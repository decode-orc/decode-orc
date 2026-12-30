/*
 * File:        picture_calibration_tool.h
 * Module:      orc-stage-plugin-video-sink
 * Purpose:     Picture Calibration, the video sink's analysis tool: sets
 *              contrast, brightness, saturation and hue from the colour bars
 *              in the sink's input
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#pragma once

#include <orc/stage/common_types.h>
#include <orc/stage/frame_id.h>
#include <orc/stage/tooling/stage_analysis_tool.h>
#include <orc/stage/tooling/stage_tool_jobs.h>
#include <orc/stage/video_frame_representation.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "decoders/picture_calibration.h"

namespace orc::picture_calibration_tool {

/// The tool's id, which projects store in their tool_refresh blocks.
inline constexpr char kToolId[] = "picture_calibration";

/// Why a search ended.
enum class SearchEnd {
  kLastFrame,    // it searched every frame of the input
  kEnoughSmpte,  // SMPTE bars were measured to the ends of their runs
  kBarsEnded,    // kQuietFrames frames searched without bars after some
  kCancelled,
  kDecodeFailed,
};

/// The fields of SMPTE bars (with their white patch) that are enough to
/// calibrate by, once their run has ended: no other kind is more reliable.
inline constexpr int32_t kFewestSmpteFields = 2;

/// Colour bars this many frames apart or fewer make one run, and a run has
/// ended once this many frames without bars (one second of NTSC) have been
/// examined beyond it on each side. The search reads each run it finds to
/// both ends before it stops, so the fit has every field of it.
inline constexpr int64_t kRunEndFrames = 30;

/// The frames searched without finding colour bars, counted at both ends,
/// after which a search that has found some stops (60 seconds of NTSC, 72 of
/// PAL). A disc's test signals sit together, a few seconds apart at most, at
/// its start or its end, so by then the search has gone well past those at
/// one end and looked at the other end for more reliable ones.
inline constexpr int64_t kQuietFrames = 1800;

/// The frames the search takes from one end of the input before it turns to
/// the other. Discs carry their test signals in their first or last frames,
/// so it searches from both ends, the start first. A frame reader reads one
/// place at a time, and on a hard disk a seek between the ends costs about
/// what reading two frames does, so the turns are kept to one every 256
/// frames (about 8 seconds of video), well under 2% of the time.
inline constexpr int64_t kEndChunkFrames = 256;

/// The frames read from an end of the input that gives no SMPTE bars before
/// it is taken to have none: about a minute. A disc can carry bars at both
/// ends that disagree, and which to use is decided by what they show
/// (choose_bars()), so the search looks at both ends before it stops.
inline constexpr int64_t kEndFrames = 7 * kEndChunkFrames;

/// The most frames decoded in one go, to keep the frames held for a decode
/// few.
inline constexpr int64_t kMaxDecodeFrames = 8;

/// What a search has read from one end of the input.
struct EndSearch {
  int64_t frames = 0;        // frames examined from this end
  int32_t smpte_fields = 0;  // fields of SMPTE bars found in them

  /// Whether this end has given SMPTE bars, or been read far enough to say
  /// that it has none.
  bool settled() const {
    return smpte_fields >= kFewestSmpteFields || frames >= kEndFrames;
  }
};

/// Whether a search has found enough to stop, having found found (all fields
/// of every kind), read start and end from the two ends of the input, and
/// examined frames_since_bars frames, at either end, since the last frame
/// with colour bars; nullopt when it must go on. Enough is kFewestSmpteFields
/// fields of SMPTE bars, or bars of any kind once kQuietFrames frames have
/// followed them, with both ends settled. The search stops only once no run
/// of bars is open as well (see open_runs()).
std::optional<SearchEnd> enough_found(
    const std::vector<chroma_sink::PatternMeasurement>& found,
    const EndSearch& start, const EndSearch& end, int64_t frames_since_bars);

/// Which ends of the runs of colour bars found may go on into frames not yet
/// examined.
struct OpenRuns {
  bool after = false;   // a run may go on after the last frame found of it
  bool before = false;  // a run may have begun before the first frame found
  bool any() const { return after || before; }
};

/// The open ends of the runs of colour bars in found. Frames are numbered
/// from 1 (frame 1 is input id first_frame_id) and examined[n] says whether
/// frame n of the input has been examined (examined[0] is not used). A frame
/// with bars leaves its run open after it while one of the kRunEndFrames
/// frames after it has not been examined, and before it likewise.
/// O(found * kRunEndFrames).
OpenRuns open_runs(const std::vector<chroma_sink::PatternMeasurement>& found,
                   const std::vector<bool>& examined, int64_t first_frame_id);

/// Decodes the input frames first to last (ids, both included) as the video
/// sink decodes them for an export and appends what measure_test_pattern()
/// finds in each field to *found. Returns false when decoding failed or was
/// cancelled.
using DecodeFrames =
    std::function<bool(FrameID first, FrameID last,
                       std::vector<chroma_sink::PatternMeasurement>* found)>;

/// The frames searched and what each field showed.
struct Scan {
  /// The frames examined, numbered from 1, as runs first-last in frame order
  /// (one at each end of the input, say): every field of them was either
  /// turned down by the pre-screen or decoded and measured. Incomplete when
  /// the search was cancelled or a decode failed.
  std::vector<std::pair<int64_t, int64_t>> searched;
  /// The frames of the input.
  int64_t input_frames = 0;
  /// The input frame id of frame 1, to number the fields measured.
  int64_t first_frame_id = 0;
  SearchEnd end = SearchEnd::kLastFrame;
  /// Fields the pre-screen passed, and the frames decoded to measure them.
  int64_t candidate_fields = 0;
  int64_t frames_decoded = 0;
  /// The fields that held colour bars, in frame order.
  std::vector<chroma_sink::PatternMeasurement> fields;

  /// How many frames were examined.
  int64_t frames_searched() const;
};

/**
 * @brief Search the input for colour bars
 *
 * Reads frames and pre-screens both fields of each undecoded
 * (chroma_sink::may_hold_colour_bars()). Runs of frames with a field that
 * passed are decoded with decode, at most kMaxDecodeFrames at a time; only
 * they are measured. It reads kEndChunkFrames frames from the start, then the
 * kEndChunkFrames before the end, then the next from the start and so on,
 * each in frame order, until the two meet. Where a run of bars may go on past
 * the frames read so far (open_runs()), it reads on from that end instead of
 * turning, and once one end is settled (EndSearch::settled()) it reads only
 * the other until that is too. It stops when enough_found() says so and no
 * run is open, checked after each frame without a candidate.
 *
 * Reads input from the calling thread only, and calls decode on it too.
 * Reports progress through context (fractions from 0 to progress_end) and
 * stops with SearchEnd::kCancelled once it is cancelled. O(frames read).
 */
