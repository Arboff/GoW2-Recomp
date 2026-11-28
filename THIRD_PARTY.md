# Third-party software

This project is licensed under GPL-3.0 (see [LICENSE](LICENSE)). It builds on the software below. The build
downloads the libraries from their own repositories onto your PC; the release package contains only
ps2recomp's source (with our changes) besides our own files.

| Component | Used for | License |
|-----------|----------|---------|
| [ps2recomp](https://github.com/ran-j/ps2recomp) (included, with `patches/ps2recomp`) | Recompiler, PS2 runtime, IOP | GPL-3.0 |
| [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) | GPU renderer | LGPL-3.0+ |
| [Granite](https://github.com/Themaister/Granite) | paraLLEl-GS's Vulkan backend | MIT |
| [volk](https://github.com/zeux/volk) | Vulkan loader | MIT |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | Vulkan API headers | Apache-2.0 / MIT |
| [raylib](https://github.com/raysan5/raylib) | Window, drawing, audio output | zlib |
| [SDL3](https://github.com/libsdl-org/SDL) | Controllers | zlib |
| [FFmpeg](https://ffmpeg.org) ([prebuilt LGPL shared build](https://github.com/System233/ffmpeg-msvc-prebuilt)) | Video decoding | LGPL-2.1+ |
| [fmt](https://github.com/fmtlib/fmt) | Recompiler | MIT |
| [toml11](https://github.com/ToruNiina/toml11) | Recompiler config | MIT |
| [ELFIO](https://github.com/serge1/ELFIO) | Reading the game executable | MIT |
| [libdwarf](https://github.com/davea42/libdwarf-code) | Recompiler | LGPL-2.1 |
| [rabbitizer](https://github.com/Decompollaborate/rabbitizer) | MIPS decoding | MIT |
| [nlohmann/json](https://github.com/nlohmann/json) | ps2recomp tools | MIT |

The launcher's background picture and icon (`launcher/background.jpg`, `launcher/GoW2Launcher.ico`) are God of War II
artwork, © Sony Interactive Entertainment, taken from a fan wallpaper site (Wallpaper Abyss, image 82742). They are
not covered by this project's license.

AMD FidelityFX Super Resolution 1.0 (EASU and RCAS, MIT) is implemented in `port/src/video.cpp`.
