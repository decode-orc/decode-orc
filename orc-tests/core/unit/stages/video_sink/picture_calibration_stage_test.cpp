/*
 * File:        picture_calibration_stage_test.cpp
 * Module:      orc-core-tests
 * Purpose:     Test of the video sink's Picture Calibration from its input to
 *              the values it sets: a generated NTSC signal goes through the
 *              search, the sink's own decoder, the choice of bars and the
 *              check
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

// What each step makes of its input is tested in picture_calibration_test.cpp
// (measurement) and picture_calibration_tool_test.cpp (search, choice, report).

#include <core_observation_service.h>
#include <gtest/gtest.h>
#include <orc/abi/orc_plugin_services.h>
#include <orc/stage/cvbs_signal_constants.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../../../../orc/plugins/stages/sinks/common/video_sink_stage.h"
#include "../../include/fake_tool_job_context.h"
#include "colour_bar_patterns.h"

namespace orc_unit_test {
namespace {

using orc::StageAnalysisReport;
using patterns::DecodeError;
using patterns::Patch;

// An NTSC composite source: SMPTE bars in some frames, each with levels and
// colours out by a DecodeError, and black in the rest. Every line carries the
// colour burst, and the subcarrier runs on at 227.5 cycles a line.
class NtscBarsSource : public orc::VideoFrameRepresentation,
                       public orc::Artifact {
 public:
  NtscBarsSource(size_t frames, const std::map<orc::FrameID, DecodeError>& bars)
      : orc::Artifact(orc::ArtifactID("ntsc_bars"), orc::Provenance{}),
        frames_(frames),
        black_(signal({})) {
    for (const auto& [id, error] : bars) {
      patterns::Pattern pattern = patterns::smpte_bars();
      for (auto& band : pattern) {
        for (auto& [width, patch] : band.patches) patch = error.of(patch);
      }
      bars_[id] = signal(pattern);
    }
    orc::SourceParameters params;
    params.system = orc::VideoSystem::NTSC;
    params.frame_width_nominal = orc::kNtscSamplesPerLine;
    params.frame_height = orc::kNtscFrameLines;
    params.sync_tip_level = orc::kNtscSyncTip;
    params.blanking_level = orc::kNtscBlanking;
    params.black_level = orc::kNtscBlack;
    params.white_level = orc::kNtscWhite;
    params.peak_level = orc::kNtscPeak;
    params.active_video_start = orc::kNtscActiveVideoStart;
    params.active_video_end = orc::kNtscActiveVideoEnd;
    params.first_active_frame_line = orc::kNtscFirstActiveFrameLine;
    params.last_active_frame_line = orc::kNtscLastActiveFrameLine;
    params.number_of_sequential_frames = static_cast<int32_t>(frames);
    params_ = params;
  }

  std::string type_name() const override { return "ntsc_bars"; }
  orc::FrameIDRange frame_range() const override {
    return frames_ > 0 ? orc::FrameIDRange{0, frames_ - 1}
                       : orc::FrameIDRange{1, 0};
  }
  size_t frame_count() const override { return frames_; }
  bool has_frame(orc::FrameID id) const override { return id < frames_; }
  std::optional<orc::FrameDescriptor> get_frame_descriptor(
      orc::FrameID id) const override {
    if (!has_frame(id)) return std::nullopt;
    orc::FrameDescriptor d;
    d.frame_id = id;
    d.system = orc::VideoSystem::NTSC;
    d.height = static_cast<size_t>(orc::kNtscFrameLines);
    d.samples_total = black_.size();
    d.samples_per_line_nominal = static_cast<size_t>(orc::kNtscSamplesPerLine);
    return d;
  }
  const sample_type* get_frame(orc::FrameID id) const override {
    if (!has_frame(id)) return nullptr;
    const auto it = bars_.find(id);
    return it != bars_.end() ? it->second.data() : black_.data();
  }
  std::vector<sample_type> get_frame_copy(orc::FrameID id) const override {
    const sample_type* frame = get_frame(id);
    return frame ? std::vector<sample_type>(frame, frame + black_.size())
                 : std::vector<sample_type>{};
  }
  std::optional<orc::SourceParameters> get_video_parameters() const override {
    return params_;
  }

  // Gives the source other parameters, or none.
  void set_video_parameters(std::optional<orc::SourceParameters> params) {
    params_ = std::move(params);
  }

 private:
  // One frame of pattern over black, field 1's lines first.
  static std::vector<sample_type> signal(const patterns::Pattern& pattern) {
    constexpr int32_t kLines = orc::kNtscFrameLines;
    constexpr int32_t kWidth = orc::kNtscSamplesPerLine;
    constexpr double kBurst = 20.0 / 100.0;  // of blanking to white
    std::vector<double> samples(static_cast<size_t>(kLines) * kWidth,
                                orc::kNtscBlack);
    const auto at = [&samples](int32_t stored_line, int32_t x) -> double& {
      return samples[static_cast<size_t>(stored_line) * kWidth + x];
    };
    // U on the sine and V on the cosine of the subcarrier.
    const auto carrier = [](int32_t stored_line, int32_t x,
                            const patterns::Chroma& c) {
      const double turns = 227.5 * stored_line + 0.25 * x;
      const double theta = 2.0 * patterns::kPi * (turns - std::floor(turns));
      return c.real() * std::sin(theta) + c.imag() * std::cos(theta);
    };
    for (int32_t line = 0; line < kLines; ++line) {
      for (int32_t x = orc::kNtscColourBurstStart; x < orc::kNtscColourBurstEnd;
           ++x) {
        at(line, x) = orc::kNtscBlanking +
                      (orc::kNtscWhite - orc::kNtscBlanking) *
                          carrier(line, x, {-kBurst, 0.0});  // at 180 degrees
      }
    }
    const double excursion = orc::kNtscWhite - orc::kNtscBlack;
    draw(pattern, orc::kNtscActiveVideoEnd - orc::kNtscActiveVideoStart,
         orc::kNtscLastActiveFrameLine - orc::kNtscFirstActiveFrameLine,
         [&](int32_t row, int32_t first, int32_t end, const Patch& patch) {
           // Even frame lines are field 1.
           const int32_t frame_line = orc::kNtscFirstActiveFrameLine + row;
           const int32_t stored_line =
               frame_line / 2 +
               (frame_line % 2 == 0 ? 0 : orc::kNtscField1Lines);
           for (int32_t x = orc::kNtscActiveVideoStart + first;
                x < orc::kNtscActiveVideoStart + end; ++x) {
             at(stored_line, x) =
                 orc::kNtscBlack +
                 excursion * (patch.y + carrier(stored_line, x, patch.c));
           }
         });
    std::vector<sample_type> out;
    out.reserve(samples.size());
    for (const double s : samples) {
      out.push_back(static_cast<sample_type>(std::lround(s)));
    }
    return out;
  }

  size_t frames_;
  std::vector<sample_type> black_;
  std::map<orc::FrameID, std::vector<sample_type>> bars_;
  std::optional<orc::SourceParameters> params_;
};

// The host's observation service, which gives the decoder each field's colour
// phase.
class PictureCalibrationStageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    services_.services_size =
        static_cast<uint32_t>(sizeof(orc::OrcPluginServices));
    services_.observation_service = &observation_service_;
    orc::plugin::set_services(&services_);
  }
  void TearDown() override { orc::plugin::set_services(nullptr); }

 private:
  orc::CoreObservationService observation_service_;
  orc::OrcPluginServices services_{};
};

}  // namespace

TEST_F(PictureCalibrationStageTest, SetsWhatUndoesTheErrorOfTheDarkerBars) {
  // Bars at both ends that disagree as Road Runner II's do. The end's leave
  // black lighter, so the start's decide.
  const DecodeError start{1.010, -0.015, 0.84, -1.3};
  const DecodeError end{1.061, -0.029, 0.89, -3.8};
  const auto source = std::make_shared<NtscBarsSource>(
      80, std::map<orc::FrameID, DecodeError>{
              {3, start}, {4, start}, {78, end}, {79, end}});
  orc::VideoSinkStage stage;
  // The bars are measured without the contrast and brightness already set.
  ASSERT_TRUE(stage.set_parameters({{"decoder_type", std::string("ntsc2d")},
                                    {"contrast", 1.5},
                                    {"brightness", 8.0}}));
  FakeToolJobContext job({source});
  const StageAnalysisReport r =
      stage.run_analysis_tool("picture_calibration", {}, job);

  ASSERT_EQ(r.status, StageAnalysisReport::Status::Success) << r.summary;
  const auto statistic = [&r](const char* name) {
    return std::get<double>(r.statistics.at(name));
  };
  std::vector<int64_t> bar_frames;  // two fields of each
  for (const auto& item : r.items) bar_frames.push_back(item.start_frame);
  EXPECT_EQ(bar_frames, (std::vector<int64_t>{3, 3, 4, 4, 78, 78, 79, 79}));
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("smpteBarsFields")), 8);
  EXPECT_EQ(std::get<int64_t>(r.statistics.at("fieldsUsed")), 4);
  EXPECT_NEAR(statistic("measuredLumaGain"), start.luma_gain, 0.002);
  EXPECT_NEAR(statistic("measuredBlackLevelIre"),
              7.5 + 92.5 * start.black_level, 0.1);
  EXPECT_NEAR(statistic("measuredSaturation"), start.chroma_gain, 0.005);
  EXPECT_NEAR(statistic("measuredHueErrorDegrees"), start.phase_degrees, 0.2);

  const auto change = [&r](const char* name) {
    return std::get<double>(r.parameter_changes.at(name));
  };
  EXPECT_NEAR(change("contrast"), 1.0 / start.luma_gain, 0.002);
  EXPECT_NEAR(change("brightness"),
              -100.0 * start.black_level / start.luma_gain, 0.1);
  EXPECT_NEAR(change("chroma_gain"), 1.0 / start.chroma_gain, 0.007);
  EXPECT_NEAR(change("chroma_phase"), -start.phase_degrees, 0.2);

  // Decoded again with those values, the bars are where they belong.
  EXPECT_NEAR(statistic("checkLumaGain"), 1.0, 0.001);
  EXPECT_NEAR(statistic("checkBlackLevelIre"), 7.5, 0.02);
  EXPECT_NEAR(statistic("checkSaturation"), 1.0, 0.001);
  EXPECT_NEAR(statistic("checkHueErrorDegrees"), 0.0, 0.05);
  EXPECT_TRUE(std::is_sorted(job.fractions.begin(), job.fractions.end()));
  EXPECT_DOUBLE_EQ(job.fractions.back(), 1.0);
}

TEST_F(PictureCalibrationStageTest, SetsNothingWhenCancelled) {
  const auto source = std::make_shared<NtscBarsSource>(
      10, std::map<orc::FrameID, DecodeError>{{3, {}}, {4, {}}});
  orc::VideoSinkStage stage;
  ASSERT_TRUE(stage.set_parameters({{"decoder_type", std::string("ntsc2d")}}));
  // Runs the tool, cancelled once it has asked checks times whether it is.
  const auto run = [&](FakeToolJobContext& job, int checks) {
    job.cancel_after_checks = checks;
    const auto r = stage.run_analysis_tool("picture_calibration", {}, job);
    EXPECT_EQ(r.parameter_changes.empty(),
              r.status == StageAnalysisReport::Status::Cancelled);
    return r.status;
  };
  // Before the first frame, and while the bars are first decoded: the search
  // asks once a frame, and decodes them at the sixth.
  for (const int checks : {0, 6}) {
    FakeToolJobContext job({source});
    EXPECT_EQ(run(job, checks), StageAnalysisReport::Status::Cancelled);
  }
  // The last moment to cancel is while the calibration is checked.
  FakeToolJobContext whole({source});
  ASSERT_EQ(run(whole, -1), StageAnalysisReport::Status::Success);
  for (int checks = whole.cancel_checks - 1; checks > 6; --checks) {
    FakeToolJobContext job({source});
    if (run(job, checks) != StageAnalysisReport::Status::Cancelled) continue;
    EXPECT_EQ(job.texts.back(), "Checking the calibration on the fields used");
    break;
  }
}

TEST_F(PictureCalibrationStageTest, SaysWhyItCannotMeasure) {
  const auto why = [](size_t frames, const auto& change, const char* decoder) {
    const auto source = std::make_shared<NtscBarsSource>(
        frames, std::map<orc::FrameID, DecodeError>{});
    change(*source);
    orc::VideoSinkStage stage;
    EXPECT_TRUE(stage.set_parameters({{"decoder_type", std::string(decoder)}}));
    FakeToolJobContext job({source});
    const StageAnalysisReport r =
        stage.run_analysis_tool("picture_calibration", {}, job);
    EXPECT_EQ(r.status, StageAnalysisReport::Status::Failed);
    return r.summary;
  };
  const auto as_it_is = [](NtscBarsSource&) {};
  EXPECT_EQ(why(0, as_it_is, "ntsc2d"), "The input produces no video.");
  EXPECT_EQ(why(1, as_it_is, "mono"),
            "The mono decoder gives no colour to measure; choose a colour "
            "decoder.");
  const std::string no_levels =
      "The input has no black and white levels to calibrate by.";
  EXPECT_EQ(
      why(1, [](auto& s) { s.set_video_parameters({}); }, "ntsc2d"), no_levels);
  EXPECT_EQ(why(
                1,
                [](auto& s) {
                  auto params = s.get_video_parameters();
                  params->white_level = params->black_level;
                  s.set_video_parameters(params);
                },
                "ntsc2d"),
            no_levels);
}

}  // namespace orc_unit_test
