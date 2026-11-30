/*
 * File:        edge_ring_correct_test.cpp
 * Module:      orc-core-tests
 * Purpose:     Unit tests for EdgeRingCorrectStage: the ring track's text
 *              form, the ring and halo removed from synthetic pictures, colour
 *              edges and dropouts, the certificate refusing a correction that
 *              does not help, untouched frames passed bit-identical, and the
 *              Edge Ring Calibration tool's report
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include <gtest/gtest.h>
#include <orc/stage/artifact.h>
#include <orc/stage/cvbs_signal_constants.h>
#include <orc/stage/observation/observation_context.h>
#include <orc/stage/tooling/stage_analysis_tool.h>
#include <orc/stage/video_frame_representation.h>
#include <orc/support/frame_line_util.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../../../../orc/plugins/stages/edge_ring_correct/edge_ring.h"
#include "../../../../orc/plugins/stages/edge_ring_correct/edge_ring_calibration.h"
#include "../../../../orc/plugins/stages/edge_ring_correct/edge_ring_calibration_tool.h"
#include "../../../../orc/plugins/stages/edge_ring_correct/edge_ring_certify.h"
#include "../../../../orc/plugins/stages/edge_ring_correct/edge_ring_correct_stage.h"
#include "../../../../orc/plugins/stages/edge_ring_correct/edge_ring_track.h"

namespace orc_unit_test {
namespace {

using orc::edge_ring::FieldImage;
using orc::edge_ring::RingTrack;
using orc::edge_ring::WindowCorrection;

constexpr size_t kSpl = 1135;
constexpr size_t kHeight = 625;
constexpr int16_t kBlack = 282;
constexpr int16_t kWhite = 844;

// The ring after a rising step, per unit step, t samples after its crossing.
double ring(double t) {
  // an oscillation and a slow deficit, as the Domesday rising edges carry
  return t < 1.0 ? 0.0
                 : -0.18 * std::exp(-t / 4.0) *
                           std::cos(2.0 * M_PI * 0.28 * (t - 1.0)) -
                       0.06 * std::exp(-t / 3.0);
}
// The halo after a thin dark line, per unit depth.
double halo(double t) {
  return t < 2.0 ? 0.0
                 : 0.12 * std::exp(-(t - 2.0) / 3.0) *
                       std::sin(M_PI * (t - 2.0) / 4.0 + 0.6);
}

// A step from a to b with its crossing at c, 1.5 samples wide.
double step(double n, double c, double a, double b) {
  const double u = std::clamp((n - c) / 1.5 + 0.5, 0.0, 1.0);
  return a + (b - a) * (0.5 - 0.5 * std::cos(M_PI * u));
}

// A black and white picture: on the upper half, bars of white on grey and
// black (sharp rising and falling steps); on the lower half, thin dark lines
// on white. Crossings drift by 0.03 samples a line so the fractional
// positions are all represented. Optionally the ring and halo, noise, and
// |chroma|: a subcarrier of that amplitude (of black..white) over the bars,
// a quarter of the sample rate and inverted two field lines on, as PAL's is,
// so the vertical comb cancels it.
std::vector<int16_t> picture(size_t frame, bool ringing, int noise,
                             double slant = 0.03, double chroma = 0.0) {
  std::vector<int16_t> x(
      orc::frame_line_sample_offset(orc::VideoSystem::PAL, kSpl, kHeight),
      kBlack);
  const size_t f1 = orc::field1_lines(orc::VideoSystem::PAL);
  uint32_t seed = 12345u + 7919u * static_cast<uint32_t>(frame);
  auto rnd = [&seed]() {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<double>(seed >> 8) / static_cast<double>(1u << 24);
  };
  for (size_t line = 0; line < kHeight; ++line) {
    const size_t fl = line < f1 ? line : line - f1;
    const size_t base =
        orc::frame_line_sample_offset(orc::VideoSystem::PAL, kSpl, line);
    const double drift = slant * static_cast<double>(fl) + 0.37 * frame;
    for (size_t n = 0; n < kSpl; ++n) {
      double y = 0.0;  // 0..1 of black..white
      if (fl >= 20 && fl < 310 && n >= 180 && n < 1105) {
        const double d = static_cast<double>(n);
        if (fl < 100) {
          // period 90: grey 0.3 -> white at +0, white -> black at +45,
          // black -> grey at +70 (each step with flat grounds of 20+)
          const double p =
              std::fmod(d - 180.0 + 90.0 - std::fmod(drift, 90.0), 90.0);
          const double c0 = d - p;
          y = 0.3;
          y = step(d, c0 + 10.0, y, 1.0);
          if (d > c0 + 30.0) y = step(d, c0 + 45.0, 1.0, 0.0);
          if (d > c0 + 60.0) y = step(d, c0 + 70.0, 0.0, 0.3);
          if (ringing) {
            for (double c : {c0 + 10.0, c0 + 70.0}) {
              const double s = c == c0 + 10.0 ? 0.7 : 0.3;
              y += s * ring(d - c);
            }
            y += -1.0 * 0.5 * ring(d - (c0 + 45.0));  // falling: half as much
          }
          if (chroma > 0.0) {
            const double sign = (fl / 2) % 2 ? -1.0 : 1.0;
            y += sign * chroma * std::sin(0.5 * M_PI * d + 0.4);
          }
        } else {
          const double p =
              std::fmod(d - 180.0 + 60.0 - std::fmod(drift, 60.0), 60.0);
          const double c = d - p + 30.0;
          const double t = d - c;
          y = 0.85 - 0.6 * std::exp(-0.5 * t * t / 0.8);
          if (ringing) y += 0.6 * halo(t);
        }
      }
      double v = kBlack + y * (kWhite - kBlack);
      if (noise > 0) v += (rnd() - 0.5) * 2.0 * noise;
      x[base + n] = static_cast<int16_t>(std::lround(v));
    }
  }
  return x;
}

class PictureSource : public orc::VideoFrameRepresentation,
                      public orc::Artifact {
 public:
  PictureSource(size_t frames, bool ringing, int noise)
      : orc::Artifact(orc::ArtifactID("edge_ring_pictures"),
                      orc::Provenance{}) {
    for (size_t f = 0; f < frames; ++f)
      frames_.push_back(picture(f, ringing, noise));
  }
  std::string type_name() const override { return "edge_ring_pictures"; }
  orc::FrameIDRange frame_range() const override {
    return orc::FrameIDRange{0u, frames_.size() - 1};
  }
  size_t frame_count() const override { return frames_.size(); }
  bool has_frame(orc::FrameID id) const override { return id < frames_.size(); }
  std::optional<orc::FrameDescriptor> get_frame_descriptor(
      orc::FrameID id) const override {
    if (!has_frame(id)) return std::nullopt;
    orc::FrameDescriptor d;
    d.frame_id = id;
    d.system = orc::VideoSystem::PAL;
    d.height = kHeight;
    d.samples_total = frames_[id].size();
    d.samples_per_line_nominal = kSpl;
    return d;
  }
  const sample_type* get_frame(orc::FrameID id) const override {
    return has_frame(id) ? frames_[id].data() : nullptr;
  }
  std::vector<sample_type> get_frame_copy(orc::FrameID id) const override {
    return has_frame(id) ? frames_[id] : std::vector<sample_type>{};
  }
  std::optional<orc::SourceParameters> get_video_parameters() const override {
    orc::SourceParameters p;
    p.system = orc::VideoSystem::PAL;
    p.frame_width_nominal = static_cast<int32_t>(kSpl);
    p.frame_height = static_cast<int32_t>(kHeight);
    p.blanking_level = 256;
    p.black_level = kBlack;
    p.white_level = kWhite;
    p.active_video_start = orc::kPalActiveVideoStart;
    p.active_video_end = orc::kPalActiveVideoEnd;
    return p;
  }

 private:
  std::vector<std::vector<int16_t>> frames_;
};

FieldImage field(const std::vector<int16_t>& frame, int which) {
  const size_t f1 = orc::field1_lines(orc::VideoSystem::PAL);
  return orc::edge_ring::field_image(frame.data(), kSpl, which ? f1 : 0,
                                     which ? kHeight - f1 : f1, kBlack, kWhite);
}

orc::edge_ring::ProfileSums sums_of(const std::vector<int16_t>& frame) {
  orc::edge_ring::ProfileSums s;
  for (int k = 0; k < 2; ++k) {
    const auto f = field(frame, k);
    const auto events = orc::edge_ring::find_events(f);
    auto m = orc::edge_ring::measure(
        f, orc::edge_ring::measured_features(f, events));
    m.events = static_cast<int>(events.size());
    m.pairs = orc::edge_ring::count_pairs(events);
    s += m;
  }
  return s;
}

// Mean |excess| of the rising steps at +2..+8 samples and of the lines'
// asymmetry at +2..+8, per unit step / depth.
struct Residual {
  double rise = 0.0;
  double fall = 0.0;
  double line = 0.0;
};
Residual residual(const orc::edge_ring::ProfileSums& s) {
  Residual r;
  int nr = 0, nf = 0, nl = 0;
  for (int j = 0; j < orc::edge_ring::kStepBins; ++j) {
    const double t =
        -orc::edge_ring::kPre + static_cast<double>(j) / orc::edge_ring::kUp;
    if (t < 2.0 || t > 8.0) continue;
    if (s.rise_count[j] > 0) {
      r.rise += std::abs(s.rise_sum[j] / s.rise_count[j]);
      ++nr;
    }
    if (s.fall_count[j] > 0) {
      r.fall += std::abs(s.fall_sum[j] / s.fall_count[j]);
      ++nf;
    }
  }
  for (int j = 0; j < orc::edge_ring::kLineBins; ++j) {
    const double t = static_cast<double>(j) / orc::edge_ring::kUp;
    if (t < 2.0 || t > 8.0 || s.line_count[j] <= 0) continue;
    r.line += std::abs(s.line_sum[j] / s.line_count[j]);
    ++nl;
  }
  if (nr) r.rise /= nr;
  if (nf) r.fall /= nf;
  if (nl) r.line /= nl;
  return r;
}

std::shared_ptr<const orc::VideoFrameRepresentation> run(
    orc::EdgeRingCorrectStage& stage,
    const std::shared_ptr<PictureSource>& source, const std::string& track) {
  orc::ObservationContext ctx;
  const auto outputs = stage.execute({source}, {{"ring_track", track}}, ctx);
  EXPECT_EQ(outputs.size(), 1u);
  return std::dynamic_pointer_cast<const orc::VideoFrameRepresentation>(
      outputs.at(0));
}

TEST(EdgeRingTrackTest, TextFormRoundTrips) {
  WindowCorrection w;
  w.first_frame = 10;
  w.end_frame = 20;
  w.adapt = true;
  w.gains = {1.0, 0.5, 0.0, 0.25};
  auto levels = std::make_shared<orc::edge_ring::LevelTables>();
  for (int j = 0; j < orc::edge_ring::kStepBins; ++j) {
    (*levels)[1][3][j] = 0.001 * (j % 7) - 0.003;
  }
  w.levels = levels;
  w.templates.line[40] = -0.123456;
  const auto t = RingTrack::from_windows({w});
  ASSERT_TRUE(t.has_value());
  const auto back = RingTrack::parse(t->to_string());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->to_string(), t->to_string());
  ASSERT_EQ(back->windows().size(), 1u);
  EXPECT_TRUE(back->windows()[0].adapt);
  EXPECT_DOUBLE_EQ(back->windows()[0].gains.fall, 0.5);
  EXPECT_DOUBLE_EQ(back->windows()[0].gains.fill, 0.25);
  ASSERT_TRUE(back->windows()[0].levels);
  EXPECT_NEAR((*back->windows()[0].levels)[1][3][5], 0.002, 1e-9);
  EXPECT_NEAR(back->windows()[0].templates.line[40], -0.12346, 1e-9);
  EXPECT_EQ(back->at(9), nullptr);
  EXPECT_NE(back->at(10), nullptr);
  EXPECT_NE(back->at(19), nullptr);
  EXPECT_EQ(back->at(20), nullptr);
}

TEST(EdgeRingTrackTest, RefusesMalformedOrOverlappingWindows) {
  EXPECT_FALSE(RingTrack::parse("garbage").has_value());
  EXPECT_FALSE(RingTrack::parse("1-2:x:1,1,1,1:1,1:0:0").has_value());
  // rising gains without the source's level templates
  WindowCorrection r;
  r.first_frame = 0;
  r.end_frame = 1;
  r.gains.rise = 1.0;
  EXPECT_FALSE(RingTrack::from_windows({r}).has_value());
  WindowCorrection a, b;
  a.first_frame = 0;
  a.end_frame = 10;
  b.first_frame = 5;
  b.end_frame = 15;
  EXPECT_FALSE(RingTrack::from_windows({a, b}).has_value());
  a.gains.rise = 1.5;
  EXPECT_FALSE(RingTrack::from_windows({a}).has_value());
  EXPECT_TRUE(RingTrack::parse("").has_value());
}

TEST(EdgeRingTest, FindsStepsAndLinesOnTheLuma) {
  const auto f = field(picture(0, false, 0), 0);
  const auto events = orc::edge_ring::find_events(f);
  const auto feats = orc::edge_ring::measured_features(f, events);
  int rises = 0, falls = 0;
  for (const auto& s : feats.steps) (s.size > 0 ? rises : falls) += 1;
  EXPECT_GT(rises, 500);
  EXPECT_GT(falls, 200);
  EXPECT_GT(feats.lines.size(), 500u);
  // No chroma: measured on the composite line itself.
  size_t on_line = 0;
  for (const auto& s : feats.steps) on_line += s.mode == 0;
  EXPECT_GT(on_line, feats.steps.size() / 2);
  // Every thin line of the lower half is a pair (about 15 a row, 140 rows).
  EXPECT_GT(orc::edge_ring::count_pairs(events), 1900);
}

// Events do not depend on orientation: lines slanted by 0.6 samples a field
// line (about 30 degrees from vertical on the frame) are found as often as
// near-vertical ones.
TEST(EdgeRingTest, FindsSlantedLinesAsOftenAsVerticalOnes) {
  const auto upright =
      orc::edge_ring::find_events(field(picture(0, false, 2), 0));
  const auto slanted =
      orc::edge_ring::find_events(field(picture(0, false, 2, 0.6), 0));
  const int a = orc::edge_ring::count_pairs(upright);
  const int b = orc::edge_ring::count_pairs(slanted);
  EXPECT_GT(a, 1900);
  EXPECT_NEAR(b, a, 0.03 * a);
}

// A dropout run is frame-flat and may carry on past the end of its line: every
// line it crosses is marked, up to the run's last sample.
TEST(EdgeRingTest, DropoutRunsAreMarkedOnEveryLineTheyCross) {
  const auto x = picture(0, false, 0);
  auto f = field(x, 0);
  const uint64_t start =
      orc::frame_line_sample_offset(orc::VideoSystem::PAL, kSpl, 100) + 1100;
  orc::edge_ring::mark_dropouts({{start, 200}}, kSpl, 0, f);
  EXPECT_FALSE(f.dropped(100, 1099, 1100));
  EXPECT_TRUE(f.dropped(100, 1100, 1101));
  EXPECT_TRUE(f.dropped(100, 1134, 1135));
  EXPECT_TRUE(f.dropped(101, 0, 1));
  EXPECT_TRUE(f.dropped(101, 164, 165));
  EXPECT_FALSE(f.dropped(101, 165, 166));
  EXPECT_FALSE(f.dropped(102, 0, static_cast<int>(kSpl)));
  // the same run marks nothing on the second field
  auto g = field(x, 1);
  orc::edge_ring::mark_dropouts({{start, 200}}, kSpl,
                                orc::field1_lines(orc::VideoSystem::PAL), g);
  EXPECT_TRUE(g.dropout.empty());
}

// No event is found on a dropout, including on the lines a long run wraps
// onto; the other rows keep theirs.
TEST(EdgeRingTest, FindsNoEventsOnDropouts) {
  const auto x = picture(0, false, 0);
  const auto clean = field(x, 0);
  auto dropped = field(x, 0);
  // from the start of field line 60 through the whole of line 61
  const uint64_t start =
      orc::frame_line_sample_offset(orc::VideoSystem::PAL, kSpl, 60);
  orc::edge_ring::mark_dropouts({{start, static_cast<uint32_t>(2 * kSpl)}},
                                kSpl, 0, dropped);
  auto on_row = [](const std::vector<orc::edge_ring::Event>& e, int row) {
    return std::count_if(e.begin(), e.end(),
                         [row](const auto& v) { return v.row == row; });
  };
  const auto a = orc::edge_ring::find_events(clean);
  const auto b = orc::edge_ring::find_events(dropped);
  ASSERT_GT(on_row(a, 60), 10);
  ASSERT_GT(on_row(a, 61), 10);
  EXPECT_EQ(on_row(b, 60), 0);
  EXPECT_EQ(on_row(b, 61), 0);
  EXPECT_EQ(on_row(b, 59), on_row(a, 59));
  EXPECT_EQ(on_row(b, 62), on_row(a, 62));
}

// Where the line carries chroma, rising edges are measured on the vertical
// comb and are isolated-class on every row, both when measured and when
// corrected: a class judged per row on the composite (whose lead-in the
// subcarrier makes look textured) would treat the rows of one edge apart.
TEST(EdgeRingTest, ColourEdgesAreIsolatedClassOnEveryRow) {
  const auto f = field(picture(0, false, 0, 0.03, 0.15), 0);
  const auto events = orc::edge_ring::find_events(f);
  const auto measured = orc::edge_ring::measured_features(f, events);
  int combed_rises = 0;
  for (const auto& s : measured.steps) {
    if (s.size <= 0 || s.mode != 1) continue;
    ++combed_rises;
    EXPECT_EQ(s.edge_class, 0) << "row " << s.row;
  }
  EXPECT_GT(combed_rises, 200);
  const auto correction = orc::edge_ring::correction_features(
      f, events, orc::edge_ring::PairMode::Untouched);
  int colour_rises = 0;
  for (const auto& s : correction.steps) {
    if (s.size <= 0 || s.row >= 100) continue;
    ++colour_rises;
    // the class the correction takes: isolated when first <= 0.1 step
    EXPECT_LE(s.first, 0.1 * s.event_step) << "row " << s.row;
  }
  EXPECT_GT(colour_rises, 200);
}

TEST(EdgeRingTest, FittedTemplatesRemoveTheRingAndHalo) {
  std::vector<std::vector<int16_t>> fit_frames, test_frames;
  // eight line-art frames: the line term needs kMinLineArtFrames
  orc::edge_ring::ProfileSums fit_sums;
  for (size_t f = 0; f < 8; ++f) fit_sums += sums_of(picture(f, true, 2));
  auto w =
      orc::edge_ring::fit(fit_sums, fit_sums, 8,
                          std::make_shared<const orc::edge_ring::LevelTables>(
                              orc::edge_ring::level_templates(fit_sums)));
  ASSERT_TRUE(w.has_value());
  EXPECT_EQ(w->gains.rise, 1.0);
  EXPECT_EQ(w->gains.line, 1.0);
  const auto input = picture(5, true, 2);
  auto output = input;
  ASSERT_TRUE(orc::edge_ring::correct_frame(input.data(), output.data(), kSpl,
                                            kHeight, kBlack, kWhite, *w));
  const auto before = residual(sums_of(input));
  const auto after = residual(sums_of(output));
  EXPECT_GT(before.rise, 0.01);
  EXPECT_LT(after.rise, 0.5 * before.rise);
  EXPECT_GT(w->gains.fall, 0.0);
  EXPECT_GT(before.fall, 0.01);
  EXPECT_LT(after.fall, 0.5 * before.fall);
  EXPECT_GT(before.line, 0.01);
  EXPECT_LT(after.line, 0.25 * before.line);
  // Outside the picture nothing changes.
  for (size_t n = 0; n < kSpl; ++n) EXPECT_EQ(output[n], input[n]);
}

std::vector<orc::edge_ring::CertifyField> certify_fields(size_t first,
                                                         size_t frames,
                                                         bool ringing) {
  std::vector<orc::edge_ring::CertifyField> out;
  for (size_t f = first; f < first + frames; ++f) {
    const auto x = picture(f, ringing, 2);
    out.emplace_back(field(x, 0));
    out.emplace_back(field(x, 1));
  }
  return out;
}

TEST(EdgeRingCertifyTest, CertifiesAWindowThatRings) {
  std::vector<FieldImage> fit;
  for (size_t f = 0; f < 8; ++f) {
    const auto x = picture(f, true, 2);
    fit.push_back(field(x, 0));
    fit.push_back(field(x, 1));
  }
  const auto r = orc::calibrate_window(0, 100, fit, certify_fields(10, 8, true),
                                       certify_fields(20, 8, true));
  EXPECT_TRUE(r.fitted);
  ASSERT_TRUE(r.accepted);
  const auto& m = r.held_out.measures.at("rise_post");
  EXPECT_LT(m.after, 0.5 * m.before);
  EXPECT_LT(r.held_out.measures.at("halo").after,
            0.5 * r.held_out.measures.at("halo").before);
}

// Three line-art frames are too few to certify the line term on: the ring is
// still corrected, the halo is not.
TEST(EdgeRingCertifyTest, NoLineTermWithFewLineArtFrames) {
  std::vector<FieldImage> fit;
  for (size_t f = 0; f < 8; ++f) {
    const auto x = picture(f, true, 2);
    fit.push_back(field(x, 0));
    fit.push_back(field(x, 1));
  }
  const auto r = orc::calibrate_window(0, 100, fit, certify_fields(10, 3, true),
                                       certify_fields(20, 3, true));
  ASSERT_TRUE(r.accepted);
  EXPECT_EQ(r.chosen.gains.line, 0.0);
  EXPECT_GT(r.chosen.gains.rise, 0.0);
}

// Clean pictures: whatever the fit finds is noise, and nothing is certain to
// help, so the window stays uncorrected.
TEST(EdgeRingCertifyTest, LeavesACleanWindowAlone) {
  std::vector<FieldImage> fit;
  for (size_t f = 0; f < 3; ++f) {
    const auto x = picture(f, false, 2);
    fit.push_back(field(x, 0));
    fit.push_back(field(x, 1));
  }
  const auto r = orc::calibrate_window(
      0, 100, fit, certify_fields(10, 4, false), certify_fields(20, 4, false));
  EXPECT_FALSE(r.accepted);
  EXPECT_FALSE(r.reasons.empty());
  for (const auto& [name, m] : r.held_out.measures) {
    if (m.measured) {
      EXPECT_EQ(m.after, m.before) << name;
    }
  }
}

TEST(EdgeRingCorrectStageTest, EmptyTrackPassesFramesThrough) {
  auto source = std::make_shared<PictureSource>(2, true, 2);
  orc::EdgeRingCorrectStage stage;
  const auto out = run(stage, source, "");
  ASSERT_NE(out, nullptr);
  EXPECT_EQ(out->get_frame(0), source->get_frame(0));
  EXPECT_EQ(out->get_frame_copy(1), source->get_frame_copy(1));
}

TEST(EdgeRingCorrectStageTest, CalibratedTrackCorrectsItsWindowsOnly) {
  auto source = std::make_shared<PictureSource>(36, true, 2);
  orc::EdgeRingCalibrationOptions o;
  o.window_frames = 18;
  o.frames_per_third = 3;
  o.probe_stride = 1;
  o.min_spacing = 1;
  const auto c = orc::calibrate_edge_ring(*source, o, nullptr);
  ASSERT_EQ(c.windows.size(), 2u);
  ASSERT_FALSE(c.track.empty());
  orc::EdgeRingCorrectStage stage;
  const auto out = run(stage, source, c.track.to_string());
  const auto input = source->get_frame_copy(30);
  const auto output = out->get_frame_copy(30);
  ASSERT_EQ(output.size(), input.size());
  EXPECT_LT(residual(sums_of(output)).rise,
            0.3 * residual(sums_of(input)).rise);
  // get_line reads the same corrected frame.
  const int16_t* line = out->get_line(30, 100);
  ASSERT_NE(line, nullptr);
  const size_t base =
      orc::frame_line_sample_offset(orc::VideoSystem::PAL, kSpl, 100);
  for (size_t n = 0; n < kSpl; ++n) EXPECT_EQ(line[n], output[base + n]);
  // A track whose window holds only frame 0 leaves frame 1 as it was.
  const auto& w0 = c.track.windows().front();
  auto only = w0;
  only.first_frame = 0;
  only.end_frame = 1;
  const auto t = RingTrack::from_windows({only});
  ASSERT_TRUE(t.has_value());
  orc::EdgeRingCorrectStage stage2;
  const auto out2 = run(stage2, source, t->to_string());
  EXPECT_EQ(out2->get_frame(1), source->get_frame(1));
  EXPECT_NE(out2->get_frame_copy(0), source->get_frame_copy(0));
}

TEST(EdgeRingCorrectStageTest, RefusesAMalformedTrack) {
  orc::EdgeRingCorrectStage stage;
  EXPECT_FALSE(stage.set_parameters({{"ring_track", std::string("1-2:f")}}));
  EXPECT_FALSE(stage.set_parameters({{"other", std::string()}}));
  EXPECT_TRUE(stage.set_parameters({{"ring_track", std::string()}}));
}

// ---------------------------------------------------------------------------
// Edge Ring Calibration tool
// ---------------------------------------------------------------------------

using Status = orc::StageAnalysisReport::Status;

// The inputs and cancel flag a run is given.
class FakeJobContext final : public orc::IToolJobContext {
 public:
  explicit FakeJobContext(std::vector<orc::ArtifactPtr> inputs,
                          bool cancelled = false)
      : inputs_(std::move(inputs)), cancelled_(cancelled) {}
  const std::vector<orc::ArtifactPtr>& inputs() const override {
    return inputs_;
  }
  void report_progress(double, const std::string&) override { ++reports; }
  bool is_cancelled() const override { return cancelled_; }

  int reports = 0;

 private:
  std::vector<orc::ArtifactPtr> inputs_;
  bool cancelled_;
};

// An artifact that is not video.
class NotVideo : public orc::Artifact {
 public:
  NotVideo() : orc::Artifact(orc::ArtifactID("not_video"), orc::Provenance{}) {}
  std::string type_name() const override { return "not_video"; }
};

orc::StageAnalysisReport run_tool(FakeJobContext& context) {
  orc::EdgeRingCorrectStage stage;
  return stage.run_analysis_tool(orc::edge_ring_calibration_tool::kToolId, {},
                                 context);
}

TEST(EdgeRingCalibrationToolTest, TheStageOffersItAsAnAnalysisTool) {
  orc::EdgeRingCorrectStage stage;
  const auto tools = stage.get_stage_tools();
  ASSERT_EQ(tools.size(), 1u);
  EXPECT_EQ(tools[0].tool_id, "edge_ring_calibration");
  EXPECT_EQ(tools[0].display_name, "Edge Ring Calibration");
  EXPECT_EQ(tools[0].kind, orc::StageToolKind::Analysis);
  EXPECT_EQ(tools[0].contract_id,
            "decode-orc.stage-tools.edge-ring-calibration.v1");
}

TEST(EdgeRingCalibrationToolTest, WithoutAnInputItSaysToConnectOne) {
  FakeJobContext context({});
  const auto report = run_tool(context);
  EXPECT_EQ(report.status, Status::Failed);
  EXPECT_EQ(report.summary,
            "Connect a source to the Edge Ring Correct node first.");
  EXPECT_TRUE(report.parameter_changes.empty());
}

TEST(EdgeRingCalibrationToolTest, AnInputThatIsNotVideoFails) {
  FakeJobContext context({std::make_shared<NotVideo>()});
  const auto report = run_tool(context);
  EXPECT_EQ(report.status, Status::Failed);
  EXPECT_EQ(report.summary, "The input produces no video.");
}

TEST(EdgeRingCalibrationToolTest, AnUnknownToolFails) {
  orc::EdgeRingCorrectStage stage;
  FakeJobContext context({std::make_shared<PictureSource>(2, true, 2)});
  const auto report = stage.run_analysis_tool("no_such_tool", {}, context);
  EXPECT_EQ(report.status, Status::Failed);
  EXPECT_EQ(context.reports, 0);
}

TEST(EdgeRingCalibrationToolTest, ACancelledRunReportsCancelled) {
  FakeJobContext context({std::make_shared<PictureSource>(6, true, 2)},
                         /*cancelled=*/true);
  const auto report = run_tool(context);
  EXPECT_EQ(report.status, Status::Cancelled);
  EXPECT_TRUE(report.parameter_changes.empty());
}

