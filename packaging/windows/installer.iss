; The Windows installer of Frankie's Karaoke Studio (Inno Setup 6), built from
; the portable package folder by package.ps1's caller:
;
;   iscc /DAppVersion=0.1.3 /DSourceDir=<package> /DOutputDir=<out> installer.iss
;
; For one person, with no administrator prompt: the program goes to
;   %LOCALAPPDATA%\Programs\Frankie's Karaoke Studio\Program
; (a path that never changes, so pinned shortcuts keep working), with Desktop
; and Start Menu shortcuts. Songs, playlists, corrections, Key/Tempo memory,
; caches and settings live in the program's data folder
; (%LOCALAPPDATA%\Granda\FrankiesKaraokeStudio): never touched here, and kept
; when the program is uninstalled.
;
; Updates run this same installer silently (/VERYSILENT /FKSUPDATE
; /RESULTFILE=...): it waits for the program to close, installs, records the
; outcome for the program and opens it again.
;
; Rollback does not depend on Inno's own. The new version is copied in full
; into Program.new and checks its own packaged components there while the
; installed Program folder stays live and untouched. Only a passing copy is
; swapped in with two renames (Program -> Program.previous, Program.new ->
; Program), then Program.previous is removed. If checking or swapping fails,
; the old version is kept, re-registered, and Setup exits with code 1.
;
; The interruption states are unambiguous. During copying or checking,
; Program is still the old version and Program.new may exist. Between the two
; swap renames there is no Program and a complete Program.previous remains.
; After both renames, Program is the complete, already-checked new version and
; Program.previous is cleanup debris. Recovery restores Program.previous only
; when Program is missing; otherwise it removes Program.previous and
; Program.new. Program.previous is never deleted while Program is missing.

#ifndef AppVersion
  #error Define AppVersion (/DAppVersion=0.1.3)
#endif
#ifndef SourceDir
  #error Define SourceDir (the portable package folder)
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif

#define AppName "Frankie's Karaoke Studio"
#define ExeName "FrankiesKaraokeStudio.exe"
; For Pascal string literals in [Code] (the apostrophe doubled).
#define AppNameInCode StringChange(AppName, "'", "''")
; The program holds <RunningMutexPrefix><user name> while it runs
; (src/platform/SingleInstance.cpp), in every session of this user.
#define RunningMutexPrefix "Global\Granda.FrankiesKaraokeStudio.Running."

