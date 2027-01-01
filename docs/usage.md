# Frame Extractor user guide

[Choosing frames](#choosing-frames) · [Formats and colour](#formats-and-colour) · [Camera metadata](#camera-metadata) · [Output files](#output-files) · [Command line](#command-line)

## Choosing frames

Drag a video into the desktop app, choose an output folder and select a preset.

- **Adaptive** selects more frames when the camera moves and fewer when it
  stays still. Start with **Medium**. Try **High** or **Ultra High** for more
  overlap between images, or **Low** for fewer images.
- **Fixed interval** selects every Nth frame. Enter `7` for every seventh
  frame or `1` for every frame.

To limit extraction to part of the video, move the playhead to the first
frame and press `I`, then move to the last frame and press `O`. Use `←` and
`→` to step one frame at a time. Repeat for more regions. Enable
**Separate region folders** to group stills by region. Click **Clear regions**
to return to the whole video.

Choose a format and click **Start extraction**. Both selection methods
include the first and last frame of each region.

For a single still, click **Extract** at the playhead. The image goes into
`manual_frames/`. If you selected MP4, the app saves this still as a PNG.

### 360° panoramas

Use a stitched, monoscopic, equirectangular video with a 2:1 aspect ratio
and a width of 128 to 32766 pixels. The decoder must support the container
and codec. MP4 and MOV are examples. A 2:1 shape alone cannot identify a
panorama.

Choose JPEG, PNG or TIFF. The desktop app recognizes tagged panoramas after
inspecting the video. For an untagged panorama, check **360 panorama input**.
MP4 output suspends these settings until you switch back to stills.
Manual stills keep the source view even with six-view export enabled.

Use **Six perspective views** for six overlapping square images per keyframe
and a COLMAP `rig_config.json`. Each side is one quarter of the source width.
**Stabilize 360 exports** aligns each region with its first frame. Visual
stabilization can drift and does not level the horizon.

## Formats and colour

| What you want | Desktop format | CLI `--format` | Bit depth |
| --- | --- | --- | --- |
| Small files for most workflows | JPEG | `jpg` | 8-bit SDR |
| Lossless stills for editing | PNG or TIFF | `png`, `tiff` | 8 or 16-bit SDR |
| Stills that preserve HDR | PNG or TIFF | `png_hdr`, `tiff_hdr` | 16-bit HDR |
| A video of the selected frames | MP4 | `mp4`, `mp4_hdr` | 8-bit SDR or 10-bit HDR |

In the desktop app, choose the format first. Changing it resets **Colour mode**
to **8-bit SDR**. **Closest to source** marks the option that retains the most
colour precision and dynamic range available for that format.

For **HDR footage**, choose SDR for compatibility. Frame Extractor uses Hable
tone mapping to fit the brightness range into SDR. Previews and tone-mapped
stills use sRGB. Tone-mapped MP4 uses BT.709. Choosing 16-bit SDR gives you
finer colour steps while editing, but highlights are still mapped to SDR.

To preserve HDR, use an HDR mode with an HLG or PQ source and an HDR-aware
viewer. The export keeps the source colour primaries and transfer curve.
Frame Extractor handles colour space automatically.

When both frame and stream lack an SDR YUV matrix tag, the decoder assumes
BT.709 for HD (long side at least 1280 pixels or short side at least 720)
and BT.601 otherwise. The summary records this assumption.

## Camera metadata

Enable **Embed GPS and camera metadata** or use `--embed-metadata` to add
available GPS coordinates, capture time and camera model to JPEG, PNG or TIFF.
This is off by default. **Anyone with the image can read its location.**

Frame Extractor looks for timed GPS readings in supported DJI and GoPro
videos. If none are available, it checks for a matching DJI subtitle file.
For example, put `flight.SRT` beside `flight.mp4`.

Each frame uses its original video timestamp, even within a region. Frames
without a valid fix still export, with GPS omitted. Camera model and capture
time can be available independently, including on iPhone footage.

## Output files

Each extraction creates a timestamped folder under the output directory.

- `keyframes/` contains the images or a single silent `keyframes.mp4`.
- `keyframes.csv` lists the original frame number (`source_frame_index`),
  timestamp in seconds (`pos_seconds_raw`) and reason for selection.
- `summary.txt` shows the frame counts, decoder and processing times.
- `config.yaml` stores the analysis and output settings for reuse.

For flat video, CSV schema 5 uses `motion_score_px`. Panorama schema 6 uses
`parallax_deg`. Six-view exports have one row per image, with the same
`keyframe_index` for all views at a given timestamp.

If saving an image fails, Frame Extractor attempts to write both reports.
The CSV keeps the original indices of images saved successfully. Gaps are
possible. The summary counts only complete keyframes and lists partial
six-view sets separately. Check that all six views exist before using a rig.

MP4 plays the selected frames at 30 fps. To find a frame in the exported
video, divide its `keyframe_index` in the CSV by 30 to get seconds.

## Command line

The CLI runs headless from a terminal, script or SSH session. Check your
installation with `--help`. For portable packages, start in the extracted folder.

| Installation | Show help |
| --- | --- |
| macOS (DMG or Homebrew) | `"/Applications/Frame Extractor.app/Contents/MacOS/frame-extractor" --help` |
| Windows ZIP (PowerShell) | `.\bin\frame-extractor.exe --help` |
| Ubuntu DEB | `frame-extractor --help` |
| Linux tar.gz | `./bin/frame-extractor --help` |

In the examples below, replace `frame-extractor` with the path above if needed.
Quote paths that contain spaces. To build just the CLI, set
`-DFRAME_EXTRACTOR_BUILD_GUI=OFF` when [configuring CMake](development.md).

### First extraction

Run one command per video. This saves JPEGs using the Medium adaptive settings.

```sh
frame-extractor "My video.mov" --output-dir frames
```

**Omit `--output-dir` for analysis only.** The CLI prints progress and timings
without saving images, video or reports.

### Examples

The CLI accepts **one range per run**. This example processes eight source
frames starting at frame 2 and saves frames 2, 5, 8 and 9 as PNGs. Frame 9
is included because it ends the range. To save just frame 2, use
`--start-frame 2 --max-frames 1`.

```sh
frame-extractor clip.mp4 --output-dir frames --start-frame 2 --max-frames 8 --frame-interval 3 --format png
```

Use `--format` to **choose SDR or HDR**. The first command converts HDR to
16-bit SDR TIFFs. The second preserves HDR.

```sh
frame-extractor hdr.mov --output-dir frames --format tiff --bit-depth 16
frame-extractor hdr.mov --output-dir frames --format tiff_hdr
```

**Add GPS and camera metadata** to JPEGs when available.

```sh
frame-extractor flight.mp4 --output-dir frames --embed-metadata
```

**Export six perspective views** from a stitched panorama.

```sh
frame-extractor panorama.mov --360 --six-views --fov 100 --output-dir frames
```

### Hardware decoding

Both interfaces try hardware decoding for 1080p and larger videos and fall
back to software when needed. To troubleshoot, set **Video decoding** to
**Software only** in the desktop app or add `--software-only` to one command.

```sh
frame-extractor clip.mp4 --output-dir frames --software-only
```

Check **Video decoder** in `summary.txt` to see what ran. The flag controls
input decoding only. The [environment override](development.md#checking-hardware-decoding)
`FRAME_EXTRACTOR_DISABLE_HWDEC=1` also works in both interfaces.

### Reusing settings

Pass a previous run's `config.yaml` or an [adaptive preset](../configs/profiles)
to `--config`. This example uses the High preset from the source tree.

```sh
frame-extractor clip.mp4 --config configs/profiles/high.yaml --output-dir frames
```

Release packages include `low.yaml`, `medium.yaml`, `high.yaml` and
`ultra_high.yaml`. Use the path to the preset in your installation.

- macOS — `"/Applications/Frame Extractor.app/Contents/Resources/configs/high.yaml"`
- Windows ZIP and Linux tar.gz — `bin/configs/high.yaml`
- Ubuntu DEB — `/opt/frame-extractor/bin/configs/high.yaml`

Command-line options override the corresponding YAML settings. Check
`output.embed_metadata` before sharing images from a saved configuration.
Specify the output directory, frame range, fixed interval and decoding
preference separately for each run.

### Options

| Option | Effect |
| --- | --- |
| `--output-dir PATH` | Save results in a new folder under PATH. |
| `--config PATH` | Load a YAML file. Defaults to Medium with JPEG output. |
| `--format FORMAT` | Choose a [format and dynamic range](#formats-and-colour). |
| `--bit-depth DEPTH` | Set PNG or TIFF precision to `auto` (default), `8` or `16`. |
| `--embed-metadata` | Include available GPS and camera metadata in stills. |
| `--360` | Use spherical parallax for adaptive selection on stitched 2:1 panoramas. Requires still output. |
| `--six-views` | With `--360`, export six square perspective images per keyframe. |
| `--fov N` | Set the shared field of view for `--six-views`, 90° to 120° (default 100°). |
| `--stabilize` | With `--360`, visually align exports to the first frame of each region. |
| `--software-only` | Disable hardware video decoding for this run. |
| `--frame-interval N` | Select every Nth frame starting with the first processed frame. |
| `--start-frame N` | Start at source frame N. The first frame is `0`. |
| `--max-frames N` | Process up to N source frames. The number saved depends on selection. |
| `--duration-frames N` | Alias for `--max-frames`. |
| `-h`, `--help` | Show supported options. |
| `--version` | Print the installed version. |

For SDR PNG and TIFF, `auto` uses 16 bits for sources above 8 bits and 8
otherwise. Use `--bit-depth 8` to match the desktop SDR default. HDR stills
require `auto` or `16`. Omit `--bit-depth` for MP4.

For scripts, the CLI prints the run directory to standard output and progress,
timings and warnings to standard error. Exit codes are `0` for success, `2`
for an error and `130` for cancellation with Ctrl+C.
