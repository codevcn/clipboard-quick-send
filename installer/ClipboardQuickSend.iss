; Clipboard Quick Send — Inno Setup Script (OneDir Packaging)
#define MyAppName "Clipboard Quick Send"
#define MyAppVersion "1.2.1"
#define MyAppPublisher "Clipboard Quick Send"
#define MyAppExeName "ClipboardQuickSend.exe"

[Setup]
AppId={{6D7E5C42-8B1E-4A92-9A6E-72F3C4E8A011}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\{#MyAppName}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
LicenseFile=THIRD_PARTY_LICENSES.txt
OutputDir=dist
OutputBaseFilename=ClipboardQuickSend-Setup-{#MyAppVersion}-win64
SetupIconFile=..\apps\windows\assets\app.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
WizardImageFile=..\apps\windows\assets\installer-wizard.bmp
WizardSmallImageFile=..\apps\windows\assets\installer-small.bmp
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
AppMutex=Local\ClipboardQuickSend_SingleInstance_v1
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=commandline
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "..\apps\windows\dist\onedir\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\Uninstall {#MyAppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{#StringChange(MyAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Clipboard Quick Send (LAN TLS)"""; Flags: runhidden; RunOnceId: "DelFwRule"
Filename: "reg.exe"; Parameters: "delete ""HKCU\Software\Microsoft\Windows\CurrentVersion\Run"" /v ClipboardQuickSend /f"; Flags: runhidden; RunOnceId: "DelAutoStart"

[Code]
procedure ConfigureFirewallRule();
var
  DelCode, AddCode: Integer;
  ExePath, AddParams: String;
begin
  ExePath := ExpandConstant('{app}\{#MyAppExeName}');
  Exec(ExpandConstant('{sys}\netsh.exe'),
       'advfirewall firewall delete rule name="Clipboard Quick Send (LAN TLS)"',
       '', SW_HIDE, ewWaitUntilTerminated, DelCode);
  Log(Format('Firewall delete old rule exit=%d', [DelCode]));

  AddParams := 'advfirewall firewall add rule name="Clipboard Quick Send (LAN TLS)" dir=in action=allow program="' +
               ExePath + '" enable=yes profile=private,domain remoteip=LocalSubnet protocol=TCP description="Allow LAN/Hotspot TLS traffic for Clipboard Quick Send"';
  if not Exec(ExpandConstant('{sys}\netsh.exe'), AddParams, '', SW_HIDE, ewWaitUntilTerminated, AddCode) then
  begin
    AddCode := -1;
  end;
  Log(Format('Firewall add rule exit=%d admin=%d', [AddCode, Integer(IsAdminInstallMode)]));

  if (AddCode <> 0) and (not WizardSilent) then
  begin
    MsgBox('Không thể tự động thêm quy tắc Windows Firewall (LocalSubnet TCP).' #13#10 +
           'Khi mở ứng dụng lần đầu, hãy chọn Allow (Private networks) hoặc cài đặt với quyền Administrator để điện thoại kết nối qua LAN.',
           mbInformation, MB_OK);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    ConfigureFirewallRule();
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
  begin
    DelTree(ExpandConstant('{localappdata}\ClipboardQuickSend\temp_transfers'), True, True, True);
  end;
end;
