; Hotspot setup (Inno Setup 7). Build it with:  .\build.ps1 -Release
; build.ps1 passes AppVersion, Stage (the folder with the files to install) and, when signing is set up, Sign.

#ifndef AppVersion
  #define AppVersion "1.2"
#endif
#ifndef Stage
  #define Stage "build\release\app"
#endif

[Setup]
AppId={{7C1E5B52-3D0A-4E6B-9F41-2A8D6C0B94E7}
AppName=Hotspot
AppVersion={#AppVersion}
AppVerName=Hotspot {#AppVersion}
AppPublisher=Versace Waterfall
AppCopyright=By Versace Waterfall
VersionInfoVersion={#AppVersion}
VersionInfoProductName=Hotspot
VersionInfoDescription=Hotspot Setup
SourceDir=..
OutputDir=build\release
OutputBaseFilename=HotspotSetup-{#AppVersion}
SetupIconFile=res\hotspot.ico
SetupArchitecture=x64
MinVersion=10.0.17763
PrivilegesRequired=admin
; Hotspot always runs with administrator rights, so its settings folder and the icon it can put on the desktop
; belong to the same account that runs Setup and the uninstaller. The per-user entries under [UninstallDelete] are meant.
UsedUserAreasWarning=no
DefaultDirName={autopf}\Hotspot
DisableProgramGroupPage=yes
WizardStyle=modern dynamic
Compression=lzma2/max
SolidCompression=yes
UninstallDisplayName=Hotspot
UninstallDisplayIcon={app}\hotspot.exe
; Setup stops a running copy itself (see PrepareToInstall), so the cable is unprotected for seconds, not minutes.
CloseApplications=no
RestartApplications=no
#ifdef Sign
; Signs Setup, its uninstaller and the temporary copies Setup makes of itself.
SignTool=hotspot
SignedUninstaller=yes
#endif

[Tasks]
Name: "autostart"; Description: "Start with Windows (12V cable protection from the moment you sign in)"; GroupDescription: "Protection:"
Name: "desktopicon"; Description: "Create a desktop icon"; GroupDescription: "Shortcuts:"; Flags: unchecked

[Files]
Source: "{#Stage}\hotspot.exe"; DestDir: "{app}"; Flags: ignoreversion
; The official PawnIO installer, unmodified. Run below if the driver is missing; also used by the button in Settings.
Source: "{#Stage}\PawnIO_setup.exe"; DestDir: "{app}"; Flags: ignoreversion
; Intel PresentMon, the official console program, unmodified. hotspot.exe runs it for the FPS counter while the overlay is open.
Source: "{#Stage}\PresentMon.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Hotspot"; Filename: "{app}\hotspot.exe"; Comment: "12V cable protection and hotspot overlay"
Name: "{autodesktop}\Hotspot"; Filename: "{app}\hotspot.exe"; Comment: "12V cable protection and hotspot overlay"; Tasks: desktopicon

[Run]
Filename: "{app}\hotspot.exe"; Parameters: "--install-task"; StatusMsg: "Turning on Start with Windows..."; Flags: runhidden waituntilterminated; Tasks: autostart
Filename: "{app}\hotspot.exe"; Description: "Start Hotspot now"; Flags: nowait postinstall skipifsilent runascurrentuser

[UninstallRun]
Filename: "{app}\hotspot.exe"; Parameters: "--remove-task"; Flags: runhidden waituntilterminated; RunOnceId: "HotspotRemoveTask"

[UninstallDelete]
; Settings, log and snapshots of the installed copy, and the open/close icon its Settings window can create.
Type: filesandordirs; Name: "{localappdata}\Hotspot"
Type: files; Name: "{userdesktop}\Hotspot overlay.lnk"

[Code]
const
  RunningMutex = 'Local\HotspotOverlay.Instance';   { MUTEX_NAME in src\main.c }

var
  DriverRestart: Boolean;

function DriverInstalled(): Boolean;
begin
  Result := RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\PawnIO')
         or RegKeyExists(HKLM, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\PawnIO');
end;

{ Asks a running copy to exit and waits up to 6 s for it to be gone. True when nothing is running afterwards. }
function StopRunningCopy(const Exe: String): Boolean;
var
  Code, I: Integer;
begin
  if CheckForMutexes(RunningMutex) and FileExists(Exe) then
  begin
    Exec(Exe, '--exit', '', SW_HIDE, ewWaitUntilTerminated, Code);
    for I := 1 to 60 do
    begin
      if not CheckForMutexes(RunningMutex) then
        Break;
      Sleep(100);
    end;
  end;
  Result := not CheckForMutexes(RunningMutex);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if CheckForMutexes(RunningMutex) then
  begin
    { the new exe can stop any running copy, installed or unzipped somewhere else }
    ExtractTemporaryFile('hotspot.exe');
    if not StopRunningCopy(ExpandConstant('{tmp}\hotspot.exe')) then
      Result := 'Hotspot is still running. Choose Exit from its tray icon, then run Setup again.';
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
begin
  if (CurStep = ssPostInstall) and not DriverInstalled() then
  begin
    WizardForm.StatusLabel.Caption := 'Installing the hotspot sensor driver (PawnIO)...';
    if not Exec(ExpandConstant('{app}\PawnIO_setup.exe'), '-install -silent', '', SW_HIDE, ewWaitUntilTerminated, Code) then
      Code := -1;
    Log(Format('PawnIO setup exit code: %d', [Code]));
    if Code = 3010 then
      DriverRestart := True
    else if Code <> 0 then
      SuppressibleMsgBox('The hotspot sensor driver could not be installed (code ' + IntToStr(Code) + ').' + #13#10 + #13#10 +
        'Cable protection works without it. The gauge shows the GPU core temperature until the driver is installed from the Settings window of Hotspot.',
        mbInformation, MB_OK, IDOK);
  end;
end;

function NeedRestart(): Boolean;
begin
  Result := DriverRestart;
end;

function InitializeUninstall(): Boolean;
begin
  StopRunningCopy(ExpandConstant('{app}\hotspot.exe'));
  Result := True;
end;

{ Hotspot writes its settings and log as it exits. Security software often still has those files open a moment
  later, and Windows then refuses to remove the folder. So the settings folder is removed here, with retries. }
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Dir: String;
  I: Integer;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    Dir := ExpandConstant('{localappdata}\Hotspot');
    for I := 1 to 20 do
    begin
      if not DirExists(Dir) then
        Break;
      DelTree(Dir, True, True, True);
      if not DirExists(Dir) then
        Break;
      Log(Format('Settings folder still present after attempt %d, retrying', [I]));
      Sleep(150);
    end;
  end;
end;
