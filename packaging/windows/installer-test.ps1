# On a clean, throwaway Windows machine: installs, upgrades, fails an upgrade
# on purpose, updates through the program's own update code, and uninstalls,
# checking each time that the user's data folder is untouched and that the
# right version is installed and works. Synthetic songs only.
param(
    [Parameter(Mandatory)] [string] $Kit,
    [Parameter(Mandatory)] [string] $Version
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$appDir = Join-Path $env:LOCALAPPDATA "Programs\Frankie's Karaoke Studio"
$exe = Join-Path $appDir 'Program\FrankiesKaraokeStudio.exe'
$obsolete = Join-Path $appDir 'Program\obsolete-file.txt'
$dataDir = Join-Path $env:LOCALAPPDATA 'Granda\FrankiesKaraokeStudio'
# Outside the data folder: the reopened program reads (and removes) its own
# result file at start-up, which must not race the checks here.
$results = New-Item -ItemType Directory -Force -Path (Join-Path $env:RUNNER_TEMP 'installer-results')
$resultFile = Join-Path $results 'update-result.json'
$uninstallKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{EAE5A212-B60C-4132-8B80-C21ABDCFC43D}_is1'
$startMenu = Join-Path ([Environment]::GetFolderPath('Programs')) "Frankie's Karaoke Studio.lnk"
$desktop = Join-Path ([Environment]::GetFolderPath('Desktop')) "Frankie's Karaoke Studio.lnk"
$logs = New-Item -ItemType Directory -Force -Path (Join-Path $env:RUNNER_TEMP 'installer-logs')
$failures = @()
function Check([bool] $ok, [string] $what) {
    if ($ok) { Write-Host "  ok: $what" } else { Write-Host "::error::$what"; $script:failures += $what }
}
function InstalledVersion { (Get-ItemProperty -Path $uninstallKey -ErrorAction SilentlyContinue).DisplayVersion }
function RunSetup([string] $setup, [string[]] $extra = @(), [string] $name) {
    $arguments = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=$(Join-Path $logs "$name.log")") + $extra
    $process = Start-Process -FilePath $setup -ArgumentList $arguments -PassThru -Wait
    return $process.ExitCode
}
function SelfCheck([string] $name) {
    $report = Join-Path $logs "$name-self-check.txt"
    $song = Get-ChildItem (Join-Path $appDir 'Test Songs') -Filter *.mp3 | Select-Object -First 1
    $process = Start-Process -FilePath $exe -ArgumentList @('--self-check', "`"$report`"", "`"$($song.FullName)`"") -PassThru -Wait
    return $process.ExitCode
}
# The installer and uninstaller must never touch the user's data folder. The
# program itself uses its databases (so they change); these sentinel files
# stand for everything else in it and must survive every step unchanged.
$sentinel = Join-Path $dataDir 'installer-test-sentinel'
function DataFingerprint {
    Get-ChildItem -Recurse -File $sentinel | ForEach-Object { "$($_.Name) $((Get-FileHash $_.FullName).Hash)" } | Sort-Object
}

New-Item -ItemType Directory -Force -Path $sentinel | Out-Null
Set-Content (Join-Path $sentinel 'marker.txt') 'the user data must survive every step'
[IO.File]::WriteAllBytes((Join-Path $sentinel 'playlists-copy.bin'), [byte[]](1..200))
[IO.File]::WriteAllBytes((Join-Path $sentinel 'settings-copy.bin'), [byte[]](200..255))
$data = DataFingerprint

Write-Host '1. First installation (an older version)'
$code = RunSetup (Join-Path $Kit 'FrankiesKaraokeStudio-Setup-0.0.1-x64.exe') @() 'install-old'
Check ($code -eq 0) "older installer exits 0 (got $code)"
Check (Test-Path $exe) 'program installed in the per-user Programs folder'
Check (Test-Path $obsolete) 'older version has its obsolete file'
Check ((InstalledVersion) -eq '0.0.1') "registered as 0.0.1 (got $(InstalledVersion))"
Check (Test-Path $startMenu) 'Start Menu shortcut'
Check (Test-Path $desktop) 'Desktop shortcut'
$code = SelfCheck 'old'
Check ($code -eq 0) "installed program passes its self-check (exit $code)"

Write-Host '2. An upgrade that fails half way keeps the old version'
Remove-Item $resultFile -ErrorAction SilentlyContinue
$code = RunSetup (Join-Path $Kit "failing\FrankiesKaraokeStudio-Setup-$Version-x64.exe") @('/FKSUPDATE', "/RESULTFILE=$resultFile") 'install-failing'
Check ($code -ne 0) "failing installer reports failure (exit $code)"
Check (Test-Path $obsolete) 'old version back in place (its obsolete file is there)'
Check (-not (Test-Path (Join-Path $appDir 'Program.previous'))) 'no Program.previous left over'
Check (-not (Test-Path (Join-Path $appDir 'Program.new'))) 'no Program.new left over'
Check (-not (Test-Path (Join-Path $appDir 'Program\fail.marker'))) 'nothing of the failed version left'
Check ((InstalledVersion) -eq '0.0.1') "still registered as 0.0.1 (got $(InstalledVersion))"
$result = if (Test-Path $resultFile) { Get-Content -Raw $resultFile | ConvertFrom-Json } else { $null }
Check ($null -ne $result -and -not $result.installed) "result file says not installed ($(if ($result) { $result.detail }))"
$code = SelfCheck 'after-failure'
Check ($code -eq 0) "old version still works after the failed upgrade (exit $code)"
Get-Process FrankiesKaraokeStudio -ErrorAction SilentlyContinue | Stop-Process -Force

Write-Host '2b. An upgrade that fails during the swap puts the old version back'
Remove-Item $resultFile -ErrorAction SilentlyContinue
$code = RunSetup (Join-Path $Kit "failing-swap\FrankiesKaraokeStudio-Setup-$Version-x64.exe") @('/FKSUPDATE', "/RESULTFILE=$resultFile") 'install-failing-swap'
Check ($code -ne 0) "installer failing in the swap reports failure (exit $code)"
Check (Test-Path $obsolete) 'old version back in place after the failed swap'
foreach ($left in 'Program.previous', 'Program.new', 'Program.failed') {
    Check (-not (Test-Path (Join-Path $appDir $left))) "no $left left after the failed swap"
}
Check ((InstalledVersion) -eq '0.0.1') "still registered as 0.0.1 after the failed swap (got $(InstalledVersion))"
$result = if (Test-Path $resultFile) { Get-Content -Raw $resultFile | ConvertFrom-Json } else { $null }
Check ($null -ne $result -and -not $result.installed) "result file says not installed after the failed swap ($(if ($result) { $result.detail }))"
Check ($null -eq (Get-Process FrankiesKaraokeStudio -ErrorAction SilentlyContinue)) 'the failed update did not open the program'
$code = SelfCheck 'after-failed-swap'
Check ($code -eq 0) "old version still works after the failed swap (exit $code)"
Get-Process FrankiesKaraokeStudio -ErrorAction SilentlyContinue | Stop-Process -Force

Write-Host '3. An update waits for the open program, then installs and reopens it'
Remove-Item $resultFile -ErrorAction SilentlyContinue
$running = Start-Process -FilePath $exe -PassThru
Start-Sleep -Seconds 8
$setup = Start-Process -FilePath (Join-Path $Kit "FrankiesKaraokeStudio-Setup-$Version-x64.exe") -PassThru `
    -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/FKSUPDATE', "/RESULTFILE=$resultFile", "/LOG=$(Join-Path $logs 'install-update.log')")
Start-Sleep -Seconds 6
Check (-not $setup.HasExited) 'installer waits while the program is open'
Check (Test-Path $obsolete) 'nothing replaced while the program is open'
[void]$running.CloseMainWindow()   # as the program closes itself for an update
Check ($running.WaitForExit(60000)) 'program closed normally'
Check ($setup.WaitForExit(240000)) 'installer finished'
Check ($setup.ExitCode -eq 0) "update installer exits 0 (got $($setup.ExitCode))"
Check (-not (Test-Path $obsolete)) 'obsolete file of the older version is gone'
Check ((InstalledVersion) -eq $Version) "registered as $Version (got $(InstalledVersion))"
$result = if (Test-Path $resultFile) { Get-Content -Raw $resultFile | ConvertFrom-Json } else { $null }
Check ($null -ne $result -and $result.installed -and $result.version -eq $Version) 'result file says installed'
Start-Sleep -Seconds 5
$reopened = Get-Process FrankiesKaraokeStudio -ErrorAction SilentlyContinue
Check ($null -ne $reopened) 'program opened again after the update'
$reopened | ForEach-Object { [void]$_.CloseMainWindow(); [void]$_.WaitForExit(60000) }
Check (-not (Test-Path (Join-Path $appDir 'Program.previous'))) 'no Program.previous left after the update'
Check (-not (Test-Path (Join-Path $appDir 'Program.new'))) 'no Program.new left after the update'
$code = SelfCheck 'new'
Check ($code -eq 0) "new version passes its self-check (exit $code)"

Write-Host '3b. An update interrupted between its two renames is put right by the next run'
Rename-Item (Join-Path $appDir 'Program') 'Program.previous'
New-Item -ItemType Directory -Force -Path (Join-Path $appDir 'Program.new') | Out-Null
Set-Content (Join-Path $appDir 'Program.new\half-copied.txt') 'an unfinished copy'
$code = RunSetup (Join-Path $Kit "FrankiesKaraokeStudio-Setup-$Version-x64.exe") @() 'install-after-interruption'
Check ($code -eq 0) "installer after an interruption exits 0 (got $code)"
Check (Test-Path $exe) 'program in place after the interruption'
Check (-not (Test-Path (Join-Path $appDir 'Program.previous'))) 'Program.previous put back and tidied'
Check (-not (Test-Path (Join-Path $appDir 'Program.new'))) 'unfinished Program.new removed'
Check (-not (Test-Path (Join-Path $appDir 'Program\half-copied.txt'))) 'nothing of the unfinished copy installed'
$code = SelfCheck 'after-interruption'
Check ($code -eq 0) "program passes its self-check after the interruption (exit $code)"

Write-Host "4. The program's own update code, end to end (older version updated to $Version)"
$code = RunSetup (Join-Path $Kit 'FrankiesKaraokeStudio-Setup-0.0.1-x64.exe') @() 'reinstall-old'
Check ((InstalledVersion) -eq '0.0.1') 'older version installed again'
$helperDir = Join-Path $env:RUNNER_TEMP 'update-helper'
if (Test-Path $helperDir) { Remove-Item -Recurse -Force $helperDir }
Copy-Item -Recurse (Join-Path $appDir 'Program') $helperDir
Copy-Item (Join-Path $Kit 'fks-update-e2e.exe') $helperDir
# The update code's own folder, outside the data folder (see $results).
$e2eUpdates = Join-Path $env:RUNNER_TEMP 'e2e-updates'
if (Test-Path $e2eUpdates) { Remove-Item -Recurse -Force $e2eUpdates }
New-Item -ItemType Directory -Force -Path $e2eUpdates | Out-Null
$e2e = Start-Process -FilePath (Join-Path $helperDir 'fks-update-e2e.exe') -PassThru -Wait -NoNewWindow `
    -ArgumentList @("`"$(Join-Path $Kit "FrankiesKaraokeStudio-Setup-$Version-x64.exe")`"", '0.0.1', $Version, "`"$e2eUpdates`"")
Check ($e2e.ExitCode -eq 0) "update code downloaded, verified and installed $Version (exit $($e2e.ExitCode))"
Check ((InstalledVersion) -eq $Version) "registered as $Version after the program's update (got $(InstalledVersion))"
Check (-not (Test-Path $obsolete)) 'obsolete file gone after the program''s update'
Get-Process FrankiesKaraokeStudio -ErrorAction SilentlyContinue | ForEach-Object { [void]$_.CloseMainWindow(); [void]$_.WaitForExit(60000) }

Write-Host '5. The user data was never touched'
$after = DataFingerprint
Check ($null -eq (Compare-Object $data $after) -and $data.Count -eq 3) 'user data sentinel files unchanged'

Write-Host '6. Uninstall keeps the user data'
$uninstaller = Join-Path $appDir 'unins000.exe'
$process = Start-Process -FilePath $uninstaller -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') -PassThru -Wait
Start-Sleep -Seconds 3
Check (-not (Test-Path $exe)) 'program removed'
Check (-not (Test-Path $startMenu)) 'Start Menu shortcut removed'
Check (-not (Test-Path $desktop)) 'Desktop shortcut removed'
Check ($null -eq (InstalledVersion)) 'no longer registered'
Check ($null -eq (Compare-Object $data (DataFingerprint)) -and (Test-Path $sentinel)) 'user data still there, unchanged'

Copy-Item (Join-Path $dataDir '*.log*') $logs -ErrorAction SilentlyContinue
Copy-Item (Join-Path $dataDir 'updates\*') $logs -ErrorAction SilentlyContinue
Copy-Item (Join-Path $e2eUpdates '*.log') $logs -ErrorAction SilentlyContinue
if ($failures) { throw "$($failures.Count) installer check(s) failed" }
Write-Host 'All installer checks passed.'
