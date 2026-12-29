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
- **PNG** and **TIFF** save lossless images.
- **MP4** combines the selected frames into one silent 30 fps video.

The app defaults to **8-bit SDR**. For higher bit depths or HDR, check
**Colour mode**.

Each run saves your images or video in `keyframes/` and the original frame
timestamps in `keyframes.csv`.

**Embed GPS and camera metadata** adds the camera model, capture time and
available GPS coordinates to stills. GPS can come from DJI or GoPro footage
or a matching DJI `.SRT` file. This is off by default to keep locations private.

## Command-line interface

The first example uses adaptive selection. The second saves every seventh
frame as a PNG. Add `--embed-metadata` to include GPS and camera metadata.

```sh
./build/release/frame-extractor input.mov --output-dir output
./build/release/frame-extractor input.mov --output-dir output --frame-interval 7 --format png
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
