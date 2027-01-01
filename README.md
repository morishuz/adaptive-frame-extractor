# Frame Extractor

**Adaptive video frame extraction for Structure from Motion, Gaussian Splatting,
photogrammetry, and related 3D reconstruction workflows.**

Frame Extractor selects frames based on camera motion or a fixed interval.
Save them as images for COLMAP and similar tools, or combine them into a video.
All processing runs locally.

![Frame Extractor desktop application showing adaptive extraction and selected keyframes](images/screenshot.png)

## Download the 360° preview

[Frame Extractor v0.6.0-rc.1](https://github.com/morishuz/adaptive-frame-extractor/releases/tag/v0.6.0-rc.1)
is a prerelease for testing [360° panorama extraction](#360-batch-extraction).
Download a prebuilt package for your platform.

| Platform | Download |
| --- | --- |
| macOS 14+ · Apple Silicon | [Signed and notarized DMG](https://github.com/morishuz/adaptive-frame-extractor/releases/download/v0.6.0-rc.1/Frame-Extractor-0.6.0-macOS-arm64.dmg) |
| Windows x64 | [ZIP](https://github.com/morishuz/adaptive-frame-extractor/releases/download/v0.6.0-rc.1/frame-extractor-0.6.0-win64.zip) |
| Ubuntu 24.04 x64 | [DEB installer](https://github.com/morishuz/adaptive-frame-extractor/releases/download/v0.6.0-rc.1/frame-extractor_0.6.0_amd64.deb) · [Portable tar.gz](https://github.com/morishuz/adaptive-frame-extractor/releases/download/v0.6.0-rc.1/frame-extractor-0.6.0-Linux-x86_64.tar.gz) |

[Latest stable release](https://github.com/morishuz/adaptive-frame-extractor/releases/latest) · [Installation](docs/installation.md) · [User guide](docs/usage.md) · [Changelog](CHANGELOG.md)

## Using Frame Extractor

1. Drag a video into the app.
2. Choose an output folder.
3. Select an adaptive preset or **Fixed interval**.
4. Optionally mark one or more regions on the timeline.
5. Choose JPEG, PNG, TIFF or MP4.
6. Click **Start extraction**.

Higher adaptive presets select more frames as the camera moves. With
**Fixed interval**, enter `7` to select every seventh frame or `1` for every frame.
Each region includes its first and last frame.

To save a single frame, move the playhead to it and click **Extract**.
You'll find it in `manual_frames/`.

## Output

- **JPEG** keeps file sizes small.
- **PNG** and **TIFF** save lossless images. TIFF uses LZW compression for
  8-bit SDR and 16-bit HDR. For 16-bit SDR it saves uncompressed RGB for speed
  (about 169 MiB per 7680 × 3840 frame). Choose PNG to save disk space.
- **MP4** combines the selected frames into one silent 30 fps video.

The app defaults to **8-bit SDR**. For higher bit depths or HDR, check
**Colour mode**.

Each run saves your images or video in `keyframes/` and the original frame
timestamps in `keyframes.csv`.

**Embed GPS and camera metadata** adds the camera model, capture time and
available GPS coordinates to stills. GPS can come from DJI or GoPro footage
or a matching DJI `.SRT` file. This is off by default to keep locations private.

## 360° batch extraction

Export a **stitched, monoscopic 2:1 equirectangular video** from the camera app.
The RC1 download requires MP4. The current source also accepts MOV and other
containers when the bundled decoder supports the video codec.
Keep the full sphere. A reframed flat video, stereo pair or unstitched lens
recording won't work. The aspect ratio alone can't verify the projection.

Choose JPEG, PNG or TIFF. The desktop app checks **360 panorama input**
automatically for supported videos with equirectangular metadata. Your saved choice
takes priority. If the export stripped the tag, check the box manually.
The CLI still requires `--360`.
Adaptive selection fits rotation to DIS tracks on the sphere. Medium triggers
at 3 degrees of residual parallax. Moving objects and stitching errors can
also trigger frames. When the tracker loses visual detail it holds the last
orientation and pauses motion triggers. Rotation during a prolonged obstruction
may be lost. Fixed interval remains available.

- Panorama stills include GPano projection tags. GPS, capture time and camera
  model are opt-in and depend on what survived the video export.
- **Six perspective views** writes front, right, back, left, up and down folders
  under `keyframes/`. Each square is one quarter of the panorama width. A shared
  100° field of view provides 10° overlap along neighboring centerlines.
  Use `keyframes/` as the COLMAP image root and apply `rig_config.json` with
  the [rig configurator](https://colmap.github.io/rigs.html). Each group
  shares a camera center. The CSV has one row per image and scores in degrees.
- **Stabilize 360 exports** visually aligns each region to its first frame.
  It can drift and does not level the horizon. Leave it off for footage
  already stabilized by the camera app. Preview and manual single-frame
  capture still show the source. Manual panorama captures include GPano tags
  and use a separate `_360` filename suffix.

```sh
frame-extractor panorama.mp4 --360 --format tiff --output-dir output
frame-extractor panorama.mp4 --360 --six-views --fov 105 --stabilize --output-dir output
```

## Command-line interface

Frame Extractor runs headless from a terminal or script. See the
[command-line guide](docs/usage.md#command-line) for executable paths,
examples and options.

```sh
frame-extractor input.mov --output-dir output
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
