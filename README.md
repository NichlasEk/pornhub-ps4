# Pornhub PS4

Native C++17 homebrew Pornhub client for **PlayStation 4** (jailbroken / GoldHEN) built with PacBrew OpenOrbis, SDL2 (Piglet OpenGL ES 2.0), libcurl + mbedTLS, and FFmpeg — plus a native **Linux desktop** build target for fast local development.

## Features

- **6-Core PS4 Jaguar Pipeline** (`scePthreadSetaffinity`):
  - **Core 0**: 60 Hz VSync UI + Piglet OpenGL ES 2.0 GPU rendering + VSync-locked video frame presenter
  - **Core 1**: Persistent Keep-Alive HTTPS/mbedTLS HLS streaming into a 4 MB ring buffer
  - **Core 2**: MPEG-TS / fMP4 demuxer (`av_read_frame`) feeding separate video & audio packet queues
  - **Core 3**: Dedicated AAC audio decoder + Swr resampler + volume control
  - **Core 4**: Dedicated H.264 video decoder feeding an 8-frame YUV420P lookahead buffer (smooth **720p** default on PS4!)
  - **Core 5**: Keep-Alive background thumbnail workers (automatically paused during playback)
- **Full HLS Support**: Handles both MPEG-TS (`.ts`) and fMP4 (`#EXT-X-MAP` + `.m4s`) CDN streams seamlessly
- **Browse & Discover**: Popular, Latest, Top Rated, and 22 Categories with 4-column thumbnail grid and pagination
- **Built-in Search**: DualShock 4 + Keyboard On-Screen Keyboard (OSK)
- **Responsive Playback Controls**: Debounced visual scrubber with sub-segment seeking, quality switching (`1080p` / `720p` / `480p` / `240p`), volume control, and instant prev/next video
- **VR Video Player (180° SBS, 180° Top-Bottom & 360°)**:
  - GPU-accelerated spherical projection via `SDL_RenderGeometry` (no extra CPU copy)
  - **2D Magic-Window Pan Mode**: Watch VR videos on a regular TV/monitor and look around smoothly with the **Right Stick**, **DualShock 4 Gyroscope**, or **Mouse Drag**
  - **PSVR Stereo Output Mode (Experimental)**: Dual 960×1080 side-by-side stereo viewports with PSVR1 radial barrel distortion, IPD offset, and lens vignette (`param.sfo` PSVR-supported hybrid flag enabled; native `libSceHmd` head-tracking coming soon!)
  - Auto-detects VR videos from the VR category or video metadata
- **Favorites & Watch History**: Saved locally in `/data/pornhub_ps4/` on PS4 (`./data/` on Linux)

## Installation (PS4)

1. Download `IV0001-PHUB00002_00-PHUB000020100000.pkg` from the [Releases](https://github.com/NichlasEk/pornhub-ps4/releases) page.
2. Copy the `.pkg` to a USB drive or upload to `/data/pkg/` via GoldHEN FTP (port `2121`).
3. Install via **GoldHEN → Debug Settings → Package Installer**.

## Controls

| Action | DualShock 4 | Keyboard |
|---|---|---|
| Navigate | D-Pad / Left Stick | Arrow Keys / WASD |
| Select / Play / Pause | Cross (X) | Enter / Space |
| Back / Exit Player | Circle (O) | Esc / Backspace |
| Toggle Favorite | Square | F |
| Search (Grid) / Switch Quality (Player) | Triangle | S (Grid) / Q (Player) |
| Switch Tabs (Grid) / Seek ±60s (Player) | L1 / R1 | Q/E or `[`/`]` or Tab |
| Prev / Next Page (Grid) / Prev / Next Video (Player) | L2 / R2 | PgUp / PgDn |
| Seek ±15s (Player) | Left / Right | Left / Right |
| Volume (Player) | Up / Down | Up / Down |
| Cycle VR Mode (Flat / 180° SBS / 180° TB / 360° / PSVR Stereo) | R3 (Right Stick Click) | V |
| Look Around in VR Mode | Right Stick | Left-Click Drag / I, J, K, L |
| Recenter VR View | L3 (Left Stick Click) | R |
| Toggle DualShock 4 Gyro Look (VR Mode) | Touchpad Click | G |
| Adjust VR Field of View (FOV) | — | Mouse Wheel / `+` / `-` |

## Building from Source

### PS4 (`.pkg` via PacBrew OpenOrbis)
Requires [PacBrew OpenOrbis](https://github.com/PacBrew/pacbrew-packages) installed at `/opt/pacbrew/ps4/openorbis` (or override `OPENORBIS=/path/to/openorbis`).
```bash
make ps4
# Build and upload directly to your PS4 via GoldHEN FTP (port 2121):
make deploy PS4_IP=<your-ps4-ip>
```

### Linux (local test build)
Requires `sdl2`, `SDL2_image`, `SDL2_ttf`, `libcurl`, and `ffmpeg` (`libavformat`, `libavcodec`, `libswscale`, `libswresample`, `libavutil`).
```bash
make linux
make run
```

## License

MIT — see [LICENSE](LICENSE).
