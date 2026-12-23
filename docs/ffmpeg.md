# FFmpeg and LGPL distribution

Lyren uses FFmpeg `libavformat` to demux fragmented MP4 audio such as Bilibili DASH. Its custom AVIO callbacks read from the existing `Spool`, so packet data remains range-backed and can be read as playback progresses. The existing AAC decoder and CENC handling remain in use for decoded packets and regular MP4 files. Lyren does not invoke the FFmpeg command-line program.

## Build dependencies

CMake requires the `libavformat`, `libavcodec` and `libavutil` pkg-config modules. The matching development headers and shared libraries are needed when building. FFmpeg's headers and runtime libraries must have compatible ABI versions.

On Arch Linux, install the `ffmpeg` package alongside the other dependencies in [development.md](development.md). Other distributions should install the development packages that provide those three pkg-config modules.

## LGPL distribution

FFmpeg can be distributed under LGPL terms when the selected build contains no GPL or nonfree components. For Lyren packages that bundle FFmpeg, use shared libraries built with GPL and nonfree components disabled, and enable only the required MP4 demuxer and dependencies. Keep the FFmpeg license text, the exact build configuration, and the corresponding source available with the package. The source and shared-library versions must match the packaged binaries.

Do not assume that every system FFmpeg build is LGPL-only. Check the actual build configuration before bundling its libraries. A package that relies on FFmpeg libraries supplied by the operating system should follow that distribution's dependency and license metadata instead of copying those libraries into the Lyren package.

For FFmpeg's licensing details, see [FFmpeg Legal](https://ffmpeg.org/legal.html). The linked [NeriPlayer FFmpeg guide](https://github.com/cwuom/NeriPlayer-Desktop/blob/main/src-tauri/crates/neri-playback/native/ffmpeg/README.md) describes a minimal shared-library build and the materials it keeps for LGPL distribution.
