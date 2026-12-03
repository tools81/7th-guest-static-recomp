<#
.SYNOPSIS
  Builds the distribution packages:
    dist\T7G-Recomp-<version>-portable.zip   unzip-and-run (the auto-updater uses this one)
    dist\T7G-Recomp-<version>-setup.exe      Inno Setup installer (if Inno Setup 6 is installed)

.DESCRIPTION
  The version comes from CMakeLists.txt (project VERSION). The game's disc
  image is never packaged: users supply their own, and the installer asks
  where it is.

  Requirements: the build requirements in README.md, plus Inno Setup 6 for
  the installer (winget install JRSoftware.InnoSetup). Without Inno Setup,
  only the zip is made.

.PARAMETER SkipBuild
  Package the t7g.exe that is already in the project root.
.PARAMETER Iscc
  Path to ISCC.exe if it is not in a standard location.
#>
param(
    [switch]$SkipBuild,
    [string]$Iscc
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$m = Select-String -Path CMakeLists.txt -Pattern 'project\(\w+ VERSION ([0-9]+\.[0-9]+\.[0-9]+)'
if (-not $m) { throw 'Could not read the version from CMakeLists.txt' }
$ver = $m.Matches[0].Groups[1].Value
Write-Host "Packaging version $ver"

if (-not $SkipBuild) {
    & (Join-Path $root 'build.bat')
    if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
}
if (-not (Test-Path t7g.exe)) { throw 't7g.exe not found: build first' }
$exeVer = (Get-Item t7g.exe).VersionInfo.FileVersion
if ($exeVer -ne $ver) { throw "t7g.exe is version ${exeVer}, expected ${ver}: rebuild" }

# stage
$dist = Join-Path $root 'dist'
$stage = Join-Path $dist 'stage\T7G-Recomp'
if (Test-Path (Join-Path $dist 'stage')) { Remove-Item (Join-Path $dist 'stage') -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item t7g.exe, installer\README.txt, installer\THIRD_PARTY_NOTICES.txt -Destination $stage

# portable zip (one top-level folder; saves\ and t7g.ini are created on first run)
$zip = Join-Path $dist "T7G-Recomp-$ver-portable.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip
Write-Host "  $zip"

# installer
if (-not $Iscc) {
    $candidates = @(
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
    )
    $Iscc = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if ($Iscc) {
    & $Iscc /Q "/DAppVersion=$ver" "/DSourceDir=$stage" "/O$dist" installer\t7g.iss
    if ($LASTEXITCODE -ne 0) { throw 'Inno Setup failed' }
    Write-Host "  $(Join-Path $dist "T7G-Recomp-$ver-setup.exe")"
} else {
    Write-Warning 'Inno Setup 6 not found: skipped the installer (winget install JRSoftware.InnoSetup)'
}
