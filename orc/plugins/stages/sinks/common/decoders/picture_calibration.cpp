/*
 * File:        picture_calibration.cpp
 * Module:      orc-chroma-decoders
 * Purpose:     Measures a decoded picture's brightness, contrast, saturation
 *              and hue errors from colour bar test patterns, and corrects
 *              decoded frames by them
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include "picture_calibration.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "componentframe.h"

namespace orc::chroma_sink {

namespace {

using Chroma = std::complex<double>;

constexpr double kPi = 3.14159265358979323846;

// ITU-R BT.601-7 Section 2.5.1: luma weights of R', G' and B'.
constexpr double kLumaWeightR = 0.299;
constexpr double kLumaWeightG = 0.587;
constexpr double kLumaWeightB = 0.114;

// Scale of U and V against B'-Y' and R'-Y', as OutputWriter uses them
// (kB = sqrt(209556997 / 96146491) / 3, kR = sqrt(221990474 / 288439473)).
constexpr double kUScale = 0.49211104112248356308804691718185;
constexpr double kVScale = 0.87728321993817866838972487283129;

// The six coloured bars after the white or grey bar, in screen order
// (SMPTE EG 1-1990 Section 3.1; the EIA and EBU full-field bars use the same
// order).
struct BarColour {
  double r;
  double g;
  double b;
};
constexpr BarColour kColouredBars[6] = {
    {1.0, 1.0, 0.0},  // yellow
    {0.0, 1.0, 1.0},  // cyan
    {0.0, 1.0, 0.0},  // green
    {1.0, 0.0, 1.0},  // magenta
    {1.0, 0.0, 0.0},  // red
    {0.0, 0.0, 1.0},  // blue
};

double ideal_luma(const BarColour& c) {
  return kLumaWeightR * c.r + kLumaWeightG * c.g + kLumaWeightB * c.b;
}

Chroma ideal_chroma(const BarColour& c) {
  const double y = ideal_luma(c);
  return {kUScale * (c.b - y), kVScale * (c.r - y)};
}

// The bar amplitudes a pattern may use: 75% bars (SMPTE EG 1, EIA RS-189-A,
// EBU 100/0/75/0) and 100% bars.
constexpr double kAmplitude75 = 0.75;
constexpr double kAmplitude100 = 1.0;

// Field lines, as fractions of the field's active lines, of the two regions
// read. The upper one lies inside the bars of SMPTE EG 1 (the top two thirds
// of the picture) and of full-field bars; the lower one inside SMPTE EG 1's
// lower row (the last quarter).
constexpr double kBarsTop = 0.10;
constexpr double kBarsBottom = 0.55;
constexpr double kLowerRowTop = 0.80;
constexpr double kLowerRowBottom = 0.94;

// Samples at each side of the active picture left out, where a picture's
// edges and blanking sit.
constexpr double kEdgeMargin = 0.02;

// Fewest field lines a picture must have to be measured.
constexpr int32_t kMinFieldLines = 40;

// Column levels are smoothed over one subcarrier period (4 samples at 4fsc),
// which removes the subcarrier a comb leaves in the luma of saturated bars;
// flatness compares samples one period apart either side.
constexpr int32_t kSmoothing = 4;
constexpr int32_t kFlatReach = 4;

// Largest change, in units of the black-to-white excursion, across 2 *
// kFlatReach samples of a column profile that still counts as flat.
constexpr double kFlatTolerance = 0.02;

// A flat run narrower than width / kMinRunDivisor is not a bar or a patch.
// Seven bars give runs of about width / 9 after their transitions.
constexpr int32_t kMinRunDivisor = 40;

// Largest luma spread down a run's columns (noise and small dropouts); more
// means the run is not uniform from top to bottom.
constexpr double kMaxColumnSpread = 0.10;

// Least luma difference between neighbouring bars. 75% blue sits 0.0855
// above black, the smallest step of the sequence.
constexpr double kMinBarStep = 0.02;

// A bar narrower than this fraction of the median bar is not one of the set.
constexpr double kMinBarWidthRatio = 0.35;

// The seven bars must span at least this fraction of the picture width.
constexpr double kMinBarsSpan = 0.55;

// Chroma below this (in units of the excursion) counts as neutral: the white
// and black patches. 75% bars carry 0.23 or more.
constexpr double kNeutralChroma = 0.05;

// Black patches of SMPTE EG 1's lower row lie within this of the bars' black.
// The PLUGE bars (4 IRE either side of black, 0.043 of the excursion) fall
// inside too; the widest patch is taken, which is a black one.
constexpr double kBlackPatchTolerance = 0.06;

// Full-field bars' black bar comes from the same generator as the bars and
// sits at their black: within this of the black the coloured bars give. A
// border around bars set in a smaller window, which may sit well below black
// (7 IRE below, 0.07 of the excursion, on one disc), is not one.
constexpr double kBlackBarTolerance = 0.03;

// A first bar whose level is within this of 0.75 or 1.0 is taken as 75% grey
// or 100% white; anything else is left out of the fit.
constexpr double kFirstBarTolerance = 0.07;

// How far the white patch may put the bars' amplitude from 0.75 or 1.0.
constexpr double kAmplitudeTolerance = 0.12;

// The pre-screen's limits (may_hold_colour_bars()). Each is looser than the
// measurement's limit it stands for, so that a field the pre-screen turns down
// would give no measurement either; the column profile it reads is the
// undecoded signal's, whose four-sample mean and chroma amplitude stand a
// little apart from the decoder's luma and chroma at the bars' edges.
constexpr double kScreenFlatTolerance = 0.03;  // kFlatTolerance 0.02
constexpr double kScreenMinBarStep = 0.01;     // kMinBarStep 0.02
constexpr double kScreenMinBarsSpan = 0.5;     // kMinBarsSpan 0.55
// Least luma range across the picture. At kMinLumaGain, 75% bars span 0.40.
constexpr double kScreenMinLumaRange = 0.25;
// Chroma amplitude, in units of the excursion, each of the six coloured bars
// must reach. The weakest 75% bars (yellow and blue) carry 0.336; the
// measurement accepts a chroma gain down to kMinChromaGain (0.4), which leaves
// them 0.134.
constexpr double kScreenMinBarChroma = 0.06;
// Samples the chroma's power is averaged over across the line before its
// amplitude is taken: 16 at 4fsc is about 1.1 us, near the decoders' chroma
// bandwidth. The four-sample estimate alone follows the noise far faster
// than the decoded chroma does, and its ripple breaks the flat runs of bars
// that are averaged over few distinct lines.
constexpr int32_t kScreenChromaSmoothing = 16;

// Acceptance limits of a fit. Beyond them the field is not taken as a test
// pattern, however bar-like it looks.
constexpr double kMaxLumaRmsError = 0.025;
constexpr double kMaxChromaRmsError = 0.15;
constexpr double kMinLumaGain = 0.6;
constexpr double kMaxLumaGain = 1.6;
constexpr double kMaxBlackOffset = 0.3;
constexpr double kMinChromaGain = 0.4;
constexpr double kMaxChromaGain = 2.5;
constexpr double kMaxChromaPhaseDegrees = 60.0;

// The median of values, which it reorders. values must not be empty.
double median_in_place(std::vector<double>& values) {
  const auto mid =
      values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
  std::nth_element(values.begin(), mid, values.end());
  const double upper = *mid;
  if (values.size() % 2 == 1) return upper;
  const double lower = *std::max_element(values.begin(), mid);
  return 0.5 * (lower + upper);
}

// The median absolute deviation of normally distributed values times this is
// their standard deviation.
constexpr double kMadToSigma = 1.4826;

// A line of a region whose luma lies further than this from the region's
// level, on average across the picture (in units of the excursion), holds
// something else: the border above or below bars set in a window, or a line
// where the picture changes. It is left out before the level is taken again.
// On the LaserDisc captures studied, noise leaves lines of bars 0.010-0.021
// from the level, where the border around bars in a window lies 0.17 or more
// from it, and the lines below a squeezed or shrunk SMPTE EG 1 picture 0.05
// or more.
constexpr double kMaxLineDeviation = 0.05;

// The level of each column of one region of one field, normalised: luma from
// black in units of the excursion, chroma in the same unit. Each is the mean
// of two medians down the column, one over the field's even lines and one
// over its odd lines, and the spread is the median absolute deviation from
// them (scaled to a standard deviation). Dropouts and sparkles, which a
// LaserDisc leaves on a few lines or samples, move none of them, where they
// would move a mean by their share of the lines times their distance from the
// bar. The decoded lines can differ a little from one line to the next (the
// subcarrier, which inverts from line to line, is not quite removed), and a
// median over all the lines would lean to the one kind or the other; the two
// medians averaged do not.
//
// A median is not moved by lines that hold something else (a border around
// bars set in a window), but it does lean toward them: noise spreads each
// column's values, and lines all to one side of them take the median that
// way by a fraction of the spread. So the level is taken over the lines that
// lie within kMaxLineDeviation of a first level taken over them all.
struct ColumnProfile {
  std::vector<double> y;
  std::vector<double> u;
  std::vector<double> v;
  std::vector<double> y_spread;  // spread down the column
};

// Lines field_row + 2 * line for line in [first_line, end_line), at least two.
ColumnProfile column_profile(const ::ComponentFrame& frame,
                             const ActivePicture& area, int32_t field_row,
                             int32_t first_line, int32_t end_line,
                             const PictureLevels& levels) {
  const auto width = static_cast<size_t>(area.width);
  // The region's lines of each parity (of their line number in the field).
  struct Lines {
    std::vector<const double*> y;
    std::vector<const double*> u;
    std::vector<const double*> v;
  };
  std::array<Lines, 2> lines;
  for (int32_t line = first_line; line < end_line; ++line) {
    const int32_t row = field_row + 2 * line;
    Lines& to = lines[static_cast<size_t>(line % 2)];
    to.y.push_back(frame.y(area.first_row + row) + area.first_column);
    to.u.push_back(frame.u(area.first_row + row) + area.first_column);
    to.v.push_back(frame.v(area.first_row + row) + area.first_column);
  }

  ColumnProfile profile;
  profile.y.assign(width, 0.0);
  profile.u.assign(width, 0.0);
  profile.v.assign(width, 0.0);
  profile.y_spread.assign(width, 0.0);

  const double excursion = levels.white - levels.black;
  std::vector<double> column;
  const auto median_down = [&](const std::vector<const double*>& rows,
                               size_t x) {
    column.clear();
    for (const double* r : rows) column.push_back(r[x]);
    return median_in_place(column);
  };
  // Each parity's luma median by column.
  const auto luma_medians = [&](const Lines& of) {
    std::vector<double> medians(width);
    for (size_t x = 0; x < width; ++x) medians[x] = median_down(of.y, x);
    return medians;
  };
  // A line's deviation summed across the picture, at most.
  const double max_deviation =
      kMaxLineDeviation * excursion * static_cast<double>(width);
  std::array<std::vector<double>, 2> y_medians;
  for (size_t p = 0; p < 2; ++p) {
    y_medians[p] = luma_medians(lines[p]);
    // The lines within kMaxLineDeviation of the median; where none are, the
    // region holds nothing that most of its lines share, and all are kept.
    Lines kept;
    for (size_t i = 0; i < lines[p].y.size(); ++i) {
      double deviation = 0.0;
      for (size_t x = 0; x < width; ++x) {
        deviation += std::abs(lines[p].y[i][x] - y_medians[p][x]);
      }
      if (deviation <= max_deviation) {
        kept.y.push_back(lines[p].y[i]);
        kept.u.push_back(lines[p].u[i]);
        kept.v.push_back(lines[p].v[i]);
      }
    }
    if (!kept.y.empty() && kept.y.size() < lines[p].y.size()) {
      lines[p] = std::move(kept);
      y_medians[p] = luma_medians(lines[p]);
    }
  }

  // The mean of the two parities' medians of one component down column x.
  const auto level = [&](std::vector<const double*> Lines::* component,
                         size_t x) {
    return 0.5 * (median_down(lines[0].*component, x) +
                  median_down(lines[1].*component, x));
  };
  std::vector<double> deviations;
  for (size_t x = 0; x < width; ++x) {
    const double even = y_medians[0][x];
    const double odd = y_medians[1][x];
    deviations.clear();
    for (const double* r : lines[0].y) {
      deviations.push_back(std::abs(r[x] - even));
    }
    for (const double* r : lines[1].y) {
      deviations.push_back(std::abs(r[x] - odd));
    }
    profile.y[x] = (0.5 * (even + odd) - levels.black) / excursion;
    profile.y_spread[x] = kMadToSigma * median_in_place(deviations) / excursion;
    profile.u[x] = level(&Lines::u, x) / excursion;
    profile.v[x] = level(&Lines::v, x) / excursion;
  }
  return profile;
}

std::vector<double> smooth(const std::vector<double>& values) {
  std::vector<double> out(values.size(), 0.0);
  const auto n = static_cast<int32_t>(values.size());
  for (int32_t x = 0; x < n; ++x) {
    const int32_t first = std::max(0, x - kSmoothing / 2);
    const int32_t end = std::min(n, first + kSmoothing);
    double sum = 0.0;
    for (int32_t i = first; i < end; ++i) sum += values[i];
    out[x] = sum / (end - first);
  }
  return out;
}

// A stretch of columns whose level does not change: a bar or a patch.
struct FlatRun {
  int32_t start = 0;  // first column
  int32_t end = 0;    // one past the last column
  double y = 0.0;
  Chroma c;
  double spread = 0.0;  // mean luma spread down its columns

  int32_t width() const { return end - start; }
  double centre() const { return 0.5 * (start + end); }
};

// The flat runs of profile within columns [first, end), at least min_width
// wide: columns whose smoothed levels change by less than tolerance across
// 2 * kFlatReach samples. Each run's level is the mean over its middle three
// quarters. The column levels are robust already (column_profile()); across
// the columns a mean takes the bar's level whatever the shape of what is left
// of the subcarrier and the edges' ringing, where a median would lean with it.
std::vector<FlatRun> find_flat_runs(const ColumnProfile& profile, int32_t first,
                                    int32_t end, int32_t min_width,
                                    double tolerance = kFlatTolerance) {
  const std::vector<double> sy = smooth(profile.y);
  const std::vector<double> su = smooth(profile.u);
  const std::vector<double> sv = smooth(profile.v);

  std::vector<FlatRun> runs;
  int32_t run_start = -1;
  const auto close_run = [&](int32_t run_end) {
    if (run_start >= 0 && run_end - run_start >= min_width) {
      const int32_t trim = (run_end - run_start) / 8;
      FlatRun run;
      run.start = run_start;
      run.end = run_end;
      double y = 0.0;
      double u = 0.0;
      double v = 0.0;
      double spread = 0.0;
      const int32_t from = run_start + trim;
      const int32_t to = run_end - trim;
      for (int32_t x = from; x < to; ++x) {
        y += profile.y[x];
        u += profile.u[x];
        v += profile.v[x];
        spread += profile.y_spread[x];
      }
      const double n = static_cast<double>(to - from);
      run.y = y / n;
      run.c = Chroma(u / n, v / n);
      run.spread = spread / n;
      runs.push_back(run);
    }
    run_start = -1;
  };

  for (int32_t x = first + kFlatReach; x < end - kFlatReach; ++x) {
    const double change =
        std::max({std::abs(sy[x + kFlatReach] - sy[x - kFlatReach]),
                  std::abs(su[x + kFlatReach] - su[x - kFlatReach]),
                  std::abs(sv[x + kFlatReach] - sv[x - kFlatReach])});
    if (change < tolerance) {
      if (run_start < 0) run_start = x;
    } else {
      close_run(x);
    }
  }
  close_run(end - kFlatReach);
  return runs;
}

// Least-squares fit of measured = gain * ideal + offset. The points always
// include the six coloured bars, so their ideals differ.
struct LineFit {
  double gain = 0.0;
  double offset = 0.0;
  double rms_error = 0.0;
};

LineFit fit_line(const std::vector<std::pair<double, double>>& points) {
  LineFit fit;
  const double n = static_cast<double>(points.size());
  double mean_x = 0.0;
  double mean_y = 0.0;
  for (const auto& [x, y] : points) {
    mean_x += x;
    mean_y += y;
  }
  mean_x /= n;
  mean_y /= n;
  double sxx = 0.0;
  double sxy = 0.0;
  for (const auto& [x, y] : points) {
    sxx += (x - mean_x) * (x - mean_x);
    sxy += (x - mean_x) * (y - mean_y);
  }
  fit.gain = sxy / sxx;
  fit.offset = mean_y - fit.gain * mean_x;
  double sum_sq = 0.0;
  for (const auto& [x, y] : points) {
    const double e = y - (fit.gain * x + fit.offset);
    sum_sq += e * e;
  }
  fit.rms_error = std::sqrt(sum_sq / n);
  return fit;
}

// Least-squares fit of measured = gain * ideal over complex chroma: gain
// carries the saturation (its magnitude) and the hue error (its angle). The
// chroma of the six coloured bars sums to zero, so a chroma bias does not pull
// on it.
struct ChromaFit {
  Chroma gain;
  double relative_rms_error = 0.0;  // over |gain| * rms |ideal|
};

ChromaFit fit_chroma(const std::vector<std::pair<Chroma, Chroma>>& points) {
  Chroma cross;
  double power = 0.0;
  for (const auto& [ideal, measured] : points) {
    cross += std::conj(ideal) * measured;
    power += std::norm(ideal);
  }
  ChromaFit fit;
  fit.gain = cross / power;
  double sum_sq = 0.0;
  for (const auto& [ideal, measured] : points) {
    sum_sq += std::norm(measured - fit.gain * ideal);
  }
  fit.relative_rms_error = std::sqrt(sum_sq / power) / std::abs(fit.gain);
  return fit;
}

double nearest_amplitude(double ratio) {
  return std::abs(std::log(ratio / kAmplitude75)) <=
                 std::abs(std::log(ratio / kAmplitude100))
             ? kAmplitude75
             : kAmplitude100;
}

// SMPTE EG 1's lower row: its brightest neutral patch, which is the 100% white
// one, and the widest black patch.
struct LowerRow {
  std::optional<FlatRun> white;
  std::optional<FlatRun> black;
};

// first_bar is the run of the grey bar above, which the white patch must not
// lie under: full-field bars carry on into the lower region, and their own
// white bar is not SMPTE's patch.
LowerRow measure_lower_row(const ::ComponentFrame& frame,
                           const ActivePicture& area, int32_t field_row,
                           int32_t field_lines, const PictureLevels& levels,
                           const FlatRun& first_bar, double black) {
  LowerRow row;
  const auto top = static_cast<int32_t>(field_lines * kLowerRowTop);
  const auto bottom = static_cast<int32_t>(field_lines * kLowerRowBottom);
  const ColumnProfile profile =
      column_profile(frame, area, field_row, top, bottom, levels);
  const auto margin = static_cast<int32_t>(area.width * kEdgeMargin);
  const std::vector<FlatRun> runs =
      find_flat_runs(profile, margin, area.width - margin,
                     std::max(6, area.width / kMinRunDivisor));

  for (const FlatRun& run : runs) {
    if (std::abs(run.c) >= kNeutralChroma || run.spread > kMaxColumnSpread) {
      continue;
    }
    if (std::abs(run.y - black) < kBlackPatchTolerance) {
      if (!row.black || run.width() > row.black->width()) row.black = run;
    } else if (run.centre() >= first_bar.end) {
      if (!row.white || run.y > row.white->y) row.white = run;
    }
  }
  return row;
}

// Fits the seven bars runs[first..first+6] (and a black bar after them, if
// there is one). Returns nullopt when they are not colour bars.
std::optional<PatternMeasurement> fit_bar_sequence(
    const std::vector<FlatRun>& runs, size_t first,
    const ::ComponentFrame& frame, const ActivePicture& area, int32_t field_row,
    int32_t field_lines, const PictureLevels& levels) {
  const FlatRun* bars = &runs[first];

  // Every 75% or 100% bar set falls in luma from left to right.
  for (int k = 0; k < 6; ++k) {
    if (bars[k].y - bars[k + 1].y < kMinBarStep) return std::nullopt;
  }

  std::vector<int32_t> widths;
  for (int k = 0; k < 7; ++k) {
    if (bars[k].spread > kMaxColumnSpread) return std::nullopt;
    widths.push_back(bars[k].width());
  }
  std::nth_element(widths.begin(), widths.begin() + 3, widths.end());
  const double median_width = widths[3];
  for (int k = 0; k < 7; ++k) {
    if (bars[k].width() < kMinBarWidthRatio * median_width) {
      return std::nullopt;
    }
  }
  if (bars[6].end - bars[0].start < kMinBarsSpan * area.width) {
    return std::nullopt;
  }

  // The coloured bars alone at unit amplitude give the luma gain times the
  // amplitude, and black.
  std::vector<std::pair<double, double>> unit_points;
  for (int k = 0; k < 6; ++k) {
    unit_points.emplace_back(ideal_luma(kColouredBars[k]), bars[k + 1].y);
  }
  const LineFit unit_fit = fit_line(unit_points);
  const double unit_gain = unit_fit.gain;
  const double black = unit_fit.offset;

  // A neutral run after blue at the bars' black: full-field bars' black bar.
  std::optional<FlatRun> black_bar;
  if (first + 7 < runs.size()) {
    const FlatRun& next = runs[first + 7];
    if (std::abs(next.c) < kNeutralChroma &&
        std::abs(next.y - black) <= kBlackBarTolerance) {
      black_bar = next;
    }
  }

  // The amplitude cannot be told from the bars alone (it scales as the gain
  // does). SMPTE's 100% white patch settles it; without one, the amplitude
  // that puts the luma gain nearer 1 is taken.
  double amplitude = nearest_amplitude(unit_gain);
  LowerRow lower = measure_lower_row(frame, area, field_row, field_lines,
                                     levels, bars[0], black);
  if (lower.white) {
    const double ratio = unit_gain / (lower.white->y - black);
    const double snapped = nearest_amplitude(ratio);
    if (std::abs(ratio - snapped) <= kAmplitudeTolerance * snapped) {
      amplitude = snapped;
    } else {
      lower.white.reset();
    }
  }
  if (!lower.white) lower.black.reset();
  const double luma_gain_estimate = unit_gain / amplitude;

  // The first bar is 75% grey or 100% white; one at neither is left out.
  std::optional<double> first_bar_level;
  const double first_level = (bars[0].y - black) / luma_gain_estimate;
  for (const double level : {kAmplitude75, kAmplitude100}) {
    if (std::abs(first_level - level) <= kFirstBarTolerance) {
      first_bar_level = level;
    }
  }

  std::vector<std::pair<double, double>> luma_points;
  std::vector<std::pair<Chroma, Chroma>> chroma_points;
  for (int k = 0; k < 6; ++k) {
    luma_points.emplace_back(amplitude * ideal_luma(kColouredBars[k]),
                             bars[k + 1].y);
    chroma_points.emplace_back(amplitude * ideal_chroma(kColouredBars[k]),
                               bars[k + 1].c);
  }
  if (first_bar_level) {
    luma_points.emplace_back(*first_bar_level, bars[0].y);
    chroma_points.emplace_back(Chroma(), bars[0].c);
  }
  if (black_bar) {
    luma_points.emplace_back(0.0, black_bar->y);
    chroma_points.emplace_back(Chroma(), black_bar->c);
  }
  if (lower.white) {
    luma_points.emplace_back(1.0, lower.white->y);
    chroma_points.emplace_back(Chroma(), lower.white->c);
  }
  if (lower.black) {
    luma_points.emplace_back(0.0, lower.black->y);
    chroma_points.emplace_back(Chroma(), lower.black->c);
  }

  const LineFit luma = fit_line(luma_points);
  const ChromaFit chroma = fit_chroma(chroma_points);
  const double chroma_gain = std::abs(chroma.gain);
  const double chroma_phase = std::arg(chroma.gain) * 180.0 / kPi;

  if (luma.gain < kMinLumaGain || luma.gain > kMaxLumaGain ||
      std::abs(luma.offset) > kMaxBlackOffset ||
      luma.rms_error > kMaxLumaRmsError || chroma_gain < kMinChromaGain ||
      chroma_gain > kMaxChromaGain ||
      std::abs(chroma_phase) > kMaxChromaPhaseDegrees ||
      chroma.relative_rms_error > kMaxChromaRmsError) {
    return std::nullopt;
  }

  PatternMeasurement m;
  m.kind =
      lower.white ? TestPatternKind::kSmpteBars : TestPatternKind::kColourBars;
  m.field = ((area.first_frame_line + field_row) % 2 == 0) ? 1 : 2;
  m.bar_amplitude = amplitude;
  m.white_reference = lower.white.has_value();
  m.luma_points = static_cast<int32_t>(luma_points.size());
  m.luma_gain = luma.gain;
  m.black_level = luma.offset;
  m.chroma_gain = chroma_gain;
  m.chroma_phase_degrees = chroma_phase;
  m.luma_rms_error = luma.rms_error;
  m.chroma_rms_error = chroma.relative_rms_error;
  return m;
}

bool area_fits(const ::ComponentFrame& frame, const ActivePicture& area) {
  return area.width > 0 && area.height > 0 && area.first_row >= 0 &&
         area.first_column >= 0 &&
         area.first_row + area.height <= frame.getHeight() &&
         area.first_column + area.width <= frame.getWidth();
}

double median(std::vector<double> values) { return median_in_place(values); }

double spread(const std::vector<double>& values) {
  const auto [lo, hi] = std::minmax_element(values.begin(), values.end());
  return *hi - *lo;
}

}  // namespace

int32_t reliability_rank(const PatternMeasurement& m) {
  if (m.white_reference) return 0;
  return m.bar_amplitude == kAmplitude75 ? 1 : 2;
}

const char* to_string(TestPatternKind kind) {
  switch (kind) {
    case TestPatternKind::kSmpteBars:
      return "smpte_bars";
    case TestPatternKind::kColourBars:
      return "colour_bars";
  }
  return "unknown";
}

void apply_picture_correction(::ComponentFrame& frame,
                              const ActivePicture& area,
                              const PictureLevels& levels,
                              const PictureCorrection& correction) {
  if (correction.is_identity()) return;
  // Clip the area to the frame rather than refuse it: a correction must
  // never be silently skipped for a frame that is merely smaller.
  const int32_t first_row = std::max(0, area.first_row);
  const int32_t first_column = std::max(0, area.first_column);
  const int32_t end_row =
      std::min(area.first_row + area.height, frame.getHeight());
  const int32_t width =
      std::min(area.first_column + area.width, frame.getWidth()) - first_column;
  if (width <= 0 || end_row <= first_row) return;

  const double black = levels.black;
  const double offset = correction.brightness * (levels.white - levels.black);
  const double contrast = correction.contrast;
  const double hue = correction.hue_degrees * kPi / 180.0;
  const double uu = correction.saturation * std::cos(hue);
  const double uv = correction.saturation * std::sin(hue);
  const bool has_chroma = !frame.getU()->empty();

  for (int32_t row = first_row; row < end_row; ++row) {
    double* y = frame.y(row) + first_column;
    for (int32_t x = 0; x < width; ++x) {
      y[x] = black + contrast * (y[x] - black) + offset;
    }
    if (!has_chroma) continue;
    double* u = frame.u(row) + first_column;
    double* v = frame.v(row) + first_column;
    for (int32_t x = 0; x < width; ++x) {
      const double u0 = u[x];
      const double v0 = v[x];
      u[x] = uu * u0 - uv * v0;
      v[x] = uv * u0 + uu * v0;
    }
  }
}

std::optional<PatternMeasurement> measure_test_pattern(
    const ::ComponentFrame& frame, const ActivePicture& area, int32_t field_row,
    const PictureLevels& levels) {
  if (field_row != 0 && field_row != 1) return std::nullopt;
  if (frame.getU()->empty()) return std::nullopt;
  if (!area_fits(frame, area)) return std::nullopt;
  if (levels.white <= levels.black) return std::nullopt;

  const int32_t field_lines = area.height / 2;
  if (field_lines < kMinFieldLines) return std::nullopt;

  const ColumnProfile bars_profile = column_profile(
      frame, area, field_row, static_cast<int32_t>(field_lines * kBarsTop),
      static_cast<int32_t>(field_lines * kBarsBottom), levels);
  const auto margin = static_cast<int32_t>(area.width * kEdgeMargin);
  const int32_t first = margin;
  const int32_t end = area.width - margin;

  const std::vector<FlatRun> runs = find_flat_runs(
      bars_profile, first, end, std::max(6, area.width / kMinRunDivisor));
  // The bars take up most of the width, so at most one set of them fits.
  for (size_t i = 0; i + 7 <= runs.size(); ++i) {
    const auto measured =
        fit_bar_sequence(runs, i, frame, area, field_row, field_lines, levels);
    if (measured) return measured;
  }
  return std::nullopt;
}

bool may_hold_colour_bars(const SourceFieldView& field,
                          const PictureLevels& levels) {
  const auto field_lines = static_cast<int32_t>(field.lines.size());
  if (field_lines < kMinFieldLines || field.width < 4 * kFlatReach ||
      levels.white <= levels.black) {
    return false;
  }
  const bool apart = !field.chroma_lines.empty();
  if (apart && field.chroma_lines.size() != field.lines.size()) return false;

  // Column sums of the samples and of the chroma's power over the bars
  // region. At four samples per subcarrier cycle, samples two apart carry the
  // chroma at opposite phases and the luma alike, so (s[x] - s[x + 2]) and
  // (s[x + 1] - s[x + 3]) are the chroma's two axes at twice its amplitude,
  // whatever the subcarrier's phase on the line.
  const auto top = static_cast<int32_t>(field_lines * kBarsTop);
  const auto bottom = static_cast<int32_t>(field_lines * kBarsBottom);
  const auto width = static_cast<size_t>(field.width);
  std::vector<int64_t> sample_sum(width, 0);
  std::vector<int64_t> power_sum(width, 0);
  for (int32_t line = top; line < bottom; ++line) {
    const int16_t* s = field.lines[static_cast<size_t>(line)];
    const int16_t* c =
        apart ? field.chroma_lines[static_cast<size_t>(line)] : s;
    if (s == nullptr || c == nullptr) return false;
    for (size_t x = 0; x < width; ++x) sample_sum[x] += s[x];
    for (size_t x = 0; x + 3 < width; ++x) {
      const int64_t i = static_cast<int64_t>(c[x]) - c[x + 2];
      const int64_t q = static_cast<int64_t>(c[x + 1]) - c[x + 3];
      power_sum[x + 1] += i * i + q * q;  // centred on samples x..x+3
    }
  }

  // The luma is the mean over one subcarrier cycle, which carries no chroma;
  // smooth() takes exactly that mean. The chroma's amplitude, from its power
  // averaged over kScreenChromaSmoothing samples, stands where U would in a
  // decoded profile, so find_flat_runs() splits runs on it too.
  std::vector<int64_t> power_before(width + 1, 0);  // prefix sums
  for (size_t x = 0; x < width; ++x) {
    power_before[x + 1] = power_before[x] + power_sum[x];
  }
  const double count = static_cast<double>(bottom - top);
  const double excursion = levels.white - levels.black;
  ColumnProfile profile;
  profile.y.assign(width, 0.0);
  profile.u.assign(width, 0.0);
  profile.v.assign(width, 0.0);
  profile.y_spread.assign(width, 0.0);
  constexpr auto kHalf = static_cast<size_t>(kScreenChromaSmoothing / 2);
  for (size_t x = 0; x < width; ++x) {
    profile.y[x] = static_cast<double>(sample_sum[x]) / count;
    const size_t from = x >= kHalf ? x - kHalf : 0;
    const size_t to = std::min(width, x + kHalf);
    const double power =
        static_cast<double>(power_before[to] - power_before[from]) /
        static_cast<double>(to - from);
    profile.u[x] = 0.5 * std::sqrt(power / count) / excursion;
  }
  profile.y = smooth(profile.y);
  for (double& y : profile.y) y /= excursion;  // only differences are used

  const auto margin = static_cast<int32_t>(field.width * kEdgeMargin);
  const int32_t first = margin;
  const int32_t end = field.width - margin;
  const auto [lo, hi] =
      std::minmax_element(profile.y.begin() + first, profile.y.begin() + end);
  if (*hi - *lo < kScreenMinLumaRange) return false;

  const std::vector<FlatRun> runs = find_flat_runs(
      profile, first, end, std::max(6, field.width / kMinRunDivisor),
      kScreenFlatTolerance);
  for (size_t i = 0; i + 7 <= runs.size(); ++i) {
    const FlatRun* bars = &runs[i];
    bool bar_like =
        bars[6].end - bars[0].start >= kScreenMinBarsSpan * field.width;
    // Each bar falls in luma to the next, and all but the first carry chroma.
    for (int k = 0; k < 7 && bar_like; ++k) {
      const bool falls =
          k == 6 || bars[k].y - bars[k + 1].y >= kScreenMinBarStep;
      const bool coloured = k == 0 || bars[k].c.real() >= kScreenMinBarChroma;
      bar_like = falls && coloured;
    }
    if (bar_like) return true;
  }
  return false;
}

CalibrationResult fit_picture_calibration(
    const std::vector<PatternMeasurement>& measurements) {
  CalibrationResult result;
  if (measurements.empty()) return result;

  int32_t best_rank = 3;
  for (const auto& m : measurements) {
    best_rank = std::min(best_rank, reliability_rank(m));
  }

  std::vector<double> luma_gain;
  std::vector<double> black_level;
  std::vector<double> chroma_gain;
  std::vector<double> chroma_phase;
  for (const auto& m : measurements) {
    if (reliability_rank(m) != best_rank) continue;
    result.kind = m.kind;  // one rank, one kind
    luma_gain.push_back(m.luma_gain);
    black_level.push_back(m.black_level);
    chroma_gain.push_back(m.chroma_gain);
    chroma_phase.push_back(m.chroma_phase_degrees);
  }

  result.calibrated = true;
  result.rank = best_rank;
  result.fields_used = static_cast<int32_t>(luma_gain.size());
  result.luma_gain = median(luma_gain);
  result.black_level = median(black_level);
  result.chroma_gain = median(chroma_gain);
  result.chroma_phase_degrees = median(chroma_phase);
  result.luma_gain_spread = spread(luma_gain);
  result.black_level_spread = spread(black_level);
  result.chroma_gain_spread = spread(chroma_gain);
  result.chroma_phase_spread_degrees = spread(chroma_phase);

  result.correction.contrast = 1.0 / result.luma_gain;
  result.correction.brightness = -result.black_level / result.luma_gain;
  result.correction.saturation = 1.0 / result.chroma_gain;
  result.correction.hue_degrees = -result.chroma_phase_degrees;

  return result;
}

PictureCalibrationScan::PictureCalibrationScan(const ActivePicture& area,
                                               const PictureLevels& levels)
    : area_(area), levels_(levels) {}

void PictureCalibrationScan::add_frame(const ::ComponentFrame& frame,
                                       int64_t frame_index) {
  for (int32_t field_row = 0; field_row < 2; ++field_row) {
    auto m = measure_test_pattern(frame, area_, field_row, levels_);
    if (m) {
      m->frame_index = frame_index;
      measurements_.push_back(*m);
    }
  }
  ++frames_scanned_;
}

}  // namespace orc::chroma_sink
