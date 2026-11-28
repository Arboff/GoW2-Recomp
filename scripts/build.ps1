<#
.SYNOPSIS
  One-shot build: your ISO -> verified boot files -> recompiled C++ -> GoW2Recomp.exe

.EXAMPLE
  ./scripts/build.ps1 -Iso "D:\Games\God of War II.iso"

.NOTES
  Needs Visual Studio 2022 or its Build Tools (C++ workload with "C++ CMake tools for Windows") and Git.
  Works from a git clone or from a release package. Everything game-derived is made on this machine from your
  own disc. The first run downloads libraries from GitHub (and, for the GPU renderer, paraLLEl-GS) and takes
  15-40 minutes; later runs only rebuild what changed. GoW2Launcher.exe runs this script for you.
#>
param(
    [string]$Iso,                         # needed on first run, or to change disc location
    [string]$InstallDir = "$PSScriptRoot\..\install",
    # RelWithDebInfo is what the project is tested with. Release adds link-time optimization, which needs
    # much more memory and is untested.
    [ValidateSet("RelWithDebInfo", "Release", "Debug")]
    [string]$Config = "RelWithDebInfo",
    [switch]$NoGpu,                       # leave out the GPU renderer (software rendering is very slow)
    [switch]$ForceRecompile,              # regenerate the C++ even if nothing changed
    [string[]]$CMakeArgs = @()            # extra arguments for every CMake configure
)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path "$PSScriptRoot\..").Path
New-Item -ItemType Directory -Force $InstallDir | Out-Null
$InstallDir = (Resolve-Path $InstallDir).Path
$Ps2Recomp = Join-Path $Root "external\ps2recomp"
$TotalSteps = 6
$script:StepNumber = 0

# The launcher shows these lines as its progress.
function Step($msg) {
    $script:StepNumber++
    Write-Host "`n==> [$($script:StepNumber)/$TotalSteps] $msg" -ForegroundColor Cyan
}

# Runs a program and stops the script if it fails. Programs write progress to stderr, which Windows
# PowerShell 5.1 would otherwise treat as a script error.
function Invoke-Checked {
    param([string]$Exe, [string[]]$Arguments)
    $ErrorActionPreference = "Continue"
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}

function Test-Succeeds {
    param([string]$Exe, [string[]]$Arguments)
    $ErrorActionPreference = "Continue"
    & $Exe @Arguments *> $null
    return $LASTEXITCODE -eq 0
}

# --- Tools: Git, the MSVC environment, CMake and Ninja -----------------------
Step "Checking build tools"
if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    throw "Git is not installed (https://git-scm.com/download/win)."
}
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = $null
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
    if (-not $vs) {
        throw "Visual Studio 2022 or Build Tools with 'Desktop development with C++' is not installed (https://aka.ms/vs/17/release/vs_BuildTools.exe)."
    }
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
    }
}
foreach ($tool in "cmake", "ninja") {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "$tool not found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'."
    }
}

# --- Sources: ps2recomp with our changes, and the GPU renderer ----------------
Step "Preparing sources"
if (Test-Path (Join-Path $Ps2Recomp ".patched")) {
    Write-Host "  ps2recomp: included in this package, already patched"
} else {
    Invoke-Checked git @("-C", $Root, "submodule", "update", "--init", "--recursive")
    foreach ($patch in Get-ChildItem (Join-Path $Root "patches\ps2recomp") -Filter *.patch | Sort-Object Name) {
        if (Test-Succeeds git @("-C", $Ps2Recomp, "apply", "--check", "--reverse", $patch.FullName)) {
            Write-Host "  already applied: $($patch.Name)"
            continue
        }
        Invoke-Checked git @("-C", $Ps2Recomp, "apply", "--whitespace=nowarn", $patch.FullName)
        Write-Host "  applied: $($patch.Name)"
    }
}

$Pgs = Join-Path $Root "build\third_party\parallel-gs"
if (-not $NoGpu) {
    # Pinned versions (see tools/pgs_probe/README.md). paraLLEl-GS is LGPL-3.0+, Granite MIT.
    $pinned = @(
        @("", "https://github.com/Arntzen-Software/parallel-gs.git", "3a66c1976170cbc2cb53a3593fabbc7c4b2ccfbd"),
        @("Granite", "https://github.com/Themaister/Granite.git", "16e7395f6a4858c1783dbf6f521f90b9d5f82ac5"),
        @("Granite\third_party\volk", "https://github.com/zeux/volk.git", "47cddf7ed97b94118a08aacb548a411188e016cc"),
        @("Granite\third_party\khronos\vulkan-headers", "https://github.com/KhronosGroup/Vulkan-Headers.git", "11d6898377797e07dbd543aaaa367e4465074597")
    )
    foreach ($repo in $pinned) {
        $dir = if ($repo[0]) { Join-Path $Pgs $repo[0] } else { $Pgs }
        $marker = Join-Path $dir ".fetched-$($repo[2])"
        if (Test-Path $marker) { continue }
        if ((Test-Path (Join-Path $dir ".git")) -and
            (Test-Succeeds git @("-C", $dir, "cat-file", "-e", "$($repo[2])^{commit}"))) {
            New-Item -ItemType File $marker | Out-Null
            continue
        }
        Write-Host "  downloading $($repo[1])"
        New-Item -ItemType Directory -Force $dir | Out-Null
        if (-not (Test-Path (Join-Path $dir ".git"))) {
            Invoke-Checked git @("init", "-q", $dir)
            Invoke-Checked git @("-C", $dir, "remote", "add", "origin", $repo[1])
        }
        Invoke-Checked git @("-C", $dir, "fetch", "-q", "--depth", "1", "origin", $repo[2])
        Invoke-Checked git @("-C", $dir, "checkout", "-q", "FETCH_HEAD")
        New-Item -ItemType File $marker | Out-Null
    }
}

