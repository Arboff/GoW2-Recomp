# GPU renderer: paraLLEl-GS

The optional GPU renderer emulates the PS2's Graphics Synthesizer in Vulkan compute with
[paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs) (LGPL-3.0+), which uses
[Granite](https://github.com/Themaister/Granite) (MIT), [volk](https://github.com/zeux/volk) and
[Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers). They are not part of this repository: fetch
them into `build/third_party/parallel-gs` (git-ignored). The versions below are the ones tested here; the
paraLLEl-GS one is also what [ps2recomp's draft GPU pull request](https://github.com/ran-j/PS2Recomp/pull/285)
pins. A standalone build needs only these four (about 65 MB).

```powershell
$pgs = "build/third_party/parallel-gs"
function Get-Pinned($dir, $url, $commit) {
    git init -q $dir
    git -C $dir remote add origin $url
    git -C $dir fetch -q --depth 1 origin $commit
    git -C $dir checkout -q FETCH_HEAD
}
Get-Pinned $pgs https://github.com/Arntzen-Software/parallel-gs.git 3a66c1976170cbc2cb53a3593fabbc7c4b2ccfbd
Get-Pinned $pgs/Granite https://github.com/Themaister/Granite.git 16e7395f6a4858c1783dbf6f521f90b9d5f82ac5
Get-Pinned $pgs/Granite/third_party/volk https://github.com/zeux/volk.git 47cddf7ed97b94118a08aacb548a411188e016cc
Get-Pinned $pgs/Granite/third_party/khronos/vulkan-headers https://github.com/KhronosGroup/Vulkan-Headers.git 11d6898377797e07dbd543aaaa367e4465074597
```

## Check the GPU

`pgs_probe` starts paraLLEl-GS, draws a square with GIF packets, checks it in PS2 video memory, and times
scanout plus copy back to the CPU. From a Visual Studio x64 prompt:

```powershell
cmake -S tools/pgs_probe -B build/pgs_probe -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/pgs_probe --target pgs_probe
build/pgs_probe/pgs_probe.exe
```

On an RTX 5070 Ti (driver 621.40) all checks pass, with 1.44 ms per frame for the test scene.

## Use it in the game

Configure the game with `-DGOW2_PARALLEL_GS=ON` (`-DGOW2_PGS_DIR=<dir>` for another location), then set
`renderer = gpu` under `[video]` in `gow2recomp.ini`, or `GOW2_RENDERER=gpu`. The F3 monitor shows which
renderer is in use. If the GPU can't run it, the game says why and uses the software renderer.
