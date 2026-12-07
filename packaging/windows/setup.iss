; Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
; This software is dual-licensed under GPLv3 and a commercial license.
; See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

#ifndef PayloadDir
  #define PayloadDir "..\..\build\installer\bin\Release"
#endif
#ifndef ClientImportLib
  #define ClientImportLib "..\..\build\installer\Release\grcm_ipc_client.lib"
#endif
[Setup]
AppId={{A21473A1-5DF0-47B2-8D92-C40AD070DD98}
AppName=GCM4DexRobot
AppVersion=1.0
DefaultDirName={autopf}\DexRobot\GCM4DexRobot
DefaultGroupName=DexRobot
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\..\build\setup
OutputBaseFilename=setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
SetupIconFile=DexRobot.ico
LicenseFile=..\..\LICENSE.md
UninstallDisplayIcon={app}\GCM4DRConfigGui.exe
CloseApplications=yes
UsePreviousTasks=no

[Dirs]
Name: "{commonappdata}\DexRobot\GCM\config"; Permissions: users-modify

[Tasks]
Name: service; Description: "Add GCM4DexRobot as service"

[Registry]
Root: HKLM64; Subkey: "Software\Kitware\CMake\Packages\grcm_ipc_client"; ValueType: string; ValueName: "GCM4DexRobot"; ValueData: "{app}\lib\cmake\grcm_ipc_client"; Flags: uninsdeletevalue uninsdeletekeyifempty

[Files]
Source: "{#ClientImportLib}"; DestDir: "{app}\lib"; Flags: ignoreversion
Source: "..\..\include\grcm_ipc.h"; DestDir: "{app}\include"; Flags: ignoreversion
Source: "..\..\proto\gcm_ipc.proto"; DestDir: "{app}\share\grcm_ipc_client"; Flags: ignoreversion
Source: "grcm_ipc_clientConfig.cmake"; DestDir: "{app}\lib\cmake\grcm_ipc_client"; Flags: ignoreversion
Source: "grcm_ipc_clientTargets.cmake"; DestDir: "{app}\lib\cmake\grcm_ipc_client"; Flags: ignoreversion
Source: "list-interfaces.ps1"; Flags: dontcopy
Source: "..\..\build\installer\sdk\lib\cmake\grcm_ipc_client\*.cmake"; DestDir: "{app}\lib\cmake\grcm_ipc_client"; Flags: ignoreversion
Source: "..\..\build\installer\sdk\lib\grcm_ipc_client.lib"; DestDir: "{app}\lib"; Flags: ignoreversion
Source: "..\..\build\installer\sdk\include\dexrobot\grcm_ipc.h"; DestDir: "{app}\include\dexrobot"; Flags: ignoreversion
Source: "..\..\build\installer\sdk\share\dexrobot\proto\gcm_ipc.proto"; DestDir: "{app}\share\dexrobot\proto"; Flags: ignoreversion
Source: "{#PayloadDir}\*.exe"; DestDir: "{app}"; Excludes: "*Test.exe"; Flags: ignoreversion
Source: "{#PayloadDir}\*.dll"; DestDir: "{app}"; Excludes: "wpcap.dll,Packet.dll,npcap*.dll"; Flags: ignoreversion
Source: "{#PayloadDir}\platforms\qwindows.dll"; DestDir: "{app}\platforms"; Flags: ignoreversion
Source: "{#PayloadDir}\styles\*.dll"; DestDir: "{app}\styles"; Flags: ignoreversion skipifsourcedoesntexist
Source: "..\..\config\devices.ini"; DestDir: "{commonappdata}\DexRobot\GCM\config"; Flags: onlyifdoesntexist uninsneveruninstall
Source: "..\..\config\gcm4dr.windows.ini"; DestDir: "{commonappdata}\DexRobot\GCM\config"; DestName: "gcm4dr.windows.ini.template"; Flags: ignoreversion
Source: "..\..\scripts\windows-service.ps1"; DestDir: "{app}\scripts"; Flags: ignoreversion
Source: "install-service.ps1"; DestDir: "{app}\scripts"; Flags: ignoreversion
Source: "..\..\LICENSE.md"; DestDir: "{app}"
Source: "..\..\LICENSES\*.txt"; DestDir: "{app}\LICENSES"
Source: "..\..\docs\README-Windows.md"; DestDir: "{app}"
Source: "..\..\build\installer\third-party-notices\*"; DestDir: "{app}\third-party-notices"; Flags: recursesubdirs createallsubdirs

Source: "..\..\docs\development-tutorials.md"; DestDir: "{app}\docs"

[Icons]
Name: "{group}\GCM Schema JSON Editor"; Filename: "{app}\GCMSchemaJsonEditor.exe"; WorkingDir: "{app}"
Name: "{group}\GCM Configuration Editor"; Filename: "{app}\GCM4DRConfigGui.exe"; WorkingDir: "{commonappdata}\DexRobot\GCM"
Name: "{group}\GCM Client Console"; Filename: "{app}\GCMCliConsoleGUI.exe"; WorkingDir: "{commonappdata}\DexRobot\GCM"

[Code]
var
  InterfacePage: TWizardPage;
  InterfaceCombo: TNewCheckListBox;
  InterfaceNames: TStringList;
  InterfaceValue: TNewStaticText;

function SelectedInterfaces: String;
var I: Integer;
begin
  Result := '';
  for I := 0 to InterfaceNames.Count - 1 do
    if InterfaceCombo.Checked[I] then begin
      if Result <> '' then Result := Result + ', ';
      Result := Result + InterfaceNames[I];
    end;
end;

procedure InterfaceChanged(Sender: TObject);
begin
  InterfaceValue.Caption := SelectedInterfaces;
  if InterfaceNames.Count = 0 then
    InterfaceValue.Caption := 'No physical Ethernet adapter found. Connect an adapter and restart setup, or disable service installation.';
end;

procedure InitializeWizard;
var
  Lines: TStringList;
  Code, I, Separator: Integer;
  OutputPath, Line: String;
begin
  InterfacePage := CreateCustomPage(wpSelectTasks, 'EtherCAT interface',
    'Select one or more dedicated physical Ethernet adapters. Npcap must be installed separately.');
  InterfaceCombo := TNewCheckListBox.Create(InterfacePage);
  InterfaceCombo.Parent := InterfacePage.Surface;
  InterfaceCombo.Width := InterfacePage.SurfaceWidth;
  InterfaceCombo.Height := ScaleY(130);
  InterfaceCombo.OnClickCheck := @InterfaceChanged;
  InterfaceValue := TNewStaticText.Create(InterfacePage);
  InterfaceValue.Parent := InterfacePage.Surface;
  InterfaceValue.Top := InterfaceCombo.Top + InterfaceCombo.Height + ScaleY(12);
  InterfaceValue.Width := InterfacePage.SurfaceWidth;
  InterfaceValue.Height := ScaleY(90);
  InterfaceValue.AutoSize := False;
  InterfaceValue.WordWrap := True;
  InterfaceNames := TStringList.Create;
  ExtractTemporaryFile('list-interfaces.ps1');
  OutputPath := ExpandConstant('{tmp}\gcm-interfaces.txt');
  if Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{tmp}\list-interfaces.ps1') + '" -OutputFile "' + OutputPath + '"',
    '', SW_HIDE, ewWaitUntilTerminated, Code) and (Code = 0) then begin
    Lines := TStringList.Create;
    try
      if FileExists(OutputPath) then begin
        Lines.LoadFromFile(OutputPath);
        for I := 0 to Lines.Count - 1 do begin
          Line := Lines[I];
          Separator := Pos(#9, Line);
          if Separator > 0 then begin
            InterfaceNames.Add(Copy(Line, 1, Separator - 1));
            InterfaceCombo.AddCheckBox(Copy(Line, Separator + 1, Length(Line)), '', 0, True, True, False, False, nil);
          end;
        end;
      end;
    finally
      Lines.Free;
    end;
  end;

  InterfaceChanged(InterfaceCombo);
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := False;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if (CurPageID = InterfacePage.ID) and WizardIsTaskSelected('service') then
    if SelectedInterfaces = '' then begin
      MsgBox('Select an available physical Ethernet adapter, or disable service installation.', mbError, MB_OK);
      Result := False;
    end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
  Arguments: String;
begin
  if CurStep = ssPostInstall then begin
    Arguments := '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\scripts\install-service.ps1') + '" -AppDirectory "' + ExpandConstant('{app}') + '"';
    Arguments := Arguments + ' -Interface "' + SelectedInterfaces + '"';
    if WizardIsTaskSelected('service') then Arguments := Arguments + ' -AddService';
    if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'), Arguments, '', SW_HIDE, ewWaitUntilTerminated, Code) or (Code <> 0) then
      RaiseException('Configuration/service installation failed. Check configuration and run the service script as administrator.');
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Code: Integer;
begin
  if CurUninstallStep = usUninstall then
    Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
      '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\scripts\windows-service.ps1') + '" uninstall', '', SW_HIDE, ewWaitUntilTerminated, Code);
end;
