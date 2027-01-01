# Changelog

## 0.6.0 — Unreleased

- Extract stills from stitched, monoscopic 2:1 equirectangular videos, including compatible MP4 and MOV inputs. The desktop app detects tagged panoramas automatically. For untagged footage, enable **360 panorama input** or use `--360` in the CLI.
- Adaptive 360 selection discounts camera rotation and uses visual parallax to choose frames. Optional **Stabilize 360 exports** (`--stabilize`) aligns each region to its first frame without requiring gyro data.
- Save full panoramas with GPano metadata or export six perspective views per keyframe with a COLMAP rig configuration. With `--six-views`, set the field of view from 90° to 120° using `--fov` (default 100°).
- Panorama runs report `parallax_deg` in the CLI and CSV schema 6. Flat video keeps schema 5. Six-view exports include one row per image.
- Reuse projection maps for unstabilized six-view exports when they fit within 160 MiB. View sizes and rig calibration stay the same.
- Keep 360 settings when switching to MP4 output and back. Wait for video inspection before starting and guard against late file-dialog results during extraction.
- Preserve reports after an image write fails when storage is still writable. The CSV lists saved images and the summary identifies incomplete six-view sets.
- Handle Unicode Windows paths in CLI arguments, reports and desktop resources.
- For untagged SDR YUV input, assume BT.709 for HD and BT.601 for smaller frames. Record the assumption in the summary.
- Accept numeric YAML booleans consistently in output and DIS settings.
- Motion analysis now prefers an exact integer reduction when both dimensions are within 6% of the target. This can speed up processing and slightly change frame selection. Export resolution stays the same.
- Improved lossless PNG encoding speed. TIFF now saves 16-bit SDR images uncompressed for faster export, which can increase file sizes. Other TIFF modes retain LZW compression.

## 0.5.0 — 2026-12-30

- Optionally include capture time, camera model and GPS in extracted stills. GPS comes from supported DJI and GoPro footage or a matching DJI subtitle file.
- Use `--software-only` to disable hardware video decoding for a single CLI run.

Thanks to [@notcooler](https://github.com/notcooler) for the original DJI support in [#14](https://github.com/morishuz/adaptive-frame-extractor/pull/14).

## 0.4.1 — 2026-12-29

- Fixed lifted shadows in HDR-to-SDR stills and improved preview and scrubbing performance.

## 0.4.0 — 2026-12-28

- Export lossless TIFFs and choose 8-bit or 16-bit SDR for PNG and TIFF. HLG and PQ footage can also be saved as 16-bit HDR stills.
- Choose **Colour mode** in the desktop app or use `--bit-depth` for PNG and TIFF in the CLI. The desktop defaults to 8-bit SDR, while the CLI defaults to automatic bit depth.
- Added automatic hardware decoding on Windows and Linux, software fallback and a **Software only** option. Compatible NVIDIA systems can resize frames on the GPU for motion analysis on Linux.
- Fixed differences in motion analysis and colour conversion between hardware and software decoding for P010 and NV12 video.
- Improved sidebar scaling on high-DPI displays and limited CPU worker pools in Linux containers.

Thanks to [@anphonic](https://github.com/anphonic) for the sidebar fix, hardware decoding and GPU resizing work, TIFF and 16-bit export contributions, and regression tests for frame conversion.

## 0.3.0 — 2026-12-21

- Fixed washed-out HDR previews and SDR exports with Hable tone mapping.
- Added 16-bit HDR PNG and 10-bit HDR MP4 for HLG and PQ footage.
- Added silent 30 fps MP4 export with source timestamps in the CSV.
- Added Ultra High and custom 1/N intervals with fps and millisecond estimates.
- Added CLI options `--format` and `--frame-interval`.
- Fixed a potential crash when converting frames at certain widths.

## 0.2.0 previews

- Added adaptive presets, regions, manual captures and desktop packages.