# --- Tools: setup + recompiler ------------------------------------------------
Step "Building the setup tool and the recompiler"
$ToolsBuild = Join-Path $Root "build\tools"
Invoke-Checked cmake (@("-S", $Root, "-B", $ToolsBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release") + $CMakeArgs)
Invoke-Checked cmake @("--build", $ToolsBuild, "--target", "gow2-setup")
$RecompBuild = Join-Path $Root "build\ps2recomp-tools"
Invoke-Checked cmake (@("-S", $Ps2Recomp, "-B", $RecompBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
    "-DPS2X_BUILD_RUNTIME=OFF", "-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_STUDIO=OFF") + $CMakeArgs)
Invoke-Checked cmake @("--build", $RecompBuild, "--target", "ps2_recomp")

# --- Install from the user's ISO ---------------------------------------------
Step "Checking your disc and extracting its boot files"
$Ini = Join-Path $InstallDir "gow2recomp.ini"
if ($Iso) {
    Invoke-Checked (Join-Path $ToolsBuild "gow2-setup.exe") @($Iso, "--out", $InstallDir)
} elseif (-not (Test-Path $Ini)) {
    throw "First run: pass -Iso <path to your God of War II ISO>"
} else {
    Write-Host "  using the files extracted earlier"
}

# --- Static recompilation -----------------------------------------------------
Step "Recompiling the game code (MIPS R5900 -> C++)"
$Toml = Get-ChildItem (Join-Path $InstallDir "recomp") -Filter "gow2_*.toml" -ErrorAction SilentlyContinue |
    Select-Object -First 1
if (-not $Toml) { throw "No recompiler config in $InstallDir\recomp. Run again with -Iso." }
$Generated = Join-Path $InstallDir "generated"
$Recompiler = Join-Path $RecompBuild "ps2xRecomp\ps2_recomp.exe"
# Regenerate only when the config or our changes to the recompiler differ (regenerating means a full rebuild).
$stampInput = (Get-FileHash $Toml.FullName).Hash
foreach ($patch in Get-ChildItem (Join-Path $Root "patches\ps2recomp") -Filter *.patch | Sort-Object Name) {
    $stampInput += (Get-FileHash $patch.FullName).Hash
}
$StampFile = Join-Path $InstallDir "recomp\generated.stamp"
$upToDate = (Test-Path $StampFile) -and ((Get-Content $StampFile -Raw).Trim() -eq $stampInput) -and
    (Test-Path (Join-Path $Generated "register_functions.cpp"))
if ($upToDate -and -not $ForceRecompile) {
    Write-Host "  unchanged since the last build"
} else {
    if (Test-Path $StampFile) { Remove-Item $StampFile }
    if (Test-Path $Generated) { Remove-Item -Recurse -Force $Generated }
    Invoke-Checked $Recompiler @($Toml.FullName) |
        Select-String -Pattern "Functions |Warnings|Recompilation" | ForEach-Object { Write-Host "  $_" }
    Set-Content -Path $StampFile -Value $stampInput
}

# --- Game ---------------------------------------------------------------------
Step "Building the game (the first time takes 10-30 minutes)"
$GameBuild = Join-Path $Root "build\game-$($Config.ToLower())"
$gpu = if ($NoGpu) { "OFF" } else { "ON" }
Invoke-Checked cmake (@("-S", $Root, "-B", $GameBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=$Config",
    "-DGOW2_BUILD_GAME=ON", "-DGOW2_GENERATED_DIR=$($Generated -replace '\\', '/')", "-DGOW2_PARALLEL_GS=$gpu",
    "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=/O2 /Ob2 /DNDEBUG", "-DCMAKE_C_FLAGS_RELWITHDEBINFO=/O2 /Ob2 /DNDEBUG",
    "-DCMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO=/INCREMENTAL:NO /OPT:NOREF") + $CMakeArgs)
Invoke-Checked cmake @("--build", $GameBuild, "--target", "GoW2Recomp")

$exeDir = Join-Path $GameBuild "port"
Copy-Item (Join-Path $exeDir "GoW2Recomp.exe") $InstallDir -Force
Get-ChildItem $exeDir -Filter *.dll | Copy-Item -Destination $InstallDir -Force

Write-Host "`n==> Done" -ForegroundColor Green
Write-Host "  Game: $InstallDir\GoW2Recomp.exe"
Write-Host "  Settings: $Ini"