[Setup]
AppId={{EAE5A212-B60C-4132-8B80-C21ABDCFC43D}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=Granda
AppPublisherURL=https://github.com/RevolutionNLW/granda-karaoke
VersionInfoVersion={#AppVersion}
VersionInfoProductName={#AppName}
DefaultDirName={localappdata}\Programs\{#AppName}
DisableDirPage=yes
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir={#OutputDir}
OutputBaseFilename=FrankiesKaraokeStudio-Setup-{#AppVersion}-x64
SetupIconFile=..\icon\FrankiesKaraokeStudio.ico
UninstallDisplayIcon={app}\Program\{#ExeName}
UninstallDisplayName={#AppName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; The program is closed by the update itself, or by asking (see the code).
CloseApplications=no
RestartApplications=no
SetupLogging=yes
#ifdef Sign
; Authenticode signing, once a certificate exists: iscc /DSign "/Sfks=signtool sign ... $f"
SignTool=fks
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
ConfirmUninstall=Remove %1 from this computer?%n%nSongs, playlists, corrections, Key and Tempo settings and all other settings are kept, and are there again if the program is installed later.

[Tasks]
Name: "desktopicon"; Description: "Put a shortcut on the desktop"; GroupDescription: "Shortcuts:"

[Files]
; The program goes to Program.new; it is swapped into place at the end (see
; the code). Note: an exception in a BeforeInstall/AfterInstall function does
; not stop Inno Setup (it is logged and installation goes on), so nothing
; here relies on one.
Source: "{#SourceDir}\Program\*"; DestDir: "{app}\Program.new"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceDir}\Test Songs\*"; DestDir: "{app}\Test Songs"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceDir}\Check Installation.cmd"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\Program\{#ExeName}"; WorkingDir: "{app}\Program"
Name: "{autoprograms}\{#AppName} - Check Installation"; Filename: "{app}\Check Installation.cmd"; WorkingDir: "{app}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\Program\{#ExeName}"; WorkingDir: "{app}\Program"; Tasks: desktopicon

[Run]
; (Shown on the last page, after the swap.) An update reopens the program from
; the code instead: plain [Run] entries run before the swap.
Filename: "{app}\Program\{#ExeName}"; Description: "Open {#AppName} now"; Flags: nowait postinstall skipifsilent; Check: CanOfferRun

[UninstallDelete]
; The program's files were installed as Program.new and renamed: removed here.
Type: filesandordirs; Name: "{app}\Program"
Type: filesandordirs; Name: "{app}\Program.new"
Type: filesandordirs; Name: "{app}\Program.previous"
Type: filesandordirs; Name: "{app}\Program.failed"
Type: files; Name: "{app}\installation-check.txt"

[Code]
var
  Started: Boolean;
  Finished: Boolean;
  SwapFailed: Boolean;
  OldVersion: String;

const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{EAE5A212-B60C-4132-8B80-C21ABDCFC43D}_is1';

function ProgramDir(): String;
begin
  Result := ExpandConstant('{app}\Program');
end;

function NewDir(): String;
begin
  Result := ExpandConstant('{app}\Program.new');
end;

function PreviousDir(): String;
begin
  Result := ExpandConstant('{app}\Program.previous');
end;

function IsUpdate(): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), '/FKSUPDATE') = 0 then
      Result := True;
end;

// For the program's next start (see Updater::takeLastResult).
procedure WriteResult(Installed: Boolean; Detail: String);
var
  Target, Text: String;
begin
  Target := ExpandConstant('{param:RESULTFILE|}');
  if Target = '' then
    Exit;
  if Installed then
    Text := '{"version":"{#AppVersion}","installed":true,"detail":""}'
  else
    Text := '{"version":"{#AppVersion}","installed":false,"detail":"' + Detail + '"}';
  DeleteFile(Target + '.partial');
  if SaveStringToFile(Target + '.partial', Text, False) then begin
    DeleteFile(Target);
    RenameFile(Target + '.partial', Target);
  end;
end;

function ProgramRunning(): Boolean;
begin
  Result := CheckForMutexes('{#RunningMutexPrefix}' + GetUserNameString());
end;

// A rename that waits for files briefly in use (the audio-plugin scanner
// finishing) for up to 30 seconds.
function RenameWaiting(Source, Target: String): Boolean;
var
  Tries: Integer;
begin
  Tries := 0;
  Result := RenameFile(Source, Target);
  while not Result and (Tries < 120) do begin
    Sleep(250);
    Tries := Tries + 1;
    Result := RenameFile(Source, Target);
  end;
end;

// What an earlier, interrupted run left: the installed version is put back
// if it was moved aside, and an unfinished new copy is removed. A
// Program.previous beside a Program is what a finished swap left behind.
// False when the installed version could not be put back: then nothing else
// may happen, or a failing new copy could take its place.
function Recover(): Boolean;
begin
  Result := True;
  if not DirExists(ProgramDir()) and DirExists(PreviousDir()) then
    if not RenameWaiting(PreviousDir(), ProgramDir()) then begin
      Log('The previous version could not be put back from ' + PreviousDir());
      Result := False;
      Exit;
    end;
  if DirExists(NewDir()) then
    DelTree(NewDir(), True, True, True);
  if DirExists(ProgramDir()) and DirExists(PreviousDir()) then
    DelTree(PreviousDir(), True, True, True);
end;

function InitializeSetup(): Boolean;
var
  Waited: Integer;
begin
  Result := True;
  if not RegQueryStringValue(HKCU, UninstallKey, 'DisplayVersion', OldVersion) then
    OldVersion := '';
  if not ProgramRunning() then
    Exit;
  if WizardSilent() then begin
    // An update: the program is closing by itself; give it a minute.
    Waited := 0;
    while ProgramRunning() and (Waited < 60000) do begin
      Sleep(250);
      Waited := Waited + 250;
    end;
    if ProgramRunning() then begin
      WriteResult(False, 'the program did not close');
      Result := False;
    end;
  end else begin
    while ProgramRunning() do
      if MsgBox('{#AppNameInCode} is open. Please close it, then press OK.', mbInformation, MB_OKCANCEL) = IDCANCEL then begin
        Result := False;
        Exit;
      end;
  end;
end;

// Before anything is copied: recovery, then a check that the installed
// version can be moved aside at all (nothing in it in use). The check renames
// it and straight back; an interruption in between is put right by Recover.
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not Recover() then begin
    WriteResult(False, 'the previous version could not be put back; please restart the computer and run it again');
    Result := '{#AppNameInCode} could not be prepared for the update. Nothing has been changed; ' +
      'please restart the computer and run the installer again.';
    Exit;
  end;
  if DirExists(ProgramDir()) then begin
    if not RenameWaiting(ProgramDir(), PreviousDir()) then begin
      WriteResult(False, 'the old version was still in use');
      Result := '{#AppNameInCode} is still in use. Nothing has been changed; please close it and try again.';
      Exit;
    end;
    if not RenameFile(PreviousDir(), ProgramDir()) then begin
      WriteResult(False, 'the installation could not continue; please run it again');
      Result := '{#AppNameInCode} could not be prepared for the update. Please run the installer again.';
      Exit;
    end;
  end;
  Started := True;
end;

// An update opens the program again (a few tries; a failure is logged, and
// the program can still be opened from its shortcut).
procedure Reopen();
var
  Code, Tries: Integer;
begin
  if not IsUpdate() or not FileExists(ProgramDir() + '\{#ExeName}') then
    Exit;
  for Tries := 1 to 3 do begin
    if Exec(ProgramDir() + '\{#ExeName}', '', ProgramDir(), SW_SHOWNORMAL, ewNoWait, Code) then
      Exit;
    Log('Could not open the program again: ' + SysErrorMessage(Code));
    Sleep(1000);
  end;
end;

// The swap, once every file is in Program.new. If it fails the old version
// is put back, the old version number is registered again, Setup ends with
// exit code 1 (GetCustomSetupExitCode) and the result says so.
function SwapIn(): Boolean;
begin
  Result := False;
  if DirExists(ProgramDir()) and not RenameWaiting(ProgramDir(), PreviousDir()) then begin
    DelTree(NewDir(), True, True, True);
    WriteResult(False, 'the old version was still in use; it was kept');
    Exit;
  end;
#ifdef FailSwapForTesting
  // Tests only: the second rename fails.
  if True then begin
#else
  if not RenameWaiting(NewDir(), ProgramDir()) then begin
#endif
    if DirExists(PreviousDir()) and RenameFile(PreviousDir(), ProgramDir()) then
      WriteResult(False, 'the new version could not be put in place; the previous version was kept')
    else
      WriteResult(False, 'the new version could not be put in place');
    DelTree(NewDir(), True, True, True);
    Exit;
  end;
  Result := True;
end;

function HealthReportPath(): String;
var
  ResultFile: String;
begin
  ResultFile := ExpandConstant('{param:RESULTFILE|}');
  if ResultFile <> '' then
    Result := AddBackslash(ExtractFileDir(ResultFile)) + 'update-health-check.txt'
  else
    Result := ExpandConstant('{tmp}\update-health-check.txt');
end;

// Component-only: no song and no sound device. --self-check has its own
// 120-second watchdog, so ewWaitUntilTerminated is bounded here.
function NewProgramPassesHealthCheck(): Boolean;
var
  Code: Integer;
  Report, Parameters: String;
  Text: AnsiString;
begin
  Report := HealthReportPath();
  DeleteFile(Report);
#ifdef FailHealthCheckForTesting
  SaveStringToFile(Report, '[FAIL] Forced health-check failure for the installer test' + #13#10 +
    'RESULT: FAIL (testing)' + #13#10, False);
  Result := False;
#else
  Parameters := '--self-check "' + Report + '"';
  Result := Exec(NewDir() + '\{#ExeName}', Parameters, NewDir(), SW_HIDE,
    ewWaitUntilTerminated, Code);
  if Result then
    Result := Code = 0;
  // Exit code 0 is not enough: the report must say that the copy used its
  // own audio components (not ones installed elsewhere on the computer).
  if Result then
    Result := LoadStringFromFile(Report, Text) and (Pos('Packaged copy: yes', Text) > 0) and
      (Pos('RESULT: PASS', Text) > 0);
#endif
  if Result then
    Log('The new program passed its component health check: ' + Report)
  else
    Log('The new program failed or timed out in its component health check: ' + Report);
end;

// An ordinary installation by a person (not a silent update) is told in
// plain words; a silent update is reported by the program from the result.
procedure TellPerson(Text: String);
begin
  if not WizardSilent() then
    MsgBox(Text, mbError, MB_OK);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  HadProgram: Boolean;
begin
  if CurStep <> ssPostInstall then
    Exit;
  Finished := True;
  // A Program.previous counts too: a failing new copy never replaces an
  // installed version, wherever it is.
  HadProgram := DirExists(ProgramDir()) or DirExists(PreviousDir());
  if NewProgramPassesHealthCheck() then begin
    if SwapIn() then begin
      if DirExists(PreviousDir()) then
        DelTree(PreviousDir(), True, True, True);
      WriteResult(True, '');
    end else begin
      SwapFailed := True;
      if OldVersion <> '' then
        RegWriteStringValue(HKCU, UninstallKey, 'DisplayVersion', OldVersion);
      Log('The swap failed; the previous version (' + OldVersion + ') was kept.');
      if DirExists(ProgramDir()) then
        TellPerson('The new version of {#AppNameInCode} could not be put in place, so it was not installed.' + #13#10#13#10 +
          'The version you had before is still installed and works as before.')
      else
        TellPerson('The new version of {#AppNameInCode} could not be put in place.' + #13#10#13#10 +
          'Please restart the computer and run this installer again.');
    end;
  end else begin
    SwapFailed := True;
    if HadProgram then begin
      DelTree(NewDir(), True, True, True);
      if OldVersion <> '' then
        RegWriteStringValue(HKCU, UninstallKey, 'DisplayVersion', OldVersion);
      WriteResult(False, 'the new version did not pass its check on this computer; the previous version was kept');
      Log('The candidate health check failed; the installed version (' + OldVersion + ') was never moved.');
      TellPerson('The new version of {#AppNameInCode} did not pass its own check on this computer, ' +
        'so it was not installed.' + #13#10#13#10 + 'The version you had before is still installed and ' +
        'works as before. Nothing else was changed.');
    end else if SwapIn() then begin
      WriteResult(False, 'the program did not pass its check on this computer');
      Log('The health check failed on a first installation; the program was installed for diagnosis.');
      TellPerson('{#AppNameInCode} was installed, but its own check found a problem on this computer, ' +
        'so it will not be opened.' + #13#10#13#10 + 'Please tell the person who set it up. The ' +
        'details are in: ' + HealthReportPath());
    end else begin
      if OldVersion <> '' then
        RegWriteStringValue(HKCU, UninstallKey, 'DisplayVersion', OldVersion);
      Log('The health check and the first-install swap both failed.');
      TellPerson('The program did not pass its own check and could not be put in place.' + #13#10#13#10 +
        'Please restart the computer and run this installer again.');
    end;
  end;
  Reopen();
end;

function CanOfferRun(): Boolean;
begin
  Result := not SwapFailed;
end;

function GetCustomSetupExitCode(): Integer;
begin
  if SwapFailed then
    Result := 1
  else
    Result := 0;
end;

// Any failure or cancel while copying: only the unfinished new copy goes; the
// installed version was never touched.
procedure DeinitializeSetup();
begin
  if Started and not Finished then begin
    if DirExists(NewDir()) then
      DelTree(NewDir(), True, True, True);
    WriteResult(False, 'the installation stopped; the previous version was kept');
  end;
end;

function InitializeUninstall(): Boolean;
begin
  Result := True;
  while ProgramRunning() do
    if UninstallSilent() or (MsgBox('{#AppNameInCode} is open. Please close it, then press OK.', mbInformation, MB_OKCANCEL) = IDCANCEL) then begin
      Result := False;
      Exit;
    end;
end;
