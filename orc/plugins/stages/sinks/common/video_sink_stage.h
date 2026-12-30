/*
 * File:        video_sink_stage.h
 * Module:      orc-core
 * Purpose:     Video sink stage (raw or FFmpeg-encoded output)
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2025-2026 Simon Inns
 */

#ifndef ORC_CORE_VIDEO_SINK_STAGE_H
#define ORC_CORE_VIDEO_SINK_STAGE_H

#if defined(ORC_GUI_BUILD)
#error \
    "GUI code cannot include sinks/common/video_sink_stage.h. Use VectorscopePresenter or RenderPresenter instead."
#endif

#include <orc/plugin/orc_stage_preview.h>
#include <orc/plugin/orc_stage_runtime.h>
#include <orc/plugin/orc_stage_tooling.h>
#include <orc/stage/frame_id.h>
#include <orc/stage/node_type.h>
#include <orc/stage/observation/colour_frame_phase_query.h>
#include <orc/stage/orc_source_parameters.h>
#include <orc/stage/params/stage_parameter.h>
#include <orc/stage/preview/orc_rendering.h>  // For PreviewImage definition
#include <orc/stage/tooling/stage_analysis_tool.h>
#include <orc/stage/tooling/stage_tool_requests.h>
#include <orc/stage/video_frame_representation.h>

#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "decoder_schedule.h"
#include "decoders/picture_calibration.h"

// Forward declarations for decoder classes
struct SourceField;
class Decoder;
class ComponentFrame;
class NoiseReducer;

