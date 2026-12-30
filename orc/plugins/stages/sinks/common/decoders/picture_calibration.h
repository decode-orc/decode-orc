/*
 * File:        picture_calibration.h
 * Module:      orc-chroma-decoders
 * Purpose:     Measures a decoded picture's brightness, contrast, saturation
 *              and hue errors from colour bar test patterns, and corrects
 *              decoded frames by them
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#ifndef PICTURE_CALIBRATION_H
#define PICTURE_CALIBRATION_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class ComponentFrame;

namespace orc::chroma_sink {

// The decoded picture's reference levels in decoder sample units: black, which
// the output writers map to Y' 16, and white (100 IRE), which they map to
// Y' 235. U and V use the black-to-white excursion as their unit, as the output
// writers do, so 75% colour bars decode to their BT.601 values when the
// picture is right.
struct PictureLevels {
  double black = 0.0;
  double white = 1.0;
};

// The part of a decoded frame that holds the active picture: height lines
// from frame row first_row and width samples from column first_column. An
// export decodes with active_area_cropping_applied, so its picture starts at
// row 0 and column 0; the preview decodes whole frames. first_frame_line is
// the frame line of the picture's first line; its parity says which field
// each line belongs to (even frame lines are field 1).
struct ActivePicture {
  int32_t width = 0;
  int32_t height = 0;
  int32_t first_row = 0;
  int32_t first_column = 0;
  int32_t first_frame_line = 0;
};

// A brightness, contrast, saturation and hue correction. With y the luma and
// c = u + i*v the chroma, both in units of the black-to-white excursion and y
// measured from black:
//   y' = contrast * y + brightness
//   c' = saturation * e^(i * hue) * c
// The hue rotates in the same sense as the NTSC decoders' chroma_phase.
struct PictureCorrection {
  double contrast = 1.0;
  double brightness = 0.0;
  double saturation = 1.0;
  double hue_degrees = 0.0;

  bool is_identity() const {
    return contrast == 1.0 && brightness == 0.0 && saturation == 1.0 &&
           hue_degrees == 0.0;
  }
  bool operator==(const PictureCorrection& other) const {
    return contrast == other.contrast && brightness == other.brightness &&
           saturation == other.saturation && hue_degrees == other.hue_degrees;
  }
  bool operator!=(const PictureCorrection& other) const {
    return !(*this == other);
  }
};

// Applies correction to the active picture of frame. A frame without U and V
// (the mono decoder) has its luma corrected only. O(width * height).
// Thread-safe for distinct frames.
void apply_picture_correction(::ComponentFrame& frame,
                              const ActivePicture& area,
                              const PictureLevels& levels,
                              const PictureCorrection& correction);

// The test patterns measure_test_pattern() recognises.
enum class TestPatternKind {
  // SMPTE EG 1 split-field bars: seven 75% bars over a lower row whose 100%
  // white and black patches are measured too.
  kSmpteBars,
  // Full-field colour bars (EIA/EBU): six coloured bars after a white or grey
  // bar, optionally followed by a black bar, at 75% or 100% amplitude.
  kColourBars,
};

const char* to_string(TestPatternKind kind);

// What one field of a test pattern shows. Levels are normalised: 0 is the
// picture's black and 1 its white, chroma in the same unit. The model is
//   measured luma   = luma_gain * ideal luma + black_level
//   measured chroma = chroma_gain * e^(i * chroma_phase) * ideal chroma
struct PatternMeasurement {
  TestPatternKind kind = TestPatternKind::kColourBars;
  int64_t frame_index = 0;       // 0-based frame of the sink's input
  int32_t field = 1;             // 1 or 2
  double bar_amplitude = 0.75;   // 0.75 or 1.0: amplitude of the colour bars
  bool white_reference = false;  // a 100% white patch was measured
  int32_t luma_points = 0;       // patches the luma fit used
  double luma_gain = 1.0;
  double black_level = 0.0;
  double chroma_gain = 1.0;
  double chroma_phase_degrees = 0.0;
  double luma_rms_error = 0.0;    // fit residual, normalised
  double chroma_rms_error = 0.0;  // fit residual over the fitted bar chroma
};

// Looks for colour bars in one field of frame: field_row 0 reads lines 0, 2,
// 4... of the active picture, field_row 1 reads lines 1, 3, 5... A bar's level
// is the mean across its columns of each column's median down the field
// (over even and odd lines apart, averaged), so dropouts and sparkles do not
// move it. Returns
// nullopt when the field holds no pattern that fits, or the frame has no U
// and V. Thread-safe. O(width * height).
std::optional<PatternMeasurement> measure_test_pattern(
    const ::ComponentFrame& frame, const ActivePicture& area, int32_t field_row,
    const PictureLevels& levels);

// One field of the source signal, undecoded, as may_hold_colour_bars() reads
// it: the field's active lines from top to bottom, each pointing at the line's
// first active sample, sampled at four times the colour subcarrier (the
// CVBS_U10_4FSC domain). A source whose luma and chroma come apart (YC) gives
// the chroma lines in chroma_lines; a composite source leaves it empty, and
// the chroma is read from lines. The pointers are not owned.
struct SourceFieldView {
  std::vector<const int16_t*> lines;
  std::vector<const int16_t*> chroma_lines;
  int32_t width = 0;  // active samples per line
};

// The pre-screen that picks the fields worth decoding: whether one field of
// the source signal may hold colour bars. It reads the field undecoded. At
// four samples per subcarrier cycle the mean of four samples is the luma, and
// the differences of samples two apart give the chroma's amplitude. Over the
// part of the field measure_test_pattern() reads for bars, it looks for seven
// flat runs that fall in luma from left to right, the last six with chroma.
// Its limits are looser than measure_test_pattern()'s, so that a field it
// turns down would give no measurement either. levels are those of the
// source signal (SourceParameters black and white). Thread-safe.
// O(width * lines), far cheaper than decoding the field.
bool may_hold_colour_bars(const SourceFieldView& field,
                          const PictureLevels& levels);

// How reliable a measurement's kind is, most reliable first: 0 for SMPTE bars
// measured with their 100% white patch, 1 for 75% bars, 2 for 100% bars
// (whose composite peaks some players and capture chains clip).
int32_t reliability_rank(const PatternMeasurement& m);

// The calibration a scan arrives at.
struct CalibrationResult {
  bool calibrated = false;
  TestPatternKind kind = TestPatternKind::kColourBars;
  // The reliability_rank() of the fields used.
  int32_t rank = 0;
  int32_t fields_used = 0;
  // Medians over the fields used, in the PatternMeasurement model.
  double luma_gain = 1.0;
  double black_level = 0.0;
  double chroma_gain = 1.0;
  double chroma_phase_degrees = 0.0;
  // Largest difference between the fields used, per value.
  double luma_gain_spread = 0.0;
  double black_level_spread = 0.0;
  double chroma_gain_spread = 0.0;
  double chroma_phase_spread_degrees = 0.0;
  // The correction that undoes the measured errors.
  PictureCorrection correction;
};

// Combines the fields measured into one calibration. Only the fields of the
// most reliable kind present (the lowest reliability_rank()) are used, and
// each value is the median over them.
CalibrationResult fit_picture_calibration(
    const std::vector<PatternMeasurement>& measurements);

// Collects the test pattern measurements of the frames of a scan. Not
// thread-safe: callers serialise add_frame().
class PictureCalibrationScan {
 public:
  PictureCalibrationScan(const ActivePicture& area,
                         const PictureLevels& levels);

  // Measures both fields of one decoded frame.
  void add_frame(const ::ComponentFrame& frame, int64_t frame_index);

  int64_t frames_scanned() const { return frames_scanned_; }
  const std::vector<PatternMeasurement>& measurements() const {
    return measurements_;
  }
  CalibrationResult result() const {
    return fit_picture_calibration(measurements_);
  }

 private:
  ActivePicture area_;
  PictureLevels levels_;
  int64_t frames_scanned_ = 0;
  std::vector<PatternMeasurement> measurements_;
};

}  // namespace orc::chroma_sink

#endif  // PICTURE_CALIBRATION_H