// Apply to Stage writes the calibration's own track, and the report lists
// every window.
TEST(EdgeRingCalibrationToolTest, TheCertifiedTrackIsWhatApplyWrites) {
  PictureSource source(36, true, 2);
  orc::EdgeRingCalibrationOptions o;
  o.window_frames = 18;
  o.frames_per_third = 3;
  o.probe_stride = 1;
  o.min_spacing = 1;
  const auto c = orc::calibrate_edge_ring(source, o, nullptr);
  ASSERT_FALSE(c.track.empty());
  const auto report = orc::edge_ring_calibration_tool::report(c);
  EXPECT_EQ(report.status, Status::Success);
  ASSERT_EQ(report.parameter_changes.count("ring_track"), 1u);
  EXPECT_EQ(std::get<std::string>(report.parameter_changes.at("ring_track")),
            c.track.to_string());
  EXPECT_EQ(report.items.size(), c.windows.size());
  EXPECT_EQ(std::get<int64_t>(report.statistics.at("windows")),
            static_cast<int64_t>(c.windows.size()));
  EXPECT_EQ(std::get<int64_t>(report.statistics.at("windowsCorrected")),
            static_cast<int64_t>(c.track.windows().size()));
}

// No certified window: Apply clears the track, so the stage changes nothing.
TEST(EdgeRingCalibrationToolTest, NoCertifiedWindowClearsTheTrack) {
  orc::EdgeRingCalibration c;
  orc::EdgeRingWindowReport w;
  w.first_frame = 0;
  w.end_frame = 100;
  w.fitted = true;
  w.reasons = {"no certain gain"};
  c.windows.push_back(w);
  const auto report = orc::edge_ring_calibration_tool::report(c);
  EXPECT_EQ(report.status, Status::Success);
  EXPECT_EQ(std::get<std::string>(report.parameter_changes.at("ring_track")),
            "");
  ASSERT_EQ(report.items.size(), 1u);
  EXPECT_EQ(report.items[0].type, "identity");
  EXPECT_EQ(report.items[0].message, "no certain gain");
}

// Nothing read (a source that is not PAL composite): nothing to apply.
TEST(EdgeRingCalibrationToolTest, NothingReadSetsNothing) {
  const auto report =
      orc::edge_ring_calibration_tool::report(orc::EdgeRingCalibration{});
  EXPECT_TRUE(report.parameter_changes.empty());
  EXPECT_NE(report.summary.find("PAL composite"), std::string::npos);
}

}  // namespace
}  // namespace orc_unit_test
