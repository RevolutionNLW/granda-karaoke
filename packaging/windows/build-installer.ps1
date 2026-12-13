# Builds the Windows installer from the portable package folder, and (with
# -TestKit) what the clean-machine installer test needs: an older-looking
# installer whose program is the real UI-driven updater test build and has
# one extra, obsolete file; installers that fail safely; and the feed helper.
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
    if (-not $BuildDir) { throw '-BuildDir is required with -TestKit' }
    New-Item -ItemType Directory -Force -Path $TestKit | Out-Null
    # An older real program: the test-only 0.0.1 executable follows the normal
    # start-up/UI/update path but trusts only the local test feed. The rest of
    # the deployed files are the same as the production package.
    $old = Join-Path $env:RUNNER_TEMP 'package-old'
    if (Test-Path $old) { Remove-Item -Recurse -Force $old }
    Copy-Item -Recurse $Package $old
    $updateTestExe = Join-Path $BuildDir 'tests\FrankiesKaraokeStudio-updatetest.exe'
    if (-not (Test-Path $updateTestExe)) { throw "Updater test program is missing: $updateTestExe" }
    Copy-Item $updateTestExe (Join-Path $old 'Program\FrankiesKaraokeStudio.exe') -Force
    Set-Content -Path (Join-Path $old 'Program\obsolete-file.txt') -Value 'only in the older version'
    Build $old '0.0.1' $TestKit | Out-Null
    # The new version, failing between the two renames of the swap.
    $failingSwap = Join-Path $TestKit 'failing-swap'
    Build $Package $Version $failingSwap @('/DFailSwapForTesting') | Out-Null
    # The new version fails its own component check in Program.new, so the old
    # installed program must never be moved.
    $failingHealth = Join-Path $TestKit 'failing-health-check'
    Build $Package $Version $failingHealth @('/DFailHealthCheckForTesting') | Out-Null
    Copy-Item $installer $TestKit
    Copy-Item (Join-Path $BuildDir 'tests\fks-update-e2e.exe') $TestKit
    Get-ChildItem -Recurse $TestKit | ForEach-Object { Write-Host "  test kit: $($_.FullName)" }
}
