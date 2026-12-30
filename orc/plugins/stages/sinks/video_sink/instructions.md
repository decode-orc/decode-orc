# Video Sink

Decodes the processed video stream to colour video and writes it to a file. The Output Mode parameter selects between FFmpeg-encoded output (MP4/MKV/MOV/MXF containers with optional audio, closed captions, and chapter metadata) and uncompressed raw output (RGB48, YUV444P16, Y4M).

## When to use

Use this sink at the end of your pipeline to export the decoded video.

- **FFmpeg mode** produces a playable, distributable, or archival video file. Choose `mp4-h264` for wide device compatibility, `mkv-ffv1` for lossless preservation, `mkv-ffv1-bt601` ("FFV1 for VP415e") or `mkv-h264` ("H.264 for VP415e") for the VP415e LaserDisc player emulator — lossless and lossy, on the BT.601 13.5 MHz grid with the disc metadata embedded — or `avi-huffyuv-mame` ("HuffYUV for MAME") for MAME, which reads the disc's VBI from the lines above the picture. Use the FFmpeg Preset Config tool to quickly apply well-tested encoder combinations.
- **Raw mode** produces an uncompressed output for integration with external tools such as FFmpeg, VirtualDub, or image-processing scripts. Choose `y4m` for maximum compatibility with tools that understand Y4M headers, or `rgb`/`yuv` for direct integration with image processing pipelines.

## What it does

Applies the selected chroma decoder to convert the incoming TBC video stream to colour video, then writes the result according to the selected output mode: encoded via FFmpeg into the chosen container and codec, or as raw decoded frames without compression. In FFmpeg mode it can optionally embed pipeline audio channel pairs (up to 8, one output stream per channel pair), closed captions (as mov_text subtitles in MP4/MOV, SubRip in `mkv-h264`), and chapter markers derived from VBI data.

PAL is decoded on the 4fsc subcarrier lattice the pipeline holds (1135.0064 samples per line), the only PAL sampling grid that stays locked to the colour subcarrier; the signal is never resampled to a 1135-sample line-locked grid first. On the lattice the start of each line (0H) falls 4/625 of a sample later than on the line before, up to 2 samples through a field, so the decoded picture is shifted line by line onto an orthogonal raster before anything else sees it: the weave decision, noise reduction, the crop, the BT.601 resample, the preview and every output format. SECAM is stored on the same lattice, so every decoder on a PAL or SECAM source (including `secam` and `mono`) gets this shift; NTSC and PAL-M are already orthogonal and are written as decoded.

Frames are decoded on worker threads, one per hardware thread up to 32. The stages before the sink keep enough frames for that many workers, so on a host with more threads the rest stay idle rather than have those stages produce frames twice.

## Parameters

### output_path (string)
Output file path. Match the extension to the selected mode and format: `.mp4`, `.mkv`, `.mov`, or `.mxf` for FFmpeg output; `.rgb`, `.yuv`, or `.y4m` for raw output. Required.

### decoder_type (string)
Chroma decoder to apply. The list offered follows the project format; the default is `pal2d` for PAL and PAL-M projects, `secam` for SECAM and `ntsc2d` for NTSC. PAL: `pal2d`, `transform2d`, `transform3d`, and in PAL projects `palstill`. SECAM projects: `secam`, the only SECAM colour decoder; the PAL and NTSC decoders cannot read FM chroma and refuse a SECAM source, and `secam` refuses anything else. NTSC: `ntsc1d`, `ntsc2d`, `ntsc3d`, `ntsc3dnoadapt`. Other: `mono`. `secam` takes each line's colour difference (D'R or D'B) from the field's colour-sequence ID, which the colour-frame observer reads from the back-porch reference and the field identification lines; a field whose ID is unknown is decoded without colour. The NTSC 3D decoders use a neighbouring frame only where its colour-sequence IDs follow on from the current frame's (a skipped or repeated field is not used); a frame whose IDs are unknown (no measurable burst, or a source that is not subcarrier phase locked) uses no other frame: `ntsc3d` decodes it with its 2D comb alone and `ntsc3dnoadapt` as `ntsc2d`.

