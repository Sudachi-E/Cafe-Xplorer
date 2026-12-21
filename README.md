# Café-Xplorer

A multi-purpose file manager for the Nintendo Wii U.

## Features

### File Management
- Browse full Wii U filesystem
- Browse, read and write to Fat32/exFat/NTFS drives
- Navigate with D-Pad
- View file information (name, size, type)
- Create new files and folders
- Copy/Paste/Move/Rename/Delete files/folders
- Select multiple files for file operations
- Side panel menu for quick access to operations

### Archive Support
- Extract ZIP and RAR archives through the context menu
- Compress a file or folder into a ZIP archive through the context menu
- Open ZIP and RAR archives to browse their contents
- Open text, image, PDF, audio, and video files directly from the archive viewer
- Extract a single file or folder from the archive viewer

### Text Editor
- View and edit text files (.txt, .json, .log, .ini, .cfg, .xml, .md)
- Insert and delete lines
- View and edit modes
- Save dialog on close when modified (Save, Save As, or Discard)

### Image Viewer
- View PNG/JPG/JPEG images
- Zoom in/out controls
- Pan when zoomed
- Reset zoom and position

### GIF Viewer
- View animated GIFs
- Play/Pause toggle
- Zoom in/out (right stick)
- Pan with left stick
- Reset zoom and position

### PDF Viewer
- View PDF documents
- Page navigation (L/R)
- Zoom in/out (right stick)
- Pan when zoomed (left stick)
- Rotate pages (ZL/ZR or 1/2)
- Reset zoom

### Video Player
- Supports up to 1080p60
- Play MP4, AVI, MKV, and MOV video files
- Playback controls (Play/Pause/Seek)
- Seek forward/backward (10 seconds)
- Progress bar with time display

### Audio Player
- Play MP3, WAV, OGG, and FLAC audio files
- Playback controls (Play/Pause)
- Seek forward/backward (10 seconds)
- Progress bar with time display

### Background Music
- Drop a file named `backgroundmusic.mp3` into `sd:/wiiu/apps/Cafe-Xplorer/`

## Screenshots

### File Browser
![File Browser](Screenshots/Screenshot_1.jpg)

### Context Menu
![Context Menu](Screenshots/Screenshot_2.jpg)

### Text Editor
![Text Editor](Screenshots/Screenshot_3.jpg)
![Audio Player](Screenshots/Screenshot_7.jpg)

### Image Viewer
![Text Editor with Keyboard](Screenshots/Screenshot_4.jpg)

### Video Player
![Image Viewer](Screenshots/Screenshot_5.jpg)

### Music Player
![Video Player](Screenshots/Screenshot_6.jpg)

## Requirements
- devkitPro toolchain with `DEVKITPRO` environment variable set
- Libraries:
  - [wut](https://github.com/devkitPro/wut)
  - [wiiu-sdl2](https://github.com/yawut/SDL) (wiiu-sdl2_ttf, wiiu-sdl2_image)
  - [FFmpeg](https://github.com/GaryOderNichts/FFmpeg-wiiu) (libavformat, libavcodec, libavutil, libswscale, libswresample)
  - [libmocha](https://github.com/wiiu-env/libmocha)

## Build

Run `make` from PowerShell or a bash shell. `DEVKITPRO` must be set.

The first build runs `tools/build-deps.sh`. It downloads the FFmpeg and SDL2
sources and applies the patches in `tools/patches/`. It installs the libraries
into `deps/install`. The build uses
the libraries before the devkitPro libraries.

To build one library only, run `tools/build-deps.sh ffmpeg` or
`tools/build-deps.sh sdl2` in devkitPro's bash.

## Installation
Copy `Café-Xplorer.wuhb` or `.rpx` to `sd:/wiiu/apps/`


## Credits

- [@GaryOderNichts](https://github.com/GaryOderNichts) for [FFmpeg-wiiu](https://github.com/GaryOderNichts/FFmpeg-wiiu) config
- [@WiiUIdent](https://github.com/GaryOderNichts/WiiUIdent) UI used as the framework
- [@FFmpeg](https://github.com/FFmpeg/FFmpeg) for audio/video
- UI/Name design inspired by [N-Xplorer](https://github.com/CompSciOrBust/N-Xplorer) by [@CompSciOrBust](https://github.com/CompSciOrBust)
- [@wiiu-env](https://github.com/wiiu-env) for [libmocha](https://github.com/wiiu-env/libmocha) filesystem access
- [@wiiu-env](https://github.com/wiiu-env) for [librpxloader](https://github.com/wiiu-env/librpxloader) for loading .rpx and .wuhb files
- [@hito16](https://github.com/hito16) for [mupdf-devkitppc](https://github.com/hito16/mupdf-devkitppc) for viewing PDFs
- [@wiiu-env](https://github.com/wiiu-env) for [libntfs](https://github.com/wiiu-env/libntfs) for NTFS support
- [RARLab](https://www.rarlab.com) for [UnRAR](https://www.rarlab.com/rar_add.htm) for reading RAR archives
- [zlib](https://zlib.net) by Jean-loup Gailly and Mark Adler for ZIP compression and decompression
- [hb-appstore](https://github.com/fortheusers/hb-appstore)
- [CoffeeFlix](https://github.com/Roastedd/CoffeeFlix) by [@Roastedd](https://github.com/Roastedd) for patched SDL2 / FFmpeg build
- Everyone whos contributed to [wiiubrew](https://wiiubrew.org/wiki/Main_Page) which helped with researching