Scan search(const VideoFrameRepresentation& input, const DecodeFrames& decode,
            IToolJobContext& context, double progress_end);

/// A set of colour bars: fields of one kind in frames no more than
/// kRunEndFrames apart, such as the bars at the start of a disc.
struct BarSet {
  std::vector<chroma_sink::PatternMeasurement> fields;  // in frame order
  chroma_sink::CalibrationResult measured;              // their medians
};

/// The sets of bars a calibration can be made by and the one chosen.
struct Choice {
  std::vector<BarSet> sets;  // of the most reliable kind found, frame order
  size_t chosen = 0;

  /// What the chosen set shows; not calibrated when no bars were found.
  const chroma_sink::CalibrationResult& measured() const;
};

/// Where black comes out once the picture is corrected by measured: the level
/// a picture recorded at nominal black gets, as a fraction of the
/// black-to-white excursion above black.
double corrected_black(const chroma_sink::CalibrationResult& measured);

/**
 * @brief Choose the set of bars to calibrate by
 *
 * A disc can carry bars at its start and at its end that disagree, since a
 * player's response changes across it. Of the sets of the most reliable kind,
 * the one that gives the darkest black (corrected_black()) is chosen: viewers
 * preferred that picture on the disc studied that has two. The order the sets
 * were found in, and where they lie, do not matter; of sets that give the
 * same black, the first is chosen. A set of a single field is left out where
 * another has more, so one odd field does not decide.
 */
Choice choose_bars(const Scan& scan);

/// The input frame ids, first to last, of the frames that hold the fields of
/// set, in runs of frames that follow one another: what the check decodes
/// again.
std::vector<std::pair<FrameID, FrameID>> frames_to_check(const BarSet& set);

/// The video sink parameters the tool sets.
inline constexpr char kContrastParameter[] = "contrast";
inline constexpr char kBrightnessParameter[] = "brightness";
inline constexpr char kChromaGainParameter[] = "chroma_gain";
inline constexpr char kChromaPhaseParameter[] = "chroma_phase";

/// What the frames were decoded with.
struct DecodeSettings {
  VideoSystem system = VideoSystem::NTSC;
  double blanking_level = 0.0;        // 0 IRE, decoder sample units
  chroma_sink::PictureLevels levels;  // black and 100 IRE white
  double chroma_gain = 1.0;
  double chroma_phase = 0.0;
};

/// The sink parameter values that undo a measured error.
struct Proposal {
  double contrast = 1.0;
  double brightness = 0.0;  // percent of the black-to-white excursion
  double chroma_gain = 1.0;
  // NTSC only. The PAL decoders average each line's chroma with its
  // neighbour's, whose V is inverted, so a phase error comes out as a loss of
  // saturation rather than a hue error, and chroma_phase cannot correct it.
  std::optional<double> chroma_phase;
};

/// The values that put the bars right: the luma correction absolute (the
/// frames are measured without contrast and brightness), the chroma settings
/// relative to those the frames were decoded with.
Proposal propose(const chroma_sink::CalibrationResult& measured,
                 const DecodeSettings& settings);

/// Whether decoding the frames again with the proposal applied put the bars
/// where they belong; *why says what was not, when not.
bool check_passes(const chroma_sink::CalibrationResult& check,
                  const DecodeSettings& settings, std::string* why);

/**
 * @brief The report of a calibration (exposed for tests)
 *
 * @param choice The sets of bars found in scan and the one calibrated by.
 * @param check What its frames showed decoded again with the proposal applied;
 *        nullopt when no bars were found, so nothing was checked.
 *
 * With no bars found the report succeeds and sets the four parameters to
 * their defaults, so a refreshed template never carries another disc's
 * calibration. A check that fails fails the report, which then sets nothing.
 */
StageAnalysisReport report(
    const Scan& scan, const Choice& choice, const DecodeSettings& settings,
    const std::optional<chroma_sink::CalibrationResult>& check);

}  // namespace orc::picture_calibration_tool
