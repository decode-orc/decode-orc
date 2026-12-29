/*
 * File:        colour_bar_patterns.h
 * Module:      orc-core-tests
 * Purpose:     Descriptions of colour bar test patterns, and of pictures that
 *              look like them, that the Picture Calibration tests draw their
 *              signals from
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#pragma once

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace orc_unit_test::patterns {

using Chroma = std::complex<double>;

inline constexpr double kPi = 3.14159265358979323846;

// One patch of a pattern, in normalised units (0 = black, 1 = white).
struct Patch {
  double y = 0.0;
  Chroma c;
};

// The patch of a colour given as R'G'B' times amplitude.
inline Patch bar(double r, double g, double b, double amplitude) {
  const double y = amplitude * (0.299 * r + 0.587 * g + 0.114 * b);
  return {y, Chroma(0.49211104112248356 * (amplitude * b - y),
                    0.87728321993817866 * (amplitude * r - y))};
}

inline Patch neutral(double y) { return {y, Chroma()}; }

// A patch of luma 0 with 20 IRE of chroma at an angle: -I and +Q.
inline Patch chroma_only(double degrees) {
  return {0.0, std::polar(20.0 / 92.5, degrees * kPi / 180.0)};
}

// Colour bars in screen order after the white or grey bar.
inline std::vector<Patch> coloured_bars(double amplitude) {
  return {bar(1, 1, 0, amplitude), bar(0, 1, 1, amplitude),
          bar(0, 1, 0, amplitude), bar(1, 0, 1, amplitude),
          bar(1, 0, 0, amplitude), bar(0, 0, 1, amplitude)};
}

// Patches from left to right, each with its width in units of their total.
using Row = std::vector<std::pair<double, Patch>>;

inline Row equal_widths(const std::vector<Patch>& patches) {
  Row row;
  for (const Patch& p : patches) row.emplace_back(1.0, p);
  return row;
}

// A row of patches over lines [top, bottom) of the picture, as fractions of
// its height.
struct Band {
  double top;
  double bottom;
  Row patches;
};
using Pattern = std::vector<Band>;

// How the pattern comes out of the decode: measured luma = luma_gain * y +
// black_level, measured chroma = chroma_gain * e^(i phase) * c.
struct DecodeError {
  double luma_gain = 1.0;
  double black_level = 0.0;
  double chroma_gain = 1.0;
  double phase_degrees = 0.0;

  Patch of(const Patch& p) const {
    return {luma_gain * p.y + black_level,
            chroma_gain * std::polar(1.0, phase_degrees * kPi / 180.0) * p.c};
  }
};

// The seven bars: a first bar at first_level and the six colours.
inline Row seven_bars(double first_level, double amplitude) {
  Row bars = equal_widths(coloured_bars(amplitude));
  bars.insert(bars.begin(), {1.0, neutral(first_level)});
  return bars;
}

// SMPTE EG 1 bars: seven 75% bars, the reversed castellations under them,
// and the -I, white, +Q, black and PLUGE row.
inline Pattern smpte_bars() {
  const std::vector<Patch> colours = coloured_bars(0.75);
  const Patch black = neutral(0.0);
  const double pluge = 4.0 / 92.5;
  return {{0.0, 0.67, seven_bars(0.75, 0.75)},
          {0.67, 0.75,
           equal_widths({colours[5], black, colours[3], black, colours[1],
                         black, neutral(0.75)})},
          {0.75,
           1.0,
           {{1.25, chroma_only(303.0)},
            {1.25, neutral(1.0)},
            {1.25, chroma_only(33.0)},
            {1.25, black},
            {1.0 / 3.0, neutral(-pluge)},
            {1.0 / 3.0, black},
            {1.0 / 3.0, neutral(pluge)},
            {1.0, black}}}};
}

// EIA RS-189-A bars: seven 75% bars over a strip of -I, white, +Q and black.
inline Pattern rs189a_bars() {
  return {{0.0, 0.75, seven_bars(0.75, 0.75)},
          {0.75,
           1.0,
           {{1.25, chroma_only(303.0)},
            {1.25, neutral(1.0)},
            {1.25, chroma_only(33.0)},
            {3.25, neutral(0.0)}}}};
}

// Full-field bars: a first bar at first_level, the six coloured bars at
// amplitude, and a black bar when with_black.
inline Pattern full_field_bars(double first_level, double amplitude,
                               bool with_black) {
  Row bars = seven_bars(first_level, amplitude);
  if (with_black) bars.emplace_back(1.0, neutral(0.0));
  return {{0.0, 1.0, bars}};
}

// A part of the picture, as fractions of its width and height.
struct Window {
  double left = 0.0;
  double right = 1.0;
  double top = 0.0;
  double bottom = 1.0;
};

// pattern drawn into window, in a border of luma border.
inline Pattern in_window(const Pattern& pattern, const Window& window,
                         double border) {
  const Patch around = neutral(border);
  const double height = window.bottom - window.top;
  Pattern out = {{0.0, window.top, {{1.0, around}}}};
  for (const Band& band : pattern) {
    double total = 0.0;
    for (const auto& [width, patch] : band.patches) total += width;
    Row row = {{window.left, around}};
    for (const auto& [width, patch] : band.patches) {
      row.emplace_back(width / total * (window.right - window.left), patch);
    }
    row.emplace_back(1.0 - window.right, around);
    out.push_back({window.top + band.top * height,
                   window.top + band.bottom * height, row});
  }
  out.push_back({window.bottom, 1.0, {{1.0, around}}});
  return out;
}

// Eight full-field bars that fall in luma as colour bars do, in colours that
// are not theirs. Road Runner II carries them beside its SMPTE bars.
inline Pattern eight_other_bars() {
  return {{0.0, 1.0,
           equal_widths({neutral(1.0), bar(0.85, 0.80, 0.30, 1.0),
                         bar(0.15, 0.95, 0.85, 1.0), bar(0.15, 0.95, 0.30, 1.0),
                         bar(0.70, 0.10, 0.80, 1.0), bar(0.60, 0.10, 0.00, 1.0),
                         bar(0.00, 0.10, 0.50, 1.0), neutral(0.0)})}};
}

// A scene of bright sky over darker, weakly coloured ground, whose horizon
// rises from left to right in seven steps. No column is of one level, but
// their averages fall from left to right with some colour in them, as those
// of bars do. Programme pictures that look like bars before they are decoded
// do so in this way.
inline Pattern rising_horizon() {
  const Patch sky = neutral(0.9);
  const Patch ground{0.3, std::polar(0.2, 150.0 * kPi / 180.0)};
  constexpr int kSteps = 7;
  const auto horizon = [](int step) { return 0.52 - 0.06 * step; };
  Pattern scene = {{0.0, horizon(kSteps - 1), {{1.0, sky}}}};
  for (int step = kSteps - 1; step > 0; --step) {
    // Between two horizons: sky over the steps left of step, ground after.
    scene.push_back({horizon(step),
                     horizon(step - 1),
                     {{static_cast<double>(step), sky},
                      {static_cast<double>(kSteps - step), ground}}});
  }
  scene.push_back({horizon(0), 1.0, {{1.0, ground}}});
  return scene;
}

// Calls visit(line, first, end, patch) for each patch of each line of
// pattern drawn over a picture of width samples and lines lines: the patch
// covers samples [first, end) of the line.
template <typename Visit>
void draw(const Pattern& pattern, int32_t width, int32_t lines, Visit visit) {
  for (const Band& band : pattern) {
    double total = 0.0;
    for (const auto& [patch_width, patch] : band.patches) total += patch_width;
    const auto top = static_cast<int32_t>(band.top * lines);
    const auto bottom = static_cast<int32_t>(band.bottom * lines);
    for (int32_t line = top; line < bottom; ++line) {
      double edge = 0.0;
      for (const auto& [patch_width, patch] : band.patches) {
        const auto first = static_cast<int32_t>(edge / total * width);
        edge += patch_width;
        const auto end = static_cast<int32_t>(edge / total * width);
        visit(line, first, end, patch);
      }
    }
  }
}

}  // namespace orc_unit_test::patterns
