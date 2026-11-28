<#
.SYNOPSIS
  Builds the release package: GoW2Launcher.exe plus the source it builds the game from.
  Writes dist\GoW2Recomp-v<version>.zip and its SHA-256.

.NOTES
  The package contains no game data and no compiled game: each player's PC builds the game from their own disc.
  Only files tracked by git are packaged (ps2recomp with our changes applied in the working tree), and the
  package is checked for game files, build output and personal paths before it is zipped.
#>
param([string]$Version)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path "$PSScriptRoot\..").Path
$Ps2Recomp = Join-Path $Root "external\ps2recomp"
if (-not $Version) {
    if ((Get-Content (Join-Path $Root "CMakeLists.txt") -Raw) -notmatch 'project\(GoW2Recomp VERSION ([0-9.]+)') {
        throw "No version in CMakeLists.txt"
    }
    $Version = $Matches[1]
}
$Name = "GoW2Recomp-v$Version"
$Dist = Join-Path $Root "dist"
$Stage = Join-Path $Dist $Name
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
New-Item -ItemType Directory -Force $Stage | Out-Null

function Copy-Tracked([string]$From, [string]$Prefix) {
    $files = & git -C $From -c core.quotepath=off ls-files
    if ($LASTEXITCODE -ne 0) { throw "git ls-files failed in $From" }
    foreach ($file in $files) {
        $source = Join-Path $From $file
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { continue } # the submodule entry
        $relative = if ($Prefix) { Join-Path $Prefix $file } else { $file }
        $target = Join-Path $Stage $relative
        New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
        Copy-Item -LiteralPath $source -Destination $target
    }
}

Write-Host "Collecting sources"
Copy-Tracked $Root ""
Copy-Tracked $Ps2Recomp "external\ps2recomp"
Remove-Item (Join-Path $Stage ".gitmodules") -ErrorAction SilentlyContinue
$upstream = (& git -C $Ps2Recomp rev-parse HEAD).Trim()
Set-Content -Path (Join-Path $Stage "external\ps2recomp\.patched") -Value @(
    "ps2recomp at https://github.com/ran-j/ps2recomp commit $upstream,",
    "with patches/ps2recomp already applied.")

Write-Host "Building the launcher"
$csc = Join-Path $env:windir "Microsoft.NET\Framework64\v4.0.30319\csc.exe"
& $csc /nologo /target:winexe /platform:x64 /optimize+ "/out:$(Join-Path $Stage 'GoW2Launcher.exe')" `
    /r:System.dll /r:System.Drawing.dll /r:System.Windows.Forms.dll (Join-Path $Root "launcher\GoW2Launcher.cs")
if ($LASTEXITCODE -ne 0) { throw "The launcher did not compile" }

Write-Host "Checking the package"
$ours = Get-ChildItem -Recurse -File -Force $Stage |
    Where-Object { -not $_.FullName.StartsWith((Join-Path $Stage "external\ps2recomp")) }
$badNames = Get-ChildItem -Recurse -File -Force $Stage | Where-Object {
    $_.Name -match '^(SCES|SCUS|SLES|SLUS|SCPS|SLPM)_' -or
    $_.Extension -match '^\.(iso|cue|chd|cso|elf|irx|img|toc|pak|pdb|obj|lib|dll)$'
}
$badOurs = $ours | Where-Object {
    $_.Extension -match '^\.(bin|png|jpg|bmp|ini|log|dat|zip)$' -or
    $_.FullName.Substring($Stage.Length) -match '\\(install|build|generated|game|dist)\\'
}
$exes = Get-ChildItem -Recurse -File -Force $Stage -Filter *.exe | Where-Object { $_.Name -ne "GoW2Launcher.exe" }
# Someone's home folder (a path from this PC); [s] keeps this line from matching itself.
$homePaths = Get-ChildItem -Recurse -File -Force $Stage | Where-Object { $_.Length -lt 20MB } |
    Select-String -Pattern "[A-Z]:[\\/]+U[s]ers[\\/]+\w+" -List
# Email addresses in our own files (ps2recomp's upstream files may credit their authors).
$emails = $ours | Where-Object { $_.Name -ne "GoW2Launcher.exe" -and $_.Extension -ne ".patch" } |
    Select-String -Pattern "[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+\.[A-Za-z]{2,}" -AllMatches |
    Where-Object { $_.Matches.Value | Where-Object { $_ -notmatch '@(users\.noreply\.github\.com|anthropic\.com)$' } }
$problems = @()
if ($badNames) { $problems += $badNames.FullName }
if ($badOurs) { $problems += $badOurs.FullName }
if ($exes) { $problems += $exes.FullName }
if ($homePaths) { $problems += ($homePaths | ForEach-Object { "home-folder path in $($_.Path):$($_.LineNumber)" }) }
if ($emails) { $problems += ($emails | ForEach-Object { "email address in $($_.Path):$($_.LineNumber)" }) }
if ($problems.Count) { $problems | ForEach-Object { Write-Host "  $_" }; throw "The package check failed" }

Write-Host "Zipping"
$Zip = Join-Path $Dist "$Name.zip"
if (Test-Path $Zip) { Remove-Item $Zip }
Compress-Archive -Path $Stage -DestinationPath $Zip -CompressionLevel Optimal
$hash = (Get-FileHash $Zip -Algorithm SHA256).Hash.ToLower()
Set-Content -Path "$Zip.sha256" -Value "$hash  $Name.zip"
$count = (Get-ChildItem -Recurse -File -Force $Stage).Count
Write-Host ("Done: {0} ({1:N1} MB, {2} files)" -f $Zip, ((Get-Item $Zip).Length / 1MB), $count)
Write-Host "SHA-256: $hash"
