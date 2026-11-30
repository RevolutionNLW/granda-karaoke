# Builds the Windows installer from the portable package folder, and (with
# -TestKit) what the clean-machine installer test needs: an older-looking
# installer whose program has one extra, obsolete file; an installer that
# fails half way; and the update end-to-end helper.
param(
    [Parameter(Mandatory)] [string] $Package,
    [Parameter(Mandatory)] [string] $Version,
    [Parameter(Mandatory)] [string] $Output,
    [string] $TestKit = '',
    [string] $BuildDir = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$script = Join-Path $here 'installer.iss'

$iscc = @(
    (Get-Command iscc.exe -ErrorAction SilentlyContinue | ForEach-Object Source),
    "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
    "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) {
    Write-Host 'Inno Setup not found; installing it.'
    choco install innosetup --yes --no-progress | Out-Host
    $iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
}
if (-not (Test-Path $iscc)) { throw 'Inno Setup (ISCC.exe) is not available' }

function Build([string] $source, [string] $version, [string] $out, [string[]] $extra = @()) {
    New-Item -ItemType Directory -Force -Path $out | Out-Null
    & $iscc /Q "/DAppVersion=$version" "/DSourceDir=$source" "/DOutputDir=$out" @extra $script
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed ($LASTEXITCODE) for $version" }
    Join-Path $out "FrankiesKaraokeStudio-Setup-$version-x64.exe"
}

$installer = Build $Package $Version $Output
Write-Host "Installer: $installer ($([math]::Round((Get-Item $installer).Length / 1MB)) MB)"

if ($TestKit) {
    New-Item -ItemType Directory -Force -Path $TestKit | Out-Null
    # An "older version": the same program, an older number, and a file the
    # newer version no longer has (it must disappear on upgrade).
    $old = Join-Path $env:RUNNER_TEMP 'package-old'
    if (Test-Path $old) { Remove-Item -Recurse -Force $old }
    Copy-Item -Recurse $Package $old
    Set-Content -Path (Join-Path $old 'Program\obsolete-file.txt') -Value 'only in the older version'
    Build $old '0.0.1' $TestKit | Out-Null
    # The new version, failing after part of it is copied.
    $failing = Join-Path $TestKit 'failing'
    Build $Package $Version $failing @('/DFailForTesting') | Out-Null
    # The new version, failing between the two renames of the swap.
    $failingSwap = Join-Path $TestKit 'failing-swap'
    Build $Package $Version $failingSwap @('/DFailSwapForTesting') | Out-Null
    Copy-Item $installer $TestKit
    if ($BuildDir) { Copy-Item (Join-Path $BuildDir 'tests\fks-update-e2e.exe') $TestKit }
    Get-ChildItem -Recurse $TestKit | ForEach-Object { Write-Host "  test kit: $($_.FullName)" }
}
