<#
.SYNOPSIS
  Builds GoW2Launcher.exe with the C# compiler that ships with Windows, embedding the background picture and icon.

.EXAMPLE
  ./scripts/build-launcher.ps1                       # writes build\launcher\GoW2Launcher.exe
  ./scripts/build-launcher.ps1 -Out dist\x\GoW2Launcher.exe
#>
param([string]$Out = "$PSScriptRoot\..\build\launcher\GoW2Launcher.exe")

$ErrorActionPreference = "Stop"
$Launcher = (Resolve-Path "$PSScriptRoot\..\launcher").Path
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
$Out = Join-Path (Resolve-Path (Split-Path $Out)).Path (Split-Path $Out -Leaf)
$csc = Join-Path $env:windir "Microsoft.NET\Framework64\v4.0.30319\csc.exe"
& $csc /nologo /target:winexe /platform:x64 /optimize+ "/out:$Out" `
    "/win32icon:$(Join-Path $Launcher 'GoW2Launcher.ico')" `
    "/resource:$(Join-Path $Launcher 'background.jpg'),GoW2Launcher.background.jpg" `
    /r:System.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll (Join-Path $Launcher "GoW2Launcher.cs")
if ($LASTEXITCODE -ne 0) { throw "The launcher did not compile" }
Write-Host "Built $Out"
