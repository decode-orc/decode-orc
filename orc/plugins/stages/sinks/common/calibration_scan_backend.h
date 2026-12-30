/*
 * File:        calibration_scan_backend.h
 * Module:      orc-core
 * Purpose:     Output backend that measures test patterns in the decoded
 *              frames instead of writing them: the video sink's picture
 *              calibration pass
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "decoders/picture_calibration.h"
#include "output_backend.h"

namespace orc {

// Takes the decoded frames of an export run in output order, as a file
// backend would, and hands each to a PictureCalibrationScan. The frames are
// those of an export with active_area_cropping_applied, so the picture starts
// at row 0 and column 0. Not thread-safe: the export serialises writeFrame().
class CalibrationScanBackend : public OutputBackend {
 public:
  // first_frame: the input frame id of the first frame written.
  explicit CalibrationScanBackend(int64_t first_frame)
      : next_frame_(first_frame) {}

  bool initialize(const Configuration& config) override {
    const SourceParameters& params = config.video_params;
    chroma_sink::ActivePicture area;
    area.width = params.active_video_end - params.active_video_start;
    area.height =
        params.last_active_frame_line - params.first_active_frame_line;
    area.first_frame_line = params.first_active_frame_line;
    const chroma_sink::PictureLevels levels{
        static_cast<double>(params.black_level),
        static_cast<double>(params.white_level)};
    if (area.width <= 0 || area.height <= 0 || levels.white <= levels.black) {
      last_error_ = "no active picture or picture levels to measure";
      return false;
    }
    scan_.emplace(area, levels);
    return true;
  }

  bool writeFrame(const ::ComponentFrame& frame) override {
    if (!scan_) return false;
    scan_->add_frame(frame, next_frame_++);
    return true;
  }

  bool finalize() override { return true; }

  std::string getFormatInfo() const override {
    return "picture calibration scan";
  }

  // The scan, once initialize() has succeeded.
  const chroma_sink::PictureCalibrationScan* scan() const {
    return scan_ ? &*scan_ : nullptr;
  }

 private:
  int64_t next_frame_;
  std::optional<chroma_sink::PictureCalibrationScan> scan_;
};

}  // namespace orc
