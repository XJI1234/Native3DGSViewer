#ifndef StageDir
  #error StageDir is required
#endif
#ifndef OutputDir
  #error OutputDir is required
#endif
#define ViewerVersion "0.3.1"
#define SetupFilename "Native3DGSViewer-0.3.1-Windows-x64-Setup"

[Setup]
AppId={{D7C155A0-3A8A-4D9A-98C2-5869E3CBF043}
AppName=3DGS Viewer
AppVersion={#ViewerVersion}
AppPublisher=Native3DGSViewer
DefaultDirName={localappdata}\Programs\3DGS Viewer
DefaultGroupName=3DGS Viewer
OutputDir={#OutputDir}
OutputBaseFilename={#SetupFilename}
UninstallDisplayIcon={app}\Native3DGSViewer.GUI.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

ChangesAssociations=yes

[Registry]
Root: HKCU; Subkey: "Software\Classes\Native3DGS.Protected\shell\open\command"; ValueType: string; ValueData: """{app}\Native3DGSViewer.GUI.exe"" ""%1"""; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\.eply\OpenWithProgids"; ValueType: string; ValueName: "Native3DGS.Protected"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.espz\OpenWithProgids"; ValueType: string; ValueName: "Native3DGS.Protected"; ValueData: ""; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\.gslic\OpenWithProgids"; ValueType: string; ValueName: "Native3DGS.Protected"; ValueData: ""; Flags: uninsdeletevalue

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\3DGS Viewer"; Filename: "{app}\Native3DGSViewer.GUI.exe"
Name: "{autodesktop}\3DGS Viewer"; Filename: "{app}\Native3DGSViewer.GUI.exe"; Tasks: desktopicon

[Tasks]
Name: desktopicon; Description: "创建桌面快捷方式"; GroupDescription: "快捷方式："; Flags: unchecked

[Run]
Filename: "{app}\Native3DGSViewer.GUI.exe"; Description: "启动 3DGS Viewer"; Flags: nowait postinstall skipifsilent
