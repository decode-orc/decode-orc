/*
 * File:        picture_calibration_tool.cpp
 * Module:      orc-stage-plugin-video-sink
 * Purpose:     Picture Calibration, the video sink's analysis tool
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include "picture_calibration_tool.h"

#include <orc/stage/cvbs_signal_constants.h>
#include <orc/support/frame_line_util.h>
#include <orc/support/logging.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iterator>
#include <limits>
#include <sstream>
#include <utility>

namespace orc::picture_calibration_tool {

namespace {

// How far the check may find the bars from where they belong. Decoding is
// linear in all four settings, so a right proposal leaves errors far below
// these; they catch a proposal that was not applied as measured.
constexpr double kCheckLumaGain = 0.01;
constexpr double kCheckBlackLevel = 0.005;  // of the black-to-white excursion
constexpr double kCheckChromaGain = 0.02;
constexpr double kCheckHueDegrees = 1.0;

// The sink parameters' limits (video_sink_stage.cpp).
constexpr double kMinContrast = 0.25;
constexpr double kMaxContrast = 4.0;
constexpr double kMaxBrightness = 50.0;
constexpr double kMaxChromaGain = 10.0;

// The most runs of fields of one kind the summary lists; the items list
// every field.
constexpr size_t kMaxRunsListed = 8;

// The reliability ranks (chroma_sink::reliability_rank()): SMPTE bars with
// their white patch, 75% bars, 100% bars.
constexpr int32_t kRanks = 3;

std::string fixed(double value, int digits) {
  std::ostringstream s;
  s << std::fixed << std::setprecision(digits) << value;
  return s.str();
}

std::string signed_fixed(double value, int digits) {
  return (value >= 0.0 ? "+" : "") + fixed(value, digits);
}

// An angle in degrees, in (-180, 180].
double wrap_degrees(double degrees) {
  double wrapped = std::fmod(degrees, 360.0);
  if (wrapped > 180.0) wrapped -= 360.0;
  if (wrapped <= -180.0) wrapped += 360.0;
  return wrapped;
}

double to_ire(double level, const DecodeSettings& settings) {
  return 100.0 * (level - settings.blanking_level) /
         (settings.levels.white - settings.blanking_level);
}

// The IRE of a level given as a fraction of the black-to-white excursion
// above black.
double fraction_to_ire(double fraction, const DecodeSettings& settings) {
  const double excursion = settings.levels.white - settings.levels.black;
  return to_ire(settings.levels.black + fraction * excursion, settings);
}

bool corrects_hue(const DecodeSettings& settings) {
  return settings.system == VideoSystem::NTSC;
}

// The name of the bars of a reliability rank.
const char* rank_name(int32_t rank) {
  switch (rank) {
    case 0:
      return "SMPTE bars";
    case 1:
      return "75% colour bars";
    default:
      return "100% colour bars";
  }
}

// The statistic counting the fields of a rank.
const char* rank_statistic(int32_t rank) {
  switch (rank) {
    case 0:
      return "smpteBarsFields";
    case 1:
      return "colourBars75Fields";
    default:
      return "colourBars100Fields";
  }
}

// A field numbered from 0 in the order the fields come: frame 1 field 1 is
// 0, frame 1 field 2 is 1, frame 2 field 1 is 2.
int64_t field_number(const chroma_sink::PatternMeasurement& m,
                     int64_t first_frame_id) {
  return (m.frame_index - first_frame_id) * 2 + (m.field - 1);
}

// "frame 4 field 2", numbered as the preview numbers them.
std::string field_text(int64_t field_number) {
  return "frame " + std::to_string(field_number / 2 + 1) + " field " +
         std::to_string(field_number % 2 + 1);
}

// The fields from first to last (field numbers, both included).
std::string field_run_text(int64_t first, int64_t last) {
  if (first == last) return field_text(first);
  if (first / 2 == last / 2) {
    return "frame " + std::to_string(first / 2 + 1) + " (both fields)";
  }
  return field_text(first) + " to " + field_text(last);
}

// Whether field a comes before field b in the input.
bool comes_before(const chroma_sink::PatternMeasurement& a,
                  const chroma_sink::PatternMeasurement& b) {
  return std::make_pair(a.frame_index, a.field) <
         std::make_pair(b.frame_index, b.field);
}

double median_of(std::vector<double> values) {
  std::sort(values.begin(), values.end());
  const size_t mid = values.size() / 2;
  return values.size() % 2 == 1 ? values[mid]
                                : 0.5 * (values[mid - 1] + values[mid]);
}

// The fields of one rank that follow one another, each run with the fields
// it holds.
std::vector<std::vector<const chroma_sink::PatternMeasurement*>> field_runs(
    const Scan& scan, int32_t rank) {
  std::vector<std::vector<const chroma_sink::PatternMeasurement*>> runs;
  int64_t previous = -2;  // follows no field: they are numbered from 0
  for (const auto& m : scan.fields) {
    if (chroma_sink::reliability_rank(m) != rank) continue;
    const int64_t n = field_number(m, scan.first_frame_id);
    if (n != previous + 1) runs.emplace_back();
    runs.back().push_back(&m);
    previous = n;
  }
  return runs;
}

// The runs of fields of one rank, as text with the median of what each
// showed: "frame 4 field 2 to frame 6 field 1 (luma gain 1.010, black 6.1
// IRE, saturation 84.0%, hue -1.4 degrees)".
std::string field_runs_text(
    const std::vector<std::vector<const chroma_sink::PatternMeasurement*>>&
        runs,
    const Scan& scan, const DecodeSettings& settings) {
  std::string text;
  for (size_t i = 0; i < runs.size() && i < kMaxRunsListed; ++i) {
    const auto& run = runs[i];
    std::vector<double> gain;
    std::vector<double> black;
    std::vector<double> saturation;
    std::vector<double> hue;
    for (const auto* m : run) {
      gain.push_back(m->luma_gain);
      black.push_back(m->black_level);
      saturation.push_back(m->chroma_gain);
      hue.push_back(m->chroma_phase_degrees);
    }
    if (i > 0) text += "; ";
    text += field_run_text(field_number(*run.front(), scan.first_frame_id),
                           field_number(*run.back(), scan.first_frame_id)) +
            " (luma gain " + fixed(median_of(gain), 3) + ", black " +
            fixed(fraction_to_ire(median_of(black), settings), 1) +
            " IRE, saturation " + fixed(100.0 * median_of(saturation), 1) +
            "%, hue " + signed_fixed(median_of(hue), 1) + " degrees)";
  }
  if (runs.size() > kMaxRunsListed) {
    text += "; and " + std::to_string(runs.size() - kMaxRunsListed) +
            " more runs (see the items)";
  }
  return text;
}

// The fields of each rank found.
std::vector<int64_t> fields_per_rank(const Scan& scan) {
  std::vector<int64_t> counts(kRanks, 0);
  for (const auto& m : scan.fields) {
    ++counts[static_cast<size_t>(chroma_sink::reliability_rank(m))];
  }
  return counts;
}

// The runs of frames searched: "5", "1-256".
std::vector<std::string> searched_runs(const Scan& scan) {
  std::vector<std::string> runs;
  for (const auto& [first, last] : scan.searched) {
    runs.push_back(first == last
                       ? std::to_string(first)
                       : std::to_string(first) + "-" + std::to_string(last));
  }
  return runs;
}

// The frames searched, as text: "frames 1-256 and 53746-54001".
std::string searched_text(const Scan& scan) {
  const std::vector<std::string> runs = searched_runs(scan);
  std::string text = "frames ";
  for (size_t i = 0; i < runs.size(); ++i) {
    if (i > 0) text += i + 1 == runs.size() ? " and " : ", ";
    text += runs[i];
  }
  return text;
}

// What was searched and why the search ended, in a sentence.
std::string search_text(const Scan& scan) {
  std::string text;
  if (scan.end == SearchEnd::kLastFrame &&
      scan.frames_searched() == scan.input_frames) {
    text = "Searched all " + std::to_string(scan.input_frames) + " frames";
  } else {
    text = "Searched " + searched_text(scan) + " of " +
           std::to_string(scan.input_frames);
  }
  if (scan.end == SearchEnd::kEnoughSmpte) {
    text += ", stopping once each end had given SMPTE bars or " +
            std::to_string(kEndFrames) + " frames without them";
  } else if (scan.end == SearchEnd::kBarsEnded) {
    text += ", stopping once " + std::to_string(kQuietFrames) +
            " frames had been searched since the last colour bars";
  }
  text += ". The pre-screen passed " + std::to_string(scan.candidate_fields) +
          " field(s), and the " + std::to_string(scan.frames_decoded) +
          " frame(s) holding them were decoded and measured.";
  return text;
}

const char* search_end_name(SearchEnd end) {
  switch (end) {
    case SearchEnd::kLastFrame:
      return "last_frame";
    case SearchEnd::kEnoughSmpte:
      return "enough_smpte_bars";
    case SearchEnd::kBarsEnded:
      return "bars_ended";
    case SearchEnd::kCancelled:
      return "cancelled";
    case SearchEnd::kDecodeFailed:
      return "decode_failed";
  }
  return "last_frame";
}

// "white at 96.3 IRE and black at 9.6 IRE, saturation 88.4%, hue 3.5 degrees
// off" for one result.
std::string levels_text(const chroma_sink::CalibrationResult& r,
                        const DecodeSettings& settings) {
  return "white at " +
         fixed(fraction_to_ire(r.black_level + r.luma_gain, settings), 1) +
         " IRE and black at " +
         fixed(fraction_to_ire(r.black_level, settings), 1) +
         " IRE, saturation " + fixed(100.0 * r.chroma_gain, 1) + "%, hue " +
         signed_fixed(r.chroma_phase_degrees, 1) + " degrees";
}

// Which of the fields_found fields of the most reliable kind the fit used
// (used: the numbers of its first and last field) and why, in a sentence.
std::string fit_text(const Choice& choice, int64_t fields_found,
                     const std::pair<int64_t, int64_t>& used,
                     const DecodeSettings& settings) {
  const int64_t count = choice.measured().fields_used;
  if (count == fields_found) {
    return "The fit used these " + std::to_string(count) + " field(s).";
  }
  const std::string text = "The fit used the " + std::to_string(count) +
                           " field(s) of " +
                           field_run_text(used.first, used.second);
  if (choice.sets.size() == 1) {
    return text + ", the only set of bars with more than one field.";
  }
  double next = std::numeric_limits<double>::infinity();
  for (size_t i = 0; i < choice.sets.size(); ++i) {
    if (i == choice.chosen) continue;
    next = std::min(next, corrected_black(choice.sets[i].measured));
  }
  const auto ire = [&settings](double black) {
    return fixed(fraction_to_ire(black, settings), 1) + " IRE";
  };
  return text + ", which of the " + std::to_string(choice.sets.size()) +
         " sets of bars give the darkest black: calibrated by them, black "
         "recorded at " +
         ire(0.0) + " comes out at " + ire(corrected_black(choice.measured())) +
         ", against " + ire(next) + " by the next darkest set.";
}

void add_result_statistics(const std::string& prefix,
                           const chroma_sink::CalibrationResult& r,
                           const DecodeSettings& settings,
                           StageAnalysisReport& report) {
  report.statistics[prefix + "LumaGain"] = r.luma_gain;
  report.statistics[prefix + "BlackLevelIre"] =
      fraction_to_ire(r.black_level, settings);
  report.statistics[prefix + "WhiteLevelIre"] =
      fraction_to_ire(r.black_level + r.luma_gain, settings);
  report.statistics[prefix + "Saturation"] = r.chroma_gain;
  report.statistics[prefix + "HueErrorDegrees"] = r.chroma_phase_degrees;
}

// Where the active lines of each field lie in a frame of the input: the
// sample offset of each line's first active sample, top to bottom.
struct FieldLayout {
  std::vector<size_t> offsets[2];
  int32_t width = 0;
  size_t frame_samples = 0;  // samples a frame must hold for the lines
};

FieldLayout field_layout(const SourceParameters& params) {
  FieldLayout layout;
  layout.width = params.active_video_end - params.active_video_start;
  if (layout.width <= 0 || params.frame_width_nominal <= 0) return layout;
  const auto spl = static_cast<size_t>(params.frame_width_nominal);
  const size_t field1 = field1_lines(params.system);
  const int32_t first = std::max(0, params.first_active_frame_line);
  const int32_t end =
      std::min(params.last_active_frame_line,
               params.frame_height > 0 ? params.frame_height
                                       : params.last_active_frame_line);
  // Frame line L is field line L / 2 of field 1 when L is even, of field 2
  // when odd; the flat frame holds field 1's lines, then field 2's.
  for (int32_t line = first; line < end; ++line) {
    const size_t field = static_cast<size_t>(line % 2);
    const size_t flat =
        (field == 0 ? 0 : field1) + static_cast<size_t>(line / 2);
    const size_t offset = frame_line_sample_offset(params.system, spl, flat) +
                          static_cast<size_t>(params.active_video_start);
    layout.offsets[field].push_back(offset);
    layout.frame_samples = std::max(layout.frame_samples,
                                    offset + static_cast<size_t>(layout.width));
  }
  return layout;
}

// How many fields of input frame id the pre-screen passes.
int32_t screen_frame(const VideoFrameRepresentation& input, FrameID id,
                     const FieldLayout& layout,
                     const chroma_sink::PictureLevels& levels,
                     std::vector<int16_t>& luma_copy) {
  const bool apart = input.has_separate_channels();
  const int16_t* luma = apart ? input.get_frame_luma(id) : input.get_frame(id);
  if (luma == nullptr) return 0;
  const int16_t* chroma = nullptr;
  if (apart) {
    // A pointer the source returns lasts only until its next call.
    luma_copy.assign(luma, luma + layout.frame_samples);
    luma = luma_copy.data();
    chroma = input.get_frame_chroma(id);
    if (chroma == nullptr) return 0;
  }
  int32_t passed = 0;
  for (const auto& offsets : layout.offsets) {
    chroma_sink::SourceFieldView field;
    field.width = layout.width;
    for (const size_t offset : offsets) field.lines.push_back(luma + offset);
    if (apart) {
      for (const size_t offset : offsets) {
        field.chroma_lines.push_back(chroma + offset);
      }
    }
    if (chroma_sink::may_hold_colour_bars(field, levels)) ++passed;
  }
  return passed;
}

}  // namespace

std::optional<SearchEnd> enough_found(
    const std::vector<chroma_sink::PatternMeasurement>& found,
    const EndSearch& start, const EndSearch& end, int64_t frames_since_bars) {
  if (found.empty() || !start.settled() || !end.settled()) return std::nullopt;
  int32_t smpte_fields = 0;
  for (const auto& m : found) {
    if (chroma_sink::reliability_rank(m) == 0) ++smpte_fields;
  }
  if (smpte_fields >= kFewestSmpteFields) return SearchEnd::kEnoughSmpte;
  if (frames_since_bars >= kQuietFrames) return SearchEnd::kBarsEnded;
  return std::nullopt;
}

OpenRuns open_runs(const std::vector<chroma_sink::PatternMeasurement>& found,
                   const std::vector<bool>& examined, int64_t first_frame_id) {
  std::vector<int64_t> bars;
  for (const auto& m : found) {
    bars.push_back(m.frame_index - first_frame_id + 1);
  }
  std::sort(bars.begin(), bars.end());
  bars.erase(std::unique(bars.begin(), bars.end()), bars.end());

  const int64_t last = static_cast<int64_t>(examined.size()) - 1;
  // Whether every frame of the input from a to b (both included) has been
  // examined.
  const auto all_examined = [&](int64_t a, int64_t b) {
    for (int64_t f = std::max<int64_t>(a, 1); f <= std::min(b, last); ++f) {
      if (!examined[static_cast<size_t>(f)]) return false;
    }
    return true;
  };
  OpenRuns open;
  for (const int64_t frame : bars) {
    open.after = open.after || !all_examined(frame + 1, frame + kRunEndFrames);
    open.before =
        open.before || !all_examined(frame - kRunEndFrames, frame - 1);
    if (open.after && open.before) break;
  }
  return open;
}

int64_t Scan::frames_searched() const {
  int64_t frames = 0;
  for (const auto& [first, last] : searched) frames += last - first + 1;
  return frames;
}

Scan search(const VideoFrameRepresentation& input, const DecodeFrames& decode,
            IToolJobContext& context, double progress_end) {
  Scan scan;
  const FrameIDRange range = input.frame_range();
  scan.input_frames = static_cast<int64_t>(range.count());
  scan.first_frame_id = static_cast<int64_t>(range.first);
  const int64_t last = scan.input_frames;

  const auto params = input.get_video_parameters();
  if (!params) return scan;
  const FieldLayout layout = field_layout(*params);
  const chroma_sink::PictureLevels levels{
      static_cast<double>(params->black_level),
      static_cast<double>(params->white_level)};
  const auto id_of = [&](int64_t frame) {
    return static_cast<FrameID>(scan.first_frame_id + frame - 1);
  };

  std::vector<int16_t> luma_copy;
  int64_t frames_examined = 0;
  int64_t frames_since_bars = 0;
  EndSearch from_start;
  EndSearch from_end;
  // examined[n]: frame n has been pre-screened and, where it passed,
  // decoded and measured.
  std::vector<bool> examined(static_cast<size_t>(last) + 1, false);
  const auto runs_open = [&]() {
    return open_runs(scan.fields, examined, scan.first_frame_id);
  };
  const auto may_stop = [&]() {
    const auto stop =
        enough_found(scan.fields, from_start, from_end, frames_since_bars);
    // Enough found, but a run of bars that may go on is read to its end
    // first, so the fit has all of it.
    if (!stop || runs_open().any()) return false;
    scan.end = *stop;
    return true;
  };

  // Examines frames chunk_first to chunk_last, taken from the given end of
  // the input, in order; false once the search has ended (it may stop, was
  // cancelled or a decode failed).
  const auto examine = [&](EndSearch& end, int64_t chunk_first,
                           int64_t chunk_last) {
    // Frames with a candidate field, waiting to be decoded.
    std::optional<std::pair<int64_t, int64_t>> pending;
    const auto decode_pending = [&]() {
      const auto [run_first, run_last] = *pending;
      pending.reset();
      scan.frames_decoded += run_last - run_first + 1;
      const size_t before = scan.fields.size();
      if (!decode(id_of(run_first), id_of(run_last), &scan.fields)) {
        scan.end = context.is_cancelled() ? SearchEnd::kCancelled
                                          : SearchEnd::kDecodeFailed;
        return false;
      }
      frames_examined += run_last - run_first + 1;
      end.frames += run_last - run_first + 1;
      for (int64_t f = run_first; f <= run_last; ++f) {
        examined[static_cast<size_t>(f)] = true;
      }
      if (scan.fields.size() > before) {
        int64_t last_bars = scan.fields[before].frame_index;
        for (size_t i = before; i < scan.fields.size(); ++i) {
          last_bars = std::max(last_bars, scan.fields[i].frame_index);
          if (chroma_sink::reliability_rank(scan.fields[i]) == 0) {
            ++end.smpte_fields;
          }
        }
        frames_since_bars = static_cast<int64_t>(id_of(run_last)) - last_bars;
      } else {
        frames_since_bars += run_last - run_first + 1;
      }
      return true;
    };

    for (int64_t frame = chunk_first; frame <= chunk_last; ++frame) {
      if (context.is_cancelled()) {
        scan.end = SearchEnd::kCancelled;
        return false;
      }
      const int32_t passed =
          screen_frame(input, id_of(frame), layout, levels, luma_copy);
      scan.candidate_fields += passed;
      if (pending && (passed == 0 || pending->second - pending->first + 1 >=
                                         kMaxDecodeFrames)) {
        if (!decode_pending()) return false;
      }
      if (passed > 0) {
        ORC_LOG_DEBUG("Picture Calibration: frame {} has {} field(s) to decode",
                      frame, passed);
        if (pending) {
          pending->second = frame;
        } else {
          pending = std::make_pair(frame, frame);
        }
      } else {
        examined[static_cast<size_t>(frame)] = true;
        ++frames_examined;
        ++end.frames;
        ++frames_since_bars;
        if (may_stop()) {
          scan.searched.emplace_back(chunk_first, frame);
          return false;
        }
      }

      context.report_progress(
          progress_end * static_cast<double>(frames_examined) /
              static_cast<double>(last),
          "Searching for colour bars: " + std::to_string(frames_examined) +
              " of " + std::to_string(last) + " frames, " +
              std::to_string(scan.fields.size()) + " field(s) with bars");
    }
    if (pending && !decode_pending()) return false;
    scan.searched.emplace_back(chunk_first, chunk_last);
    return !may_stop();
  };

  // From the start and the end in turn, until the two meet. The frames not
  // yet examined are those from front to back - 1.
  int64_t front = 1;        // the next frame from the start
  int64_t back = last + 1;  // the first frame searched from the end
  bool turn_to_end = false;
  while (front < back) {
    const OpenRuns open = runs_open();
    if (open.after || open.before) {
      // A run of bars open after its last frame goes on at front, and one
      // open before its first at back - 1: read on from that end.
      turn_to_end = !open.after;
    } else if (from_start.settled() != from_end.settled()) {
      turn_to_end = from_start.settled();
    }
    int64_t chunk_first = front;
    int64_t chunk_last = std::min(front + kEndChunkFrames, back) - 1;
    if (turn_to_end) {
      chunk_first = std::max(front, back - kEndChunkFrames);
      chunk_last = back - 1;
      back = chunk_first;
    } else {
      front = chunk_last + 1;
    }
    if (!examine(turn_to_end ? from_end : from_start, chunk_first,
                 chunk_last)) {
      break;
    }
    turn_to_end = !turn_to_end;
  }

  // The runs searched in frame order, joined where they meet; a search that
  // covered every frame of the input ended at its last frame.
  std::sort(scan.searched.begin(), scan.searched.end());
  std::vector<std::pair<int64_t, int64_t>> joined;
  for (const auto& run : scan.searched) {
    if (!joined.empty() && run.first <= joined.back().second + 1) {
      joined.back().second = std::max(joined.back().second, run.second);
    } else {
      joined.push_back(run);
    }
  }
  scan.searched = std::move(joined);
  if (scan.frames_searched() == last) scan.end = SearchEnd::kLastFrame;
  std::sort(scan.fields.begin(), scan.fields.end(), comes_before);
  return scan;
}

const chroma_sink::CalibrationResult& Choice::measured() const {
  static const chroma_sink::CalibrationResult kNone;
  return chosen < sets.size() ? sets[chosen].measured : kNone;
}

double corrected_black(const chroma_sink::CalibrationResult& measured) {
  // Subtracted, so that a right black gives 0 and not -0.
  return 0.0 - measured.black_level / measured.luma_gain;
}

Choice choose_bars(const Scan& scan) {
  int32_t rank = kRanks;
  for (const auto& m : scan.fields) {
    rank = std::min(rank, chroma_sink::reliability_rank(m));
  }
  Choice choice;
  size_t most_fields = 0;
  for (const auto& m : scan.fields) {
    if (chroma_sink::reliability_rank(m) != rank) continue;
    if (choice.sets.empty() ||
        m.frame_index - choice.sets.back().fields.back().frame_index >
            kRunEndFrames) {
      choice.sets.emplace_back();
    }
    choice.sets.back().fields.push_back(m);
    most_fields = std::max(most_fields, choice.sets.back().fields.size());
  }
  if (most_fields > 1) {
    choice.sets.erase(
        std::remove_if(choice.sets.begin(), choice.sets.end(),
                       [](const BarSet& s) { return s.fields.size() == 1; }),
        choice.sets.end());
  }
  for (BarSet& set : choice.sets) {
    set.measured = chroma_sink::fit_picture_calibration(set.fields);
  }
  const auto darkest = std::min_element(choice.sets.begin(), choice.sets.end(),
                                        [](const BarSet& a, const BarSet& b) {
                                          return corrected_black(a.measured) <
                                                 corrected_black(b.measured);
                                        });
  choice.chosen =
      static_cast<size_t>(std::distance(choice.sets.begin(), darkest));
  return choice;
}

std::vector<std::pair<FrameID, FrameID>> frames_to_check(const BarSet& set) {
  std::vector<int64_t> frames;
  for (const auto& m : set.fields) frames.push_back(m.frame_index);
  frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
  std::vector<std::pair<FrameID, FrameID>> runs;
  for (const int64_t frame : frames) {
    const auto id = static_cast<FrameID>(frame);
    if (!runs.empty() && id == runs.back().second + 1 &&
        static_cast<int64_t>(id - runs.back().first) < kMaxDecodeFrames) {
      runs.back().second = id;
    } else {
      runs.emplace_back(id, id);
    }
  }
  return runs;
}

Proposal propose(const chroma_sink::CalibrationResult& measured,
                 const DecodeSettings& settings) {
  Proposal p;
  p.contrast = std::clamp(1.0 / measured.luma_gain, kMinContrast, kMaxContrast);
  p.brightness = std::clamp(100.0 * corrected_black(measured), -kMaxBrightness,
                            kMaxBrightness);
  p.chroma_gain = std::clamp(settings.chroma_gain / measured.chroma_gain, 0.0,
                             kMaxChromaGain);
  if (corrects_hue(settings)) {
    p.chroma_phase =
        wrap_degrees(settings.chroma_phase - measured.chroma_phase_degrees);
  }
  return p;
}

bool check_passes(const chroma_sink::CalibrationResult& check,
                  const DecodeSettings& settings, std::string* why) {
  std::string problems;
  const auto note = [&problems](const std::string& problem) {
    problems += (problems.empty() ? "" : ", ") + problem;
  };
  if (!check.calibrated) {
    note("no colour bars were found");
  } else {
    if (std::abs(check.luma_gain - 1.0) > kCheckLumaGain) {
      note("luma gain " + fixed(check.luma_gain, 3));
    }
    if (std::abs(check.black_level) > kCheckBlackLevel) {
      note("black at " +
           fixed(fraction_to_ire(check.black_level, settings), 1) + " IRE");
    }
    if (std::abs(check.chroma_gain - 1.0) > kCheckChromaGain) {
      note("saturation " + fixed(100.0 * check.chroma_gain, 1) + "%");
    }
    if (corrects_hue(settings) &&
        std::abs(check.chroma_phase_degrees) > kCheckHueDegrees) {
      note("hue " + signed_fixed(check.chroma_phase_degrees, 1) + " degrees");
    }
  }
  if (why != nullptr) *why = problems;
  return problems.empty();
}

StageAnalysisReport report(
    const Scan& scan, const Choice& choice, const DecodeSettings& settings,
    const std::optional<chroma_sink::CalibrationResult>& check) {
  const chroma_sink::CalibrationResult& measured = choice.measured();
  // The fields the fit used, by number: the first and last of the chosen set.
  std::pair<int64_t, int64_t> used_fields{0, -1};
  if (measured.calibrated) {
    const auto& fields = choice.sets[choice.chosen].fields;
    used_fields = {field_number(fields.front(), scan.first_frame_id),
                   field_number(fields.back(), scan.first_frame_id)};
  }
  StageAnalysisReport r;
  r.status = StageAnalysisReport::Status::Success;

  for (const auto& m : scan.fields) {
    StageAnalysisItem item;
    item.type = chroma_sink::to_string(m.kind);
    const int64_t index = m.frame_index - scan.first_frame_id;
    const int64_t number = field_number(m, scan.first_frame_id);
    const bool used = chroma_sink::reliability_rank(m) == measured.rank &&
                      number >= used_fields.first &&
                      number <= used_fields.second;
    item.start_frame = index;
    item.end_frame = index;
    item.message = "preview " + field_text(number) + ": " +
                   rank_name(chroma_sink::reliability_rank(m)) +
                   (used ? " (used)" : " (not used)") + ", luma gain " +
                   fixed(m.luma_gain, 3) + ", black " +
                   signed_fixed(m.black_level, 3) + ", saturation " +
                   fixed(m.chroma_gain, 3) + ", hue " +
                   signed_fixed(m.chroma_phase_degrees, 1) + " degrees";
    item.data["field"] = static_cast<int64_t>(m.field);
    item.data["barAmplitude"] = m.bar_amplitude;
    item.data["whiteReference"] = m.white_reference;
    item.data["used"] = used;
    item.data["lumaGain"] = m.luma_gain;
    item.data["blackLevel"] = m.black_level;
    item.data["saturation"] = m.chroma_gain;
    item.data["hueErrorDegrees"] = m.chroma_phase_degrees;
    item.data["lumaRmsError"] = m.luma_rms_error;
    item.data["chromaRmsError"] = m.chroma_rms_error;
    r.items.push_back(std::move(item));
  }

  r.statistics["fieldsMeasured"] = static_cast<int64_t>(scan.fields.size());
  r.statistics["searchEnd"] = std::string(search_end_name(scan.end));
  r.statistics["framesSearched"] = scan.frames_searched();
  std::string searched_list;
  for (const std::string& run : searched_runs(scan)) {
    searched_list += (searched_list.empty() ? "" : ", ") + run;
  }
  r.statistics["searchedFrames"] = searched_list;
  r.statistics["inputFrames"] = scan.input_frames;
  r.statistics["candidateFields"] = scan.candidate_fields;
  r.statistics["framesDecoded"] = scan.frames_decoded;
  const std::vector<int64_t> per_rank = fields_per_rank(scan);
  for (int32_t rank = 0; rank < kRanks; ++rank) {
    r.statistics[rank_statistic(rank)] = per_rank[static_cast<size_t>(rank)];
  }

  // Where each kind was found, most reliable first.
  std::string found;
  for (int32_t rank = 0; rank < kRanks; ++rank) {
    const int64_t count = per_rank[static_cast<size_t>(rank)];
    if (count == 0) continue;
    const auto runs = field_runs(scan, rank);
    found += std::string(rank_name(rank)) +
             (rank == 0 ? " (with their 100% white patch)" : "") + " in " +
             std::to_string(count) +
             " field(s): " + field_runs_text(runs, scan, settings) + ".";
    if (measured.calibrated && rank == measured.rank) {
      found += " " + fit_text(choice, count, used_fields, settings);
    } else if (measured.calibrated) {
      found += std::string(" Not used: the ") + rank_name(measured.rank) +
               " are more reliable.";
    }
    found += "\n";
  }
  const std::string searched = search_text(scan);

  if (!measured.calibrated) {
    r.summary = "No colour bars were found. " + searched +
                "\nApply to Stage returns contrast, brightness, chroma_gain "
                "and chroma_phase to their defaults, leaving the picture as "
                "decoded.";
    r.parameter_changes[kContrastParameter] = 1.0;
    r.parameter_changes[kBrightnessParameter] = 0.0;
    r.parameter_changes[kChromaGainParameter] = 1.0;
    r.parameter_changes[kChromaPhaseParameter] = 0.0;
    return r;
  }

  r.statistics["pattern"] = std::string(rank_name(measured.rank));
  r.statistics["barSets"] = static_cast<int64_t>(choice.sets.size());
  r.statistics["fieldsUsed"] = static_cast<int64_t>(measured.fields_used);
  add_result_statistics("measured", measured, settings, r);
  r.statistics["lumaGainSpread"] = measured.luma_gain_spread;
  r.statistics["blackLevelSpread"] = measured.black_level_spread;
  r.statistics["saturationSpread"] = measured.chroma_gain_spread;
  r.statistics["hueSpreadDegrees"] = measured.chroma_phase_spread_degrees;

  std::string summary =
      found + searched + "\nAs decoded (chroma_gain " +
      fixed(settings.chroma_gain, 3) + ", chroma_phase " +
      fixed(settings.chroma_phase, 1) +
      "), the median of the fields used: " + levels_text(measured, settings) +
      ". They belong at " + fixed(fraction_to_ire(1.0, settings), 1) + " and " +
      fixed(fraction_to_ire(0.0, settings), 1) + " IRE, 100% and 0 degrees.";
  if (!corrects_hue(settings)) {
    summary +=
        "\nThe PAL decoders average hue errors out between lines, so "
        "chroma_phase is left as it is.";
  }

  std::string why;
  if (!check || !check_passes(*check, settings, &why)) {
    r.status = StageAnalysisReport::Status::Failed;
    r.summary = summary +
                "\nDecoding those fields' frames again with the corrected "
                "values did not put the bars right (" +
                (why.empty() ? std::string("not checked") : why) +
                "), so nothing is set.";
    if (check && check->calibrated) {
      add_result_statistics("check", *check, settings, r);
    }
    return r;
  }

  add_result_statistics("check", *check, settings, r);
  const Proposal p = propose(measured, settings);
  r.parameter_changes[kContrastParameter] = p.contrast;
  r.parameter_changes[kBrightnessParameter] = p.brightness;
  r.parameter_changes[kChromaGainParameter] = p.chroma_gain;
  if (p.chroma_phase) {
    r.parameter_changes[kChromaPhaseParameter] = *p.chroma_phase;
  }

  summary +=
      "\nThose fields' frames decoded again with the corrected values: " +
      levels_text(*check, settings) + ".\nApply to Stage sets contrast " +
      fixed(p.contrast, 4) + ", brightness " + signed_fixed(p.brightness, 2) +
      "%, chroma_gain " + fixed(p.chroma_gain, 4) +
      (p.chroma_phase ? ", chroma_phase " + fixed(*p.chroma_phase, 2)
                      : std::string()) +
      ".";
  r.summary = summary;
  return r;
}

}  // namespace orc::picture_calibration_tool