namespace orc {

class VbiObservationDigest;

class OutputBackend;

/**
 * @brief Video Sink Stage
 *
 * Decodes composite PAL or NTSC video into component output and writes it to
 * disk. This is a SINK stage - it has inputs but no outputs.
 *
 * When triggered, it reads all fields from its input and decodes them using
 * the selected chroma decoder, writing the result to an output file. The
 * output_mode parameter selects between two output paths:
 *
 * - "raw": Uncompressed raw file output (rgb, yuv, y4m via raw_format)
 * - "ffmpeg": Encoded container output (mp4-h264, mkv-ffv1, ... via
 *   ffmpeg_format) with optional embedded audio, closed captions, and chapter
 *   metadata
 *
 * Supported Decoders:
 * - PAL: pal2d, transform2d, transform3d
 * - SECAM: secam
 * - NTSC: ntsc1d, ntsc2d, ntsc3d, ntsc3dnoadapt
 * - Other: mono
 * - multiple: a decoder per frame range, from decoder_schedule
 *
 * This sink supports preview - it decodes fields on-demand for GUI
 * visualization.
 *
 * The FFmpeg Preset Config stage tool configures FFmpeg output; applying a
 * preset switches output_mode to "ffmpeg".
 *
 * Parameters:
 * - output_path: Output file path for video
 * - decoder_type: Which decoder to use (pal2d, ntsc2d, etc.), or "multiple"
 * - decoder_schedule: With decoder_type "multiple", the decoder for each
 *   range of input frames ("pal2d,0-99:transform3d"; 0-based, a bare decoder
 *   covers the frames no range lists)
 * - output_mode: "raw" (uncompressed file) or "ffmpeg" (encoded container)
 * - raw_format: Raw output format (rgb, yuv, y4m) when output_mode is "raw"
 * - ffmpeg_format: Container/codec (mp4-h264, mkv-ffv1, ...) when output_mode
 *   is "ffmpeg"
 * - chroma_gain: Chroma gain factor (0.0-10.0, default 1.0)
 * - chroma_phase: Chroma phase rotation in degrees (-180 to 180, default 0)
 * - encoder_preset/encoder_crf/encoder_bitrate/hardware_encoder/
 *   prores_profile/use_lossless_mode/apply_deinterlace: FFmpeg encoder options
 * - display_aspect_ratio: Display aspect ratio metadata for playback (auto,
 *   4:3, 16:9); FFmpeg mode only
 * - video_filter: Custom FFmpeg video filter chain (same syntax as -vf,
 *   e.g. "fieldmatch,decimate" for inverse telecine); FFmpeg mode only
 * - embed_audio: Embed pipeline audio in output (MP4/MKV only, default: false)
 * - audio_channel_pairs: Which audio channel pairs to embed, one output
 *   stream per pair ("all" or comma-separated 0-based indices; requires
 *   embed_audio)
 * - audio_gain_db: Gain applied to all embedded audio channel pairs in dB
 *   (requires embed_audio; 0 = unchanged)
 * - embed_closed_captions: Embed closed captions as a text subtitle track
 *   (mov_text in MP4/MOV, SubRip in MKV)
 * - embed_chapter_metadata: Write chapter markers from VBI data (MKV/MP4/MOV)
 */
class VideoSinkStage : public DAGStage,
                       public ParameterizedStage,
                       public TriggerableStage,
                       public IStagePreviewCapability,
                       public IColourPreviewProvider,
                       public StageToolProvider,
                       public IStageToolRequestHandler,
                       public IStageAnalysisTool {
 public:
  ORC_STAGE_INSTRUCTIONS_MD
  VideoSinkStage();
  ~VideoSinkStage()
      override;  // Need custom destructor for unique_ptr with incomplete types

  // DAGStage interface
  std::string version() const override { return "1.1"; }
  NodeTypeInfo get_node_type_info() const override;

  std::vector<ArtifactPtr> execute(
      const std::vector<ArtifactPtr>& inputs,
      const std::map<std::string, ParameterValue>& parameters,
      ObservationContext& observation_context) override;

  size_t required_input_count() const override { return 1; }
  size_t output_count() const override { return 0; }  // Sink has no outputs

  // ParameterizedStage interface
  std::vector<ParameterDescriptor> get_parameter_descriptors(
      VideoSystem project_format, SourceType source_type) const override;
  using ParameterizedStage::get_parameter_descriptors;
  std::map<std::string, ParameterValue> get_parameters() const override;
  bool set_parameters(
      const std::map<std::string, ParameterValue>& params) override;

  // TriggerableStage interface. Collects closed caption and VBI chapter
  // observations first when producing FFmpeg output, then decodes and writes
  // the output file.
  bool trigger(const std::vector<ArtifactPtr>& inputs,
               const std::map<std::string, ParameterValue>& parameters,
               IObservationContext& observation_context) override;

  std::string get_trigger_status() const override;

  void set_progress_callback(TriggerProgressCallback callback) override {
    progress_callback_ = callback;
  }

  bool is_trigger_in_progress() const override {
    return trigger_in_progress_.load();
  }

  void cancel_trigger() override { cancel_requested_.store(true); }

  // IStagePreviewCapability interface
  StagePreviewCapability get_preview_capability() const override;

  // IColourPreviewProvider interface
  std::optional<ColourFrameCarrier> get_colour_preview_carrier(
      uint64_t frame_index, PreviewNavigationHint hint) const override;

  // StageToolProvider interface. The FFmpeg Preset Config dialog lives in
  // orc-view_core.
  std::vector<StageToolDescriptor> get_stage_tools() const override;

  // IStageToolRequestHandler: "hardware_encoders" tells the dialog which
  // hardware encoders this build can use
  // (orc/plugins/stages/common/config-tools/stage_config_wire.h).
  StageToolReply handle_tool_request(
      const std::string& contract_id, const std::string& verb,
      const std::vector<uint8_t>& payload) override;

  // IStageAnalysisTool: Picture Calibration (picture_calibration_tool.h),
  // which sets contrast, brightness, chroma_gain and chroma_phase from the
  // colour bars in the input.
  std::vector<ParameterDescriptor> analysis_tool_parameters(
      const std::string& tool_id) const override;
  StageAnalysisReport run_analysis_tool(
      const std::string& tool_id,
      const std::map<std::string, ParameterValue>& parameters,
      IToolJobContext& context) override;

 private:
  mutable std::mutex
      cached_input_mutex_;  // Protects cached_input_ from race conditions
  mutable std::shared_ptr<const orc::VideoFrameRepresentation>
      cached_input_;  // For preview

  // Cached decoders for preview (avoid recreating expensive FFTW plans), one
  // per decoder type the schedule has needed so far.
  struct PreviewDecoderCache {
    std::string decoder_selection;  // decoder_type_ and decoder_schedule_
    double chroma_gain;
    double chroma_phase;
    bool ntsc_phase_comp;
    bool simple_pal;
    bool secam_temporal_chroma;
    bool secam_cross_colour_suppression;
    bool blackandwhite;
    double transform_threshold;
    double motion_threshold;
    double detail_threshold;

    // Built on first use; a type whose decoder could not be built (it does
    // not suit the source) holds nullptr.
    std::map<std::string, std::unique_ptr<Decoder>> decoders;
    bool configured = false;

    bool matches_config(const std::string& selection, double cg, double cp,
                        bool npc, bool sp, bool bw, double tt, double mt,
                        double dt, bool stc, bool sccs) const {
      return configured && decoder_selection == selection &&
             chroma_gain == cg && chroma_phase == cp &&
             ntsc_phase_comp == npc && simple_pal == sp &&
             blackandwhite == bw && transform_threshold == tt &&
             motion_threshold == mt && detail_threshold == dt &&
             secam_temporal_chroma == stc &&
             secam_cross_colour_suppression == sccs;
    }
  };
  mutable PreviewDecoderCache preview_decoder_cache_;

  // Noise reduction state for the preview. The export runs one
  // filter over its frames in presentation order; the preview reproduces
  // that for single-frame requests by keeping the filter state of the last
  // frame it returned. A request for that frame again is answered from the
  // kept output, a request for the next frame continues the recursion with
  // one more decode, and any other request warms a fresh filter up over the
  // kPreviewWarmupFrames frames before it first (fewer at the start of the
  // range, so frame 0 is filtered within itself, as in an export).
  struct PreviewNoiseFilter {
    // The input the state was built from; a different input discards it.
    std::weak_ptr<const orc::VideoFrameRepresentation> source;
    std::unique_ptr<NoiseReducer> denoiser;
    // The last frame returned and its preview index, valid when has_frame.
    bool has_frame = false;
    uint64_t frame_index = 0;
    std::unique_ptr<ComponentFrame> frame;
    // The picture correction the filtered frames had.
    chroma_sink::PictureCorrection correction;
  };
  // Frames decoded in order through a fresh filter before a randomly sought
  // preview frame. The warm-up frames are decoded in one call with the
  // target, so the decoders with look-around see one window rather than
  // one per frame; a seek then costs three to four single decodes rather
  // than five. Measured in a Release build on the development machine with
  // noise reduction on, a seek took 0.08 s (ntsc2d), 0.10 s (pal2d),
  // 0.14 s (transform2d) and 0.35 s (transform3d); the spatial filter added
  // later costs at most 10 ms more per frame. The motion-adaptive ntsc3d,
  // measured on a machine where the ntsc2d seek took 0.16 s, took 0.74 s
  // (0.17 s a step in playback). Every decoder stays inside the plan's
  // one-second budget and the same value serves them all.
  static constexpr int32_t kPreviewWarmupFrames = 4;
  mutable PreviewNoiseFilter preview_noise_filter_;
  // Serialises preview decodes: the decoder cache and the filter state are
  // shared by every caller of get_colour_preview_carrier() (the frame render
  // and the scope payloads), and a recursive filter must see one request at
  // a time.
  mutable std::mutex preview_mutex_;

  // Current parameters
  std::string output_path_;
  std::string decoder_type_;
  std::string decoder_schedule_;  // Used when decoder_type_ is "multiple"
  std::string output_mode_;       // "raw" or "ffmpeg"
  std::string raw_format_;        // rgb, yuv, y4m
  std::string ffmpeg_format_;     // mp4-h264, mkv-ffv1, ...
  std::string output_format_;     // Effective format derived from the above
  double chroma_gain_;
  double chroma_phase_;
  int threads_;
  double noise_reduction_;         // Noise reduction strength in dB;
                                   // 0 disables it
  double noise_reduction_motion_;  // Multiplier on the noise filter's motion
                                   // thresholds
  // "full" filters moving picture and unrelated frames spatially as well;
  // "still_only" leaves them as they came and averages only still picture.
  std::string noise_reduction_mode_ = "full";
  bool ntsc_phase_comp_;
  bool simple_pal_;
  bool secam_temporal_chroma_;
  bool secam_cross_colour_suppression_;
  double transform_threshold_;
  double motion_threshold_;
  double detail_threshold_;
  int output_padding_;
  bool embed_audio_;  // Embed pipeline audio in output (MP4/MKV only)
  std::string audio_channel_pairs_;  // "all" or comma-separated 0-based
                                     // indices
  double audio_gain_db_;         // Gain for embedded audio in dB (0 = unity)
  bool embed_closed_captions_;   // Embed closed captions as text subtitles
                                 // (mov_text in MP4/MOV, SubRip in MKV)
  bool embed_chapter_metadata_;  // Write chapter markers from VBI data
                                 // (MKV/MP4/MOV)

  // Encoder quality parameters (for FFmpeg output)
  std::string encoder_preset_;    // "fast", "medium", "slow", "veryslow"
  int encoder_crf_;               // 0-51, typically 18-28 for good quality
  int encoder_bitrate_;           // bits per second, 0 = use CRF instead
  std::string hardware_encoder_;  // "none", "vaapi", "nvenc", "qsv", "amf",
                                  // "videotoolbox"
  std::string
      prores_profile_;      // "proxy", "lt", "standard", "hq", "4444", "4444xq"
  bool use_lossless_mode_;  // Enable lossless H.264/H.265/AV1 encoding
  bool apply_deinterlace_;  // Apply bwdif deinterlacing filter
  // Which frames apply_deinterlace deinterlaces: "all" or "motion_only"
  // (weave_decision.h).
  std::string deinterlace_mode_ = "motion_only";
  std::string display_aspect_ratio_;  // "auto", "4:3", "16:9"
  std::string video_filter_;     // Custom FFmpeg -vf filter chain ("" = none)
  std::string bt601_bit_depth_;  // "8" or "10" (mkv-ffv1-bt601 only)
  std::string ffv1_slices_;      // "auto" or an explicit FFV1 slice count
  bool embed_disc_metadata_;     // Attach the LaserDisc VBI document (MKV)
  std::string disc_metadata_detail_;  // "map" or "full"
  // Luma correction applied to every decoded frame: y' = contrast * y +
  // brightness, with y measured from black in units of the black-to-white
  // excursion and brightness in percent of it. Set by hand or by the Picture
  // Calibration tool.
  double contrast_ = 1.0;
  double brightness_ = 0.0;

  // Status tracking
  std::string trigger_status_;
  std::atomic<bool> trigger_in_progress_{false};
  std::atomic<bool> cancel_requested_{false};

  // The VBI values this trigger's captions, chapters and disc metadata need,
  // taken out of the observation context frame by frame (trigger() and
  // run_export_trigger()).
  // Held by pointer so this header needs no disc-metadata include path.
  std::shared_ptr<VbiObservationDigest> vbi_digest_;
  TriggerProgressCallback progress_callback_;

  // Colour-sequence phase for phase-aware chroma decoders (currently the NTSC
  // 3D adaptive comb) is measured from the burst signal by the host
  // "colour_frame_phase" observer, not taken from source-side metadata, so it
  // is available uniformly for TBC and CVBS sources across PAL / NTSC / PAL_M.
  // Results are cached per frame id; the observer handle is not thread-safe, so
  // the render path's worker threads serialise measurement behind this mutex.
  mutable std::mutex colour_phase_mutex_;
  mutable std::unordered_map<int32_t, orc::observation::FramePhase>
      colour_phase_cache_;

  // Decode the input and write the output file. Called by trigger() after
  // any observation collection has completed. With vbi_during_export, the
  // chapter/disc-metadata VBI was not collected beforehand: each frame is
  // observed as the export reads it, and the backend adds the metadata once
  // the frames are written.
  //
  // pass says what else the run does: the Picture Calibration tool decodes
  // a few frames and measures their colour bars instead of writing a file.
  // observation_context is needed only with vbi_during_export.
  struct ExportPass {
    // Set for a measuring run: the frames go to a colour bar scan, whose
    // measurements are appended here, instead of to the output file. The
    // run decodes the source's own active picture, without noise reduction
    // or the fixed BT.601 and MAME grids.
    std::vector<chroma_sink::PatternMeasurement>* measurements = nullptr;
    // The input frame ids a measuring run decodes (inclusive), within the
    // input's frame range; nullopt = the whole range.
    std::optional<std::pair<FrameID, FrameID>> frames;
    // Whether the frames get contrast_ and brightness_. A measuring run
    // turns it off to measure the picture as decoded.
    bool apply_correction = true;
    // At most this many decoding threads; 0 = as many as the export uses.
    int32_t max_threads = 0;
  };
  bool run_export_trigger(
      const std::vector<ArtifactPtr>& inputs,
      const std::map<std::string, ParameterValue>& parameters,
      IObservationContext* observation_context, bool vbi_during_export,
      const ExportPass& pass);

  // contrast_ and brightness_ as a correction of the decoded picture.
  chroma_sink::PictureCorrection picture_correction() const;

  // Whether an export decides per frame between weaving and deinterlacing
  // (an FFmpeg export with apply_deinterlace and deinterlace_mode
  // motion_only).
  bool weaves_motion_only() const;

  // The decoder schedule the current parameters describe: decoder_type_ for
  // every frame, or decoder_schedule_ parsed when decoder_type_ is
  // "multiple". For a Y/C source, Transform PAL entries become pal2d (there is
  // no composite chroma to filter). Empty, with *error set, when the schedule
  // does not parse.
  std::optional<chroma_sink::DecoderSchedule> resolve_decoder_schedule(
      bool is_yc_source, std::string* error) const;

  // Helper methods for integration

  // Copy frame_id's buffers out of the VFrameR into owned_buffers and append
  // SourceFields for field 1 and field 2 viewing those copies. The SDK
  // forbids retaining get_frame() pointers across calls (upstream caches may
  // evict or replace buffers while other threads still read them), so
  // decoder input must view sink-owned memory. owned_buffers must outlive
  // the appended fields. Returns false (appending nothing) when the frame
  // has no data.
  bool appendSourceFields(const orc::VideoFrameRepresentation* vfr,
                          orc::FrameID frame_id,
                          const orc::SourceParameters& videoParams,
                          std::deque<std::vector<int16_t>>& owned_buffers,
                          std::vector<SourceField>& out_fields) const;

  // Measure the colour-sequence phase of frame_id (per-field phase ids and
  // the frame's colour_frame_index) by running the host "colour_frame_phase"
  // observer over the frame's burst signal. Thread-safe and cached per frame
  // id. Fields are -1 when the phase is unknown (no observation service, or
  // burst not detectable).
  orc::observation::FramePhase observer_frame_phase(
      const orc::VideoFrameRepresentation& vfr, orc::FrameID frame_id) const;

  // Build a SourceField view over caller-owned frame buffers. For PAL,
  // populates line_ptrs (and luma/chroma_line_ptrs for YC sources) to handle
  // non-uniform 1135/1136-sample lines. luma_ptr/chroma_ptr may be null for
  // composite-only sources (is_yc false).
  SourceField buildSourceField(const int16_t* frame_ptr,
                               const int16_t* luma_ptr,
                               const int16_t* chroma_ptr, bool is_yc,
                               std::optional<int32_t> field_phase_id,
                               orc::FrameID frame_id, bool is_first_field,
                               const orc::SourceParameters& videoParams) const;
};

}  // namespace orc

#endif  // ORC_CORE_VIDEO_SINK_STAGE_H
