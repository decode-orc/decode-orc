/*
 * File:        picture_calibration_tool_test.cpp
 * Module:      orc-core-tests
 * Purpose:     Unit tests for the video sink's Picture Calibration tool:
 *              its search, the bars it chooses, the values it proposes, its
 *              check and its report
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include "../../../../orc/plugins/stages/sinks/common/picture_calibration_tool.h"

#include <gtest/gtest.h>
#include <orc/stage/cvbs_signal_constants.h>
#include <orc/support/frame_line_util.h>

#include <cmath>
#include <complex>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../../include/fake_tool_job_context.h"

namespace orc_unit_test {
namespace {

namespace tool = orc::picture_calibration_tool;
using orc::StageAnalysisReport;
using orc::chroma_sink::CalibrationResult;
using orc::chroma_sink::PatternMeasurement;

constexpr double kPi = 3.14159265358979323846;

tool::DecodeSettings ntsc() {
  tool::DecodeSettings s;
  s.system = orc::VideoSystem::NTSC;
  s.blanking_level = 240.0;
  s.levels = {282.0, 800.0};
  return s;
}

tool::DecodeSettings pal() {
  tool::DecodeSettings s;
  s.system = orc::VideoSystem::PAL;
  s.blanking_level = 256.0;
  s.levels = {256.0, 844.0};
  return s;
}

CalibrationResult measured(double luma_gain, double black, double chroma_gain,
                           double phase) {
  CalibrationResult r;
  r.calibrated = true;
  r.rank = 0;
  r.fields_used = 3;
  r.luma_gain = luma_gain;
  r.black_level = black;
  r.chroma_gain = chroma_gain;
  r.chroma_phase_degrees = phase;
  return r;
}

CalibrationResult perfect() { return measured(1.0, 0.0, 1.0, 0.0); }

// The choice of what measured shows, for the bars found in scan.
tool::Choice choice_of(const tool::Scan& scan,
                       const CalibrationResult& measured) {
  tool::Choice choice = tool::choose_bars(scan);
  choice.sets.at(choice.chosen).measured = measured;
  return choice;
}

// A search of frames 1-20 of a 54001-frame input that found SMPTE bars in
// fields fields, from frame 4 field 1 on.
tool::Scan scan_of(int fields) {
  tool::Scan scan;
  scan.searched = {{1, 20}};
  scan.input_frames = 54001;
  scan.first_frame_id = 100;
  scan.candidate_fields = fields;
  scan.frames_decoded = (fields + 1) / 2;
  for (int i = 0; i < fields; ++i) {
    PatternMeasurement m;
    m.kind = orc::chroma_sink::TestPatternKind::kSmpteBars;
    m.white_reference = true;
    m.frame_index = 103 + i / 2;
    m.field = 1 + i % 2;
    scan.fields.push_back(m);
  }
  return scan;
}

double number(const StageAnalysisReport& r, const std::string& name) {
  return std::get<double>(r.parameter_changes.at(name));
}

// A field of bars of a reliability rank: 0 SMPTE bars with their white
// patch, 1 75% bars, 2 100% bars.
PatternMeasurement bars_field(int64_t frame_id, int32_t field, int32_t rank) {
  PatternMeasurement m;
  m.frame_index = frame_id;
  m.field = field;
  m.white_reference = rank == 0;
  m.kind = rank == 0 ? orc::chroma_sink::TestPatternKind::kSmpteBars
                     : orc::chroma_sink::TestPatternKind::kColourBars;
  m.bar_amplitude = rank == 2 ? 1.0 : 0.75;
  return m;
}

// How BarsSource carries its signal.
struct SignalForm {
  orc::VideoSystem system = orc::VideoSystem::NTSC;
  bool separate = false;  // luma and chroma apart (YC), not composite
};

// A source whose frames are 75% colour bars, black, or missing (no picture),
// by frame number (from 1). Frames carry the signal undecoded: composite, or
// luma and chroma apart with the chroma about a DC level of 512.
class BarsSource : public orc::VideoFrameRepresentation {
 public:
  BarsSource(int64_t frames, std::set<int64_t> bars,
             std::set<int64_t> missing = {}, SignalForm form = {})
      : frames_(frames),
        bars_(std::move(bars)),
        missing_(std::move(missing)),
        separate_(form.separate) {
    const bool pal = form.system == orc::VideoSystem::PAL;
    params_.system = form.system;
    params_.frame_width_nominal = pal ? 1135 : orc::kNtscSamplesPerLine;
    params_.frame_height = pal ? orc::kPalFrameLines : orc::kNtscFrameLines;
    params_.blanking_level = pal ? orc::kPalBlanking : orc::kNtscBlanking;
    params_.black_level = pal ? orc::kPalBlack : orc::kNtscBlack;
    params_.white_level = pal ? orc::kPalWhite : orc::kNtscWhite;
    params_.active_video_start =
        pal ? orc::kPalActiveVideoStart : orc::kNtscActiveVideoStart;
    params_.active_video_end =
        pal ? orc::kPalActiveVideoEnd : orc::kNtscActiveVideoEnd;
    params_.first_active_frame_line =
        pal ? orc::kPalFirstActiveFrameLine : orc::kNtscFirstActiveFrameLine;
    params_.last_active_frame_line =
        pal ? orc::kPalLastActiveFrameLine : orc::kNtscLastActiveFrameLine;

    const auto spl = static_cast<size_t>(params_.frame_width_nominal);
    const auto lines = static_cast<size_t>(params_.frame_height);
    const size_t samples =
        orc::frame_line_sample_offset(form.system, spl, lines - 1) +
        orc::frame_line_sample_count(form.system, spl, lines - 1);
    const auto black = static_cast<sample_type>(params_.black_level);
    black_.assign(samples, black);
    colour_ = black_;
    chroma_.assign(samples, kChromaDc);
    // Grey, yellow, cyan, green, magenta, red, blue at 75%.
    const double rgb[7][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0},
                              {1, 0, 1}, {1, 0, 0}, {0, 0, 1}};
    const double excursion = params_.white_level - params_.black_level;
    const int32_t width = params_.active_video_end - params_.active_video_start;
    for (size_t flat = 0; flat < lines; ++flat) {
      const size_t at = orc::frame_line_sample_offset(form.system, spl, flat) +
                        static_cast<size_t>(params_.active_video_start);
      // NTSC's subcarrier inverts from line to line; PAL's moves on by
      // three quarters of a cycle, and its V switches.
      const double line_phase = pal ? 1.5 * kPi * static_cast<double>(flat)
                                    : kPi * static_cast<double>(flat);
      const double v_sign = pal && flat % 2 == 1 ? -1.0 : 1.0;
      for (int32_t x = 0; x < width; ++x) {
        const double* c = rgb[x * 7 / width];
        const double y = 0.75 * (0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]);
        const std::complex<double> chroma(0.492 * (0.75 * c[2] - y),
                                          v_sign * 0.877 * (0.75 * c[0] - y));
        const double carrier =
            excursion *
            (chroma * std::polar(1.0, 0.5 * kPi * x + line_phase)).real();
        const double luma = params_.black_level + excursion * y;
        if (separate_) {
          colour_[at + x] = static_cast<sample_type>(std::lround(luma));
          chroma_[at + x] =
              static_cast<sample_type>(std::lround(kChromaDc + carrier));
        } else {
          colour_[at + x] =
              static_cast<sample_type>(std::lround(luma + carrier));
        }
      }
    }
  }

  orc::FrameIDRange frame_range() const override {
    return {kFirstId, kFirstId + static_cast<orc::FrameID>(frames_) - 1};
  }
  size_t frame_count() const override { return static_cast<size_t>(frames_); }
  bool has_frame(orc::FrameID id) const override {
    return id >= kFirstId && id < kFirstId + static_cast<orc::FrameID>(frames_);
  }
  std::optional<orc::FrameDescriptor> get_frame_descriptor(
      orc::FrameID) const override {
    return std::nullopt;
  }
  const sample_type* get_frame(orc::FrameID id) const override {
    if (!has_frame(id)) return nullptr;
    const auto frame = static_cast<int64_t>(id - kFirstId) + 1;
    if (missing_.count(frame) > 0) return nullptr;
    return bars_.count(frame) > 0 ? colour_.data() : black_.data();
  }
  std::vector<sample_type> get_frame_copy(orc::FrameID id) const override {
    const sample_type* frame = get_frame(id);
    return frame ? std::vector<sample_type>(frame, frame + black_.size())
                 : std::vector<sample_type>{};
  }
  bool has_separate_channels() const override { return separate_; }
  const sample_type* get_frame_luma(orc::FrameID id) const override {
    return separate_ ? get_frame(id) : nullptr;
  }
  const sample_type* get_frame_chroma(orc::FrameID id) const override {
    if (!separate_ || get_frame(id) == nullptr) return nullptr;
    const auto frame = static_cast<int64_t>(id - kFirstId) + 1;
    // A neutral chroma channel for frames without bars.
    return bars_.count(frame) > 0 ? chroma_.data() : neutral_chroma();
  }
  std::optional<orc::SourceParameters> get_video_parameters() const override {
    return params_;
  }

  // The input frame id of frame 1.
  static constexpr orc::FrameID kFirstId = 100;

 private:
  static constexpr sample_type kChromaDc = 512;

  const sample_type* neutral_chroma() const {
    if (neutral_.empty()) neutral_.assign(chroma_.size(), kChromaDc);
    return neutral_.data();
  }

  int64_t frames_;
  std::set<int64_t> bars_;
  std::set<int64_t> missing_;
  bool separate_;
  orc::SourceParameters params_;
  std::vector<sample_type> black_;
  std::vector<sample_type> colour_;
  std::vector<sample_type> chroma_;
  mutable std::vector<sample_type> neutral_;
};

// A decode that finds bars of rank in both fields of the frames of bars (by
// frame number, from 1), and records what it was asked to decode.
struct FakeDecode {
  std::set<int64_t> bars;
  int32_t rank = 0;
  bool fails = false;
  std::vector<std::pair<orc::FrameID, orc::FrameID>> calls;

  tool::DecodeFrames function() {
    return [this](orc::FrameID first, orc::FrameID last,
                  std::vector<PatternMeasurement>* found) {
      calls.emplace_back(first, last);
      if (fails) return false;
      for (orc::FrameID id = first; id <= last; ++id) {
        const auto frame = static_cast<int64_t>(id - BarsSource::kFirstId) + 1;
        if (bars.count(frame) == 0) continue;
        for (int32_t field = 1; field <= 2; ++field) {
          found->push_back(bars_field(static_cast<int64_t>(id), field, rank));
        }
      }
      return true;
    };
  }
};

using Calls = std::vector<std::pair<orc::FrameID, orc::FrameID>>;
using Runs = std::vector<std::pair<int64_t, int64_t>>;

// The frames from first to last, both included.
std::set<int64_t> frames(int64_t first, int64_t last) {
  std::set<int64_t> out;
  for (int64_t f = first; f <= last; ++f) out.insert(f);
  return out;
}

// Every frame of 1..count but those of keep: frames without a picture,
// which the pre-screen passes over at no cost.
std::set<int64_t> all_but(int64_t count, const std::set<int64_t>& keep) {
  std::set<int64_t> out;
  for (int64_t f = 1; f <= count; ++f) {
    if (keep.count(f) == 0) out.insert(f);
  }
  return out;
}

}  // namespace

namespace {

// An end of the input read far enough without SMPTE bars.
constexpr tool::EndSearch kReadFar{tool::kEndFrames, 0};

// Frames 1..count, those from first to last (both included) examined.
std::vector<bool> examined(int64_t count, int64_t first, int64_t last) {
  std::vector<bool> out(static_cast<size_t>(count) + 1, false);
  for (int64_t f = first; f <= last; ++f) out[static_cast<size_t>(f)] = true;
  return out;
}

}  // namespace

TEST(PictureCalibrationToolTest, EnoughFound_TwoFieldsOfSmpteBarsAreEnough) {
  // Whether their run has ended is open_runs()'s to say.
  std::vector<PatternMeasurement> found;
  EXPECT_FALSE(tool::enough_found(found, kReadFar, kReadFar, 5000));
  found.push_back(bars_field(500, 2, 0));
  EXPECT_FALSE(tool::enough_found(found, kReadFar, kReadFar, 0));
  found.push_back(bars_field(501, 1, 0));
  EXPECT_EQ(tool::enough_found(found, kReadFar, kReadFar, 0),
            tool::SearchEnd::kEnoughSmpte);
}

TEST(PictureCalibrationToolTest, EnoughFound_BothEndsMustBeSettled) {
  // SMPTE bars at the start do not stop the search until the end has given
  // some too, or been read far enough to have none.
  const std::vector<PatternMeasurement> found = {bars_field(103, 1, 0),
                                                 bars_field(103, 2, 0)};
  const tool::EndSearch with_bars{256, 2};
  EXPECT_FALSE(tool::enough_found(found, with_bars, {}, 5000));
  EXPECT_FALSE(
      tool::enough_found(found, with_bars, {tool::kEndFrames - 1, 1}, 5000));
  EXPECT_TRUE(tool::enough_found(found, with_bars, with_bars, 0));
  EXPECT_TRUE(tool::enough_found(found, with_bars, kReadFar, 0));
  EXPECT_FALSE(tool::enough_found(found, {}, with_bars, 0));
}

TEST(PictureCalibrationToolTest, EnoughFound_AQuietStretchAfterOtherBars) {
  // Plenty of 75% bars do not stop the search: SMPTE bars may follow.
  std::vector<PatternMeasurement> found;
  for (int i = 0; i < 40; ++i) found.push_back(bars_field(10 + i / 2, 1, 1));
  EXPECT_FALSE(
      tool::enough_found(found, kReadFar, kReadFar, tool::kQuietFrames - 1));
  EXPECT_EQ(tool::enough_found(found, kReadFar, kReadFar, tool::kQuietFrames),
            tool::SearchEnd::kBarsEnded);
}

TEST(PictureCalibrationToolTest, OpenRuns_ARunIsOpenUntilASecondAfterItIsRead) {
  // Bars in frames 41-48 of 1000 (frame 1 is id 100), read from frame 1.
  std::vector<PatternMeasurement> found;
  for (int64_t f = 41; f <= 48; ++f) found.push_back(bars_field(99 + f, 1, 0));
  const int64_t end = 48 + tool::kRunEndFrames;
  const auto open = tool::open_runs(found, examined(1000, 1, end - 1), 100);
  EXPECT_TRUE(open.after);
  EXPECT_FALSE(open.before);
  EXPECT_FALSE(tool::open_runs(found, examined(1000, 1, 48), 100).before);
  EXPECT_FALSE(tool::open_runs(found, examined(1000, 1, end), 100).any());
}

TEST(PictureCalibrationToolTest, OpenRuns_ARunReadFromTheEndIsOpenBeforeIt) {
  // Bars in frames 745-750, read from frame 745 to the end: the frames
  // before them are not yet examined.
  std::vector<PatternMeasurement> found;
  for (int64_t f = 745; f <= 750; ++f)
    found.push_back(bars_field(99 + f, 2, 0));
  auto seen = examined(1000, 745, 1000);
  const auto open = tool::open_runs(found, seen, 100);
  EXPECT_TRUE(open.before);
  EXPECT_FALSE(open.after);
  for (int64_t f = 745 - tool::kRunEndFrames; f < 745; ++f) {
    seen[static_cast<size_t>(f)] = true;
  }
  EXPECT_FALSE(tool::open_runs(found, seen, 100).any());
}

TEST(PictureCalibrationToolTest, OpenRuns_TheEdgesOfTheInputCloseARun) {
  // Bars in the first and last frames of the input, all of which was read:
  // nothing lies beyond either. A frame between them not yet read leaves
  // both open.
  const std::vector<PatternMeasurement> found = {bars_field(100, 1, 0),
                                                 bars_field(119, 2, 1)};
  auto seen = examined(20, 1, 20);
  EXPECT_FALSE(tool::open_runs(found, seen, 100).any());
  seen[10] = false;
  const auto open = tool::open_runs(found, seen, 100);
  EXPECT_TRUE(open.after);
  EXPECT_TRUE(open.before);
}

TEST(PictureCalibrationToolTest, Search_DecodesOnlyFramesThePreScreenPasses) {
  const BarsSource source(30, {5, 6});
  FakeDecode decode{{5, 6}, 1};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{104, 105}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kLastFrame);
  EXPECT_EQ(scan.searched, (Runs{{1, 30}}));
  EXPECT_EQ(scan.input_frames, 30);
  EXPECT_EQ(scan.first_frame_id, 100);
  EXPECT_EQ(scan.candidate_fields, 4);
  EXPECT_EQ(scan.frames_decoded, 2);
  EXPECT_EQ(scan.fields.size(), 4U);
  EXPECT_DOUBLE_EQ(job.fractions.back(), 0.9);
  EXPECT_EQ(job.texts.back(),
            "Searching for colour bars: 30 of 30 frames, 4 field(s) with bars");
}

TEST(PictureCalibrationToolTest, Search_ReadsPalFramesAndLumaChromaSources) {
  // PAL's lines are not all the same length, and a YC source's chroma comes
  // apart from its luma.
  for (const SignalForm form : {SignalForm{orc::VideoSystem::PAL, false},
                                SignalForm{orc::VideoSystem::PAL, true},
                                SignalForm{orc::VideoSystem::NTSC, true}}) {
    const BarsSource source(12, {7}, {}, form);
    FakeDecode decode{{7}, 1};
    FakeToolJobContext job({});
    const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
    EXPECT_EQ(decode.calls, (Calls{{106, 106}}))
        << static_cast<int>(form.system) << " " << form.separate;
    EXPECT_EQ(scan.candidate_fields, 2);
  }
}

TEST(PictureCalibrationToolTest, Search_ReadsBothEndsForSmpteBars) {
  // SMPTE bars in the first frames and in the last two, as some discs carry:
  // finding the first does not end the search, and it stops once it has
  // both, without the middle.
  const int64_t count = 5000;
  const std::set<int64_t> bars = {4, 5, 6, 4999, 5000};
  const BarsSource source(count, bars, all_but(count, bars));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{103, 105}, {5098, 5099}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kEnoughSmpte);
  EXPECT_EQ(scan.searched, (Runs{{1, tool::kEndChunkFrames},
                                 {count - tool::kEndChunkFrames + 1, count}}));
  EXPECT_EQ(scan.fields.size(), 10U);
}

TEST(PictureCalibrationToolTest, Search_BarsAtTheStartOnly) {
  // The end is read for kEndFrames frames before it is taken to have none.
  const int64_t count = 5000;
  const std::set<int64_t> bars = {3, 4, 5, 20, 21};
  const BarsSource source(count, bars, all_but(count, bars));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{102, 104}, {119, 120}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kEnoughSmpte);
  EXPECT_EQ(scan.searched, (Runs{{1, tool::kEndChunkFrames},
                                 {count - tool::kEndFrames + 1, count}}));
}

TEST(PictureCalibrationToolTest, Search_BarsAtTheEndOnly) {
  // Frames 500-503 pass the pre-screen and turn out to hold no bars.
  const int64_t count = 5000;
  const std::set<int64_t> bars = frames(4990, 4992);
  std::set<int64_t> passed = frames(500, 503);
  passed.insert(bars.begin(), bars.end());
  const BarsSource source(count, passed, all_but(count, passed));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{5089, 5091}, {599, 602}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kEnoughSmpte);
  EXPECT_EQ(scan.searched, (Runs{{1, tool::kEndFrames},
                                 {count - tool::kEndChunkFrames + 1, count}}));
}

TEST(PictureCalibrationToolTest, Search_ReadsOnFromTheStartThroughARun) {
  // A run of bars across the end of the first kEndChunkFrames frames: the
  // search reads on from the start rather than turn to the end.
  const int64_t count = 5000;
  const std::set<int64_t> bars = frames(250, 262);
  const BarsSource source(count, bars, all_but(count, bars));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{349, 355}, {356, 361}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kEnoughSmpte);
  EXPECT_EQ(scan.searched, (Runs{{1, 2 * tool::kEndChunkFrames},
                                 {count - tool::kEndFrames + 1, count}}));
  EXPECT_EQ(scan.fields.size(), 26U);
}

TEST(PictureCalibrationToolTest, Search_ReadsBackFromTheEndThroughARun) {
  // A run of bars across the start of the last kEndChunkFrames frames: the
  // search takes the frames before those next, rather than turn to the
  // start.
  const int64_t count = 5000;
  const std::set<int64_t> bars = frames(4740, 4750);
  const BarsSource source(count, bars, all_but(count, bars));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{4844, 4849}, {4839, 4843}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kEnoughSmpte);
  EXPECT_EQ(scan.searched,
            (Runs{{1, tool::kEndFrames},
                  {count - 2 * tool::kEndChunkFrames + 1, count}}));
  EXPECT_EQ(scan.fields.size(), 22U);
}

TEST(PictureCalibrationToolTest, Search_ReadsARunToItsEndBeforeItStops) {
  // The end has given its bars when a run of 11 frames comes up at the
  // start. The first 8 decoded are enough fields; the rest are read too.
  const int64_t count = 5000;
  std::set<int64_t> bars = frames(300, 310);
  bars.insert(count);
  const BarsSource source(count, bars, all_but(count, bars));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{5099, 5099}, {399, 406}, {407, 409}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kEnoughSmpte);
  EXPECT_EQ(scan.searched, (Runs{{1, 310 + tool::kRunEndFrames},
                                 {count - tool::kEndChunkFrames + 1, count}}));
  // In frame order, not as they were found.
  EXPECT_EQ(scan.fields.front().frame_index, 399);
  EXPECT_EQ(scan.fields.back().frame_index, 5099);
}

TEST(PictureCalibrationToolTest, Search_TakesTheStartFirstThenTheEnd) {
  // 75% bars near both ends: the start's are decoded first. Neither end's
  // bars are enough to stop, so the whole input is searched, and the fields
  // come out in frame order.
  const int64_t count = 1000;
  const std::set<int64_t> bars = {10, 995};
  const BarsSource source(count, bars, all_but(count, bars));
  FakeDecode decode{bars, 1};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{109, 109}, {1094, 1094}}));
  EXPECT_EQ(scan.end, tool::SearchEnd::kLastFrame);
  EXPECT_EQ(scan.searched, (Runs{{1, count}}));
  ASSERT_EQ(scan.fields.size(), 4U);
  EXPECT_EQ(scan.fields.front().frame_index, 109);
  EXPECT_EQ(scan.fields.back().frame_index, 1094);
  EXPECT_DOUBLE_EQ(job.fractions.back(), 0.9);
}

TEST(PictureCalibrationToolTest, Search_StopsAQuietStretchAfterOtherBars) {
  // 75% bars in frames 2 and 1700, then frames without bars: the search stops
  // kQuietFrames frames later, counted at both ends. Some of those pass the
  // pre-screen and turn out to hold none when decoded.
  const int64_t count = 9000;
  std::set<int64_t> passed = frames(1800, 1809);
  passed.insert({2, 1700});
  const BarsSource source(count, passed, all_but(count, passed));
  FakeDecode decode{{2, 1700}, 1};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls,
            (Calls{{101, 101}, {1799, 1799}, {1899, 1906}, {1907, 1908}}));
  EXPECT_EQ(scan.frames_decoded, 12);
  EXPECT_EQ(scan.end, tool::SearchEnd::kBarsEnded);
  // By then the end had been read for kEndFrames frames, all but one chunk
  // of them before frame 1700.
  EXPECT_EQ(
      scan.frames_searched(),
      1700 + tool::kEndFrames - tool::kEndChunkFrames + tool::kQuietFrames);
}

TEST(PictureCalibrationToolTest, Search_FindsTheBarsOfTheDiscsStudied) {
  // Where the LaserDiscs the tool was developed on carry their bars: the
  // length of the side, the frames with bars and their kind. Each search must
  // find every frame of them, reading only this much of the disc.
  struct DiscLayout {
    const char* disc;
    int64_t frames;
    std::vector<std::pair<int64_t, int64_t>> bars;
    int32_t rank;  // 0 SMPTE bars, 1 75% bars
    Runs searched;
    tool::SearchEnd end;
  };
  const std::vector<DiscLayout> discs = {
      {"Road Runner II: at both ends",
       54001,
       {{4, 6}, {54000, 54001}},
       0,
       {{1, 256}, {53746, 54001}},
       tool::SearchEnd::kEnoughSmpte},
      {"Freedom Fighter: near the start",
       43616,
       {{41, 89}},
       0,
       {{1, 256}, {41825, 43616}},
       tool::SearchEnd::kEnoughSmpte},
      {"Laser GrandPrix: 1,500 frames from the end",
       29701,
       {{28043, 28192}},
       0,
       {{1, 1792}, {27910, 29701}},
       tool::SearchEnd::kEnoughSmpte},
      {"Top Gear V.1-11: 75% bars, 1,350 frames from the end",
       52201,
       {{50400, 50849}},
       1,
       {{1, 2560}, {49130, 49137}, {49386, 52201}},
       tool::SearchEnd::kBarsEnded},
  };
  for (const DiscLayout& disc : discs) {
    SCOPED_TRACE(disc.disc);
    std::set<int64_t> bars;
    for (const auto& [first, last] : disc.bars) {
      bars.merge(frames(first, last));
    }
    const BarsSource source(disc.frames, bars, all_but(disc.frames, bars));
    FakeDecode decode{bars, disc.rank};
    FakeToolJobContext job({});
    const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
    EXPECT_EQ(scan.fields.size(), 2 * bars.size());
    EXPECT_EQ(scan.searched, disc.searched);
    EXPECT_EQ(scan.end, disc.end);
  }
}

TEST(PictureCalibrationToolTest, Search_WithoutBarsSearchesEverything) {
  for (const int64_t count : {12, 1, 0}) {
    const BarsSource source(count, {});
    FakeDecode decode;
    FakeToolJobContext job({});
    const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
    EXPECT_TRUE(decode.calls.empty());
    EXPECT_EQ(scan.end, tool::SearchEnd::kLastFrame);
    EXPECT_EQ(scan.frames_searched(), count);
    EXPECT_TRUE(scan.fields.empty());
  }
}

TEST(PictureCalibrationToolTest, Search_EnoughFoundInTheLastFrame) {
  // Nothing was left to search when the bars were enough.
  const std::set<int64_t> bars = {4, 300};
  const BarsSource source(300, bars, all_but(300, bars));
  FakeDecode decode{bars, 0};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(scan.end, tool::SearchEnd::kLastFrame);
  EXPECT_EQ(scan.searched, (Runs{{1, 300}}));
}

TEST(PictureCalibrationToolTest, Search_DecodesALongRunInPieces) {
  std::set<int64_t> bars;
  for (int64_t f = 1; f <= 20; ++f) bars.insert(f);
  const BarsSource source(22, bars);
  FakeDecode decode{bars, 1};
  FakeToolJobContext job({});
  tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(decode.calls, (Calls{{100, 107}, {108, 115}, {116, 119}}));
}

TEST(PictureCalibrationToolTest, Search_StopsWhenCancelled) {
  const BarsSource source(30, {20});
  FakeDecode decode{{20}, 0};
  FakeToolJobContext job({});
  job.cancel_after_checks = 5;
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(scan.end, tool::SearchEnd::kCancelled);
  EXPECT_TRUE(decode.calls.empty());
  EXPECT_LE(job.fractions.size(), 5U);
}

TEST(PictureCalibrationToolTest, Search_ReportsAFailedDecode) {
  const BarsSource source(30, {4});
  FakeDecode decode{{4}, 0, true};
  FakeToolJobContext job({});
  const tool::Scan scan = tool::search(source, decode.function(), job, 0.9);
  EXPECT_EQ(scan.end, tool::SearchEnd::kDecodeFailed);
  EXPECT_EQ(decode.calls.size(), 1U);
}

TEST(PictureCalibrationToolTest, Check_DecodesTheFramesOfTheFieldsUsed) {
  tool::BarSet set;
  for (const int64_t id : {103, 104, 105, 109}) {
    set.fields.push_back(bars_field(id, 1, 0));
    set.fields.push_back(bars_field(id, 2, 0));
  }
  EXPECT_EQ(tool::frames_to_check(set), (Calls{{103, 105}, {109, 109}}));

  // At most kMaxDecodeFrames in one go.
  set.fields.clear();
  for (int64_t id = 103; id <= 111; ++id) {
    set.fields.push_back(bars_field(id, 1, 0));
  }
  EXPECT_EQ(tool::frames_to_check(set), (Calls{{103, 110}, {111, 111}}));
}

namespace {

// Two frames of SMPTE bars from frame id on that show luma_gain and black.
std::vector<PatternMeasurement> bars_showing(int64_t id, double luma_gain,
                                             double black) {
  std::vector<PatternMeasurement> out;
  for (int i = 0; i < 4; ++i) {
    PatternMeasurement m = bars_field(id + i / 2, 1 + i % 2, 0);
    m.luma_gain = luma_gain;
    m.black_level = black;
    out.push_back(m);
  }
  return out;
}

tool::Scan scan_with(
    const std::vector<std::vector<PatternMeasurement>>& groups) {
  tool::Scan scan = scan_of(0);
  for (const auto& group : groups) {
    scan.fields.insert(scan.fields.end(), group.begin(), group.end());
  }
  return scan;
}

// What Road Runner II's two sets of bars show: 1.010 and 6.1 IRE at its
// start, 1.061 and 4.8 IRE at its end. Calibrating by the start's gives the
// darker black, and is what viewers preferred.
constexpr double kFrontGain = 1.0101;
constexpr double kFrontBlack = -0.0152;
constexpr double kEndGain = 1.061;
constexpr double kEndBlack = -0.0292;

}  // namespace

TEST(PictureCalibrationToolTest, Choose_TheBarsThatGiveTheDarkestBlack) {
  const auto choice =
      tool::choose_bars(scan_with({bars_showing(103, kFrontGain, kFrontBlack),
                                   bars_showing(54099, kEndGain, kEndBlack)}));
  ASSERT_EQ(choice.sets.size(), 2U);
  EXPECT_EQ(choice.chosen, 0U);
  // Its values alone, not a median over both sets.
  EXPECT_EQ(choice.measured().fields_used, 4);
  EXPECT_DOUBLE_EQ(choice.measured().luma_gain, kFrontGain);
  EXPECT_NEAR(tool::corrected_black(choice.sets[0].measured), 0.0150, 1e-4);
  EXPECT_NEAR(tool::corrected_black(choice.sets[1].measured), 0.0275, 1e-4);
}

TEST(PictureCalibrationToolTest, Choose_DoesNotDependOnWhereTheBarsLie) {
  // The same two sets, the other way round on the disc.
  const auto choice = tool::choose_bars(
      scan_with({bars_showing(103, kEndGain, kEndBlack),
                 bars_showing(54099, kFrontGain, kFrontBlack)}));
  ASSERT_EQ(choice.sets.size(), 2U);
  EXPECT_EQ(choice.chosen, 1U);
  EXPECT_EQ(choice.sets[1].fields.front().frame_index, 54099);
  EXPECT_DOUBLE_EQ(choice.measured().luma_gain, kFrontGain);
}

TEST(PictureCalibrationToolTest, Choose_TheFirstOfSetsThatAgree) {
  const auto choice = tool::choose_bars(scan_with(
      {bars_showing(103, 1.02, 0.01), bars_showing(54099, 1.02, 0.01)}));
  ASSERT_EQ(choice.sets.size(), 2U);
  EXPECT_EQ(choice.chosen, 0U);
}

TEST(PictureCalibrationToolTest, Choose_FieldsWithinASecondAreOneSet) {
  // A field turned down in the middle of a run does not split it.
  const int64_t gap = tool::kRunEndFrames;
  const auto one = tool::choose_bars(
      scan_with({{bars_field(103, 1, 0)}, {bars_field(103 + gap, 1, 0)}}));
  ASSERT_EQ(one.sets.size(), 1U);
  EXPECT_EQ(one.measured().fields_used, 2);
  const auto two = tool::choose_bars(
      scan_with({{bars_field(103, 1, 0)}, {bars_field(104 + gap, 1, 0)}}));
  EXPECT_EQ(two.sets.size(), 2U);
}

TEST(PictureCalibrationToolTest, Choose_TheMostReliableKindOnly) {
  // 75% bars that would give a darker black do not count beside SMPTE bars.
  PatternMeasurement dark = bars_field(103, 1, 1);
  dark.black_level = 0.05;
  const auto choice = tool::choose_bars(
      scan_with({{dark, dark}, bars_showing(200, kEndGain, kEndBlack)}));
  ASSERT_EQ(choice.sets.size(), 1U);
  EXPECT_EQ(choice.measured().rank, 0);
  EXPECT_EQ(choice.measured().fields_used, 4);
}

TEST(PictureCalibrationToolTest, Choose_OneOddFieldDoesNotDecide) {
  PatternMeasurement odd = bars_field(5000, 1, 0);
  odd.black_level = 0.05;
  const auto choice = tool::choose_bars(
      scan_with({bars_showing(103, kFrontGain, kFrontBlack), {odd}}));
  ASSERT_EQ(choice.sets.size(), 1U);
  EXPECT_DOUBLE_EQ(choice.measured().luma_gain, kFrontGain);
  // On its own it is all there is to go by.
  const auto alone = tool::choose_bars(scan_with({{odd}}));
  ASSERT_EQ(alone.sets.size(), 1U);
  EXPECT_TRUE(alone.measured().calibrated);
}

TEST(PictureCalibrationToolTest, Choose_NothingWithoutBars) {
  const auto choice = tool::choose_bars(scan_of(0));
  EXPECT_TRUE(choice.sets.empty());
  EXPECT_FALSE(choice.measured().calibrated);
}

TEST(PictureCalibrationToolTest, Propose_UndoesTheMeasuredError) {
  const tool::Proposal p =
      tool::propose(measured(0.92, 0.035, 0.85, 7.0), ntsc());
  EXPECT_DOUBLE_EQ(p.contrast, 1.0 / 0.92);
  EXPECT_DOUBLE_EQ(p.brightness, -100.0 * 0.035 / 0.92);
  EXPECT_DOUBLE_EQ(p.chroma_gain, 1.0 / 0.85);
  ASSERT_TRUE(p.chroma_phase.has_value());
  EXPECT_DOUBLE_EQ(*p.chroma_phase, -7.0);
}

TEST(PictureCalibrationToolTest, Propose_BuildsOnTheChromaSettingsDecodedWith) {
  tool::DecodeSettings settings = ntsc();
  settings.chroma_gain = 1.2;
  settings.chroma_phase = 10.0;
  const tool::Proposal p =
      tool::propose(measured(1.0, 0.0, 0.8, 4.0), settings);
  EXPECT_DOUBLE_EQ(p.chroma_gain, 1.2 / 0.8);
  EXPECT_DOUBLE_EQ(*p.chroma_phase, 6.0);

  // The hue stays within a half turn either way.
  settings.chroma_phase = 175.0;
  EXPECT_DOUBLE_EQ(
      *tool::propose(measured(1.0, 0.0, 1.0, -10.0), settings).chroma_phase,
      -175.0);
  settings.chroma_phase = -175.0;
  EXPECT_DOUBLE_EQ(
      *tool::propose(measured(1.0, 0.0, 1.0, 10.0), settings).chroma_phase,
      175.0);
}

TEST(PictureCalibrationToolTest, Propose_LeavesPalHueAlone) {
  const tool::Proposal p = tool::propose(measured(1.0, 0.0, 0.9, 3.0), pal());
  EXPECT_FALSE(p.chroma_phase.has_value());
  EXPECT_DOUBLE_EQ(p.chroma_gain, 1.0 / 0.9);
}

TEST(PictureCalibrationToolTest, Check_PassesBarsThatAreRight) {
  std::string why = "stale";
  EXPECT_TRUE(tool::check_passes(perfect(), ntsc(), &why));
  EXPECT_TRUE(why.empty());
}

TEST(PictureCalibrationToolTest, Check_FailsWhatIsLeftOver) {
  const std::vector<std::pair<CalibrationResult, std::string>> cases = {
      {CalibrationResult{}, "no colour bars were found"},
      {measured(1.03, 0.0, 1.0, 0.0), "luma gain 1.030"},
      {measured(1.0, 0.02, 1.0, 0.0), "black at 9.4 IRE"},
      {measured(1.0, 0.0, 0.9, 0.0), "saturation 90.0%"},
      {measured(1.0, 0.0, 1.0, -4.0), "hue -4.0 degrees"},
      {measured(1.03, 0.0, 0.9, 0.0), "luma gain 1.030, saturation 90.0%"}};
  for (const auto& [check, expected] : cases) {
    std::string why;
    EXPECT_FALSE(tool::check_passes(check, ntsc(), &why));
    EXPECT_EQ(why, expected);
  }
}

TEST(PictureCalibrationToolTest, Check_IgnoresPalHue) {
  EXPECT_TRUE(tool::check_passes(measured(1.0, 0.0, 1.0, 4.0), pal(), nullptr));
}

TEST(PictureCalibrationToolTest, Report_NoBarsReturnsTheDefaults) {
  const StageAnalysisReport r =
      tool::report(scan_of(0), tool::Choice{}, ntsc(), std::nullopt);
  EXPECT_EQ(r.status, StageAnalysisReport::Status::Success);
  EXPECT_NE(r.summary.find("No colour bars were found. Searched frames 1-20 "
                           "of 54001."),
            std::string::npos)
      << r.summary;
  EXPECT_DOUBLE_EQ(number(r, "contrast"), 1.0);
  EXPECT_DOUBLE_EQ(number(r, "brightness"), 0.0);
  EXPECT_DOUBLE_EQ(number(r, "chroma_gain"), 1.0);
  EXPECT_DOUBLE_EQ(number(r, "chroma_phase"), 0.0);
}

TEST(PictureCalibrationToolTest, Report_ACheckedCalibrationSetsTheProposal) {
  const CalibrationResult m = measured(0.92, 0.035, 0.85, 7.0);
  const StageAnalysisReport r =
      tool::report(scan_of(3), choice_of(scan_of(3), m), ntsc(), perfect());
  ASSERT_EQ(r.status, StageAnalysisReport::Status::Success) << r.summary;
  const tool::Proposal p = tool::propose(m, ntsc());
  EXPECT_DOUBLE_EQ(number(r, "contrast"), p.contrast);
  EXPECT_DOUBLE_EQ(number(r, "brightness"), p.brightness);
  EXPECT_DOUBLE_EQ(number(r, "chroma_gain"), p.chroma_gain);
  EXPECT_DOUBLE_EQ(number(r, "chroma_phase"), *p.chroma_phase);

  // NTSC black (282) is 7.5 IRE above blanking (240) on a 560-code scale.
  const double black_ire = 100.0 * (282.0 + 0.035 * 518.0 - 240.0) / 560.0;
  EXPECT_NEAR(std::get<double>(r.statistics.at("measuredBlackLevelIre")),
              black_ire, 1e-9);
  EXPECT_NEAR(std::get<double>(r.statistics.at("checkBlackLevelIre")), 7.5,
              1e-9);
  EXPECT_NEAR(std::get<double>(r.statistics.at("measuredWhiteLevelIre")),
              black_ire + 0.92 * 92.5, 1e-9);
  EXPECT_NE(r.summary.find("As decoded (chroma_gain 1.000, chroma_phase 0.0), "
                           "the median of the fields used: white at 95.8 IRE "
                           "and black at 10.7 IRE, saturation 85.0%, hue +7.0 "
                           "degrees. They belong at 100.0 and 7.5 IRE"),
            std::string::npos)
      << r.summary;
  EXPECT_NE(r.summary.find("Apply to Stage sets contrast 1.0870, brightness "
                           "-3.80%, chroma_gain 1.1765, chroma_phase -7.00."),
            std::string::npos)
      << r.summary;

  // One item per field, numbered from the first frame of the input (from 0,
  // as items are; the message numbers it as the preview does).
  ASSERT_EQ(r.items.size(), 3U);
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("fieldsMeasured")), 3);
  EXPECT_EQ(r.items[0].start_frame, 3);
  EXPECT_EQ(r.items[0].end_frame, 3);
  EXPECT_EQ(r.items[0].type, "smpte_bars");
  EXPECT_TRUE(std::get<bool>(r.items[0].data.at("used")));
  EXPECT_EQ(r.items[0].message.rfind("preview frame 4 field 1: ", 0), 0U)
      << r.items[0].message;
}

TEST(PictureCalibrationToolTest, Report_SaysWhereEachKindWasFound) {
  tool::Scan scan = scan_of(0);
  for (const auto& [id, field] : std::vector<std::pair<int64_t, int32_t>>{
           {103, 2}, {104, 1}, {104, 2}, {105, 1}}) {
    scan.fields.push_back(bars_field(id, field, 0));
  }
  for (const auto& [id, field] :
       std::vector<std::pair<int64_t, int32_t>>{{110, 1}, {110, 2}, {130, 1}}) {
    scan.fields.push_back(bars_field(id, field, 1));
  }
  const StageAnalysisReport r =
      tool::report(scan, tool::choose_bars(scan), ntsc(), perfect());
  ASSERT_EQ(r.status, StageAnalysisReport::Status::Success) << r.summary;
  const std::string perfect_values =
      " (luma gain 1.000, black 7.5 IRE, saturation 100.0%, hue +0.0 "
      "degrees)";
  EXPECT_NE(r.summary.find("SMPTE bars (with their 100% white patch) in 4 "
                           "field(s): frame 4 field 2 to frame 6 field 1" +
                           perfect_values + ". The fit used these 4 field(s)."),
            std::string::npos)
      << r.summary;
  EXPECT_NE(
      r.summary.find("75% colour bars in 3 field(s): frame 11 (both "
                     "fields)" +
                     perfect_values + "; frame 31 field 1" + perfect_values +
                     ". Not used: the SMPTE bars are more reliable."),
      std::string::npos)
      << r.summary;
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("smpteBarsFields")), 4);
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("colourBars75Fields")), 3);
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("colourBars100Fields")), 0);
  EXPECT_FALSE(std::get<bool>(r.items.back().data.at("used")));
}

TEST(PictureCalibrationToolTest, Report_GivesTheMediansOfAtMostEightRuns) {
  // Ten runs of 75% bars; the first holds three fields that differ.
  tool::Scan scan = scan_of(0);
  for (const double gain : {1.02, 1.00, 1.07}) {
    PatternMeasurement m =
        bars_field(100 + scan.fields.size() / 2, 1 + scan.fields.size() % 2, 1);
    m.luma_gain = gain;
    m.chroma_gain = gain - 0.2;
    scan.fields.push_back(m);
  }
  for (int64_t id = 110; id < 119; ++id) {
    scan.fields.push_back(bars_field(id, 1, 1));
  }
  const auto summary_of = [](const tool::Scan& s) {
    return tool::report(s, tool::choose_bars(s), ntsc(), perfect()).summary;
  };
  const std::string summary = summary_of(scan);
  EXPECT_NE(summary.find("frame 1 field 1 to frame 2 field 1 (luma gain "
                         "1.020, black 7.5 IRE, saturation 82.0%"),
            std::string::npos)
      << summary;
  EXPECT_NE(summary.find("; frame 17 field 1 ("), std::string::npos) << summary;
  EXPECT_EQ(summary.find("; frame 18 field 1 ("), std::string::npos) << summary;
  EXPECT_NE(summary.find("degrees); and 2 more runs (see the items)."),
            std::string::npos)
      << summary;
  // Eight runs are all given.
  scan.fields.resize(scan.fields.size() - 2);
  EXPECT_EQ(summary_of(scan).find("more runs"), std::string::npos);
}

TEST(PictureCalibrationToolTest, Report_SaysWhichSetOfBarsItUsedAndWhy) {
  tool::Scan scan = scan_with({bars_showing(103, kEndGain, kEndBlack),
                               bars_showing(20099, kFrontGain, kFrontBlack),
                               bars_showing(54099, kEndGain, -0.05)});
  const StageAnalysisReport r =
      tool::report(scan, tool::choose_bars(scan), ntsc(), perfect());
  // Each set's values, and the choice.
  EXPECT_NE(r.summary.find("SMPTE bars (with their 100% white patch) in 12 "
                           "field(s): frame 4 field 1 to frame 5 field 2 (luma "
                           "gain 1.061, black 4.8 IRE"),
            std::string::npos)
      << r.summary;
  EXPECT_NE(r.summary.find("; frame 20000 field 1 to frame 20001 field 2 (luma "
                           "gain 1.010, black 6.1 IRE"),
            std::string::npos)
      << r.summary;
  EXPECT_NE(
      r.summary.find(
          "The fit used the 4 field(s) of frame 20000 field 1 to "
          "frame 20001 field 2, which of the 3 sets of bars give the darkest "
          "black: calibrated by them, black recorded at 7.5 IRE "
          "comes out at 8.9 IRE, against 10.0 IRE by the next "
          "darkest set."),
      std::string::npos)
      << r.summary;
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("barSets")), 3);
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("fieldsUsed")), 4);
  ASSERT_EQ(r.items.size(), 12U);
  for (size_t i = 0; i < r.items.size(); ++i) {
    EXPECT_EQ(std::get<bool>(r.items[i].data.at("used")), i >= 4 && i < 8) << i;
  }

  // A single field beside a set of more is not weighed against it.
  scan = scan_with(
      {bars_showing(103, kFrontGain, kFrontBlack), {bars_field(54099, 1, 0)}});
  const std::string summary =
      tool::report(scan, tool::choose_bars(scan), ntsc(), perfect()).summary;
  EXPECT_NE(summary.find("The fit used the 4 field(s) of frame 4 field 1 to "
                         "frame 5 field 2, the only set of bars with more than "
                         "one field."),
            std::string::npos)
      << summary;
}

TEST(PictureCalibrationToolTest, Report_SaysWhatWasSearchedAndWhyItStopped) {
  tool::Scan scan = scan_of(4);
  const tool::Choice choice =
      choice_of(scan, measured(1.01, -0.015, 0.84, -1.4));
  scan.searched = {{1, 256}, {53746, 54001}};
  scan.end = tool::SearchEnd::kEnoughSmpte;
  StageAnalysisReport r = tool::report(scan, choice, ntsc(), perfect());
  EXPECT_NE(r.summary.find("Searched frames 1-256 and 53746-54001 of 54001, "
                           "stopping once each end had given SMPTE bars or "
                           "1792 frames without them. The pre-screen passed 4 "
                           "field(s), and the 2 frame(s) holding them were "
                           "decoded"),
            std::string::npos)
      << r.summary;
  EXPECT_EQ(std::get<std::string>(r.statistics.at("searchEnd")),
            "enough_smpte_bars");
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("framesSearched")), 512);
  EXPECT_EQ(std::get<std::string>(r.statistics.at("searchedFrames")),
            "1-256, 53746-54001");
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("candidateFields")), 4);
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("framesDecoded")), 2);

  scan.end = tool::SearchEnd::kBarsEnded;
  r = tool::report(scan, choice, ntsc(), perfect());
  EXPECT_NE(r.summary.find("of 54001, stopping once 1800 frames had been "
                           "searched since the last colour bars."),
            std::string::npos)
      << r.summary;

  scan.end = tool::SearchEnd::kLastFrame;
  scan.searched = {{1, 54001}};
  r = tool::report(scan, choice, ntsc(), perfect());
  EXPECT_NE(r.summary.find("Searched all 54001 frames."), std::string::npos)
      << r.summary;
}

TEST(PictureCalibrationToolTest, Report_PalLeavesChromaPhaseOut) {
  const StageAnalysisReport r = tool::report(
      scan_of(2), choice_of(scan_of(2), measured(1.0, 0.0, 0.9, 2.0)), pal(),
      perfect());
  ASSERT_EQ(r.status, StageAnalysisReport::Status::Success) << r.summary;
  EXPECT_EQ(r.parameter_changes.count("chroma_phase"), 0U);
  EXPECT_EQ(r.parameter_changes.count("chroma_gain"), 1U);
  EXPECT_NE(r.summary.find("sets contrast 1.0000, brightness +0.00%, "
                           "chroma_gain 1.1111."),
            std::string::npos)
      << r.summary;
}

TEST(PictureCalibrationToolTest, Report_AFailedCheckSetsNothing) {
  const tool::Scan scan = scan_of(2);
  const tool::Choice choice = choice_of(scan, measured(0.92, 0.035, 0.85, 7.0));
  const auto expect_failed = [&](const StageAnalysisReport& r,
                                 const std::string& why, bool has_check) {
    EXPECT_EQ(r.status, StageAnalysisReport::Status::Failed);
    EXPECT_TRUE(r.parameter_changes.empty());
    EXPECT_NE(r.summary.find("did not put the bars right (" + why +
                             "), so nothing is set."),
              std::string::npos)
        << r.summary;
    EXPECT_EQ(r.statistics.count("checkHueErrorDegrees") > 0, has_check);
  };
  expect_failed(
      tool::report(scan, choice, ntsc(), measured(1.0, 0.0, 1.0, -14.0)),
      "hue -14.0 degrees", true);
  expect_failed(tool::report(scan, choice, ntsc(), CalibrationResult{}),
                "no colour bars were found", false);
  expect_failed(tool::report(scan, choice, ntsc(), std::nullopt), "not checked",
                false);
}

}  // namespace orc_unit_test