`palstill` is a specialist decoder for still pictures: frames that show a picture that does not move, with unrelated pictures in the frames before and after it, such as the maps, text pages and photographs of the BBC Domesday discs. It is not meant for moving video, which it combs, or for a picture held over many frames, where `transform3d` can combine the copies and does better; schedule those frames to another decoder through `multiple`. It decodes each frame from its own two fields as one picture and separates the colour on the woven frame rather than field by field, so the second field's lines, offset by one line, sit between the first's. It then estimates the colour with a vertical fit that keeps colour edges sharp where the picture is quiet and smooths where fine luma detail could leak into it, and hands the colour it cannot explain back to the luma. On videosynth's test stills, with the Domesday capture noise, it has lower error than `pal2d` and `transform2d` on every still: town map ΔE 3.5 against 5.4 and 4.8, text cross-colour 1.3 % against 4.6 and 2.5 %, and transform2d's "||||" dots at sharp green edges gone. It reads only the frame it decodes, so a picture that moves between its two fields is combed; decode motion with another decoder, through `multiple`. Film, whose two fields are one instant, is not combed, but it is moving footage and should be decoded with `transform3d`, which uses the related neighbouring frames. Slow interlaced motion (a pan of 2 samples a field) costs little, but by 8 samples a field it is no better than `transform2d`, and by 24 it is the worst of the 2D decoders. A frame whose burst is under a quarter of the nominal level (PalColour's colour-kill threshold) has no colour to decode: it comes out with no U or V and the composite as its luma, as `mono` gives it. 625-line PAL composite only. It costs about 2.6 times `transform2d`'s decode time: on one core, 44 ms a frame against 17 ms (`pal2d` 10 ms).

`multiple` uses a different decoder for different ranges of frames, set in `decoder_schedule` — for example `transform2d` for the stills on a disc and `transform3d` for its motion sequences. Choosing it shows the Decoder Schedule field, and keeps every decoder-specific setting below editable, since the schedule can use any of them.

### decoder_schedule (string)
Only used when `decoder_type` is `multiple`. Comma-separated `first-last:decoder` entries, each giving the decoder for a range of the frames fed to the stage (both ends included; a single frame is `first:decoder`). A decoder given without a range decodes every frame no range lists; at most one may be given. Ranges may be listed in any order but must not overlap. Example: `transform3d, 1001-1500:transform2d, 2001-2400:transform2d`.

Frame numbers are 1-based in the GUI, matching the preview, and stored 0-based in the project file (`transform3d,1000-1499:transform2d,...` for the example above).

A `held:decoder` entry decodes the frames that show a held picture, as the stage before the sink reports it, and needs a default decoder beside it for the rest: `transform2d, held:transform3d`. Today the Stacker reports it, from the repeats `still_frame_stacking` finds: a frame counts as held when the same picture is shown for at least as many frames either side as the held decoder reads (4 for `transform3d`, 2 for `ntsc3d`), so the 3D decoder only ever sees one picture, and a disc of single-frame stills is decoded entirely with the default. A range overrules it, so a hand-written range can still force a decoder. Without a Stacker with `still_frame_stacking` on upstream, no frame is held and the default decodes everything.

Every frame must have a decoder: an export whose schedule leaves a frame without one, and gives no default, is refused before anything is written. The decoders must all suit the project format, and the dialog only accepts the decoders the Decoder Type list offers. Each frame is decoded with exactly the look-around its own decoder uses, so a frame comes out as it would from an export with that decoder alone; `noise_reduction` runs over the whole output and carries on across schedule boundaries. The preview shows each frame with its scheduled decoder. For a Y/C source, `transform2d`/`transform3d`/`palstill` ranges are decoded with `pal2d`, as for a single decoder.

### output_mode (string)
Output path selection. Values: `ffmpeg` (encoded output via FFmpeg) or `raw` (uncompressed file output). Default: `ffmpeg`.

### raw_format (string)
Raw output format (raw mode only). Values: `rgb` (RGB48, 16-bit per channel), `yuv` (YUV444P16, planar), `y4m` (YUV444P16 with Y4M header). Default: `rgb`.

### ffmpeg_format (string)
Container and codec (FFmpeg mode only). Values include `mp4-h264`, `mkv-ffv1`, `mkv-ffv1-bt601`, `mkv-h264`, `avi-huffyuv-mame`, `mov-prores`, `mov-v210`, `mov-v410`, `mxf-mpeg2video`, `mov-h264`, `mp4-hevc`, `mov-hevc`, and `mp4-av1`. Default: `mp4-h264`.

`mkv-ffv1-bt601` is the **FFV1 for VP415e** preset: the same lossless FFV1, but resampled onto the ITU-R BT.601 13.5 MHz sampling grid instead of the 4fsc grid, for players that drive real BT.601 hardware and would otherwise repeat that resample on every frame of every playback. The output is 720 pixels wide with the line count unchanged; the conversion is horizontal only, so the interlaced field structure survives untouched.

Both grids are anchored to the 0H timing datum, so the 4fsc window that sits under the BT.601 720-sample digital active line is derived from the video system rather than taken from the source's own active window — 173..1119 for 625-line, 129..893 for 525-line. Taking the whole 720 from source means nothing is cropped and the margins carry the source's own blanking rather than synthetic digital black, which is what Rec. 601 expects of an analogue-sourced picture. The resample is band-limited (Lanczos-3): a naive 0.76 downsample aliases badly on fine detail. `output_padding` does not apply, and the sample aspect ratio is signalled from the standard (128:117 for 625-line) rather than as a whole-frame 4:3.

The preset defaults to 8-bit 4:2:2 and 16 slices — see `bt601_bit_depth` and `ffv1_slices`. The 4fsc `mkv-ffv1` export remains the master; this is a derived, player-ready file.

`mkv-h264` is the **H.264 for VP415e** preset, the lossy companion to `mkv-ffv1-bt601` for emulator users who would rather have a file of about 4–5 GB a side than 18–25 GB. Everything except the codec matches the lossless format — the same BT.601 grid and sample aspect ratio, the same field structure, one file frame per output frame at a constant frame rate, the same disc metadata attachment, tags and chapters — so an emulator handles one raster and one metadata path for both. The video is H.264 High 4:2:2 Intra, 8-bit 4:2:2 like the lossless format, interlaced coding with the field order signalled, every frame a keyframe and four slices per frame. A player shows one file frame per picture in any order — stills, jumps, reverse play, scanning — so all-intra coding keeps every one of those to a single decode, and the slices let the decoder use slice threading. Audio is AAC-LC. Quality is set with `encoder_crf` (the preset uses 16; 14–18 is the useful range) and speed with `encoder_preset`. It is encoded with the software x264 encoder only: `hardware_encoder`, `use_lossless_mode` and `encoder_bitrate` are ignored for it, because they would move the file off its specification, and so is `apply_deinterlace`. `output_padding` does not apply.

`avi-huffyuv-mame` is the **HuffYUV for MAME** preset: the AVI that MAME's `chdman createld` turns into a LaserDisc CHD. MAME does not read embedded metadata; `chdman` reads the white flag and the Philips codes out of the picture rows themselves, so this export keeps the lines above the picture on exactly the rows `chdman` reads. The frame is 720 × 524 for 525-line sources (720 × 624 for 625-line), on the same BT.601 720-sample grid as the VP415e formats; row *R* holds field line ⌊*R* / 2⌋ of field *R* mod 2, rows 0 and 1 are black, and the picture MAME shows starts at row 44. Video is lossless HuffYUV 8-bit 4:2:2, interlaced; audio is the first selected channel pair as 16-bit 48 kHz PCM. AVI carries no attachments, tags or chapters, so `embed_disc_metadata` and `embed_chapter_metadata` do not apply. Noise reduction leaves the rows above the source's picture alone; `apply_deinterlace` and `video_filter` are ignored, as either could move the rows `chdman` reads; `output_padding` does not apply. No MAME driver plays a PAL disc yet, so the 625-line geometry is a best guess that follows the same rules.

All three emulation formats are specified, with the disc metadata the VP415e formats carry, in the [LaserDisc Emulation Formats](https://decode-orc.github.io/decode-orc/technical/laserdisc-emulation-formats/) reference. Emulators get the disc's metadata in different ways — VP415e from the embedded document, MAME from the VBI lines — and each format is shaped for its emulator. From the CLI, set `display_aspect_ratio=auto` with any of them, or the default `4:3` overrides the standard sample aspect ratio (see `display_aspect_ratio`).

### bt601_bit_depth (string)
Output bit depth for `mkv-ffv1-bt601`. Values: `8` (yuv422p) or `10` (yuv422p10le). Default: `8`, which decodes roughly 1.5x faster and is about a third smaller; the quantisation it costs cannot reach an analogue output stage.

### ffv1_slices (string)
Number of FFV1 slices per frame (FFV1 formats only: `mkv-ffv1`, `mkv-ffv1-bt601`). Values: `auto`, `4`, `12`, `16`, `24`, `30`, `36`. Default: `auto` — 4 for `mkv-ffv1`, 16 for `mkv-ffv1-bt601`. The slice count is fixed at encode time and caps how far a decoder can parallelise, so a file meant for real-time playback wants enough slices to saturate the playback machine's cores. Higher counts cost a little compression.

### contrast (double)
Luma gain about black, applied to every decoded frame: 1.0 leaves the picture as decoded, above 1 stretches it towards white, below 1 compresses it towards black. With the luma `y` measured from black in units of the black-to-white range, the picture gets `contrast·y + brightness`. Black stays at reference black (Y′ 16) unless `brightness` moves it. The correction is applied before the weave decision, the noise reduction and the output's clipping, so a decode that came out too bright loses nothing to the clip. A MAME export leaves the VBI rows above the picture alone. The [Picture Calibration](#picture-calibration) tool sets it from the colour bars on the disc. Range: 0.25–4.0. Default: `1.0`.

### brightness (double)
Luma offset in percent of the black-to-white range, added after `contrast`: negative darkens the picture, positive lightens it. The [Picture Calibration](#picture-calibration) tool sets it. Range: -50 to 50. Default: `0`.

### chroma_gain (double)
Chroma gain multiplier applied before output: the saturation. The [Picture Calibration](#picture-calibration) tool sets it from the colour bars on the disc. Range: 0.0–10.0. Default: `1.0`.

### chroma_phase (double)
Chroma phase rotation in degrees: the hue. On NTSC the [Picture Calibration](#picture-calibration) tool sets it from the colour bars on the disc. Range: -180 to 180. Default: `0`.

### noise_reduction (double)
Noise reduction in dB, applied after decoding to every decoder, in raw and FFmpeg output modes. Where the picture is still, each decoded frame is blended towards the previous output, so noise averages out over successive frames at no cost in detail. Where it is not, the frame is smoothed within itself by a small window that leaves edges and detail above the noise alone: moving picture, a scene cut, the first frame, and any frame that does not continue the one before it (a disc of stills, where every frame is a different picture, is the usual case) all get this spatial filter instead, so no part of the output is left at the input noise level and nothing of a previous picture is blended into an unrelated one. With `noise_reduction_mode` set to `still_only` they are left as they came instead. The spatial filter reaches just under 6 dB; above that the temporal part keeps rising and the spatial part stays at its maximum. The filter lengthens an export by about a fifth with the fastest decoders (`ntsc2d`, `pal2d`) and by less with the others, though on some material it can reach a half. The preview shows the filtered picture: stepping to the next frame continues the filter, and jumping to any other frame first runs it over the four frames before that one, so a preview seek costs up to five decodes. Range: 0.0–12.0. Default: `0` (disabled; the output is identical to an export without it).

### noise_reduction_mode (string)
What `noise_reduction` changes. `full` (the default) averages still picture over frames and smooths everything else within the frame, as described above. `still_only` averages still picture over frames and leaves moving picture, scene cuts and frames that do not continue the one before as they came: a disc of single-frame stills keeps its stills exactly as decoded, while its held pictures (a title card, a test card, a caption held for a few seconds) are cleaned. Where the input comes from a Stacker with `still_frame_stacking` on, `still_only` takes the Stacker's word for which frames repeat the one before (from the repeats it found), because the filter's own test cannot tell two related stills apart, such as two maps of the same area, and would average one into the other; frames the Stacker found no repeat of are left exactly as decoded. On eleven captures of Community South this left every single-frame map still of a 140-frame window bit-identical and cleaned the 15-frame black hold between them by about 3 dB. Values: `full`, `still_only`. Default: `full`.

### noise_reduction_motion (double)
Scales how much frame-to-frame change `noise_reduction` treats as motion rather than noise. Above 1 smooths more of the picture at the risk of a short trail behind slow, low-contrast movement; below 1 protects movement at the cost of less smoothing. Only used when `noise_reduction` is above 0. Range: 0.5–4.0. Default: `1.0`.

### ntsc_phase_comp (bool)
Enable NTSC phase compensation: adjust the chroma phase line by line from the measured burst phase. Applies to NTSC sources only. Default: `true`.

### secam_temporal_chroma (bool)
SECAM projects only (`secam` decoder). Each SECAM line carries only D'R or D'B, and because a frame has 625 (odd) lines every line swaps component from one frame to the next. Filling the missing component from the neighbouring lines therefore places horizontal colour edges one line differently in alternate frames, so they jump up and down by a line. When enabled, the missing component is taken from the same line of the previous frame wherever the luma shows the picture is still, which keeps such edges in place; moving areas fall back to the neighbouring lines. A frame whose luma has changed over most of the picture is treated as a new scene and takes nothing from the previous frame, so the first frame after a cut does not pick up the old picture's colour where the two pictures' luma happen to agree. A cut between two pictures with the same luma almost everywhere is not detected. Needs one frame of look-behind and roughly doubles SECAM decoding time. Default: `true`.

### secam_cross_colour_suppression (bool)
SECAM projects only (`secam` decoder). When enabled, chroma is separated with a tight 3.75–4.95 MHz band-pass and colour is faded out where the demodulated subcarrier envelope or frequency shows interference from fine luma detail, which removes most cross-colour (false colour on fine detail around 4.3 MHz). Disable it to use the plain wide 3.3–5.4 MHz band-pass, which keeps genuine colour on such detail but shows cross-colour. Default: `false`.

### simple_pal (bool)
Enable simple PAL mode (1D UV filter for Transform PAL: simpler, faster, lower quality). Applies to the `transform2d`/`transform3d` decoders only.

### transform_threshold (double)
Similarity threshold for the Transform PAL decoder. Higher values apply more transform filtering. Range: 0.0–1.0. Default: `0.4`. Applies to the `transform2d`/`transform3d`/`palstill` decoders only.

### motion_threshold (double)
NTSC 3D: how much the picture may change between frames, at low frequencies and in multiples of the noise measured on each frame, and still count as still. Higher values frame-comb slow motion and slow pans too; lower it if moving edges show dots or hanging colour. Range: 1.0–10.0. Default: `4.0`. Applies to the `ntsc3d` decoder only.

### detail_threshold (double)
NTSC 3D: how badly the 2D comb must fail, in multiples of its noise, before the frame comb is used. Lower values frame-comb more widely, removing more cross-colour from fine still detail but keeping more of the capture's noise as a fine dot pattern in flat areas; `0` frame-combs wherever the picture is still. Range: 0.0–10.0. Default: `2.0`. Applies to the `ntsc3d` decoder only.

### output_padding (int)
Pad the output frame to a multiple of this many pixels on both axes. Range: 1–32. Default: `8`. Ignored by `mkv-ffv1-bt601`, `mkv-h264` and `avi-huffyuv-mame`, whose width is fixed at the BT.601 720.

### encoder_preset (string)
FFmpeg mode only. Encoder speed/quality trade-off. Values: `fast`, `medium`, `slow`, `veryslow`. Default: `medium`. Slower presets produce smaller files at the same quality level.

### encoder_crf (int)
FFmpeg mode only. Constant Rate Factor for quality-based encoding. Range: 0–51; lower values produce higher quality and larger files. Default: `18`. AV1 compact delivery typically uses CRF 30–35; the AV1 web-delivery preset uses 32. For `mkv-h264` 14–18 is the useful range; its preset uses 16. CRF is used only when lossless mode is off and `encoder_bitrate` is `0`.

### encoder_bitrate (int)
FFmpeg mode only. Target bitrate in bits per second. When non-zero, it overrides CRF mode. Range: 0–100,000,000. Default: `0` (use CRF). Rate-control precedence for H.264, H.265, and AV1 is lossless mode first, then a non-zero target bitrate, then CRF quality.

### hardware_encoder (string)
FFmpeg mode only. Hardware-accelerated encoding backend. Values: `none`, `vaapi`, `nvenc`, `qsv`, `amf`, `videotoolbox`. Default: `none`.

### prores_profile (string)
FFmpeg mode only, `mov-prores` format. ProRes quality profile: `proxy`, `lt`, `standard`, `hq`, `4444`, `4444xq`. Default: `hq`.

### use_lossless_mode (bool)
FFmpeg mode only. Enable mathematically lossless encoding (H.264/H.265/AV1 only, overrides bitrate and CRF). Default: `false`.

### apply_deinterlace (bool)
FFmpeg mode only. Apply the bwdif deinterlacing filter for progressive web playback. One frame is produced per field, so the output frame rate doubles (50 fps for PAL, 59.94 fps for NTSC). Default: `false`.

### deinterlace_mode (string)
FFmpeg mode only, read only while `apply_deinterlace` is on. Which frames are deinterlaced:

- `motion_only` (default) — only the frames whose two fields are different instants. A frame is woven, its two fields shown exactly as recorded, when an upstream Stacker with still-frame stacking reports its picture as held, or when its own fields score as one instant. Stills, maps, text pages and film keep their full vertical detail, which bwdif halves: it judges motion from the neighbouring frames, and on a disc of stills those are a different picture. The output keeps the field rate (50 or 59.94 fps), a woven frame shown for both of its field periods, so the frame count is the same as with `all`.
- `all` — every frame, through bwdif. A project saved before `motion_only` became the default and without the parameter now exports with `motion_only`; set `all` to get every frame deinterlaced.

The score compares how well each line is predicted from the other field's lines (half as far away, so better on one instant) and from its own field's, on the luma low-passed below the subcarrier and over the picture's edges, within the active area less 16 lines and samples at each side. A frame is woven when the score over the whole picture is below 0.75 and the second-worst 32-line by 64-sample block's is below 1.2. The block score catches motion in a small part of a still picture, such as an animated graphic, which the whole-picture score averages away; the second-worst block rather than the worst, so that a streak on one line does not count as motion. The thresholds were measured on Community South, stacked and from one capture: maps, photographs and text pages score up to 0.69 over the picture and 1.04 in the second-worst block; interlaced motion 0.71 and more over the picture, and an animated graphic over a still 1.37 and more in the second-worst block. Unflagged dropouts on a single capture can make a still frame score as motion, which deinterlaces it where it need not be; run Dropout Correct before the sink, or stack.

The decision for each frame depends only on that frame and its held hint, and is logged at debug level with its two scores.

### display_aspect_ratio (string)
FFmpeg mode only. Display aspect ratio signalled to players. This is metadata only — the video is not rescaled; players stretch the picture at playback time. Values: `4:3` (standard-definition television), `16:9` (widescreen), `auto` (square pixels, no aspect metadata). Default: `4:3` — most SD LaserDisc and tape material should be played back at this aspect, and leaving it unset (the pre-existing `auto` behaviour) meant the file carried no aspect ratio metadata at all.

For the LaserDisc emulation formats (`mkv-ffv1-bt601`, `mkv-h264`, `avi-huffyuv-mame`) set this to `auto`: the export then signals the BT.601 sample aspect ratio from the standard (128:117 for 625-line), as their specification requires. Any other value replaces it with a whole-frame ratio, which squeezes the picture into the blanking margins (`4:3` gives 16:15 on 625-line). The FFmpeg Preset Config tool's emulation presets set `auto` for you; from the CLI, set it yourself, e.g. `orc-cli nodes set <project> <node> display_aspect_ratio=auto`.

### video_filter (string)
FFmpeg mode only. Custom FFmpeg video filter chain applied before encoding, using the same syntax as ffmpeg's `-vf` option. Examples:

- `fieldmatch,decimate` — inverse telecine NTSC film content to 23.976 fps
- `bwdif=mode=send_frame` — deinterlace without doubling the frame rate
- `crop=692:554` — crop the output frame

Filters may change the output dimensions and frame rate; the encoder follows the filter output automatically. They may improve compressibility, but do not control the encoded bitrate. Leave empty for no filtering (the default). An invalid filter string causes the export to fail with the FFmpeg error message in the trigger status. Ignored by `avi-huffyuv-mame`, whose rows are fixed by MAME's `chdman`.

### embed_audio (bool)
FFmpeg mode only. Embed pipeline audio into the output file, one output audio stream per selected channel pair. Requires audio data to be present in the pipeline. `avi-huffyuv-mame` carries one stereo stream, the first selected channel pair, as 16-bit PCM. Default: `false`.

### audio_channel_pairs (string)
FFmpeg mode only; available only when `embed_audio` is enabled. Selects which audio channel pairs to embed: `all` (default) embeds every channel pair carried by the input; otherwise a comma-separated list of 0-based channel pair indices, e.g. `0,2`. Channel pair indices match the CVBS container's `_audio_<p>.wav` numbering. Each output stream carries the channel pair's name as its title metadata. The export fails if a listed channel pair does not exist.

Every stream is declared at 48,000 Hz — the pipeline's only audio rate, frame-locked (synchronous) to video per SMPTE 272M-1994 and exact for all video systems — and samples are never resampled. The pipeline's 24-bit samples are preserved by the lossless audio codecs (24-bit FLAC with FFV1, 24-bit PCM with ProRes/V210/V410/D10) and fed to AAC (MP4/H.264 and similar) as full-scale float; `avi-huffyuv-mame` takes them as 16-bit PCM, as MAME's AVI reader requires. Frames without audio are filled with silence of the correct length, so the audio streams match the video duration.

### audio_gain_db (double)
FFmpeg mode only; available only when `embed_audio` is enabled. Gain applied uniformly to all embedded audio channel pairs in decibels. `0` leaves the audio unchanged; positive values boost (6 dB roughly doubles the amplitude), negative values attenuate. Samples are clipped at full scale, so large boosts can distort. Range: -24 to 24. Default: `0`.

### embed_closed_captions (bool)
FFmpeg mode only. Embed closed captions as a text subtitle track, converting EIA-608 captions from VBI: mov_text in MP4/MOV output, SubRip in `mkv-h264`. Default: `false`.

The container carries one subtitle track, so this embeds the primary caption service, CC1. A recording that also used CC2 or one of the text services carries them on the same Line 21 byte stream; use the Closed Caption Sink to export those, which lets you choose the service.

The byte pairs are taken as the Closed Caption Sink takes them: both bytes' parity (a character whose partner failed is kept alone), the bytes with no function on their field ignored, the codes EIA-608 defines for their field, Line 21 data around them, and the field order — a capture whose first stored field is television field 2 is recognised from its control codes and read the other way round, so its CC1 is still found. The embedded subtitles are therefore the sink's CC1, in UTF-8, the music note and the accented letters included.

### embed_chapter_metadata (bool)
FFmpeg mode only, MKV/MP4/MOV formats (not MXF). Write chapter markers derived from VBI data (the chapter numbers decoded by the biphase observer) into the output file. Default: `false`.

### embed_disc_metadata (bool)
FFmpeg mode, Matroska only. Attach the LaserDisc VBI metadata — picture numbers, programme time codes, chapter markers, stop codes, lead-in/lead-out markers and the programme status word — as a file inside the output, so a player emulator needs no sidecar. Default: `false`.

The attachment is named `orc-disc-metadata.yaml` with MIME type `application/vnd.decode-orc.disc-metadata+yaml`, and a consumer can read it with one lookup at file open: it arrives whole in the attachment stream's `extradata`, with no packet demuxed and no seek performed. The disc-level summary is mirrored into container tags (`ORC_DISC_FORMAT`, `ORC_FIRST_PICTURE`, and so on) so the file is self-describing to `ffprobe` without extracting anything.

MP4 and MOV reject attachment streams outright, so this is Matroska only; asking for it on another container fails the export rather than writing a file that silently lacks the document. Enabling it adds a VBI pre-scan over the export range, because Matroska writes attachments into the file header and the whole map must therefore exist before the first frame is encoded. `embed_chapter_metadata` shares that one pass when both are on. The pass reads the frames in order, with the frames just ahead produced on the other threads, so a stacked input is stacked on every core. On 140 frames of eleven captures stacked with still-frame repeats, the pass took 8.4 s on 16 threads against 13.7 s for the export itself. Closed-caption embedding's pre-scan works the same way.

The format — including the picture-number map, how NTSC pulldown frames are handled, and the version-compatibility rules — is documented in full in the [LaserDisc Emulation Formats](https://decode-orc.github.io/decode-orc/technical/laserdisc-emulation-formats/) reference, which also specifies the two VP415e formats that carry it, `mkv-ffv1-bt601` and `mkv-h264`. AVI cannot carry it, and `avi-huffyuv-mame` does not need it: MAME reads the VBI from the picture rows.

### disc_metadata_detail (string)
How much of the disc metadata to write. Values: `map`, `full`. Default: `map`.

`map` writes the address map, the events and the voted disc status — a few kilobytes. `full` additionally dumps the raw biphase words for every field (about 2.3 MB for a full side), so codes decode-orc does not yet interpret stay recoverable from the file itself. Most consumers only need `map`; `full` is an archival choice.

## Preview

The stage preview shows the decoded colour frame using the configured decoder
and chroma settings. Two display modes are available in the preview mode
selector:

- **Interlaced** — the broadcast frame with both fields weaved together
  (natural temporal order, field 1 on top).
- **Sequential** — the two fields shown as separate blocks, field 1 stacked
  above field 2. Useful for inspecting per-field content such as field-order
  or comb artefacts.

## Tools

### FFmpeg Preset Config
Opens a preset helper dialog that lets you select common encoder configurations without manually setting each parameter. Invoke from the Stage Tools menu. Applying a preset switches the stage to FFmpeg output mode. The **LaserDisc Emulation** category holds the emulation presets: **FFV1 for VP415e** (`mkv-ffv1-bt601`, also listed under Lossless/Archive) and **H.264 for VP415e** (`mkv-h264`), which turn on audio, disc metadata and chapter markers and return the display aspect ratio to Auto, and **HuffYUV for MAME** (`avi-huffyuv-mame`), which turns on audio, turns chapters, captions and disc metadata off, clears any custom video filter and returns the display aspect ratio to Auto. The **Hardware Acceleration** group appears for presets that can use a hardware encoder, and only when the FFmpeg this build of Decode-Orc uses has one of them (NVENC, Quick Sync, AMF, VA-API or VideoToolbox); **Auto-detect hardware** picks the first. Whether the machine has the hardware is only found out when the export starts. The **Bitrate** box goes up to 100 Mbps, the most `encoder_bitrate` accepts.

### Picture Calibration
Sets `contrast`, `brightness`, `chroma_gain` and (NTSC) `chroma_phase` from the colour bars on the disc, so that the bars' black lands on reference black (Y′ 16), their 100% white on reference white (Y′ 235), and their colours at full saturation and true hue. A full-range conversion of the export then gives RGB 0 and 255, and 75% bars give RGB 191. Before triggering the export, press **Picture Calibration...** in the Edit Parameters window, then **Run Analysis**, then **Apply to Stage**. There is nothing to choose: it finds the bars by itself. Or run it from the CLI:

```bash
orc-cli tools run disc.orcprj picture_calibration --node "Video Sink" --apply
orc-cli disc.orcprj --process
```

Or make it the stage's refresh tool with `orc-cli tools refresh-config disc.orcprj "Video Sink" picture_calibration`. Then `orc-cli tools refresh disc.orcprj --process` measures and exports in one command.

It searches from both ends of the input, since discs carry their test signals in their first or last frames: the first 256 frames, then the last 256, then the next 256 from each end in turn. It reads each end until it has SMPTE bars there (two fields or more), or for 1792 frames (a minute of NTSC), so bars at one end never hide bars at the other. After bars of another kind it goes on until 1800 more frames, counted at both ends, have shown no bars, in case SMPTE bars follow. A disc without bars is searched from both ends to the middle.

It reads every run of bars it finds to its ends, so the fit has every field of the run. A run has ended once a second's worth of frames (30) on each side of it has turned up no more bars, or the input ends; where a run goes on past the frames read so far, the search reads on from that end before it turns. A frame reader reads one place at a time, so the two ends take turns rather than being read at once; on a hard disk the turn costs a seek, under 2% of the time.

The search reads each frame once and looks at each field undecoded first: at four samples per subcarrier cycle, the mean of four samples is the luma and the difference of samples two apart is the chroma, so it can see whether a field has seven flat bars that fall in luma from left to right, coloured after the first, without decoding it. Only the frames with a field that does are decoded and measured, so the search runs at about the speed the capture can be read. That quick look is set more leniently than the measurement, so it passes every field the measurement would take, and some that it then turns down.

The fields decoded are decoded with the stage's decoder, `chroma_gain` and `chroma_phase`, without `contrast` and `brightness`. Each field is measured on its own, since a disc may carry different signals in its two fields. It recognises:

- SMPTE EG 1 bars: the seven 75% bars over the -I, white, +Q, black and PLUGE row.
- Full-field bars at 75% or 100%, with or without a black bar after blue. Bars set in a window that fills most of the picture (the seven bars across at least 55% of its width, and most of the upper half) count too. A bar after blue is taken as the black bar only where it sits within 3% of the black-to-white range of the bars' own black: the border around a window, which may sit below black, is left out.

Each bar's level is taken from all its samples in the field, robustly: down each column, the median of the field's even lines and of its odd lines, averaged, and across the bar the mean of those columns. Dropouts and sparkles, which touch a few lines or samples, do not move it (a plain mean would move by their share of the samples times their distance from the bar), and random noise averages out over the several thousand samples a bar holds. Lines that hold something else are left out first: a line whose luma lies, on average across the picture, more than 5% of the black-to-white range from the median is not used, and the median is taken again over the rest. That leaves out the border above or below bars in a window, and the lines where the picture changes. A median is not moved by such lines, but with noise it leans toward them, by a fraction of the noise.

SMPTE bars are the most reliable, because their 100% white patch fixes the luma gain. Full-field 75% bars come next, and 100% bars last, because players and capture chains often clip their peaks. Only the most reliable kind found is used, and each value is the median over the fields of the set used (see below). A field is not used when the bars do not fit: a residual above 2.5% of the black-to-white range for luma or 15% for chroma. Nor is it used when the bars would need a luma gain outside 0.6–1.6, a black offset beyond 30% of the range, a chroma gain outside 0.4–2.5 or a hue error beyond 60°. Staircases, ramps, multiburst, flat fields and bars in colours other than the standard set's (some discs carry a palette of their own in bar form) are not used.

Some discs carry bars at the start and at the end of a side, and the two sets can disagree, since a player's response changes across a disc. It then uses the set that gives the darkest black: each set asks for a `contrast` and a `brightness`, and the one whose correction leaves a picture recorded at black (7.5 IRE on NTSC) at the lowest level wins. Where the set lies on the disc does not matter. Bars less than a second apart are one set, and a set of a single field is left out where another has more, so one odd field does not decide.

It then decodes again, with the values it found, the frames that hold the fields used, and checks that the bars come out right. The check allows 1% in luma gain, 0.5% in black, 2% in saturation and 1° in hue. Apply to Stage writes the four values. A check that fails sets nothing.

The report says:

- where each kind of bars was found, as runs of fields numbered as the preview numbers them (for example `frame 4 field 2 to frame 6 field 1`), with the luma gain, black, saturation and hue of each run, which fields the fit used and, where there is more than one set of bars, the black the fit gives and the black the next darkest set would give;
- which frames were searched (for example `frames 1-256 and 53746-54001`), why the search stopped, how many fields passed the quick look and how many frames were decoded;
- the black and white the bars were decoded at in IRE, their saturation and hue error, and what the check found;
- each field measured, as an item.

`chroma_gain` and `chroma_phase` are set relative to the values they were measured with, so running the tool again leaves them where they are. On PAL and PAL-M, `chroma_phase` is left alone: the PAL decoders average each line's chroma with the next, whose V is inverted, so a phase error comes out as a loss of saturation rather than a hue error.

When no bars are found, the report says so and Apply to Stage returns the four values to their defaults (the picture as decoded). That way a refreshed template never carries another disc's calibration.

## Notes

- Raw mode does not support audio, closed caption, or chapter embedding; those options apply to FFmpeg output only.
- Raw output files can be very large; ensure sufficient disk space before triggering.
- The `y4m` raw format adds a Y4M header to the file, making it directly readable by tools such as FFmpeg and rav1e without specifying the pixel format manually.
- Closed caption embedding is only supported in MP4/MOV containers.
- Lossless mode overrides bitrate and CRF. Otherwise, set `encoder_bitrate` to a non-zero value to switch from CRF quality mode.
- Video filtering (`apply_deinterlace` or `video_filter`) is not supported with hardware encoders that use GPU surfaces (`vaapi`, `qsv`, `videotoolbox`); the export automatically falls back to the software encoder in that case.
- When a video filter chain is active, interlaced coding flags are not forced on the encoder; the field structure of the filter output determines how frames are flagged. Filters like `bwdif` and `fieldmatch,decimate` produce progressive frames.

## Video systems

All four: PAL, NTSC, PAL-M and SECAM. A SECAM project offers `secam`, `mono` and `multiple`, with the two SECAM settings; a PAL, NTSC or PAL-M project does not offer `secam`. SECAM pictures get PAL's 625-line output geometry and lattice shift.

## Status Indicator

The coloured dot in the top-right corner of the node shows its configuration status.

| Colour | Meaning |
|--------|---------|
| Green | Fully configured and ready to run. All required parameters are set. |
| Yellow | Partially configured. Set the output path before triggering. |

Parameters can be set via **Edit Parameters...** in the node context menu. The FFmpeg Preset Config tool (listed under **Tools** above) sets encoder parameters directly from within the tool.
