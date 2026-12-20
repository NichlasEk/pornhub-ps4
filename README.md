# Pornhub PS4

Native C++17 homebrew Pornhub client for PlayStation 4 (PacBrew OpenOrbis) with a Linux desktop build target for fast local testing.

## Features

- **Browse Feeds**: Popular, Latest, Top Rated, and 22 Categories with 4-column thumbnail grid and pagination
- **Search**: Built-in DualShock 4 / Keyboard On-Screen Keyboard (OSK)
- **Direct HLS Video Playback**: Custom `libcurl` + `mbedtls` HLS segment fetcher with background prefetching + FFmpeg (`libavformat`/`libavcodec`/`libswscale`/`libswresample`) + SDL2 YUV/Audio rendering
- **Quality Switching & Seeking**: Switch between available HLS qualities (`1080p`/`720p`/`480p`/`240p`) on the fly, seek ±15s / ±60s
- **Favorites & Watch History**: Persisted locally (`/data/pornhub_ps4/` on PS4, `./data/` on Linux)

## Building

### Linux (local test build)
```bash
make linux
make run
```

### PS4 (`.pkg` via PacBrew OpenOrbis)
Requires PacBrew OpenOrbis installed at `/opt/pacbrew/ps4/openorbis` (or override `OPENORBIS=/path/to/openorbis`).
```bash
make ps4
# Build and upload directly to your PS4 via GoldHEN FTP (port 2121):
make deploy PS4_IP=192.168.32.242
```
Outputs `IV0001-PHUB00002_00-PHUB000020100000.pkg` ready to install via GoldHEN Package Installer.

### Both targets
```bash
make all
```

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
