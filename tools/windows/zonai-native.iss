; Inno Setup script for the Zonai Native compiler (Windows x64). Built by .github/workflows/release-compiler.yml:
;   ISCC.exe /DAppVersion=<version> /DSource=<extracted compiler folder> /DOutputDir=<dist> tools\windows\zonai-native.iss
; Installs the compiler folder exactly as in the release ZIP (bundle.json hashes still match), per user, without
; administrator rights. It contains no game content; the player's PC compiles the game from their own files.

#ifndef AppVersion
  #error AppVersion is required
#endif
#ifndef Source
  #error Source is required
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif

[Setup]
AppId={{5B1C6F0E-7A43-4C1E-9E7B-2C1F9A0D3E61}
AppName=Zonai Native
AppVersion={#AppVersion}
AppVerName=Zonai Native {#AppVersion}
AppPublisher=Zonai Native contributors
AppPublisherURL=https://github.com/fgabe/zonai-native
AppSupportURL=https://github.com/fgabe/zonai-native/issues
DefaultDirName={localappdata}\Programs\Zonai Native
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=Zonai-Native-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
LicenseFile={#Source}\source\LICENSE
UninstallDisplayIcon={app}\Zonai Native Compiler.exe
UninstallDisplayName=Zonai Native {#AppVersion}

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[InstallDelete]
; An update replaces the whole compiler: files a newer bundle dropped must not stay behind.
Type: filesandordirs; Name: "{app}\python"
Type: filesandordirs; Name: "{app}\llvm"
Type: filesandordirs; Name: "{app}\deps"
Type: filesandordirs; Name: "{app}\bin"
Type: filesandordirs; Name: "{app}\translator"
Type: filesandordirs; Name: "{app}\source"
Type: filesandordirs; Name: "{app}\licenses"

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Icons]
Name: "{autoprograms}\Zonai Native Compiler"; Filename: "{app}\Zonai Native Compiler.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\Zonai Native Compiler"; Filename: "{app}\Zonai Native Compiler.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\Zonai Native Compiler.exe"; Description: "Open the Zonai Native compiler"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Python writes bytecode caches beside the sources; compiled games live in the output folder the player chose and
; are never touched.
Type: filesandordirs; Name: "{app}\source"
Type: filesandordirs; Name: "{app}\python"
