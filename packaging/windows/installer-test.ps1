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
$settingsKey = 'HKCU:\Software\Granda\FrankiesKaraokeStudio'
$startMenu = Join-Path ([Environment]::GetFolderPath('Programs')) "Frankie's Karaoke Studio.lnk"
$desktop = Join-Path ([Environment]::GetFolderPath('Desktop')) "Frankie's Karaoke Studio.lnk"
$logs = New-Item -ItemType Directory -Force -Path (Join-Path $env:RUNNER_TEMP 'installer-logs')
$failures = @()
function Check([bool] $ok, [string] $what) {
    if ($ok) { Write-Host "  ok: $what" } else { Write-Host "::error::$what"; $script:failures += $what }
}
function Wait-Until([scriptblock] $condition, [int] $seconds) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $seconds) {
        if (& $condition) { return $true }
        Start-Sleep -Milliseconds 250
    }
    return $false
}
function InstalledVersion {
    # $null once uninstalled (StrictMode forbids reading a property of $null).
    $key = Get-ItemProperty -Path $uninstallKey -ErrorAction SilentlyContinue
    if ($null -eq $key) { return $null }
    return $key.DisplayVersion
}
function RunSetup([string] $setup, [string[]] $extra = @(), [string] $name) {
    $arguments = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=$(Join-Path $logs "$name.log")") + $extra
    # Not -Wait: that also waits for the program an update reopens.
    $process = Start-Process -FilePath $setup -ArgumentList $arguments -PassThru
    $null = $process.Handle   # keeps the exit code readable
    if (-not $process.WaitForExit(600000)) { $process.Kill(); return -1 }
    return $process.ExitCode
}
function CloseProgram {
    Get-Process FrankiesKaraokeStudio -ErrorAction SilentlyContinue | ForEach-Object {
        [void]$_.CloseMainWindow()
        if (-not $_.WaitForExit(60000)) { $_.Kill() }
    }
}
function Find-NormalProgram([int[]] $exclude = @()) {
    Get-CimInstance Win32_Process -Filter "Name = 'FrankiesKaraokeStudio.exe'" -ErrorAction SilentlyContinue |
        Where-Object {
            [StringComparer]::OrdinalIgnoreCase.Equals($_.ExecutablePath, $exe) -and
            $_.CommandLine -notmatch '(?i)(?:^|\s)--self-check(?:\s|$)' -and
            $_.ProcessId -notin $exclude
        } | Select-Object -First 1
}
function Wait-NormalProgram([int[]] $exclude = @(), [int] $seconds = 30) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $seconds) {
        $candidate = Find-NormalProgram $exclude
        if ($null -ne $candidate) { return $candidate }
        Start-Sleep -Milliseconds 250
    }
    return $null
}
function SingleInstanceProbe {
    $probe = Start-Process -FilePath $exe -ArgumentList '--single-instance-probe' -PassThru
    $null = $probe.Handle
    if (-not $probe.WaitForExit(30000)) {
        $probe.Kill()
        return -1
    }
    return $probe.ExitCode
}
function Check-NormalProgramStaysAlive($candidate, [string] $stage) {
    Check ($null -ne $candidate) "normal installed program reopened $stage"
    if ($null -eq $candidate) { return }
    $pidToCheck = [int]$candidate.ProcessId
    Start-Sleep -Seconds 15
    $same = Get-CimInstance Win32_Process -Filter "ProcessId = $pidToCheck" -ErrorAction SilentlyContinue
    $sameNormalProgram = $null -ne $same -and
        [StringComparer]::OrdinalIgnoreCase.Equals($same.ExecutablePath, $exe) -and
        $same.CommandLine -notmatch '(?i)(?:^|\s)--self-check(?:\s|$)'
    Check $sameNormalProgram "the same reopened program PID stays alive for 15 seconds $stage"
    if ($sameNormalProgram) {
        $probeCode = SingleInstanceProbe
        Check ($probeCode -eq 3) "single-instance probe finds the reopened program $stage (exit $probeCode)"
    }
}
function SelfCheck([string] $name) {
    $report = Join-Path $logs "$name-self-check.txt"
    $song = Get-ChildItem (Join-Path $appDir 'Test Songs') -Filter *.mp3 | Select-Object -First 1
    $process = Start-Process -FilePath $exe -ArgumentList @('--self-check', "`"$report`"", "`"$($song.FullName)`"") -PassThru
    $null = $process.Handle
    if (-not $process.WaitForExit(300000)) { $process.Kill(); return -1 }
    return $process.ExitCode
}
# The installer and uninstaller must never touch the user's data folder. The
# program itself uses its databases (so they change); these sentinel files
# stand for everything else in it and must survive every step unchanged.
$sentinel = Join-Path $dataDir 'installer-test-sentinel'
function DataFingerprint {
    if (-not (Test-Path $sentinel)) { return '__MISSING__' }
    Get-ChildItem -Recurse -File $sentinel | ForEach-Object { "$($_.Name) $((Get-FileHash $_.FullName).Hash)" } | Sort-Object
}
function FolderFingerprint([string] $folder) {
    if (-not (Test-Path $folder)) { return '__MISSING__' }
    Get-ChildItem -Recurse -File $folder | ForEach-Object {
        $relative = $_.FullName.Substring($folder.Length).TrimStart('\')
        "$relative|$((Get-FileHash $_.FullName).Hash)|$($_.LastWriteTimeUtc.Ticks)"
    } | Sort-Object
}

New-Item -ItemType Directory -Force -Path $sentinel | Out-Null
Set-Content (Join-Path $sentinel 'marker.txt') 'the user data must survive every step'
[IO.File]::WriteAllBytes((Join-Path $sentinel 'playlists-copy.bin'), [byte[]](1..200))
[IO.File]::WriteAllBytes((Join-Path $sentinel 'settings-copy.bin'), [byte[]](200..255))
$data = DataFingerprint

# The real native QSettings location comes from organization Granda and
# application FrankiesKaraokeStudio (set in main.cpp/KnownLibraryRoots.cpp).
New-Item -ItemType Directory -Force -Path $settingsKey | Out-Null
New-ItemProperty -Path $settingsKey -Name 'InstallerTestSentinel' -Value 'keep this registry setting' `
    -PropertyType String -Force | Out-Null
$registrySentinel = (Get-ItemProperty -Path $settingsKey).InstallerTestSentinel

# Synthetic user-owned music, outside both the installation and data folder.
# The program has not been told this is a library, so it must remain untouched.
$musicSentinel = Join-Path ([Environment]::GetFolderPath('MyMusic')) 'FKS Installer Test'
New-Item -ItemType Directory -Force -Path (Join-Path $musicSentinel 'Disc 1') | Out-Null
Set-Content (Join-Path $musicSentinel 'song-one.mp3') 'synthetic music sentinel one'
[IO.File]::WriteAllBytes((Join-Path $musicSentinel 'Disc 1\song-one.cdg'), [byte[]](0..127))
Set-Content (Join-Path $musicSentinel 'notes.txt') 'not karaoke media; must stay byte-for-byte unchanged'
$musicFingerprint = FolderFingerprint $musicSentinel

# Song Maker's real defaults are <data>\My Karaoke Songs for saved songs and
# <Music>\Frankies Karaoke Songs for exports, even though Song Maker is not
# offered on Windows. Fake finished-song files in both must survive unchanged.
$savedSongSentinel = Join-Path $dataDir 'My Karaoke Songs\Installer Test Finished Song'
$exportSongSentinel = Join-Path ([Environment]::GetFolderPath('MyMusic')) `
    'Frankies Karaoke Songs\Installer Test Finished Song'
foreach ($folder in $savedSongSentinel, $exportSongSentinel) {
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    Set-Content (Join-Path $folder 'Installer Test Finished Song.mp3') 'synthetic finished song audio'
    [IO.File]::WriteAllBytes((Join-Path $folder 'Installer Test Finished Song.cdg'), [byte[]](255..128))
    Set-Content (Join-Path $folder 'Installer Test Finished Song.fksproj') '{"synthetic":true}'
}
$savedSongFingerprint = FolderFingerprint $savedSongSentinel
$exportSongFingerprint = FolderFingerprint $exportSongSentinel

function CheckUserSentinels([string] $stage) {
    $registryNow = Get-ItemPropertyValue -Path $settingsKey -Name 'InstallerTestSentinel' `
        -ErrorAction SilentlyContinue
    Check ($registryNow -eq $registrySentinel) "QSettings registry sentinel unchanged $stage"
    Check ($null -eq (Compare-Object $data (DataFingerprint))) "data sentinel unchanged $stage"
    Check ($null -eq (Compare-Object $musicFingerprint (FolderFingerprint $musicSentinel))) `
        "external music hashes and times unchanged $stage"
    Check ($null -eq (Compare-Object $savedSongFingerprint (FolderFingerprint $savedSongSentinel))) `
        "saved Song Maker song unchanged $stage"
    Check ($null -eq (Compare-Object $exportSongFingerprint (FolderFingerprint $exportSongSentinel))) `
        "exported Song Maker song unchanged $stage"
}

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
CheckUserSentinels 'after the first installation'

Write-Host '2. An installation stopped while copying (killed) leaves the old version working'
# What a killed installer or a power cut while copying leaves: the installed
# Program untouched, a half-copied Program.new beside it.
New-Item -ItemType Directory -Force -Path (Join-Path $appDir 'Program.new') | Out-Null
Set-Content (Join-Path $appDir 'Program.new\half-copied.txt') 'an unfinished copy'
Check ((InstalledVersion) -eq '0.0.1') 'still registered as 0.0.1'
$code = SelfCheck 'after-interrupted-copy'
Check ($code -eq 0) "old version works beside an unfinished copy (exit $code)"
CloseProgram
CheckUserSentinels 'after an interrupted copy'

Write-Host '2b. An upgrade that fails during the swap puts the old version back'
Remove-Item $resultFile -ErrorAction SilentlyContinue
$code = RunSetup (Join-Path $Kit "failing-swap\FrankiesKaraokeStudio-Setup-$Version-x64.exe") @('/FKSUPDATE', "/RESULTFILE=$resultFile") 'install-failing-swap'
Check ($code -ne 0) "installer failing in the swap reports failure (exit $code)"
Check (Test-Path $obsolete) 'old version back in place after the failed swap'
foreach ($left in 'Program.previous', 'Program.new') {
    Check (-not (Test-Path (Join-Path $appDir $left))) "no $left left after the failed swap"
}
Check ((InstalledVersion) -eq '0.0.1') "still registered as 0.0.1 after the failed swap (got $(InstalledVersion))"
$result = if (Test-Path $resultFile) { Get-Content -Raw $resultFile | ConvertFrom-Json } else { $null }
Check ($null -ne $result -and -not $result.installed) "result file says not installed after the failed swap ($(if ($result) { $result.detail }))"
$reopened = Wait-NormalProgram
Check-NormalProgramStaysAlive $reopened 'after the failed swap'
CloseProgram
$code = SelfCheck 'after-failed-swap'
Check ($code -eq 0) "old version still works after the failed swap (exit $code)"
CloseProgram
CheckUserSentinels 'after the failed swap'

Write-Host '2c. A new version that fails its component check never moves the old version'
Remove-Item $resultFile -ErrorAction SilentlyContinue
$code = RunSetup (Join-Path $Kit "failing-health-check\FrankiesKaraokeStudio-Setup-$Version-x64.exe") `
    @('/FKSUPDATE', "/RESULTFILE=$resultFile") 'install-failing-health-check'
Check ($code -ne 0) "installer failing its health check reports failure (exit $code)"
Check (Test-Path $obsolete) 'old version stayed in place after the failed health check'
foreach ($left in 'Program.previous', 'Program.new', 'Program.failed') {
    Check (-not (Test-Path (Join-Path $appDir $left))) "no $left left after the failed health check"
}
Check ((InstalledVersion) -eq '0.0.1') `
    "still registered as 0.0.1 after the failed health check (got $(InstalledVersion))"
$result = if (Test-Path $resultFile) { Get-Content -Raw $resultFile | ConvertFrom-Json } else { $null }
$healthDetail = 'the new version did not pass its check on this computer; the previous version was kept'
Check ($null -ne $result -and -not $result.installed -and $result.detail -eq $healthDetail) `
    "result reports the health-check failure ($(if ($result) { $result.detail }))"
$reopened = Wait-NormalProgram
Check-NormalProgramStaysAlive $reopened 'after the failed health check'
CloseProgram
$code = SelfCheck 'after-failed-health-check'
Check ($code -eq 0) "old version still works after the failed health check (exit $code)"
CloseProgram
CheckUserSentinels 'after the failed health check'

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
$reopened = Wait-NormalProgram @($running.Id)
Check-NormalProgramStaysAlive $reopened 'after the update'
CloseProgram
Check (-not (Test-Path (Join-Path $appDir 'Program.previous'))) 'no Program.previous left after the update'
Check (-not (Test-Path (Join-Path $appDir 'Program.new'))) 'no Program.new left after the update'
Check (-not (Test-Path (Join-Path $appDir 'Program.failed'))) 'no Program.failed left after the update'
$healthReport = Join-Path $results 'update-health-check.txt'
Check ((Test-Path $healthReport) -and (Get-Content -Raw $healthReport).Contains('RESULT: PASS')) `
    'new version component health report says PASS'
$code = SelfCheck 'new'
Check ($code -eq 0) "new version passes its self-check (exit $code)"
CheckUserSentinels 'after a successful update'

Write-Host '3b. Interrupted cleanup never replaces the complete program with a partial previous copy'
$partialPrevious = Join-Path $appDir 'Program.previous'
New-Item -ItemType Directory -Force -Path $partialPrevious | Out-Null
Set-Content (Join-Path $partialPrevious 'partial-old-copy.txt') 'cleanup stopped after deleting most of the old copy'
$code = RunSetup (Join-Path $Kit "FrankiesKaraokeStudio-Setup-$Version-x64.exe") @() 'install-after-interrupted-cleanup'
Check ($code -eq 0) "installer after interrupted cleanup exits 0 (got $code)"
Check (Test-Path $exe) 'complete Program is kept after interrupted cleanup'
Check (-not (Test-Path $partialPrevious)) 'partial Program.previous is removed'
Check (-not (Test-Path (Join-Path $appDir 'Program\partial-old-copy.txt'))) `
    'partial previous copy was never promoted over Program'
$code = SelfCheck 'after-interrupted-cleanup'
Check ($code -eq 0) "complete Program works after interrupted cleanup (exit $code)"
CloseProgram
CheckUserSentinels 'after interrupted cleanup recovery'

Write-Host '3c. An update interrupted between its two renames is put right by the next run'
Rename-Item (Join-Path $appDir 'Program') 'Program.previous'
New-Item -ItemType Directory -Force -Path (Join-Path $appDir 'Program.new') | Out-Null
Set-Content (Join-Path $appDir 'Program.new\half-copied.txt') 'an unfinished copy'
$code = RunSetup (Join-Path $Kit "FrankiesKaraokeStudio-Setup-$Version-x64.exe") @() 'install-after-interruption'
Check ($code -eq 0) "installer after an interruption exits 0 (got $code)"
Check (Test-Path $exe) 'program in place after the interruption'
Check (-not (Test-Path (Join-Path $appDir 'Program.previous'))) 'Program.previous put back and tidied'
Check (-not (Test-Path (Join-Path $appDir 'Program.new'))) 'unfinished Program.new removed'
Check (-not (Test-Path (Join-Path $appDir 'Program.failed'))) 'no Program.failed after interruption recovery'
Check (-not (Test-Path (Join-Path $appDir 'Program\half-copied.txt'))) 'nothing of the unfinished copy installed'
$code = SelfCheck 'after-interruption'
Check ($code -eq 0) "program passes its self-check after the interruption (exit $code)"
CheckUserSentinels 'after interruption recovery'

Write-Host "4. The program's own update code, end to end (older version updated to $Version)"
$code = RunSetup (Join-Path $Kit 'FrankiesKaraokeStudio-Setup-0.0.1-x64.exe') @() 'reinstall-old'
Check ($code -eq 0 -and (InstalledVersion) -eq '0.0.1') 'older real updater-test program installed again'
Check (Test-Path $obsolete) 'older real program has its obsolete file'
$helperDir = Join-Path $env:RUNNER_TEMP 'update-helper'
if (Test-Path $helperDir) { Remove-Item -Recurse -Force $helperDir }
Copy-Item -Recurse (Join-Path $appDir 'Program') $helperDir
Copy-Item (Join-Path $Kit 'fks-update-e2e.exe') $helperDir

$newInstaller = Join-Path $Kit "FrankiesKaraokeStudio-Setup-$Version-x64.exe"
$portFile = Join-Path $env:RUNNER_TEMP 'fks-update-feed-port.txt'
Remove-Item $portFile -ErrorAction SilentlyContinue
$feedServer = Start-Process -FilePath (Join-Path $helperDir 'fks-update-e2e.exe') -PassThru -NoNewWindow `
    -ArgumentList @('--serve', "`"$newInstaller`"", $Version, "`"$portFile`"")
$null = $feedServer.Handle
Check (Wait-Until { Test-Path $portFile } 30) 'local signed update feed started'
$port = if (Test-Path $portFile) { (Get-Content -Raw $portFile).Trim() } else { '' }
Check ($port -match '^\d+$') "local update feed wrote a port ($port)"
Check (-not $feedServer.HasExited) 'local signed update feed is still running'

# The fresh-start path in main.cpp has no first-run modal dialog: it shows only
# the normal main window (and its non-modal splash), so no invented user
# preference needs to be seeded. The test-only old executable clicks the real offer's
# named Update & Restart button; the production executable ignores these env
# variables and is what the new installer puts in place.
$env:FKS_UPDATE_TEST_FEED = "http://127.0.0.1:$port/fks-update.json"
$env:FKS_UPDATE_TEST_ACCEPT = '1'
try {
    $oldProgram = Start-Process -FilePath $exe -PassThru
    $null = $oldProgram.Handle
} finally {
    Remove-Item Env:FKS_UPDATE_TEST_FEED -ErrorAction SilentlyContinue
    Remove-Item Env:FKS_UPDATE_TEST_ACCEPT -ErrorAction SilentlyContinue
}

$updated = Wait-Until { (InstalledVersion) -eq $Version } 480
Check $updated "real program registered the update as $Version"
Check (Wait-Until { $oldProgram.HasExited } 120) 'old real program closed itself for the update'

$realHealthReport = Join-Path $dataDir 'updates\update-health-check.txt'
$transactionFinished = Wait-Until {
    (InstalledVersion) -eq $Version -and
        (Test-Path $realHealthReport) -and
        (Get-Content -Raw $realHealthReport).Contains('RESULT: PASS') -and
        -not (Test-Path (Join-Path $appDir 'Program.new')) -and
        -not (Test-Path (Join-Path $appDir 'Program.previous'))
} 180
Check $transactionFinished 'real installer finished its checked swap before reopened-process detection'
# Inno registers the new version before its post-install swap, so the old
# files are only gone once the checked swap has finished (above).
Check (-not (Test-Path $obsolete)) 'obsolete file gone after the real program update'
$reopened = Wait-NormalProgram @($oldProgram.Id) 120
Check-NormalProgramStaysAlive $reopened 'after the real program update'

$programLog = Join-Path $dataDir 'frankies-karaoke-studio.log'
$loggedResult = Wait-Until {
    (Test-Path $programLog) -and
        (Select-String -Path $programLog -SimpleMatch "Update result: update to version $Version was installed" `
            -Quiet -ErrorAction SilentlyContinue)
} 60
Check $loggedResult "new program log records that update $Version was installed"
Check ((Test-Path $programLog) -and
       (Select-String -Path $programLog -SimpleMatch "Frankie's Karaoke Studio $Version starting" -Quiet)) `
    "reopened production program logs version $Version"
foreach ($left in 'Program.previous', 'Program.new', 'Program.failed') {
    Check (-not (Test-Path (Join-Path $appDir $left))) "no $left after the real program update"
}
Check ((Test-Path $realHealthReport) -and (Get-Content -Raw $realHealthReport).Contains('RESULT: PASS')) `
    'real program update health report says PASS'

if (-not $feedServer.HasExited) { $feedServer.Kill(); [void]$feedServer.WaitForExit(30000) }
CloseProgram
CheckUserSentinels 'after the real program update'

Write-Host '5. The user data was never touched'
$after = DataFingerprint
Check ($null -eq (Compare-Object $data $after) -and $data.Count -eq 3) 'user data sentinel files unchanged'
CheckUserSentinels 'at the end of all install and update steps'

Write-Host '6. Uninstall keeps the user data'
$uninstaller = Join-Path $appDir 'unins000.exe'
$process = Start-Process -FilePath $uninstaller -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART') -PassThru
$null = $process.Handle
if (-not $process.WaitForExit(300000)) { $process.Kill() }
Check ($process.HasExited -and $process.ExitCode -eq 0) "uninstaller exits 0 (got $(if ($process.HasExited) { $process.ExitCode } else { 'timeout' }))"
Check (Wait-Until { -not (Test-Path $exe) } 30) 'program removal completed'
Check (-not (Test-Path $exe)) 'program removed'
Check (-not (Test-Path $startMenu)) 'Start Menu shortcut removed'
Check (-not (Test-Path $desktop)) 'Desktop shortcut removed'
Check ($null -eq (InstalledVersion)) 'no longer registered'
Check ($null -eq (Compare-Object $data (DataFingerprint)) -and (Test-Path $sentinel)) 'user data still there, unchanged'
CheckUserSentinels 'after uninstall'

Copy-Item (Join-Path $dataDir '*.log*') $logs -ErrorAction SilentlyContinue
Copy-Item (Join-Path $dataDir 'updates\*') $logs -ErrorAction SilentlyContinue
if ($failures) { throw "$($failures.Count) installer check(s) failed" }
Write-Host 'All installer checks passed.'
