# Frame Extractor

**Adaptive video frame extraction for Structure from Motion, Gaussian Splatting,
photogrammetry, and related 3D reconstruction workflows.**

Frame Extractor selects frames based on camera motion or a fixed interval.
Save them as images for COLMAP and similar tools, or combine them into a video.
All processing runs locally.

![Frame Extractor desktop application showing adaptive extraction and selected keyframes](images/screenshot.png)

## Download

Choose the DMG for Apple Silicon, ZIP for Windows x64, or DEB or tar.gz
for Ubuntu 24.04 x64 on [GitHub Releases](https://github.com/morishuz/adaptive-frame-extractor/releases).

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
reuses the file. With MP4 selected, manual captures use the corresponding PNG mode.

### Video decoding

**Automatic** tries hardware decoding for videos with at least as many pixels as
1920×1080. Choose **Software only** if you encounter driver problems or want
consistent decoding across machines. The app remembers this setting for previews,
manual captures and extraction. It does not change the MP4 encoder.

On Linux with NVIDIA hardware, adaptive extraction can also resize frames on
the GPU for motion analysis. Check **CUDA scaled frames** in `summary.txt`.
If GPU scaling is unavailable, CPU resizing takes over automatically.
Set `FRAME_EXTRACTOR_DISABLE_GPU_SCALE=1` to keep NVDEC and skip GPU resizing.

Hardware and software may select slightly different frames in adaptive mode.
Check **Video decoder** in `summary.txt` to see what ran. Set
`FRAME_EXTRACTOR_DISABLE_HWDEC=1` to force software in the CLI or GUI.

## Output

The app detects HDR by the HLG or PQ transfer function. It uses the original
luma for motion analysis and shows an SDR preview even when exporting HDR.

| Format | Output | Handling of HDR sources |
| --- | --- | --- |
| JPEG | 8-bit stills | Hable to BT.709 SDR |
| PNG / TIFF | 8-bit or 16-bit RGB stills | Hable to BT.709 SDR |
| PNG / TIFF with 16-bit HDR | 16-bit RGB stills | Original transfer and primaries |
| MP4 | 8-bit video | Hable to BT.709 SDR |
| MP4 with 10-bit HDR | 10-bit video | Original transfer and primaries, without tone mapping |

Changing the format in the desktop app resets output to **8-bit SDR**.
The app remembers your choice for each video. When only one output is available,
the sidebar shows it directly. For high-precision sources, PNG and lossless LZW
TIFF offer **16-bit SDR**. HLG and PQ sources also offer **16-bit HDR** for
stills or **10-bit HDR** for MP4. Both SDR options tone map HDR footage.
The **Extract** button follows the same choice, using 16-bit HDR PNG for HDR MP4.

Only HLG and PQ sources offer HDR export. HDR display requires a viewer that
understands the PNG cICP chunk or the TIFF ICC profile and its cICP tag.
Some viewers display HDR TIFFs as SDR. Compatible iPhone Dolby Vision footage retains its HLG
base layer without dynamic Dolby Vision metadata.

Each run saves `config.yaml`, `summary.txt`, `keyframes.csv` and a `keyframes/`
folder. Images can be grouped by region. MP4 combines all regions into one
silent 30 fps video. The CSV keeps source timestamps. Divide `keyframe_index`
by 30 for playback time in seconds.

## Command-line interface

Choose `jpg`, `png`, `png_hdr`, `tiff`, `tiff_hdr`, `mp4` or `mp4_hdr` with
`--format` or `output.image_format` in YAML. For PNG and TIFF, set
`--bit-depth` or `output.image_bit_depth` to `auto` (CLI default), `8` or `16`.
The CLI's `auto` uses 16 bits for sources above 8 bits. Choose `--bit-depth 8`
for the desktop default with `png` or `tiff`.

```sh
./build/release/frame-extractor input.mov --output-dir output --format tiff --bit-depth auto
./build/release/frame-extractor input.mov --output-dir output --frame-interval 7 --format png_hdr
./build/release/frame-extractor input.mov --output-dir output --config configs/profiles/ultra_high.yaml --format mp4
./build/release/frame-extractor --help
```

## Building from source

Frame Extractor uses C++20, CMake, FFmpeg, OpenCV, SDL3, Dear ImGui, yaml-cpp,
and Catch2.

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
