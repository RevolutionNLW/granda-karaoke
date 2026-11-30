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
; Program.new -> Program), as the last file step (Setup can still abort and
; put the old version back), and Program.previous is removed at the end. A failure or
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
; Entries are installed in this order. The program goes to Program.new; the
; last entry swaps it into place (SwapIn) while Setup can still abort and
; roll back, before the uninstall entry and log are written.
Source: "{#SourceDir}\Program\*"; DestDir: "{app}\Program.new"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#SourceDir}\Test Songs\*"; DestDir: "{app}\Test Songs"; Flags: ignoreversion recursesubdirs createallsubdirs
#ifdef FailForTesting
; Tests only: an installation that fails after copying part of the program.
Source: "{#SourceDir}\Check Installation.cmd"; DestDir: "{app}\Program.new"; DestName: "fail.marker"; AfterInstall: FailForTesting
#endif
Source: "{#SourceDir}\Check Installation.cmd"; DestDir: "{app}"; Flags: ignoreversion; AfterInstall: SwapIn

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\Program\{#ExeName}"; WorkingDir: "{app}\Program"
Name: "{autoprograms}\{#AppName} - Check Installation"; Filename: "{app}\Check Installation.cmd"; WorkingDir: "{app}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\Program\{#ExeName}"; WorkingDir: "{app}\Program"; Tasks: desktopicon

[Run]
Filename: "{app}\Program\{#ExeName}"; Description: "Open {#AppName} now"; Flags: nowait postinstall skipifsilent
; An update reopens the program by itself.
Filename: "{app}\Program\{#ExeName}"; Flags: nowait; Check: IsUpdate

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
  if DirExists(ExpandConstant('{app}\Program.failed')) then
    DelTree(ExpandConstant('{app}\Program.failed'), True, True, True);
  if DirExists(ProgramDir()) and DirExists(PreviousDir()) then
    DelTree(PreviousDir(), True, True, True);
end;

function InitializeSetup(): Boolean;
var
  Waited: Integer;
begin
  Result := True;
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

// The last [Files] entry: Program.new is complete, so it is swapped in. Any
// failure puts the old version back and aborts Setup (before the uninstall
// entry and log are written); DeinitializeSetup then reports it.
procedure SwapIn();
begin
  if DirExists(ProgramDir()) and not RenameWaiting(ProgramDir(), PreviousDir()) then
    RaiseException('the old version was still in use');
#ifdef FailSwapForTesting
  // Tests only: the second rename fails.
  RaiseException('Simulated swap failure for testing');
#endif
  if not RenameWaiting(NewDir(), ProgramDir()) then
    RaiseException('the new version could not be put in place');
end;

// Committed: the old version is no longer needed.
procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep <> ssPostInstall then
    Exit;
  Finished := True;
  if DirExists(PreviousDir()) then
    DelTree(PreviousDir(), True, True, True);
  WriteResult(True, '');
end;

// Any failure or cancel before the end: the installed version is put back
// (if it had been moved aside) and the new copy removed.
procedure DeinitializeSetup();
var
  Restored: Boolean;
begin
  if not Started or Finished then
    Exit;
  Restored := True;
  if DirExists(PreviousDir()) then begin
    // The new version was (partly) swapped in: out again first, as one rename.
    if DirExists(ProgramDir()) then
      if not RenameFile(ProgramDir(), ExpandConstant('{app}\Program.failed')) then
        Restored := False;
    if Restored and not RenameFile(PreviousDir(), ProgramDir()) then
      Restored := False;
    DelTree(ExpandConstant('{app}\Program.failed'), True, True, True);
  end;
  if DirExists(NewDir()) then
    DelTree(NewDir(), True, True, True);
  if Restored then
    WriteResult(False, 'the installation stopped; the previous version was kept')
  else
    WriteResult(False, 'the installation stopped and the previous version could not be put back');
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

#ifdef FailForTesting
procedure FailForTesting();
begin
  RaiseException('Simulated failure for testing');
end;
#endif
