; Installer for the current user, without administrator rights. release-local.ps1 calls it:
;   ISCC.exe /DAppVersion=<version> installer\LightConvert.iss

#ifndef AppVersion
  #error Use scripts\release-local.ps1, or give /DAppVersion=<version>
#endif

[Setup]
AppId={{0E4B76A8-7C63-4E31-B1D4-72912E75DF37}
AppName=LightConvert
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}
AppPublisher=LightSuite
AppPublisherURL=https://github.com/LightSuite/LightConvert
AppSupportURL=https://github.com/LightSuite/LightConvert/issues
DefaultDirName={localappdata}\Programs\LightConvert
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19045
LicenseFile=..\LICENSE
OutputDir=..\dist
OutputBaseFilename=LightConvert-v{#AppVersion}-win64-setup
SetupIconFile=..\resources\lightconvert.ico
Compression=lzma2
SolidCompression=yes
CloseApplications=yes
UninstallDisplayIcon={app}\LightConvert.exe

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: checkedonce

[Files]
Source: "..\build\LightConvert.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD-PARTY.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\LightConvert"; Filename: "{app}\LightConvert.exe"; Comment: "Convert files on this PC"
Name: "{autodesktop}\LightConvert"; Filename: "{app}\LightConvert.exe"; Comment: "Convert files on this PC"; Tasks: desktopicon

[Run]
Filename: "{app}\LightConvert.exe"; Description: "Launch LightConvert"; Flags: nowait postinstall skipifsilent
