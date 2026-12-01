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
; into Program.new while the installed Program folder is left alone; only
; then are the two swapped with two renames (Program -> Program.previous,
; Program.new -> Program) and Program.previous removed. If the swap fails the
; old version is put back, re-registered, and Setup exits with code 1. A failure or
; cancel while copying removes Program.new and nothing else. If the power
; fails between the two renames, the next run of any installer finds no
; Program but a Program.previous and puts it back before doing anything
; else; Program.previous is never deleted while Program is missing.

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
Filename: "{app}\Program\{#ExeName}"; Description: "Open {#AppName} now"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; The program's files were installed as Program.new and renamed: removed here.
Type: filesandordirs; Name: "{app}\Program"
Type: filesandordirs; Name: "{app}\Program.new"
Type: filesandordirs; Name: "{app}\Program.previous"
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
procedure Recover();
begin
  if not DirExists(ProgramDir()) and DirExists(PreviousDir()) then
    RenameFile(PreviousDir(), ProgramDir());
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
  Recover();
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

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep <> ssPostInstall then
    Exit;
  Finished := True;
  if SwapIn() then begin
    if DirExists(PreviousDir()) then
      DelTree(PreviousDir(), True, True, True);
    WriteResult(True, '');
  end else begin
    SwapFailed := True;
    if OldVersion <> '' then
      RegWriteStringValue(HKCU, UninstallKey, 'DisplayVersion', OldVersion);
    Log('The swap failed; the previous version (' + OldVersion + ') was kept.');
  end;
  Reopen();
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
