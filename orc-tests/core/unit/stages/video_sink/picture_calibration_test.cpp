/*
 * File:        picture_calibration_test.cpp
 * Module:      orc-core-tests
 * Purpose:     Unit tests for the video sink's picture calibration: colour
 *              bar measurement, the calibration fit and the correction
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include "../../../../orc/plugins/stages/sinks/common/decoders/picture_calibration.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "../../../../orc/plugins/stages/sinks/common/decoders/componentframe.h"
#include "colour_bar_patterns.h"

namespace orc_unit_test {
namespace {

using orc::chroma_sink::ActivePicture;
using orc::chroma_sink::apply_picture_correction;
using orc::chroma_sink::CalibrationResult;
using orc::chroma_sink::fit_picture_calibration;
using orc::chroma_sink::may_hold_colour_bars;
using orc::chroma_sink::measure_test_pattern;
using orc::chroma_sink::PatternMeasurement;
using orc::chroma_sink::PictureCalibrationScan;
using orc::chroma_sink::PictureCorrection;
using orc::chroma_sink::PictureLevels;
using orc::chroma_sink::reliability_rank;
using orc::chroma_sink::SourceFieldView;
using orc::chroma_sink::TestPatternKind;
using patterns::Chroma;
using patterns::coloured_bars;
using patterns::DecodeError;
using patterns::draw;
using patterns::equal_widths;
using patterns::full_field_bars;
using patterns::in_window;
using patterns::kPi;
using patterns::neutral;
using patterns::Patch;
using patterns::Pattern;
using patterns::Row;
using patterns::smpte_bars;
using patterns::Window;

// NTSC levels in decoder units, as the CVBS source gives them.
const PictureLevels kLevels{282.0, 800.0};

// An export frame: the picture from row 0 and column 0, field 1 on the even
// rows.
const ActivePicture kArea{752, 484, 0, 0, 40};

ComponentFrame make_frame(bool mono = false) {
  orc::SourceParameters params;
  params.system = orc::VideoSystem::NTSC;
  params.frame_width_nominal = 910;
  ComponentFrame frame;
  frame.init(params, mono);
  return frame;
}

// Paints pattern onto the rows of one field (field_row 0 or 1), or both
// (field_row -1), with error applied and Gaussian noise of noise_sigma
// (normalised) added to Y, U and V.
void paint(ComponentFrame& frame, const ActivePicture& area,
           const Pattern& pattern, const DecodeError& error, int field_row = -1,
           double noise_sigma = 0.0) {
  const double excursion = kLevels.white - kLevels.black;
  std::mt19937 rng(1234);
  std::normal_distribution<double> noise(0.0, noise_sigma);
  const auto jitter = [&] { return noise_sigma > 0.0 ? noise(rng) : 0.0; };
  const bool mono = frame.getU()->empty();

  draw(pattern, area.width, area.height,
       [&](int32_t row, int32_t first, int32_t end, const Patch& patch) {
         if (field_row >= 0 && row % 2 != field_row) return;
         const Patch p = error.of(patch);
         double* y = frame.y(area.first_row + row) + area.first_column;
         double* u = mono ? nullptr : frame.u(area.first_row + row);
         double* v = mono ? nullptr : frame.v(area.first_row + row);
         for (int32_t x = first; x < end; ++x) {
           y[x] = kLevels.black + excursion * (p.y + jitter());
           if (!mono) {
             u[area.first_column + x] = excursion * (p.c.real() + jitter());
             v[area.first_column + x] = excursion * (p.c.imag() + jitter());
           }
         }
       });
}

const DecodeError kTypicalError{0.92, 0.035, 0.85, 7.0};

// What field 1 of a picture of pattern measures as.
std::optional<PatternMeasurement> measured(const Pattern& pattern,
                                           const DecodeError& error = {},
                                           double noise_sigma = 0.0) {
  ComponentFrame frame = make_frame();
  paint(frame, kArea, pattern, error, -1, noise_sigma);
  return measure_test_pattern(frame, kArea, 0, kLevels);
}

void expect_measures(const PatternMeasurement& m, const DecodeError& error,
                     double tolerance) {
  EXPECT_NEAR(m.luma_gain, error.luma_gain, tolerance);
  EXPECT_NEAR(m.black_level, error.black_level, tolerance);
  EXPECT_NEAR(m.chroma_gain, error.chroma_gain, tolerance);
  EXPECT_NEAR(m.chroma_phase_degrees, error.phase_degrees, 100.0 * tolerance);
}

// The active lines of one field of the source signal, undecoded: the luma
// plus the chroma on a subcarrier at four samples per cycle, at opposite
// phase on neighbouring lines as NTSC carries it. With separate set, the
// luma and the chroma come apart (a YC source), the chroma about a DC level
// of 512.
struct SignalField {
  std::vector<std::vector<int16_t>> lines;
  std::vector<std::vector<int16_t>> chroma;
  int32_t width = 0;

  SourceFieldView view() const {
    SourceFieldView v;
    v.width = width;
    for (const auto& line : lines) v.lines.push_back(line.data());
    for (const auto& line : chroma) v.chroma_lines.push_back(line.data());
    return v;
  }
};

constexpr int32_t kSignalWidth = 768;
constexpr int32_t kSignalLines = 242;

SignalField signal_field(const Pattern& pattern, const DecodeError& error,
                         double noise_sigma = 0.0, bool separate = false) {
  const double excursion = kLevels.white - kLevels.black;
  std::mt19937 rng(4321);
  std::normal_distribution<double> noise(0.0, noise_sigma);
  const auto jitter = [&] { return noise_sigma > 0.0 ? noise(rng) : 0.0; };

  SignalField field;
  field.width = kSignalWidth;
  field.lines.assign(kSignalLines, std::vector<int16_t>(kSignalWidth, 0));
  if (separate) {
    field.chroma.assign(kSignalLines, std::vector<int16_t>(kSignalWidth, 512));
  }
  draw(pattern, kSignalWidth, kSignalLines,
       [&](int32_t line, int32_t first, int32_t end, const Patch& patch) {
         const Patch p = error.of(patch);
         for (int32_t x = first; x < end; ++x) {
           const double luma = kLevels.black + excursion * (p.y + jitter());
           const double carrier =
               excursion *
               (p.c * std::polar(1.0, kPi * (0.5 * x + line))).real();
           if (separate) {
             field.lines[line][x] = static_cast<int16_t>(std::lround(luma));
             field.chroma[line][x] =
                 static_cast<int16_t>(std::lround(512.0 + carrier));
           } else {
             field.lines[line][x] =
                 static_cast<int16_t>(std::lround(luma + carrier));
           }
         }
       });
  return field;
}

bool screens_in(const SignalField& field) {
  return may_hold_colour_bars(field.view(), kLevels);
}

}  // namespace

TEST(PictureCalibrationTest, Measure_SmpteBarsGiveTheDecodeErrorAndWhite) {
  const auto m = measured(smpte_bars(), kTypicalError);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  EXPECT_TRUE(m->white_reference);
  EXPECT_DOUBLE_EQ(m->bar_amplitude, 0.75);
  EXPECT_EQ(m->field, 1);
  // The seven bars and the white and black patches under them.
  EXPECT_EQ(m->luma_points, 9);
  expect_measures(*m, kTypicalError, 1e-3);
  EXPECT_NEAR(m->luma_rms_error, 0.0, 1e-3);
  EXPECT_NEAR(m->chroma_rms_error, 0.0, 1e-3);
}

TEST(PictureCalibrationTest, Measure_FieldFollowsTheFrameLineParity) {
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);

  const auto m = measure_test_pattern(frame, kArea, 1, kLevels);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->field, 2);

  ActivePicture odd_start = kArea;
  odd_start.first_frame_line = 41;
  const auto shifted = measure_test_pattern(frame, odd_start, 1, kLevels);
  ASSERT_TRUE(shifted.has_value());
  EXPECT_EQ(shifted->field, 1);
}

TEST(PictureCalibrationTest, Measure_ToleratesNoise) {
  const auto m = measured(smpte_bars(), kTypicalError, 0.01);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 5e-3);
}

// Dropouts as a LaserDisc player leaves them: lines of one field turned to a
// streak of over-white without chroma, across the whole picture.
void streak(ComponentFrame& frame, const ActivePicture& area, int32_t row) {
  const double excursion = kLevels.white - kLevels.black;
  double* y = frame.y(area.first_row + row) + area.first_column;
  double* u = frame.u(area.first_row + row) + area.first_column;
  double* v = frame.v(area.first_row + row) + area.first_column;
  for (int32_t x = 0; x < area.width; ++x) {
    y[x] = kLevels.black + 1.1 * excursion;
    u[x] = 0.0;
    v[x] = 0.0;
  }
}

TEST(PictureCalibrationTest, Measure_DropoutStreaksMoveNothing) {
  // Three lines in a hundred of the bars and one of the lower row, in the
  // field measured: a mean would move every bar by 3% of the way to white.
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);
  for (const int32_t row : {100, 200, 300, 420}) streak(frame, kArea, row);

  const auto m = measure_test_pattern(frame, kArea, 0, kLevels);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_SparklesMoveNothing) {
  // One sample in fifty of the field turned full white or full black, with
  // chroma to match, as FM clicks leave them.
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);
  const double excursion = kLevels.white - kLevels.black;
  std::mt19937 rng(77);
  std::uniform_int_distribution<int32_t> column(0, kArea.width - 1);
  std::bernoulli_distribution white(0.5);
  for (int32_t row = 0; row < kArea.height; row += 2) {
    for (int32_t n = 0; n < kArea.width / 50; ++n) {
      const int32_t x = column(rng);
      const bool up = white(rng);
      frame.y(row)[x] = kLevels.black + (up ? 1.1 : -0.1) * excursion;
      frame.u(row)[x] = (up ? 0.4 : -0.4) * excursion;
      frame.v(row)[x] = (up ? -0.4 : 0.4) * excursion;
    }
  }

  const auto m = measure_test_pattern(frame, kArea, 0, kLevels);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_FullFieldSeventyFivePercentBars) {
  const auto m = measured(full_field_bars(0.75, 0.75, false), kTypicalError);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kColourBars);
  EXPECT_FALSE(m->white_reference);
  EXPECT_DOUBLE_EQ(m->bar_amplitude, 0.75);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_EightBarsWithWhiteAndBlackAt100Percent) {
  const DecodeError error{1.05, -0.02, 1.2, -12.0};
  const auto m = measured(full_field_bars(1.0, 1.0, true), error);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kColourBars);
  EXPECT_DOUBLE_EQ(m->bar_amplitude, 1.0);
  // Six coloured bars, the white bar and the black bar.
  EXPECT_EQ(m->luma_points, 8);
  expect_measures(*m, error, 1e-3);
}

TEST(PictureCalibrationTest, Measure_SeventyFivePercentBarsUnderFullWhite) {
  // EBU 100/0/75/0: a 100% white bar before 75% colours.
  const auto m = measured(full_field_bars(1.0, 0.75, true), kTypicalError);
  ASSERT_TRUE(m.has_value());
  EXPECT_DOUBLE_EQ(m->bar_amplitude, 0.75);
  expect_measures(*m, kTypicalError, 1e-3);
}

// RS-189-A bars in a window whose border is 7 IRE below black, as Top Gear
// V.1-11 carries them. The window begins at 18% of the picture's height,
// inside the band the bars are read in (from 10%), and the border runs on
// right after the blue bar.
Pattern bars_in_a_window() {
  return in_window(patterns::rs189a_bars(), {0.18, 0.83, 0.18, 0.82}, -0.08);
}

TEST(PictureCalibrationTest, Measure_BarsInAWindowLeaveOutTheBorderBelowBlack) {
  // The border after the blue bar looks like full-field bars' black bar, but
  // it is not at the bars' black, and as a black bar it would pull the black
  // down and the gain up.
  const auto m = measured(bars_in_a_window(), kTypicalError);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kColourBars);
  EXPECT_DOUBLE_EQ(m->bar_amplitude, 0.75);
  // Six coloured bars and the grey bar; no black bar.
  EXPECT_EQ(m->luma_points, 7);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_NoisyBarsInAWindowDoNotLeanToTheBorder) {
  // With noise, the border's lines in the band, all below the bars, would
  // pull the median down each column toward the border by a fraction of the
  // noise: here the black by 0.003 and the chroma gain by 0.008. The bars are
  // read over their own lines only.
  const auto m = measured(bars_in_a_window(), kTypicalError, 0.01);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kColourBars);
  EXPECT_EQ(m->luma_points, 7);
  expect_measures(*m, kTypicalError, 1e-3);
}

// The colour bars of the LaserDiscs the tool was developed on, as what sets
// one disc apart from another: the pattern, where it lies in the picture and
// the error it was decoded with.
struct DiscBars {
  const char* disc;
  TestPatternKind kind;
  Pattern pattern;
  DecodeError error;
};

std::vector<DiscBars> discs_studied() {
  const auto smpte = TestPatternKind::kSmpteBars;
  // Freedom Fighter's bars pass through an effects unit that squeezes them up
  // and then shrinks them, black around them. Either way the lower row ends
  // inside the band it is read in (80% to 94% of the height), at 88% at the
  // least.
  const DecodeError freedom_fighter{0.955, -0.005, 1.09, 1.9};
  const Pattern squeezed = in_window(smpte_bars(), {0.0, 1.0, 0.0, 0.885}, 0.0);
  const Pattern shrunk = in_window(smpte_bars(), {0.17, 0.78, 0.0, 0.885}, 0.0);
  return {
      {"Road Runner II, start",
       smpte,
       smpte_bars(),
       {1.010, -0.015, 0.84, -1.3}},
      {"Road Runner II, end", smpte, smpte_bars(), {1.061, -0.029, 0.89, -3.8}},
      {"Freedom Fighter", smpte, smpte_bars(), freedom_fighter},
      {"Freedom Fighter, squeezed", smpte, squeezed, freedom_fighter},
      {"Freedom Fighter, shrunk", smpte, shrunk, freedom_fighter},
      {"Laser GrandPrix", smpte, smpte_bars(), {1.017, 0.013, 1.01, 2.3}},
      {"Top Gear V.1-11",
       TestPatternKind::kColourBars,
       bars_in_a_window(),
       {1.014, 0.008, 0.99, 4.6}},
  };
}

// The noise of the discs' bars, of the black-to-white range.
constexpr double kDiscNoise = 0.02;

TEST(PictureCalibrationTest, Measure_TheBarsOfTheDiscsStudied) {
  for (const DiscBars& bars : discs_studied()) {
    SCOPED_TRACE(bars.disc);
    ComponentFrame frame = make_frame();
    paint(frame, kArea, bars.pattern, bars.error, -1, kDiscNoise);
    for (const int32_t field_row : {0, 1}) {
      const auto m = measure_test_pattern(frame, kArea, field_row, kLevels);
      ASSERT_TRUE(m.has_value());
      EXPECT_EQ(m->kind, bars.kind);
      EXPECT_DOUBLE_EQ(m->bar_amplitude, 0.75);
      expect_measures(*m, bars.error, 1e-3);
    }
  }
}

TEST(PictureCalibrationTest, Screen_PassesTheBarsOfTheDiscsStudied) {
  for (const DiscBars& bars : discs_studied()) {
    EXPECT_TRUE(screens_in(signal_field(bars.pattern, bars.error, kDiscNoise)))
        << bars.disc;
  }
}

TEST(PictureCalibrationTest, Measure_TurnsDownWhatTheScreenTakesForBars) {
  // Pictures that look like bars undecoded, so the pre-screen passes them:
  // the measurement must not calibrate by them.
  for (const auto& [name, pattern] :
       {std::pair{"eight bars in other colours", patterns::eight_other_bars()},
        std::pair{"a scene with a rising horizon",
                  patterns::rising_horizon()}}) {
    SCOPED_TRACE(name);
    EXPECT_TRUE(screens_in(signal_field(pattern, DecodeError{}, kDiscNoise)));
    EXPECT_FALSE(measured(pattern, DecodeError{}, kDiscNoise).has_value());
  }
}

TEST(PictureCalibrationTest, Measure_SoftEdgesMoveNothing) {
  // A disc's bars run into each other over some 15 samples. Here each sample
  // is the mean of the 16 around it.
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);
  for (int32_t row = 0; row < kArea.height; ++row) {
    for (double* line : {frame.y(row), frame.u(row), frame.v(row)}) {
      const std::vector<double> sharp(line, line + kArea.width);
      for (int32_t x = 8; x + 8 <= kArea.width; ++x) {
        line[x] =
            std::accumulate(sharp.begin() + x - 8, sharp.begin() + x + 8, 0.0) /
            16.0;
      }
    }
  }

  const auto m = measure_test_pattern(frame, kArea, 0, kLevels);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_ThePlugeIsNotTakenForBlack) {
  // A PLUGE stripe is only 4 IRE from black. Here wide ones, below black, lie
  // on either side of the black patch.
  Pattern bars = smpte_bars();
  bars[2].patches = {{1.25, patterns::chroma_only(303.0)},
                     {1.25, neutral(1.0)},
                     {1.25, patterns::chroma_only(33.0)},
                     {1.0, neutral(-4.0 / 92.5)},
                     {1.25, neutral(0.0)},
                     {1.0, neutral(-4.0 / 92.5)}};
  const auto m = measured(bars, kTypicalError);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_ColourAloneEndsAPatch) {
  // Black beside a patch of the same luma, coloured along either axis.
  for (const Chroma colour : {Chroma(0.3, 0.0), Chroma(0.0, 0.3)}) {
    Pattern bars = patterns::rs189a_bars();
    bars[1].patches[2].second = Patch{0.0, colour};
    const auto m = measured(bars);
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->luma_points, 9);
  }
}

TEST(PictureCalibrationTest, Measure_TheWhitePatchIsTheBrightest) {
  // The border around these bars is neutral and not black either.
  const auto m = measured(in_window(smpte_bars(), {0.1, 0.9, 0.0, 1.0}, -0.08),
                          kTypicalError);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_LeavesOutGreysThatAreNoReference) {
  // A patch under the bars that is not white, then a first bar that is
  // neither 75% nor 100%.
  Pattern no_white = smpte_bars();
  no_white[2].patches[1].second = neutral(0.87);
  const auto without_white = measured(no_white, kTypicalError);
  ASSERT_TRUE(without_white.has_value());
  EXPECT_EQ(without_white->kind, TestPatternKind::kColourBars);
  EXPECT_EQ(without_white->luma_points, 7);
  expect_measures(*without_white, kTypicalError, 1e-3);

  const auto odd_first = measured(full_field_bars(0.87, 0.75, false));
  ASSERT_TRUE(odd_first.has_value());
  EXPECT_EQ(odd_first->luma_points, 6);
  expect_measures(*odd_first, DecodeError{}, 1e-3);
}

TEST(PictureCalibrationTest, Measure_LinesThatAlternateAreAveraged) {
  // What is left of the subcarrier in decoded luma inverts from each line of
  // a field to the next.
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);
  const double residue = 0.01 * (kLevels.white - kLevels.black);
  for (int32_t row = 0; row < kArea.height; ++row) {
    const double sign = (row / 2) % 2 == 0 ? 1.0 : -1.0;
    for (int32_t x = 0; x < kArea.width; ++x) {
      frame.y(row)[x] += sign * residue;
    }
  }

  const auto m = measure_test_pattern(frame, kArea, 0, kLevels);
  ASSERT_TRUE(m.has_value());
  expect_measures(*m, kTypicalError, 1e-3);
}

// Full-field 75% bars in a part of the picture, black around them.
Pattern bars_within(const Window& window) {
  return in_window(full_field_bars(0.75, 0.75, false), window, 0.0);
}

// Full-field 75% bars whose first is narrower than the others.
Pattern bars_with_a_narrow_one(double width) {
  Pattern bars = full_field_bars(0.75, 0.75, false);
  bars[0].patches[0].first = width;
  return bars;
}

TEST(PictureCalibrationTest, Measure_NeedsBarsAcrossThePicture) {
  EXPECT_TRUE(measured(bars_within({0.3, 0.9, 0.0, 1.0})).has_value());
  EXPECT_FALSE(measured(bars_within({0.3, 0.8, 0.0, 1.0})).has_value());
  // The bars are looked for from 10% to 55% of the picture's height.
  EXPECT_TRUE(measured(bars_within({0.0, 1.0, 0.10, 0.36})).has_value());
  EXPECT_FALSE(measured(bars_within({0.0, 1.0, 0.10, 0.30})).has_value());

  EXPECT_TRUE(measured(bars_with_a_narrow_one(0.65)).has_value());
  EXPECT_FALSE(measured(bars_with_a_narrow_one(0.5)).has_value());
}

TEST(PictureCalibrationTest, Measure_NeedsBarsUniformFromTopToBottom) {
  // The luma of the first columns of each line above or below the bars' by
  // strength, in pairs of the field's lines.
  const auto flickering = [](double strength, int32_t columns) {
    const ActivePicture area{752, 480, 0, 0, 40};
    ComponentFrame frame = make_frame();
    paint(frame, area, full_field_bars(0.75, 0.75, false), DecodeError{});
    for (int32_t row = 0; row < area.height; ++row) {
      const double sign = (row / 4) % 2 == 0 ? 1.0 : -1.0;
      for (int32_t x = 0; x < columns; ++x) {
        frame.y(row)[x] += sign * strength * (kLevels.white - kLevels.black);
      }
    }
    return measure_test_pattern(frame, area, 0, kLevels);
  };
  // The whole picture, then the first bar alone.
  EXPECT_TRUE(flickering(0.06, 752).has_value());
  EXPECT_FALSE(flickering(0.08, 752 / 7).has_value());
}

TEST(PictureCalibrationTest, Measure_NeedsTheLumaAndTheColoursOfBars) {
  const Row bars = patterns::seven_bars(0.75, 0.75);
  // A disc's bars are a little off.
  Row near = bars;
  near[1].second.y += 0.03;
  near[2].second.c += 0.03;
  EXPECT_TRUE(measured({{0.0, 1.0, near}}).has_value());

  // A first bar darker than yellow.
  EXPECT_FALSE(measured(full_field_bars(0.5, 0.75, false)).has_value());

  // Yellow's colour where cyan's belongs.
  Row wrong_colour = bars;
  wrong_colour[2].second.c = bars[1].second.c;
  EXPECT_FALSE(measured({{0.0, 1.0, wrong_colour}}).has_value());

  // Luma that falls mostly in one step.
  Row wrong_luma = bars;
  for (int k = 0; k < 7; ++k) {
    wrong_luma[k].second.y = (k < 4 ? 0.75 : 0.4) - 0.05 * k;
  }
  EXPECT_FALSE(measured({{0.0, 1.0, wrong_luma}}).has_value());

  // Magenta and red at one luma.
  Row level = bars;
  level[4].second.y = level[5].second.y =
      0.5 * (bars[4].second.y + bars[5].second.y);
  EXPECT_FALSE(measured({{0.0, 1.0, level}}).has_value());
}

TEST(PictureCalibrationTest, Measure_GivesTheChromaErrorRelativeToTheBars) {
  // One bar of 100% bars off by 0.03, at half saturation. The bars' chroma
  // adds up to 1.90 in power, cyan's 0.40 of it: what the fit cannot take up
  // is 0.03 * sqrt(1 - 0.40 / 1.90) / sqrt(1.90), whatever the saturation.
  Row bars = patterns::seven_bars(1.0, 1.0);
  bars[2].second.c += 0.03;
  const auto m = measured({{0.0, 1.0, bars}}, DecodeError{1.0, 0.0, 0.5, 0.0});
  ASSERT_TRUE(m.has_value());
  EXPECT_NEAR(m->chroma_rms_error, 0.0193, 0.0005);
}

TEST(PictureCalibrationTest, Measure_OneFieldOfBarsOnly) {
  ComponentFrame frame = make_frame();
  paint(frame, kArea, {{0.0, 1.0, {{1.0, neutral(0.5)}}}}, DecodeError{});
  paint(frame, kArea, smpte_bars(), kTypicalError, 1);

  EXPECT_FALSE(measure_test_pattern(frame, kArea, 0, kLevels).has_value());
  const auto m = measure_test_pattern(frame, kArea, 1, kLevels);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->field, 2);
  expect_measures(*m, kTypicalError, 1e-3);
}

TEST(PictureCalibrationTest, Measure_RejectsAFlatField) {
  EXPECT_FALSE(measured({{0.0, 1.0, {{1.0, neutral(0.5)}}}}).has_value());
}

TEST(PictureCalibrationTest, Measure_RejectsARamp) {
  Row ramp;
  for (int i = 0; i < 200; ++i) ramp.emplace_back(1.0, neutral(i / 199.0));
  EXPECT_FALSE(measured({{0.0, 1.0, ramp}}).has_value());
}

TEST(PictureCalibrationTest, Measure_RejectsANeutralStaircase) {
  // Falling steps like bars' luma, but without their colour.
  Row steps;
  for (const Patch& p : coloured_bars(0.75)) {
    steps.emplace_back(1.0, neutral(p.y));
  }
  steps.insert(steps.begin(), {1.0, neutral(0.75)});
  EXPECT_FALSE(measured({{0.0, 1.0, steps}}).has_value());
}

TEST(PictureCalibrationTest, Measure_RejectsReversedBars) {
  Row reversed;
  const std::vector<Patch> bars = coloured_bars(0.75);
  for (auto it = bars.rbegin(); it != bars.rend(); ++it) {
    reversed.emplace_back(1.0, *it);
  }
  reversed.emplace_back(1.0, neutral(0.75));
  EXPECT_FALSE(measured({{0.0, 1.0, reversed}}).has_value());
}

TEST(PictureCalibrationTest, Measure_RejectsNoise) {
  EXPECT_FALSE(measured({{0.0, 1.0, {{1.0, neutral(0.5)}}}}, DecodeError{}, 0.3)
                   .has_value());
}

TEST(PictureCalibrationTest, Measure_TakesBarsUpToTheAcceptedErrors) {
  for (const DecodeError& error :
       {DecodeError{0.62, 0.0, 1.0, 0.0}, DecodeError{1.55, 0.0, 1.0, 0.0},
        DecodeError{1.0, -0.28, 1.0, 0.0}, DecodeError{1.0, 0.28, 1.0, 0.0},
        DecodeError{1.0, 0.0, 0.42, 0.0}, DecodeError{1.0, 0.0, 2.4, 0.0},
        DecodeError{1.0, 0.0, 1.0, -58.0}, DecodeError{1.0, 0.0, 1.0, 58.0}}) {
    const auto m = measured(smpte_bars(), error);
    ASSERT_TRUE(m.has_value());
    EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
    expect_measures(*m, error, 1e-3);
  }
  for (const DecodeError& error :
       {DecodeError{0.58, 0.0, 1.0, 0.0}, DecodeError{1.65, 0.0, 1.0, 0.0},
        DecodeError{1.0, -0.32, 1.0, 0.0}, DecodeError{1.0, 0.32, 1.0, 0.0},
        DecodeError{1.0, 0.0, 0.38, 0.0}, DecodeError{1.0, 0.0, 2.6, 0.0},
        DecodeError{1.0, 0.0, 1.0, -62.0}, DecodeError{1.0, 0.0, 1.0, 62.0}}) {
    EXPECT_FALSE(measured(smpte_bars(), error).has_value());
  }
}

TEST(PictureCalibrationTest, Measure_NeedsChroma) {
  ComponentFrame frame = make_frame(true);
  paint(frame, kArea, smpte_bars(), kTypicalError);
  EXPECT_FALSE(measure_test_pattern(frame, kArea, 0, kLevels).has_value());
}

TEST(PictureCalibrationTest, Measure_RefusesAnAreaOutsideTheFrame) {
  ComponentFrame frame = make_frame();
  const ActivePicture whole{frame.getWidth(), frame.getHeight(), 0, 0, 0};
  paint(frame, whole, smpte_bars(), kTypicalError);
  EXPECT_TRUE(measure_test_pattern(frame, whole, 0, kLevels).has_value());

  ActivePicture too_low = whole;
  too_low.first_row = 1;
  EXPECT_FALSE(measure_test_pattern(frame, too_low, 0, kLevels).has_value());
  ActivePicture too_far_right = whole;
  too_far_right.first_column = 1;
  EXPECT_FALSE(
      measure_test_pattern(frame, too_far_right, 0, kLevels).has_value());
}

TEST(PictureCalibrationTest, Measure_NeedsFortyLinesInAField) {
  for (const int32_t height : {80, 78}) {
    const ActivePicture area{752, height, 0, 0, 40};
    ComponentFrame frame = make_frame();
    paint(frame, area, smpte_bars(), kTypicalError);
    EXPECT_EQ(measure_test_pattern(frame, area, 0, kLevels).has_value(),
              height == 80);
  }
}

TEST(PictureCalibrationTest, Measure_ReadsThePictureAtItsPlaceInTheFrame) {
  // The preview decodes whole frames; the picture sits at an offset.
  ComponentFrame frame = make_frame();
  const ActivePicture area{752, 484, 40, 134, 40};
  paint(frame, area, smpte_bars(), kTypicalError);

  const auto m = measure_test_pattern(frame, area, 0, kLevels);
  ASSERT_TRUE(m.has_value());
  EXPECT_EQ(m->kind, TestPatternKind::kSmpteBars);
  expect_measures(*m, kTypicalError, 1e-3);
}

// The pre-screen passes every pattern the measurement takes, at the edges of
// the errors the measurement accepts too.
TEST(PictureCalibrationTest, Screen_PassesSmpteBars) {
  EXPECT_TRUE(screens_in(signal_field(smpte_bars(), kTypicalError)));
  EXPECT_TRUE(screens_in(signal_field(smpte_bars(), DecodeError{})));
}

TEST(PictureCalibrationTest, Screen_PassesFullFieldBars) {
  EXPECT_TRUE(screens_in(
      signal_field(full_field_bars(0.75, 0.75, false), kTypicalError)));
  EXPECT_TRUE(
      screens_in(signal_field(full_field_bars(1.0, 1.0, true), kTypicalError)));
  EXPECT_TRUE(screens_in(
      signal_field(full_field_bars(1.0, 0.75, true), kTypicalError)));
}

TEST(PictureCalibrationTest, Screen_PassesBarsAtTheMeasurementsLimits) {
  // The measurement takes a luma gain down to 0.6 and a chroma gain down to
  // 0.4, with the hue up to 60 degrees out.
  const DecodeError weak{0.62, 0.05, 0.42, 55.0};
  EXPECT_TRUE(screens_in(signal_field(smpte_bars(), weak)));
  EXPECT_TRUE(
      screens_in(signal_field(full_field_bars(0.75, 0.75, false), weak)));
  const DecodeError strong{1.55, -0.1, 2.4, -55.0};
  EXPECT_TRUE(screens_in(signal_field(smpte_bars(), strong)));
}

TEST(PictureCalibrationTest, Screen_ToleratesNoise) {
  EXPECT_TRUE(screens_in(signal_field(smpte_bars(), kTypicalError, 0.03)));
}

TEST(PictureCalibrationTest, Screen_PassesBarsWithDropoutsAndSparkles) {
  // As the measurement does: three streaks of over-white without chroma in a
  // hundred lines, then one sample in fifty turned full white or black.
  SignalField field = signal_field(smpte_bars(), kTypicalError);
  const auto white = static_cast<int16_t>(
      kLevels.black + 1.1 * (kLevels.white - kLevels.black));
  for (const int32_t line : {40, 70, 100}) {
    std::fill(field.lines[line].begin(), field.lines[line].end(), white);
  }
  EXPECT_TRUE(screens_in(field));

  std::mt19937 rng(77);
  std::uniform_int_distribution<int32_t> column(0, kSignalWidth - 1);
  std::bernoulli_distribution up(0.5);
  for (auto& line : field.lines) {
    for (int32_t n = 0; n < kSignalWidth / 50; ++n) {
      line[column(rng)] = up(rng) ? white : static_cast<int16_t>(0);
    }
  }
  EXPECT_TRUE(screens_in(field));
}

TEST(PictureCalibrationTest, Screen_ReadsTheChromaOfALumaAndChromaSource) {
  const SignalField yc = signal_field(smpte_bars(), kTypicalError, 0.0, true);
  EXPECT_TRUE(screens_in(yc));
  // The luma alone carries no chroma.
  SignalField luma_only = yc;
  luma_only.chroma.clear();
  EXPECT_FALSE(screens_in(luma_only));
}

TEST(PictureCalibrationTest, Screen_TurnsDownWhatHoldsNoBars) {
  EXPECT_FALSE(screens_in(
      signal_field({{0.0, 1.0, {{1.0, neutral(0.5)}}}}, DecodeError{})));

  Row ramp;
  for (int i = 0; i < 200; ++i) ramp.emplace_back(1.0, neutral(i / 199.0));
  EXPECT_FALSE(screens_in(signal_field({{0.0, 1.0, ramp}}, DecodeError{})));

  // Falling steps like bars' luma, but without their colour.
  Row steps = {{1.0, neutral(0.75)}};
  for (const Patch& p : coloured_bars(0.75)) {
    steps.emplace_back(1.0, neutral(p.y));
  }
  EXPECT_FALSE(screens_in(signal_field({{0.0, 1.0, steps}}, DecodeError{})));

  Row reversed;
  const std::vector<Patch> bars = coloured_bars(0.75);
  for (auto it = bars.rbegin(); it != bars.rend(); ++it) {
    reversed.emplace_back(1.0, *it);
  }
  reversed.emplace_back(1.0, neutral(0.75));
  EXPECT_FALSE(screens_in(signal_field({{0.0, 1.0, reversed}}, DecodeError{})));

  EXPECT_FALSE(screens_in(
      signal_field({{0.0, 1.0, {{1.0, neutral(0.5)}}}}, DecodeError{}, 0.3)));

  // Coloured steps of one luma, as a multiburst's packets near the subcarrier
  // read.
  Row level = {{1.0, neutral(0.75)}};
  for (const double strength : {0.2, 0.4, 0.2, 0.4, 0.2, 0.4}) {
    level.emplace_back(1.0, Patch{0.5, strength});
  }
  level.emplace_back(1.0, neutral(0.0));
  EXPECT_FALSE(screens_in(signal_field({{0.0, 1.0, level}}, DecodeError{})));

  // The same steps falling by a little: a dim scene of many colours.
  for (int k = 0; k < 8; ++k) level[k].second.y = 0.3 - 0.02 * k;
  EXPECT_FALSE(screens_in(signal_field({{0.0, 1.0, level}}, DecodeError{})));
}

TEST(PictureCalibrationTest, Screen_TurnsDownWhatTheMeasurementWouldNotTake) {
  // Bars narrower, below the part of the field they are read in, of little
  // luma range and of little colour, each beside bars that just pass.
  const auto screens = [](const Pattern& pattern, const DecodeError& error) {
    return screens_in(signal_field(pattern, error));
  };
  EXPECT_TRUE(screens(bars_within({0.3, 0.85, 0.0, 1.0}), DecodeError{}));
  EXPECT_FALSE(screens(bars_within({0.3, 0.75, 0.0, 1.0}), DecodeError{}));
  EXPECT_FALSE(screens(bars_within({0.0, 1.0, 0.6, 1.0}), DecodeError{}));

  EXPECT_TRUE(screens(smpte_bars(), DecodeError{0.40, 0.0, 1.0, 0.0}));
  EXPECT_FALSE(screens(smpte_bars(), DecodeError{0.35, 0.0, 1.0, 0.0}));
  EXPECT_TRUE(screens(smpte_bars(), DecodeError{1.0, 0.0, 0.20, 0.0}));
  EXPECT_FALSE(screens(smpte_bars(), DecodeError{1.0, 0.0, 0.16, 0.0}));
}

TEST(PictureCalibrationTest, Screen_TurnsDownAFieldTooSmallToMeasure) {
  SignalField field = signal_field(smpte_bars(), kTypicalError);
  field.lines.resize(40);
  EXPECT_TRUE(screens_in(field));
  field.lines.resize(39);
  EXPECT_FALSE(screens_in(field));

  SignalField mismatched = signal_field(smpte_bars(), kTypicalError, 0.0, true);
  mismatched.chroma.pop_back();
  EXPECT_FALSE(screens_in(mismatched));
}

TEST(PictureCalibrationTest, Fit_NoMeasurementsIsUncalibrated) {
  const CalibrationResult result = fit_picture_calibration({});
  EXPECT_FALSE(result.calibrated);
  EXPECT_TRUE(result.correction.is_identity());
}

TEST(PictureCalibrationTest, Fit_CorrectionUndoesTheMedianError) {
  std::vector<PatternMeasurement> fields(3);
  for (size_t i = 0; i < fields.size(); ++i) {
    // 0, 1 and 3: the median is not the mean.
    const double step = i == 2 ? 3.0 : static_cast<double>(i);
    fields[i].luma_gain = 0.90 + 0.02 * step;
    fields[i].black_level = 0.03 + 0.01 * step;
    fields[i].chroma_gain = 0.75 + 0.05 * step;
    fields[i].chroma_phase_degrees = 4.0 + step;
  }

  CalibrationResult result = fit_picture_calibration(fields);
  ASSERT_TRUE(result.calibrated);
  EXPECT_EQ(result.fields_used, 3);
  EXPECT_NEAR(result.luma_gain, 0.92, 1e-12);
  EXPECT_NEAR(result.luma_gain_spread, 0.06, 1e-12);
  EXPECT_NEAR(result.black_level_spread, 0.03, 1e-12);
  EXPECT_NEAR(result.chroma_gain_spread, 0.15, 1e-12);
  EXPECT_NEAR(result.chroma_phase_spread_degrees, 3.0, 1e-12);
  EXPECT_NEAR(result.correction.contrast, 1.0 / 0.92, 1e-12);
  EXPECT_NEAR(result.correction.brightness, -0.04 / 0.92, 1e-12);
  EXPECT_NEAR(result.correction.saturation, 1.0 / 0.8, 1e-12);
  EXPECT_NEAR(result.correction.hue_degrees, -5.0, 1e-12);

  // Of an even number, the middle two are averaged.
  fields.pop_back();
  result = fit_picture_calibration(fields);
  EXPECT_NEAR(result.luma_gain, 0.91, 1e-12);
}

TEST(PictureCalibrationTest, Fit_RanksSmpteThenSeventyFiveThenFullBars) {
  PatternMeasurement smpte;
  smpte.white_reference = true;
  PatternMeasurement bars75;
  bars75.bar_amplitude = 0.75;
  PatternMeasurement bars100;
  bars100.bar_amplitude = 1.0;
  EXPECT_EQ(reliability_rank(smpte), 0);
  EXPECT_EQ(reliability_rank(bars75), 1);
  EXPECT_EQ(reliability_rank(bars100), 2);
  EXPECT_EQ(fit_picture_calibration({bars100, bars75}).rank, 1);
}

TEST(PictureCalibrationTest, Fit_UsesOnlyTheMostReliableKind) {
  PatternMeasurement smpte;
  smpte.kind = TestPatternKind::kSmpteBars;
  smpte.white_reference = true;
  smpte.luma_gain = 0.9;
  PatternMeasurement full;
  full.bar_amplitude = 1.0;
  full.luma_gain = 0.7;  // 100% bars the player clipped

  const CalibrationResult result = fit_picture_calibration({full, smpte, full});
  ASSERT_TRUE(result.calibrated);
  EXPECT_EQ(result.fields_used, 1);
  EXPECT_EQ(result.kind, TestPatternKind::kSmpteBars);
  EXPECT_DOUBLE_EQ(result.luma_gain, 0.9);
}

TEST(PictureCalibrationTest, Correct_MeasuringAgainFindsNoError) {
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);

  PictureCalibrationScan scan(kArea, kLevels);
  scan.add_frame(make_frame(), 3);  // holds no bars
  scan.add_frame(frame, 4);
  EXPECT_EQ(scan.frames_scanned(), 2);
  ASSERT_EQ(scan.measurements().size(), 2U);
  EXPECT_EQ(scan.measurements()[0].frame_index, 4);
  const CalibrationResult result = scan.result();
  ASSERT_TRUE(result.calibrated);

  apply_picture_correction(frame, kArea, kLevels, result.correction);
  const auto m = measure_test_pattern(frame, kArea, 0, kLevels);
  ASSERT_TRUE(m.has_value());
  expect_measures(*m, DecodeError{}, 1e-6);
}

TEST(PictureCalibrationTest, Correct_MapsLevelsAsTheModelSays) {
  ComponentFrame frame = make_frame();
  const double excursion = kLevels.white - kLevels.black;
  frame.y(0)[0] = kLevels.black;
  frame.y(0)[1] = kLevels.white;
  frame.u(0)[0] = 0.2 * excursion;
  frame.v(0)[0] = 0.0;

  PictureCorrection correction;
  correction.contrast = 1.25;
  correction.brightness = -0.05;
  correction.saturation = 2.0;
  correction.hue_degrees = 90.0;
  apply_picture_correction(frame, kArea, kLevels, correction);

  EXPECT_NEAR(frame.y(0)[0], kLevels.black - 0.05 * excursion, 1e-9);
  EXPECT_NEAR(frame.y(0)[1], kLevels.black + 1.2 * excursion, 1e-9);
  // +90 degrees turns U into V, as chroma_phase does.
  EXPECT_NEAR(frame.u(0)[0], 0.0, 1e-9);
  EXPECT_NEAR(frame.v(0)[0], 0.4 * excursion, 1e-9);
}

TEST(PictureCalibrationTest, Correct_LeavesEverythingOutsideTheArea) {
  ComponentFrame frame = make_frame();
  for (int32_t row = 0; row < frame.getHeight(); ++row) {
    for (int32_t x = 0; x < frame.getWidth(); ++x) {
      frame.y(row)[x] = 500.0;
      frame.u(row)[x] = 50.0;
    }
  }
  const ActivePicture area{100, 10, 20, 30, 40};
  apply_picture_correction(frame, area, kLevels,
                           PictureCorrection{2.0, 0.0, 0.5, 0.0});

  EXPECT_DOUBLE_EQ(frame.y(19)[50], 500.0);   // above
  EXPECT_DOUBLE_EQ(frame.y(30)[50], 500.0);   // below
  EXPECT_DOUBLE_EQ(frame.y(25)[29], 500.0);   // left
  EXPECT_DOUBLE_EQ(frame.y(25)[130], 500.0);  // right
  EXPECT_DOUBLE_EQ(frame.y(25)[30], 282.0 + 2.0 * (500.0 - 282.0));
  EXPECT_DOUBLE_EQ(frame.u(25)[129], 25.0);
  EXPECT_DOUBLE_EQ(frame.u(25)[130], 50.0);
}

TEST(PictureCalibrationTest, Correct_ClipsAnAreaLargerThanTheFrame) {
  ComponentFrame frame = make_frame();
  const ActivePicture area{2000, 2000, 0, 0, 40};
  apply_picture_correction(frame, area, kLevels,
                           PictureCorrection{1.0, 0.1, 1.0, 0.0});
  const int32_t last = frame.getHeight() - 1;
  EXPECT_NEAR(frame.y(last)[frame.getWidth() - 1],
              0.1 * (kLevels.white - kLevels.black), 1e-9);
}

TEST(PictureCalibrationTest, Correct_MonoFramesHaveLumaCorrectedOnly) {
  ComponentFrame frame = make_frame(true);
  frame.y(0)[0] = kLevels.white;
  apply_picture_correction(frame, kArea, kLevels,
                           PictureCorrection{0.5, 0.0, 2.0, 30.0});
  EXPECT_NEAR(frame.y(0)[0],
              kLevels.black + 0.5 * (kLevels.white - kLevels.black), 1e-9);
  EXPECT_TRUE(frame.getU()->empty());
}

TEST(PictureCalibrationTest, Correct_IdentityChangesNothing) {
  ComponentFrame frame = make_frame();
  paint(frame, kArea, smpte_bars(), kTypicalError);
  frame.y(0)[0] = 0.1;  // rounding would change it: 282 + (0.1 - 282)
  const std::vector<double> y = *frame.getY();
  const std::vector<double> u = *frame.getU();
  apply_picture_correction(frame, kArea, kLevels, PictureCorrection{});
  EXPECT_EQ(*frame.getY(), y);
  EXPECT_EQ(*frame.getU(), u);
}

}  // namespace orc_unit_test
