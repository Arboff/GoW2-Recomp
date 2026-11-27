<#
.SYNOPSIS
  One-shot build: ISO -> verified boot files -> recompiled C++ -> GoW2Recomp.exe

.EXAMPLE
  ./scripts/build.ps1 -Iso "D:\Games\God of War II.iso"

.NOTES
  Needs Visual Studio 2022 (or Build Tools) with the C++ workload, CMake 3.21+
  and Ninja. Everything is built and generated on this machine from your own
  disc; nothing from the game is downloaded or committed.
#>
param(
    [string]$Iso,                         # needed on first run, or to change disc location
    [string]$InstallDir = "$PSScriptRoot\..\install",
    [ValidateSet("Release", "RelWithDebInfo", "Debug")]
    [string]$Config = "Release",
    [switch]$SkipRecompile                # reuse existing generated C++
)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path "$PSScriptRoot\..").Path
New-Item -ItemType Directory -Force $InstallDir | Out-Null
$InstallDir = (Resolve-Path $InstallDir).Path
$Ps2Recomp = Join-Path $Root "external\ps2recomp"

function Step($msg) { Write-Host "`n==> $msg" -ForegroundColor Cyan }

function Invoke-Checked {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed with exit code $LASTEXITCODE" }
}

# --- MSVC environment ---------------------------------------------------------
function Import-VsEnv {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw "Visual Studio 2022 / Build Tools not found" }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "No Visual Studio install with the C++ x64 tools" }
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] }
    }
}
Import-VsEnv

# --- ps2recomp submodule + our host-hook patches ------------------------------
Step "Preparing ps2recomp"
Invoke-Checked git @("-C", $Root, "submodule", "update", "--init", "--recursive")
foreach ($patch in Get-ChildItem (Join-Path $Root "patches\ps2recomp") -Filter *.patch | Sort-Object Name) {
    git -C $Ps2Recomp apply --check --reverse $patch.FullName 2>$null
    if ($LASTEXITCODE -eq 0) { Write-Host "  already applied: $($patch.Name)"; continue }
    Invoke-Checked git @("-C", $Ps2Recomp, "apply", "--whitespace=nowarn", $patch.FullName)
    Write-Host "  applied: $($patch.Name)"
}

# --- Tools: installer + recompiler -------------------------------------------
Step "Building tools"
$ToolsBuild = Join-Path $Root "build\tools"
Invoke-Checked cmake @("-S", $Root, "-B", $ToolsBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release")
Invoke-Checked cmake @("--build", $ToolsBuild, "--target", "gow2-setup")
$RecompBuild = Join-Path $Root "build\ps2recomp-tools"
Invoke-Checked cmake @("-S", $Ps2Recomp, "-B", $RecompBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
    "-DPS2X_BUILD_RUNTIME=OFF", "-DPS2X_BUILD_TEST=OFF", "-DPS2X_BUILD_STUDIO=OFF")
Invoke-Checked cmake @("--build", $RecompBuild, "--target", "ps2_recomp")

# --- Install from the user's ISO ---------------------------------------------
$Ini = Join-Path $InstallDir "gow2recomp.ini"
if ($Iso) {
    Step "Verifying your disc and extracting boot files"
    Invoke-Checked (Join-Path $ToolsBuild "gow2-setup.exe") @($Iso, "--out", $InstallDir)
} elseif (-not (Test-Path $Ini)) {
    throw "First run: pass -Iso <path to your God of War II ISO>"
}

# --- Static recompilation -----------------------------------------------------
$Toml = Get-ChildItem (Join-Path $InstallDir "recomp") -Filter "gow2_*.toml" | Select-Object -First 1
$Generated = Join-Path $InstallDir "generated"
if (-not $SkipRecompile) {
    if (-not $Toml) { throw "No recompiler config in $InstallDir\recomp. Re-run with -Iso." }
    Step "Recompiling $($Toml.Name) (MIPS R5900 -> C++)"
    if (Test-Path $Generated) { Remove-Item -Recurse -Force $Generated }
    Invoke-Checked (Join-Path $RecompBuild "ps2xRecomp\ps2_recomp.exe") @($Toml.FullName) |
        Select-String -Pattern "Functions |Warnings|Recompilation" | ForEach-Object { Write-Host "  $_" }
}

# --- Game ---------------------------------------------------------------------
Step "Building GoW2Recomp.exe ($Config) - the first build takes a while"
$GameBuild = Join-Path $Root "build\game-$($Config.ToLower())"
Invoke-Checked cmake @("-S", $Root, "-B", $GameBuild, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=$Config",
    "-DGOW2_BUILD_GAME=ON", "-DGOW2_GENERATED_DIR=$Generated")
Invoke-Checked cmake @("--build", $GameBuild, "--target", "GoW2Recomp")

$exeDir = Join-Path $GameBuild "port"
Copy-Item (Join-Path $exeDir "GoW2Recomp.exe") $InstallDir -Force
Get-ChildItem $exeDir -Filter *.dll | Copy-Item -Destination $InstallDir -Force

Step "Done"
Write-Host "  Run: $InstallDir\GoW2Recomp.exe"
Write-Host "  Settings: $Ini"
