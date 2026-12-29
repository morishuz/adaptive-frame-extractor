# Frame Extractor

**Adaptive video frame extraction for Structure from Motion, Gaussian Splatting,
photogrammetry, and related 3D reconstruction workflows.**

Frame Extractor selects frames based on camera motion or a fixed interval.
Save them as images for COLMAP and similar tools, or combine them into a video.
All processing runs locally.

![Frame Extractor desktop application showing adaptive extraction and selected keyframes](images/screenshot.png)

## Download

[Download the latest release](https://github.com/morishuz/adaptive-frame-extractor/releases/latest)
for macOS 14+ on Apple Silicon (DMG), Windows x64 (ZIP) or Ubuntu 24.04 x64
(DEB or tar.gz).

[Installation](docs/installation.md) · [Changelog](CHANGELOG.md)

## Using Frame Extractor

1. Drag a video into the application.
2. Choose an output directory.
3. Select an adaptive preset or fixed interval.
4. Optionally mark one or more regions on the timeline.
5. Choose JPEG, PNG, TIFF or MP4. The desktop app defaults to **8-bit SDR**.
   Use **Colour mode** to change bit depth and dynamic range. **Closest to source**
   marks the option that best preserves both in your chosen format.
6. Click **Start extraction**.

Higher adaptive presets select more frames as the camera moves. **Ultra High**
targets roughly twice as many as **High**, depending on motion.

With **Fixed interval**, enter a positive denominator. At 60 fps, 1/7 gives
about 8.57 fps or 116.67 ms between frames. Estimates use the average source
rate. Each region includes its first and last frame.

**Extract** saves a single frame under `manual_frames/`. Repeating a capture
reuses the file. With metadata enabled, each capture refreshes a separate
`_metadata` file, even if the frame has no GPS fix.

**Video decoding** defaults to **Automatic**. For 1080p and larger videos it
tries hardware acceleration and falls back to software when needed. Choose
**Software only** to troubleshoot driver issues. The run summary shows which
decoder ran. See [hardware decoding](docs/development.md#checking-hardware-decoding)
for supported backends and CLI overrides.

## Output

| Format | SDR | HDR from HLG or PQ footage |
| --- | --- | --- |
| JPEG | 8-bit | — |
| PNG or lossless TIFF | 8-bit, or 16-bit for higher-precision sources | 16-bit |
| MP4 | 8-bit | 10-bit |

Changing the format resets the desktop selection to **8-bit SDR**. The app
remembers your settings for each video. MP4 combines all regions into one
silent 30 fps video. Manual captures use PNG when MP4 is selected.

For HDR footage, previews and SDR exports use Hable tone mapping. Previews
and SDR stills use sRGB, while SDR video uses BT.709. Tone-mapped manual
captures include `_srgb` in the filename.

HDR exports retain the original transfer and primaries. Use a viewer that supports PNG
cICP or TIFF ICC profiles with cICP. Some viewers show HDR TIFFs as SDR.
Compatible Dolby Vision recordings retain the HLG base layer without dynamic metadata.

Each run saves `config.yaml`, `summary.txt`, `keyframes.csv` and a `keyframes/`
folder. The CSV keeps source timestamps. For MP4 playback time in seconds,
divide `keyframe_index` by 30.

### Camera metadata

Enable **Embed GPS and camera metadata** for JPEG, PNG or TIFF, or use
`--embed-metadata` in the CLI (`output.embed_metadata` in YAML). This is off
by default because anyone with the image can read its location.

Frame Extractor reads supported DJI and GoPro telemetry or a matching DJI
subtitle file such as `flight.SRT` beside `flight.mp4`. Embedded timing takes
priority. Each frame uses its original video timestamp, including across
regions. Frames without a valid reading omit GPS. Capture time and camera
model are included when available, including from iPhone QuickTime tags.

## Command-line interface

Choose `jpg`, `png`, `png_hdr`, `tiff`, `tiff_hdr`, `mp4` or `mp4_hdr` with
`--format` or `output.image_format` in YAML. For PNG and TIFF, set
`--bit-depth` or `output.image_bit_depth` to `auto` (CLI default), `8` or `16`.
The CLI's `auto` uses 16 bits for sources above 8 bits. Choose `--bit-depth 8`
for the desktop default with `png` or `tiff`.

```sh
./build/release/frame-extractor input.mov --output-dir output --format tiff --bit-depth auto
./build/release/frame-extractor input.mov --output-dir output --frame-interval 7 --format png_hdr
./build/release/frame-extractor --help
```

## Building from source

See the [development guide](docs/development.md) for complete build instructions
for macOS, Windows, and Ubuntu Linux. Maintainer packaging and release details
are in the [release guide](docs/releasing.md).

## Current limitations

- Blur/sharpness-aware automatic selection is not yet implemented.
- macOS packages currently target Apple Silicon.
- Windows and Linux have received less hands-on testing than macOS.

## License

Frame Extractor is released under the [MIT License](LICENSE). Distributed
packages also contain third-party software covered by the
[third-party notices](THIRD_PARTY_NOTICES.md).

Bug reports and contributions are welcome. See
[CONTRIBUTING.md](CONTRIBUTING.md). Please report suspected security
vulnerabilities privately as described in [SECURITY.md](SECURITY.md).
