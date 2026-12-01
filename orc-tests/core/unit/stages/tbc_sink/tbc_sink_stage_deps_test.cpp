/*
 * File:        tbc_sink_stage_deps_test.cpp
 * Module:      orc-core-tests
 * Purpose:     Unit tests for TBCSinkStageDeps
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include "tbc_sink_stage_deps.h"

#include <gtest/gtest.h>
#include <orc/stage/cvbs_signal_constants.h>
#include <orc/support/frame_line_util.h>
#include <orc/support/pal_line_locked_resample.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../../include/file_io_interface_mock.h"
#include "../../include/observation_context_interface_mock.h"
#include "../../include/video_frame_representation_artifact_mock.h"
#include "../../stage_services_mock.h"
#include "audio-resample/audio_resampler.h"
#include "tbc-format/ntsc_tbc_origin.h"
#include "tbc_metadata_writer_interface_mock.h"
#include "tbc_sink_levels.h"
#include "tbc_sink_pcm_writer.h"
#include "tbc_sink_sidecars.h"

using testing::_;  // NOLINT(bugprone-reserved-identifier)
using testing::Ref;
using testing::Return;
using testing::StrictMock;

namespace orc_unit_test {
// test fixture for TBCSinkStageDeps suite of tests
class TBCSinkStageDepsTest : public ::testing::Test {
 public:
  void SetUp() override {
    pMockFileWriterUint16_ =
        std::make_shared<StrictMock<MockFileWriterUint16>>();
    pMockMetadataWriter_ =
        std::make_shared<StrictMock<MockTBCMetadataWriter>>();

    instance_ = std::make_unique<orc::TBCSinkStageDeps>(&mockStageServices_,
                                                        pMockMetadataWriter_);
    instance_->init({}, &isProcessing_, &cancelRequested_);

    // No audio by default; the sidecar tests below use their own fixture.
    // has_efm() is not mocked, so it keeps the base class's false.
    EXPECT_CALL(mockRepresentation_, audio_channel_pair_count())
        .WillRepeatedly(Return(0));

    cancelRequested_.store(false);
    isProcessing_.store(true);
  }

  void TearDown() override { instance_.reset(); }

 protected:
  MockStageServices mockStageServices_;
  std::shared_ptr<StrictMock<MockFileWriterUint16>> pMockFileWriterUint16_;
  std::shared_ptr<StrictMock<MockTBCMetadataWriter>> pMockMetadataWriter_;
  MockObservationContext mockObservationContext_;

  StrictMock<MockVideoFrameRepresentationArtifact> mockRepresentation_;

  std::atomic<bool> cancelRequested_{};
  std::atomic<bool> isProcessing_{};
  std::unique_ptr<orc::TBCSinkStageDeps> instance_;
};

////////////////////////////////////////////////////////////////////////////////////////////

TEST_F(TBCSinkStageDepsTest, WriteTbc_AddsExtensionAndSucceedsWithEmptyRange) {
  // Empty range: last < first → count() == 0 → loop doesn't execute
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, open("out_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));

  orc::SourceParameters video_params;
  video_params.system = orc::VideoSystem::PAL;
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(video_params));

  EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);

  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_);

  EXPECT_TRUE(result);
}

TEST_F(TBCSinkStageDepsTest, WriteTbc_ReturnsFalseWhenTbcFileOpenFails) {
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));
  // Read before any file is opened; checked after.
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(std::nullopt));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(false));

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_);

  EXPECT_FALSE(result);
}

// The ld-decode schema has no SECAM system: SECAM is written as a PAL capture,
// so the writer is handed the SECAM parameters and maps them itself
// (tbc_capture_system_name, tbc_capture_notes).
TEST_F(TBCSinkStageDepsTest, WriteTbc_WritesSecam) {
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));
  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));
  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, open("out_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));
  orc::SourceParameters video_params;
  video_params.system = orc::VideoSystem::SECAM;
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(video_params));
  EXPECT_CALL(*pMockMetadataWriter_,
              write_video_parameters(testing::Field(
                  &orc::SourceParameters::system, orc::VideoSystem::SECAM)))
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  EXPECT_TRUE(instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_));
}

// The pipeline holds PAL on the subcarrier lattice and reports it locked, but
// the export is resampled back to line-locked samples, as ld-decode writes
// them: the capture record says it is not locked.
TEST_F(TBCSinkStageDepsTest, WriteTbc_WritesPalAsLineLocked) {
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));
  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));
  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, open("out_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));
  orc::SourceParameters video_params;
  video_params.system = orc::VideoSystem::PAL;
  video_params.is_subcarrier_locked = true;
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(video_params));
  EXPECT_CALL(*pMockMetadataWriter_,
              write_video_parameters(testing::Field(
                  &orc::SourceParameters::is_subcarrier_locked, false)))
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  EXPECT_TRUE(instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_));
}

TEST_F(TBCSinkStageDepsTest, WriteTbc_ReturnsFalseWhenMetadataDbOpenFails) {
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));
  // Read before any file is opened; checked after.
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(std::nullopt));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, open("out_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(false));

  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_);

  EXPECT_FALSE(result);
}

TEST_F(TBCSinkStageDepsTest,
       WriteTbc_ReturnsFalseWhenGetVideoParametersReturnsNullopt) {
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, open("out_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(std::nullopt));

  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_);

  EXPECT_FALSE(result);
}

TEST_F(TBCSinkStageDepsTest,
       WriteTbc_ReturnsFalseWhenWriteVideoParametersFails) {
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{1, 0}));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("out_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, open("out_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));

  orc::SourceParameters video_params;
  video_params.system = orc::VideoSystem::PAL;
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(video_params));

  EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
      .Times(1)
      .WillOnce(Return(false));

  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "out_path", 0, mockObservationContext_);

  EXPECT_FALSE(result);
}

TEST_F(TBCSinkStageDepsTest,
       WriteTbc_PaddingFrameWritesPadMarkedFieldMetadata) {
  // A padding frame is written as two blanking-level fields whose metadata
  // carries pad=true, so the padding identity round-trips through a
  // re-imported TBC (issue #77).
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{0, 0}));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("pad_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, open("pad_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));

  orc::SourceParameters video_params;
  video_params.system = orc::VideoSystem::PAL;
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(video_params));

  EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
      .Times(1)
      .WillOnce(Return(true));

  orc::FrameDescriptor padding_desc;
  padding_desc.is_padding_frame = true;
  EXPECT_CALL(mockRepresentation_, get_frame_descriptor(orc::FrameID(0)))
      .Times(1)
      .WillOnce(Return(padding_desc));

  // Two blanking-level fields are written for the padding frame.
  EXPECT_CALL(*pMockFileWriterUint16_,
              write(testing::A<const std::vector<uint16_t>&>()))
      .Times(2);

  std::vector<orc::FieldMetadata> written;
  EXPECT_CALL(*pMockMetadataWriter_, write_field_metadata(_))
      .Times(2)
      .WillRepeatedly([&written](const orc::FieldMetadata& fm) {
        written.push_back(fm);
        return true;
      });

  EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "pad_path", 0, mockObservationContext_);

  EXPECT_TRUE(result);
  ASSERT_EQ(written.size(), 2u);
  EXPECT_EQ(written[0].is_first_field, std::optional<bool>(true));
  EXPECT_EQ(written[1].is_first_field, std::optional<bool>(false));
  EXPECT_EQ(written[0].is_pad, std::optional<bool>(true));
  EXPECT_EQ(written[1].is_pad, std::optional<bool>(true));
}

TEST_F(TBCSinkStageDepsTest,
       WriteTbc_ClosesFilesAndMarksProcessingFalseWhenCancelled) {
  // Non-empty range: FrameIDRange{0, 1} = 2 frames. Cancel is checked at the
  // top of each iteration, so the first frame (0) triggers cancel before any
  // frame data is read.
  EXPECT_CALL(mockRepresentation_, frame_range())
      .Times(1)
      .WillOnce(Return(orc::FrameIDRange{0, 1}));

  EXPECT_CALL(mockStageServices_,
              create_buffered_file_writer_uint16(16UL * 1024 * 1024))
      .Times(1)
      .WillOnce(Return(pMockFileWriterUint16_));

  EXPECT_CALL(*pMockFileWriterUint16_, open("cancel_path.tbc"))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, open("cancel_path.tbc.db"))
      .Times(1)
      .WillOnce(Return(true));

  orc::SourceParameters video_params;
  video_params.system = orc::VideoSystem::PAL;
  EXPECT_CALL(mockRepresentation_, get_video_parameters())
      .Times(1)
      .WillOnce(Return(video_params));

  EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
      .Times(1)
      .WillOnce(Return(true));

  EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
      .Times(1)
      .WillOnce(Return(true));

  // On cancel: commit + close metadata, close tbc
  EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
      .Times(1)
      .WillOnce(Return(true));
  EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
  EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

  cancelRequested_.store(true);

  const bool result = instance_->write_tbc_and_metadata(
      &mockRepresentation_, "cancel_path", 0, mockObservationContext_);

  EXPECT_FALSE(result);
  EXPECT_FALSE(isProcessing_.load());
}

////////////////////////////////////////////////////////////////////////////////////////////
// Field ordering (issue #257)
////////////////////////////////////////////////////////////////////////////////////////////

namespace {

// Fixture for the single-frame export tests: drives one NTSC frame whose every
// sample on VFR line L carries the value L, so the field buffers handed to the
// TBC writer say exactly which VFR lines they were built from.
class TBCSinkFieldOrderTest : public TBCSinkStageDepsTest {
 protected:
  // Sets up one non-padding NTSC frame and captures the two field buffers
  // written for it into written_fields_ / written_meta_.
  void ExportOneNtscFrame(std::vector<orc::DropoutRun> dropout_hints = {}) {
    EXPECT_CALL(mockRepresentation_, frame_range())
        .WillOnce(Return(orc::FrameIDRange{0, 0}));
    EXPECT_CALL(mockStageServices_,
                create_buffered_file_writer_uint16(16UL * 1024 * 1024))
        .WillOnce(Return(pMockFileWriterUint16_));
    EXPECT_CALL(*pMockFileWriterUint16_, open("order.tbc"))
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, open("order.tbc.db"))
        .WillOnce(Return(true));

    orc::SourceParameters video_params;
    video_params.system = orc::VideoSystem::NTSC;
    EXPECT_CALL(mockRepresentation_, get_video_parameters())
        .WillOnce(Return(video_params));
    EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
        .WillOnce(Return(true));

    orc::FrameDescriptor desc;
    desc.is_padding_frame = false;
    EXPECT_CALL(mockRepresentation_, get_frame_descriptor(orc::FrameID(0)))
        .WillOnce(Return(desc));
    EXPECT_CALL(mockRepresentation_, get_dropout_hints(orc::FrameID(0)))
        .WillOnce(Return(dropout_hints));

    // Every sample on VFR line L is the CVBS value L, unless ntsc_frame_
    // holds a whole frame to serve instead.
    EXPECT_CALL(mockRepresentation_, get_line(orc::FrameID(0), _))
        .WillRepeatedly([this](orc::FrameID, size_t line) -> const int16_t* {
          constexpr auto kSpl = static_cast<size_t>(orc::kNtscSamplesPerLine);
          if (!ntsc_frame_.empty()) return ntsc_frame_.data() + line * kSpl;
          line_buffer_.assign(kSpl, static_cast<int16_t>(line));
          return line_buffer_.data();
        });

    EXPECT_CALL(*pMockFileWriterUint16_,
                write(testing::A<const std::vector<uint16_t>&>()))
        .Times(2)
        .WillRepeatedly([this](const std::vector<uint16_t>& data) {
          written_fields_.push_back(data);
        });
    EXPECT_CALL(*pMockMetadataWriter_, write_field_metadata(_))
        .Times(2)
        .WillRepeatedly([this](const orc::FieldMetadata& fm) {
          written_meta_.push_back(fm);
          return true;
        });
    EXPECT_CALL(*pMockMetadataWriter_, write_dropout(_, _))
        .WillRepeatedly(
            [this](orc::FieldID field_id, const orc::DropoutInfo& di) {
              written_dropouts_.push_back({field_id, di});
              return true;
            });

    EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
    EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

    ASSERT_TRUE(instance_->write_tbc_and_metadata(&mockRepresentation_, "order",
                                                  0, mockObservationContext_));
  }

  // Sets up one PAL frame whose samples are |frame| (frame-flat, 709,379
  // samples) and captures the two field buffers and the dropouts written.
  void ExportOnePalFrame(const std::vector<int16_t>& frame,
                         std::vector<orc::DropoutRun> dropout_hints = {}) {
    EXPECT_CALL(mockRepresentation_, frame_range())
        .WillOnce(Return(orc::FrameIDRange{0, 0}));
    EXPECT_CALL(mockStageServices_,
                create_buffered_file_writer_uint16(16UL * 1024 * 1024))
        .WillOnce(Return(pMockFileWriterUint16_));
    EXPECT_CALL(*pMockFileWriterUint16_, open("order.tbc"))
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, open("order.tbc.db"))
        .WillOnce(Return(true));

    orc::SourceParameters video_params;
    video_params.system = orc::VideoSystem::PAL;
    EXPECT_CALL(mockRepresentation_, get_video_parameters())
        .WillOnce(Return(video_params));
    EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
        .WillOnce(Return(true));

    orc::FrameDescriptor desc;
    desc.is_padding_frame = false;
    EXPECT_CALL(mockRepresentation_, get_frame_descriptor(orc::FrameID(0)))
        .WillOnce(Return(desc));
    EXPECT_CALL(mockRepresentation_, get_dropout_hints(orc::FrameID(0)))
        .WillOnce(Return(dropout_hints));
    EXPECT_CALL(mockRepresentation_, get_line(orc::FrameID(0), _))
        .WillRepeatedly([&frame](orc::FrameID, size_t line) {
          return frame.data() +
                 orc::frame_line_sample_offset(
                     orc::VideoSystem::PAL,
                     static_cast<size_t>(orc::kPalSamplesPerLineNominal), line);
        });

    EXPECT_CALL(*pMockFileWriterUint16_,
                write(testing::A<const std::vector<uint16_t>&>()))
        .Times(2)
        .WillRepeatedly([this](const std::vector<uint16_t>& data) {
          written_fields_.push_back(data);
        });
    EXPECT_CALL(*pMockMetadataWriter_, write_field_metadata(_))
        .Times(2)
        .WillRepeatedly([this](const orc::FieldMetadata& fm) {
          written_meta_.push_back(fm);
          return true;
        });
    EXPECT_CALL(*pMockMetadataWriter_, write_dropout(_, _))
        .WillRepeatedly(
            [this](orc::FieldID field_id, const orc::DropoutInfo& di) {
              written_dropouts_.push_back({field_id, di});
              return true;
            });

    EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
    EXPECT_CALL(*pMockFileWriterUint16_, close()).Times(1);

    ASSERT_TRUE(instance_->write_tbc_and_metadata(&mockRepresentation_, "order",
                                                  0, mockObservationContext_));
  }

  // The VFR line index recorded in field |field| at stored line |line|,
  // undoing the x64 widening the export applies to every sample.  Read at
  // stored sample 2: the TBC is on ld-decode's NTSC line origin, so its first
  // two samples on each line are the previous VFR line's last two.
  int32_t SourceLineOf(size_t field, size_t line) const {
    return static_cast<int32_t>(written_fields_.at(field).at(
               line * static_cast<size_t>(orc::kNtscSamplesPerLine) +
               orc::ntsc_tbc_origin::kOriginShiftSamples)) /
           64;
  }

  std::vector<int16_t> ntsc_frame_;
  std::vector<int16_t> line_buffer_;
  std::vector<std::vector<uint16_t>> written_fields_;
  std::vector<orc::FieldMetadata> written_meta_;
  std::vector<std::pair<orc::FieldID, orc::DropoutInfo>> written_dropouts_;
};

}  // namespace

// ld-decode writes the isFirstField=true field first and that field is the top
// spatial field, so VFR field 1 must become TBC field 1. Emitting them the
// other way round transposed every field pair on export (issue #257).
TEST_F(TBCSinkFieldOrderTest, WriteTbc_FirstFieldIsTheTopVfrField) {
  ASSERT_NO_FATAL_FAILURE(ExportOneNtscFrame());

  ASSERT_EQ(written_meta_.size(), 2u);
  EXPECT_EQ(written_meta_[0].is_first_field, std::optional<bool>(true));
  EXPECT_EQ(written_meta_[1].is_first_field, std::optional<bool>(false));

  ASSERT_EQ(written_fields_.size(), 2u);
  const size_t stored_lines = orc::calculate_padded_field_height(
      orc::VideoSystem::NTSC);  // 263 lines per stored field
  const size_t stored_samples =
      stored_lines * static_cast<size_t>(orc::kNtscSamplesPerLine);
  EXPECT_EQ(written_fields_[0].size(), stored_samples);
  EXPECT_EQ(written_fields_[1].size(), stored_samples);

  // TBC field 1 = VFR lines [0, 263); TBC field 2 = VFR lines [263, 525).
  EXPECT_EQ(SourceLineOf(0, 0), 0);
  EXPECT_EQ(SourceLineOf(0, 1), 1);
  EXPECT_EQ(SourceLineOf(0, orc::kNtscField1Lines - 1),
            orc::kNtscField1Lines - 1);
  EXPECT_EQ(SourceLineOf(1, 0), orc::kNtscField1Lines);
  EXPECT_EQ(SourceLineOf(1, orc::kNtscFrameLines - orc::kNtscField1Lines - 1),
            orc::kNtscFrameLines - 1);
}

// The 525-line systems have one fewer line in the bottom field; ld-decode
// stores both fields at the same height, so only the second field is padded.
TEST_F(TBCSinkFieldOrderTest, WriteTbc_PadsOnlyTheShorterSecondField) {
  ASSERT_NO_FATAL_FAILURE(ExportOneNtscFrame());

  ASSERT_EQ(written_fields_.size(), 2u);
  const size_t last_line =
      orc::calculate_padded_field_height(orc::VideoSystem::NTSC) - 1;
  // Field 1 carries real picture on every stored line.
  EXPECT_EQ(SourceLineOf(0, last_line), orc::kNtscField1Lines - 1);
  // Field 2's final stored line is blanking-level padding.
  EXPECT_EQ(written_fields_[1].at(
                last_line * static_cast<size_t>(orc::kNtscSamplesPerLine)),
            static_cast<uint16_t>(orc::kTbcNtscBlanking));
}

// Samples must survive the export untouched: the ld-decode 16-bit domain is
// CVBS_U10_4FSC x 64, so the widening is the only change (issue #257).
TEST_F(TBCSinkFieldOrderTest, WriteTbc_ScalesSamplesByExactly64) {
  ASSERT_NO_FATAL_FAILURE(ExportOneNtscFrame());

  ASSERT_EQ(written_fields_.size(), 2u);
  for (size_t line = 0; line < static_cast<size_t>(orc::kNtscField1Lines);
       ++line) {
    EXPECT_EQ(written_fields_[0].at(
                  line * static_cast<size_t>(orc::kNtscSamplesPerLine) +
                  orc::ntsc_tbc_origin::kOriginShiftSamples),
              static_cast<uint16_t>(line * 64))
        << "line " << line;
  }
}

// The pipeline carries NTSC on the CVBS specification's line origin and the
// .tbc on ld-decode's, two samples later: TBC sample j is frame sample j - 2,
// and the TBC's first two samples are the frame's last two.  This is the exact
// inverse of the TBC source's move (NtscTBCConverter), so a frame round-trips
// bit for bit.
TEST_F(TBCSinkFieldOrderTest, WriteTbc_NtscMovesSamplesBackToTheTbcOrigin) {
  constexpr size_t kFrame = static_cast<size_t>(orc::kNtscFrameSamples);
  ntsc_frame_.resize(kFrame);
  for (size_t i = 0; i < kFrame; ++i) {
    ntsc_frame_[i] = static_cast<int16_t>(i % 1000);
  }

  ASSERT_NO_FATAL_FAILURE(ExportOneNtscFrame());
  ASSERT_EQ(written_fields_.size(), 2u);

  // The TBC frame: field 1, then field 2 without its padding line.
  std::vector<uint16_t> tbc(written_fields_[0]);
  tbc.insert(
      tbc.end(), written_fields_[1].begin(),
      written_fields_[1].begin() +
          static_cast<std::ptrdiff_t>(kFrame - written_fields_[0].size()));
  ASSERT_EQ(tbc.size(), kFrame);

  EXPECT_EQ(tbc[0], static_cast<uint16_t>(ntsc_frame_[kFrame - 2] * 64));
  EXPECT_EQ(tbc[1], static_cast<uint16_t>(ntsc_frame_[kFrame - 1] * 64));
  size_t mismatches = 0;
  for (size_t j = 0; j < kFrame; ++j) {
    const size_t spec = orc::ntsc_tbc_origin::spec_index_from_tbc(j);
    if (tbc[j] != static_cast<uint16_t>(ntsc_frame_[spec] * 64)) ++mismatches;
  }
  EXPECT_EQ(mismatches, 0u);
}

// Dropouts follow the same field mapping as the samples they mark.
TEST_F(TBCSinkFieldOrderTest, WriteTbc_DropoutsFollowTheSameFieldMapping) {
  // One run wholly inside VFR line 10 (top field, TBC field 1) and one wholly
  // inside VFR line 300 (bottom field, TBC field 2).
  const auto spl = static_cast<uint64_t>(orc::kNtscSamplesPerLine);
  std::vector<orc::DropoutRun> hints;
  orc::DropoutRun top;
  top.frame_id = orc::FrameID(0);
  top.sample_start = 10 * spl + 100;
  top.sample_count = 50;
  hints.push_back(top);
  orc::DropoutRun bottom;
  bottom.frame_id = orc::FrameID(0);
  bottom.sample_start = 300 * spl + 200;
  bottom.sample_count = 30;
  hints.push_back(bottom);

  ASSERT_NO_FATAL_FAILURE(ExportOneNtscFrame(hints));

  ASSERT_EQ(written_dropouts_.size(), 2u);
  // Exported field 0 is TBC field 1 and carries the top-field dropout at its
  // field-local line 10, two samples later on ld-decode's line origin.
  EXPECT_EQ(written_dropouts_[0].first, orc::FieldID(0));
  EXPECT_EQ(written_dropouts_[0].second.line, 10u);
  EXPECT_EQ(written_dropouts_[0].second.start_sample, 102u);
  EXPECT_EQ(written_dropouts_[0].second.end_sample, 152u);
  // Exported field 1 is TBC field 2; VFR line 300 is its field-local line 37.
  EXPECT_EQ(written_dropouts_[1].first, orc::FieldID(1));
  EXPECT_EQ(written_dropouts_[1].second.line,
            static_cast<uint32_t>(300 - orc::kNtscField1Lines));
  EXPECT_EQ(written_dropouts_[1].second.start_sample, 202u);
  EXPECT_EQ(written_dropouts_[1].second.end_sample, 232u);
}

// A dropout over the frame's last samples moves past the frame end on
// ld-decode's origin and lands at the start of TBC field 1, where those
// samples are written.
TEST_F(TBCSinkFieldOrderTest,
       WriteTbc_NtscDropoutAtTheFrameEndWrapsToTheStart) {
  const auto frame = static_cast<uint64_t>(orc::kNtscFrameSamples);
  std::vector<orc::DropoutRun> hints;
  hints.push_back({orc::FrameID(0), frame - 3, 3, 100});

  ASSERT_NO_FATAL_FAILURE(ExportOneNtscFrame(hints));

  ASSERT_EQ(written_dropouts_.size(), 2u);
  // Frame sample N-3 is TBC sample N-1: the last sample of field 2's last real
  // line (field-local line 261).
  EXPECT_EQ(written_dropouts_[1].first, orc::FieldID(1));
  EXPECT_EQ(
      written_dropouts_[1].second.line,
      static_cast<uint32_t>(orc::kNtscFrameLines - orc::kNtscField1Lines - 1));
  EXPECT_EQ(written_dropouts_[1].second.start_sample,
            static_cast<uint32_t>(orc::kNtscSamplesPerLine - 1));
  EXPECT_EQ(written_dropouts_[1].second.end_sample,
            static_cast<uint32_t>(orc::kNtscSamplesPerLine));
  // Frame samples N-2 and N-1 are TBC samples 0 and 1.
  EXPECT_EQ(written_dropouts_[0].first, orc::FieldID(0));
  EXPECT_EQ(written_dropouts_[0].second.line, 0u);
  EXPECT_EQ(written_dropouts_[0].second.start_sample, 0u);
  EXPECT_EQ(written_dropouts_[0].second.end_sample, 2u);
}

// PAL: the CVBS frame is the 4fsc lattice and the .tbc is line-locked, so the
// sink resamples each field back to 1135 samples per line — the inverse of the
// TBC source (issue #369). A line-locked field taken onto the lattice and
// exported comes back to within two 10-bit codes.
TEST_F(TBCSinkFieldOrderTest, WriteTbc_PalResamplesTheLatticeBackToLineLocked) {
  namespace pll = orc::pal_line_locked;
  constexpr double kPi = 3.14159265358979323846;

  // Line-locked CVBS fields with a carrier, a slow ramp and a pedestal.
  std::array<std::vector<int16_t>, 2> line_locked;
  std::vector<int16_t> frame(static_cast<size_t>(orc::kPalFrameSamples));
  for (int field = 1; field <= 2; ++field) {
    auto& f = line_locked[static_cast<size_t>(field - 1)];
    f.resize(pll::line_locked_field_samples(field));
    for (size_t m = 0; m < f.size(); ++m) {
      const double x = static_cast<double>(m);
      f[m] = static_cast<int16_t>(std::lround(
          400.0 + 150.0 * std::cos(kPi / 2.0 * x * 1.0000056 + 0.4) +
          100.0 * std::sin(2.0 * kPi * x / 5000.0)));
    }
    pll::to_lattice(
        field, f.data(), frame.data() + pll::lattice_field_start(field),
        [](float v) { return static_cast<int16_t>(std::lround(v)); });
  }

  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(frame));
  ASSERT_EQ(written_fields_.size(), 2u);

  const orc::TbcSinkLevelScale levels =
      orc::make_tbc_sink_level_scale(orc::VideoSystem::PAL);
  for (size_t f = 0; f < 2; ++f) {
    const auto& orig = line_locked[f];
    ASSERT_GE(written_fields_[f].size(), orig.size());
    int32_t worst = 0;
    for (size_t m = 32; m + 32 < orig.size(); ++m) {
      worst = std::max(worst,
                       std::abs(static_cast<int32_t>(written_fields_[f][m]) -
                                static_cast<int32_t>(levels.to_tbc(orig[m]))));
    }
    // 64 TBC units = one 10-bit code. The lattice frame is rounded to 10
    // bits before the export resamples it back, so allow two codes.
    EXPECT_LE(worst, 128) << "field " << f;
  }
}

// PAL dropouts are mapped back to the line-locked samples that lie within
// them: the TBC source rounded them outward onto the lattice, so rounding
// back outward again would widen them on every pass through a project.
TEST_F(TBCSinkFieldOrderTest, WriteTbc_PalDropoutsMapBackToLineLocked) {
  const std::vector<int16_t> frame(static_cast<size_t>(orc::kPalFrameSamples),
                                   static_cast<int16_t>(orc::kPalBlanking));
  // Near the bottom of field 1 the lattice sits ~1.9 samples later than the
  // line-locked grid; field 2 starts at frame offset 313 × 1135 + 2.
  constexpr uint64_t kL = orc::kPalSamplesPerLineNominal;
  constexpr uint64_t kField2 = 313 * kL + 2;
  std::vector<orc::DropoutRun> hints;
  hints.push_back({orc::FrameID(0), 300 * kL + 501, 52, 100});
  hints.push_back({orc::FrameID(0), kField2 + 200 * kL + 101, 51, 100});

  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(frame, hints));
  ASSERT_EQ(written_dropouts_.size(), 2u);

  // Line-locked position of lattice sample j: (625 j − c) × 1135 / 709379.
  const auto line_locked = [](double j, double c) {
    return (625.0 * j - c) * 1135.0 / 709379.0;
  };
  const auto check = [&](size_t index, orc::FieldID field, double j_first,
                         double j_last, double c) {
    const auto first =
        static_cast<uint64_t>(std::ceil(line_locked(j_first, c)));
    const auto last = static_cast<uint64_t>(std::floor(line_locked(j_last, c)));
    const auto& [fid, di] = written_dropouts_[index];
    EXPECT_EQ(fid, field);
    EXPECT_EQ(di.line, static_cast<uint32_t>(first / kL));
    EXPECT_EQ(di.start_sample, static_cast<uint32_t>(first % kL));
    EXPECT_EQ(di.end_sample, static_cast<uint32_t>(last % kL + 1));
  };
  check(0, orc::FieldID(0), 300 * kL + 501, 300 * kL + 552, 0);
  EXPECT_EQ(written_dropouts_[0].second.start_sample, 500u);
  check(1, orc::FieldID(1), 200 * kL + 101, 200 * kL + 151, 2);
}

////////////////////////////////////////////////////////////////////////////////////////////
// .pcm and .efm sidecars
////////////////////////////////////////////////////////////////////////////////////////////

namespace {

// has_efm() and prime_audio_decode() are plain virtuals on
// VideoFrameRepresentation rather than mocked members of the shared artifact
// mock, so the sidecar tests extend it locally.
class MockVfrWithSidecars : public MockVideoFrameRepresentationArtifact {
 public:
  MOCK_METHOD(bool, has_efm, (), (const, override));
  MOCK_METHOD(void, prime_audio_decode, (const orc::AudioDecodeProgressFn&),
              (const, override));
};

// Drives a one-frame PAL export whose input carries both sidecars, capturing
// what each writer received.
class TBCSinkSidecarTest : public ::testing::Test {
 public:
  // Records the path it opened and every byte written to it.
  class RecordingByteWriter : public orc::IFileWriterUint8 {
   public:
    explicit RecordingByteWriter(TBCSinkSidecarTest* owner) : owner_(owner) {}
    bool open(const std::string& path) override {
      path_ = path;
      owner_->opened_byte_paths_.push_back(path);
      return true;
    }
    void write(const uint8_t* data, size_t count) override {
      auto& bytes = owner_->byte_writes_[path_];
      bytes.insert(bytes.end(), data, data + count);
    }
    void write(const std::vector<uint8_t>& data) override {
      write(data.data(), data.size());
    }
    void flush() override {}
    void close() override { ++closes_; }
    int closes() const { return closes_; }

   private:
    TBCSinkSidecarTest* owner_;
    std::string path_;
    int closes_ = 0;
  };

  void SetUp() override {
    pMockTbcWriter_ = std::make_shared<StrictMock<MockFileWriterUint16>>();
    pMockMetadataWriter_ =
        std::make_shared<StrictMock<MockTBCMetadataWriter>>();

    instance_ = std::make_unique<orc::TBCSinkStageDeps>(&mockStageServices_,
                                                        pMockMetadataWriter_);
    instance_->init({}, &isProcessing_, &cancelRequested_);
    cancelRequested_.store(false);
    isProcessing_.store(true);
  }

 protected:
  // |audio_pairs| is how many channel pairs the input reports; |efm| adds an
  // EFM payload. Returns after a successful export.
  void ExportOnePalFrame(size_t audio_pairs, bool efm,
                         size_t requested_pair = 0) {
    EXPECT_CALL(mockRepresentation_, frame_range())
        .WillRepeatedly(Return(orc::FrameIDRange{0, 0}));
    EXPECT_CALL(mockRepresentation_, audio_channel_pair_count())
        .WillRepeatedly(Return(audio_pairs));
    EXPECT_CALL(mockRepresentation_, has_efm()).WillRepeatedly(Return(efm));
    EXPECT_CALL(mockRepresentation_, prime_audio_decode(_))
        .Times(audio_pairs > 0 ? 1 : 0);

    EXPECT_CALL(mockStageServices_,
                create_buffered_file_writer_uint16(16UL * 1024 * 1024))
        .WillOnce(Return(pMockTbcWriter_));
    EXPECT_CALL(*pMockTbcWriter_, open("sc.tbc")).WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, open("sc.tbc.db"))
        .WillOnce(Return(true));

    orc::SourceParameters video_params;
    video_params.system = orc::VideoSystem::PAL;
    EXPECT_CALL(mockRepresentation_, get_video_parameters())
        .WillOnce(Return(video_params));
    EXPECT_CALL(*pMockMetadataWriter_, write_video_parameters(_))
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, write_pcm_audio_parameters(_))
        .Times(audio_pairs > 0 ? 1 : 0)
        .WillRepeatedly([this](const orc::PcmAudioParameters& p) {
          pcm_params_ = p;
          return true;
        });
    EXPECT_CALL(*pMockMetadataWriter_, begin_transaction())
        .WillOnce(Return(true));

    // Byte writers: the .pcm and the .efm, both written as the loop walks
    // frames. Each factory call hands out its own recording writer, so the
    // writes are kept apart by the path each one opened.
    const int byte_writers = (efm ? 1 : 0) + (audio_pairs > 0 ? 1 : 0);
    EXPECT_CALL(mockStageServices_, create_buffered_file_writer_uint8(_))
        .Times(byte_writers)
        .WillRepeatedly([this](size_t) {
          auto writer = std::make_shared<RecordingByteWriter>(this);
          byte_writers_.push_back(writer);
          return writer;
        });

    orc::FrameDescriptor desc;
    desc.is_padding_frame = false;
    EXPECT_CALL(mockRepresentation_, get_frame_descriptor(orc::FrameID(0)))
        .WillOnce(Return(desc));
    EXPECT_CALL(mockRepresentation_, get_dropout_hints(orc::FrameID(0)))
        .WillOnce(Return(std::vector<orc::DropoutRun>{}));
    EXPECT_CALL(mockRepresentation_, get_line(orc::FrameID(0), _))
        .WillRepeatedly([this](orc::FrameID, size_t) {
          // Long enough for the two extra samples on rows 312 and 624.
          line_buffer_.assign(
              static_cast<size_t>(orc::kPalSamplesPerLineNominal) + 2, 0);
          return line_buffer_.data();
        });
    EXPECT_CALL(*pMockTbcWriter_,
                write(testing::A<const std::vector<uint16_t>&>()))
        .Times(2);

    if (audio_pairs > 0) {
      // A full PAL frame of audio: 1920 stereo pairs, every sample distinct
      // per requested channel pair so the test can tell which pair was taken.
      EXPECT_CALL(mockRepresentation_, get_audio_samples(_, orc::FrameID(0)))
          .WillRepeatedly([](size_t pair, orc::FrameID) {
            std::vector<int32_t> samples(1920 * 2);
            for (size_t i = 0; i < samples.size(); ++i) {
              samples[i] = static_cast<int32_t>((pair + 1) * 256);
            }
            return samples;
          });
    }
    if (efm) {
      EXPECT_CALL(mockRepresentation_, get_efm_samples(orc::FrameID(0)))
          .WillOnce(Return(std::vector<uint8_t>{3, 4, 5, 6, 7}));
    }

    EXPECT_CALL(*pMockMetadataWriter_, write_field_metadata(_))
        .Times(2)
        .WillRepeatedly([this](const orc::FieldMetadata& fm) {
          written_meta_.push_back(fm);
          return true;
        });
    EXPECT_CALL(*pMockMetadataWriter_, commit_transaction())
        .WillOnce(Return(true));
    EXPECT_CALL(*pMockMetadataWriter_, close()).Times(1);
    EXPECT_CALL(*pMockTbcWriter_, close()).Times(1);

    ASSERT_TRUE(instance_->write_tbc_and_metadata(
        &mockRepresentation_, "sc", requested_pair, mockObservationContext_));
    for (const auto& writer : byte_writers_) EXPECT_EQ(writer->closes(), 1);
  }

  MockStageServices mockStageServices_;
  std::shared_ptr<StrictMock<MockFileWriterUint16>> pMockTbcWriter_;
  std::vector<std::shared_ptr<RecordingByteWriter>> byte_writers_;
  std::shared_ptr<StrictMock<MockTBCMetadataWriter>> pMockMetadataWriter_;
  MockObservationContext mockObservationContext_;
  StrictMock<MockVfrWithSidecars> mockRepresentation_;

  std::vector<int16_t> line_buffer_;
  std::vector<std::string> opened_byte_paths_;
  std::map<std::string, std::vector<uint8_t>> byte_writes_;
  std::vector<orc::FieldMetadata> written_meta_;
  orc::PcmAudioParameters pcm_params_;

  std::atomic<bool> cancelRequested_{};
  std::atomic<bool> isProcessing_{};
  std::unique_ptr<orc::TBCSinkStageDeps> instance_;
};

}  // namespace

// ld-decode names the sidecars off the base with the .tbc replaced, which is
// the layout tbc_source auto-detects.
TEST_F(TBCSinkSidecarTest, WriteTbc_UsesLdDecodeSidecarPaths) {
  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(1, true));

  EXPECT_NE(
      std::find(opened_byte_paths_.begin(), opened_byte_paths_.end(), "sc.efm"),
      opened_byte_paths_.end());
  EXPECT_NE(
      std::find(opened_byte_paths_.begin(), opened_byte_paths_.end(), "sc.pcm"),
      opened_byte_paths_.end());
}

// An input with no audio and no EFM writes neither sidecar and records no
// pcm_audio_parameters row.
TEST_F(TBCSinkSidecarTest, WriteTbc_WritesNoSidecarsWhenTheInputHasNone) {
  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(0, false));
  EXPECT_TRUE(opened_byte_paths_.empty());
}

// The EFM sidecar is one byte per T-value, and the per-field counts are what
// let tbc_source find a frame's payload again.
TEST_F(TBCSinkSidecarTest, WriteTbc_EfmSidecarIsRawTValuesWithFieldCounts) {
  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(0, true));

  const auto& efm = byte_writes_["sc.efm"];
  EXPECT_EQ(efm, (std::vector<uint8_t>{3, 4, 5, 6, 7}));

  ASSERT_EQ(written_meta_.size(), 2u);
  // Five bytes split across the frame's two fields, odd byte to the first.
  EXPECT_EQ(written_meta_[0].efm_t_values, std::optional<int32_t>(3));
  EXPECT_EQ(written_meta_[1].efm_t_values, std::optional<int32_t>(2));
}

// PAL: 1920 pipeline pairs per frame at 48 kHz become 1764 at 44.1 kHz, split
// evenly across the frame's two fields.
TEST_F(TBCSinkSidecarTest, WriteTbc_PcmSidecarIsS16leAt44100) {
  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(1, false));

  EXPECT_EQ(pcm_params_.bits, 16);
  EXPECT_TRUE(pcm_params_.is_signed);
  EXPECT_TRUE(pcm_params_.is_little_endian);
  EXPECT_DOUBLE_EQ(pcm_params_.sample_rate, 44100.0);

  // 4 bytes per stereo pair.
  EXPECT_EQ(byte_writes_["sc.pcm"].size(), 1764u * 4u);

  ASSERT_EQ(written_meta_.size(), 2u);
  EXPECT_EQ(written_meta_[0].audio_samples, std::optional<int32_t>(882));
  EXPECT_EQ(written_meta_[1].audio_samples, std::optional<int32_t>(882));
}

// The parameter picks the pair; the default is the lowest.
TEST_F(TBCSinkSidecarTest, WriteTbc_ExportsTheRequestedChannelPair) {
  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(3, false, 2));

  // Pair 2's samples are (2 + 1) * 256 in the 24-bit carrier, which narrows to
  // 3 in the 16-bit sidecar; a steady level survives the resample unchanged.
  const auto& pcm = byte_writes_["sc.pcm"];
  ASSERT_GE(pcm.size(), 4u);
  const int16_t mid = static_cast<int16_t>(
      static_cast<uint16_t>(pcm[pcm.size() / 2 & ~size_t{1}]) |
      (static_cast<uint16_t>(pcm[(pcm.size() / 2 & ~size_t{1}) + 1]) << 8));
  EXPECT_EQ(mid, 3);
}

// A pair the input does not carry falls back to the lowest one rather than
// exporting silence.
TEST_F(TBCSinkSidecarTest, WriteTbc_FallsBackToPairZeroWhenOutOfRange) {
  ASSERT_NO_FATAL_FAILURE(ExportOnePalFrame(1, false, 5));

  const auto& pcm = byte_writes_["sc.pcm"];
  ASSERT_GE(pcm.size(), 4u);
  const size_t at = pcm.size() / 2 & ~size_t{1};
  const int16_t mid =
      static_cast<int16_t>(static_cast<uint16_t>(pcm[at]) |
                           (static_cast<uint16_t>(pcm[at + 1]) << 8));
  EXPECT_EQ(mid, 1);  // pair 0 → (0 + 1) * 256 → 1
}

// ---------------------------------------------------------------------------
// Streamed .pcm
// ---------------------------------------------------------------------------

namespace {

// Collects what a TbcPcmStreamWriter writes.
class CollectingByteWriter : public orc::IFileWriterUint8 {
 public:
  bool open(const std::string&) override { return true; }
  void write(const uint8_t* data, size_t count) override {
    bytes.insert(bytes.end(), data, data + count);
  }
  void write(const std::vector<uint8_t>& data) override {
    write(data.data(), data.size());
  }
  void flush() override {}
  void close() override { ++closes; }

  std::vector<uint8_t> bytes;
  int closes = 0;
};

// Stereo programme material in the 24-bit carrier: two tones and a ramp, so
// a misplaced chunk boundary would show.
std::vector<int32_t> make_pipeline_audio(size_t pairs) {
  std::vector<int32_t> audio(pairs * 2);
  for (size_t i = 0; i < pairs; ++i) {
    const double t = static_cast<double>(i) / 48000.0;
    audio[i * 2] = static_cast<int32_t>(
        3000000.0 * std::sin(2.0 * 3.14159265358979 * 997.0 * t));
    audio[i * 2 + 1] = static_cast<int32_t>(
        2000000.0 * std::sin(2.0 * 3.14159265358979 * 3001.0 * t) +
        static_cast<double>(i % 4096) * 100.0);
  }
  return audio;
}

// The .pcm the export wrote before it streamed: one resample of the whole
// stream, narrowed, cut or silence-padded to the declared length.
std::vector<uint8_t> whole_stream_pcm(const std::vector<int32_t>& audio,
                                      uint64_t declared_pairs) {
  const auto resampled = orc::AudioResampler::resample(audio, 48000.0, 44100.0);
  std::vector<int32_t> cut(
      resampled.begin(),
      resampled.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(
                              resampled.size(), declared_pairs * 2)));
  return orc::tbc_pcm_pack_s16le(cut, static_cast<size_t>(declared_pairs));
}

}  // namespace

// Fed frame by frame (the NTSC 1602/1601 cadence, so pieces never line up
// with the resampler's chunk), the stream writer produces the same bytes as
// one whole-stream resample.
TEST(TbcPcmStreamWriterTest, FrameByFrameEqualsWholeStreamResample) {
  constexpr size_t kFrames = 300;  // about 480k pairs: several SoXR chunks
  const auto sys = orc::VideoSystem::NTSC;
  const auto audio = make_pipeline_audio(orc::audio_pair_offset(kFrames, sys));
  const uint64_t declared = orc::tbc_pcm_total_pairs(sys, kFrames);

  auto writer = std::make_shared<CollectingByteWriter>();
  orc::TbcPcmStreamWriter pcm(writer, declared);
  ASSERT_TRUE(pcm.ok());
  for (size_t f = 0; f < kFrames; ++f) {
    pcm.append(audio.data() + orc::audio_pair_offset(f, sys) * 2,
               orc::audio_pairs_in_frame(f, sys));
  }
  ASSERT_TRUE(pcm.finish(declared));

  EXPECT_EQ(writer->closes, 1);
  EXPECT_EQ(pcm.pairs_written(), declared);
  EXPECT_EQ(writer->bytes, whole_stream_pcm(audio, declared));
}

// A stream that ends short of the declared length is silence-padded to it,
// as the whole-stream path did.
TEST(TbcPcmStreamWriterTest, ShortStreamIsPaddedToTheDeclaredLength) {
  const auto audio = make_pipeline_audio(1920 * 3);
  const uint64_t declared = orc::tbc_pcm_total_pairs(orc::VideoSystem::PAL, 5);

  auto writer = std::make_shared<CollectingByteWriter>();
  orc::TbcPcmStreamWriter pcm(writer, declared);
  pcm.append(audio.data(), audio.size() / 2);
  ASSERT_TRUE(pcm.finish(declared));

  EXPECT_EQ(writer->bytes.size(), declared * 4);
  EXPECT_EQ(writer->bytes, whole_stream_pcm(audio, declared));
}

// The per-frame field counts sum to the file's declared length over any
// whole number of frames, odd pair to the first field.
TEST(TbcPcmStreamWriterTest, FrameFieldPairsSumToTheTotal) {
  for (const auto sys : {orc::VideoSystem::PAL, orc::VideoSystem::NTSC,
                         orc::VideoSystem::PAL_M}) {
    uint64_t sum = 0;
    for (size_t f = 0; f < 1001; ++f) {
      const auto pairs = orc::tbc_pcm_frame_field_pairs(sys, f);
      EXPECT_GE(pairs.first_field, pairs.second_field);
      EXPECT_LE(pairs.first_field - pairs.second_field, 1);
      sum += static_cast<uint64_t>(pairs.first_field + pairs.second_field);
    }
    EXPECT_EQ(sum, orc::tbc_pcm_total_pairs(sys, 1001));
  }
}

// The sidecar's 16 bits are the 24-bit sample rounded to the nearest step:
// a 16-bit source comes back exactly, and a stacked or resampled sample
// with a fraction is not moved down by truncation (half a step on average).
TEST(TbcPcmNarrowTest, RoundsToTheNearestStep) {
  for (const int32_t v : {-32768, -1, 0, 1, 1234, 32767}) {
    EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16(v * 256), v);
  }
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16((5 * 256) + 127), 5);
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16((5 * 256) + 128), 6);
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16((-5 * 256) - 129), -6);
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16((-5 * 256) - 128), -5);
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16((32767 * 256) + 200), 32767);
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16(INT32_MAX), 32767);
  EXPECT_EQ(orc::tbc_pcm_narrow_24_to_16(INT32_MIN), -32768);

  // Over a uniform spread of fractions the mean error is zero.
  double error = 0.0;
  for (int32_t f = 0; f < 256; ++f) {
    const int32_t sample = (100 * 256) + f;
    error += orc::tbc_pcm_narrow_24_to_16(sample) - (sample / 256.0);
  }
  EXPECT_NEAR(error / 256.0, 0.0, 0.01);
}

}  // namespace orc_unit_test
