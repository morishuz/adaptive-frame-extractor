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
   Tick **Embed drone GPS metadata** to copy DJI telemetry into still images (see
   [Drone metadata](#drone-metadata)).
6. Click **Start extraction**.

Higher adaptive presets select more frames as the camera moves. **Ultra High**
targets roughly twice as many as **High**, depending on motion.

With **Fixed interval**, enter a positive denominator. At 60 fps, 1/7 gives
about 8.57 fps or 116.67 ms between frames. Estimates use the average source
rate. Each region includes its first and last frame.

**Extract** saves a single frame under `manual_frames/`. Repeating a capture
reuses the file.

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

For HDR footage, previews and SDR exports use Hable tone mapping to BT.709. HDR exports
retain the original transfer and primaries. Use a viewer that supports PNG
cICP or TIFF ICC profiles with cICP. Some viewers show HDR TIFFs as SDR.
Compatible Dolby Vision recordings retain the HLG base layer without dynamic metadata.

Each run saves `config.yaml`, `summary.txt`, `keyframes.csv` and a `keyframes/`
folder. The CSV keeps source timestamps. For MP4 playback time in seconds,
divide `keyframe_index` by 30.

## Drone metadata

DJI drones record timed telemetry for every video frame, in a `djmd` metadata
track inside the video and/or in an `.SRT` subtitle file saved next to it
(turn on **Video Subtitles** in the DJI app to get one). With **Embed drone
GPS metadata** (GUI) or `--embed-metadata` (CLI), each saved image gets the
telemetry sample closest to its frame, under the same names a DJI photo
uses, so GIS and photogrammetry tools can read it like a photo from the
drone. Only values the telemetry actually holds are written:

| Written as | Value | From |
| --- | --- | --- |
| GPS Latitude, Longitude, Altitude, Status, Map Datum | Position and height above or below sea level | Track or SRT |
| Date/Time Original, Create Date, Modify Date, Sub Sec Time Original | Capture time | Track (GPS time, UTC, also written as GPS date and time) or SRT (the drone's local clock, without a time zone) |
| Make, Camera Model Name, Serial Number | Camera | Track (the SRT has the make only) |
| Exposure Time, Shutter Speed Value, F Number, Aperture Value, ISO, Exposure Compensation, Focal Length In 35mm Format | Camera settings | SRT |
| XMP `drone-dji` Absolute Altitude, Relative Altitude, White Balance CCT | Heights above sea level and above the take-off point, colour temperature | Altitudes from track or SRT, the rest from SRT |

The **Source** setting (GUI), `--metadata-source` (CLI), or
`output.drone_metadata_source` (config file) chooses where telemetry comes
from:

| Source | Reads |
| --- | --- |
| `auto` (default) | Both the video's metadata track and the SRT file with the same name in the same folder (`DJI_0001.MP4` → `DJI_0001.SRT`), combined: each track sample gets the values it lacks from the nearest SRT cue. Either one alone is used when the other is missing. |
| `video` | Only the video's metadata track |
| `srt` | Only the SRT file |

To use an SRT file with a different name or location, click **Choose SRT...**
(GUI) or pass `--metadata-srt FILE` (CLI).

It works with JPEG, PNG (`eXIf` and `iTXt` chunks), and TIFF output, in SDR and
HDR, and for manual **Extract** captures (which then add `_gps` to the file
name). MP4 output does not carry it. Videos without telemetry are processed
normally, with a warning, and no metadata is written. The track layouts follow those documented by
[ExifTool](https://exiftool.org/); models that ExifTool does not yet
describe are not recognised.

## Command-line interface

Choose `jpg`, `png`, `png_hdr`, `tiff`, `tiff_hdr`, `mp4` or `mp4_hdr` with
`--format` or `output.image_format` in YAML. For PNG and TIFF, set
`--bit-depth` or `output.image_bit_depth` to `auto` (CLI default), `8` or `16`.
The CLI's `auto` uses 16 bits for sources above 8 bits. Choose `--bit-depth 8`
for the desktop default with `png` or `tiff`.

Add `--embed-metadata` (or `output.embed_drone_metadata: true` in YAML) to embed
drone metadata, or `--metadata-srt DJI_0001.SRT` to take it from a specific SRT
file; see [Drone metadata](#drone-metadata).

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
