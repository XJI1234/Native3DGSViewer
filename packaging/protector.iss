[Setup]
AppId={{47C1DFA7-9AA2-4B62-94F0-235AAA33CA51}
AppName=Native3DGS Model Protector
AppVersion={#ProductVersion}
AppPublisher=Native3DGSViewer
VersionInfoVersion={#ProductVersion}.0
DefaultDirName={localappdata}\Programs\Native3DGS Model Protector
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=Native3DGSModelProtector-{#ProductVersion}-Windows-x64-Setup
UninstallDisplayIcon={app}\Native3DGS.ModelProtector.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[Icons]
Name: "{autoprograms}\Native3DGS Model Protector"; Filename: "{app}\Native3DGS.ModelProtector.exe"
