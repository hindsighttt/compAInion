; Inno Setup script for compAInion. Built by tools\package.ps1, which passes AppVersion, StageDir and OutputDir.
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef StageDir
  #error StageDir is required. Run tools\package.ps1.
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif

[Setup]
AppId={{6B4E2C7A-3D1F-4E58-9A0B-C0A1F7E5D2B3}
AppName=compAInion
AppVersion={#AppVersion}
AppPublisher=compAInion
; Per-user install: no administrator prompt, and the app can write its settings, keys and speech model beside itself.
PrivilegesRequired=lowest
DefaultDirName={localappdata}\Programs\compAInion
DefaultGroupName=compAInion
DisableProgramGroupPage=yes
OutputDir={#OutputDir}
OutputBaseFilename=compAInion-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
UninstallDisplayIcon={app}\build\Release\compAInion.exe
CloseApplications=yes
RestartApplications=no

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion

[Dirs]
Name: "{app}\build\voice-chat"

[Icons]
Name: "{autoprograms}\compAInion"; Filename: "{app}\build\Release\compAInion.exe"; WorkingDir: "{app}\build\Release"
Name: "{autoprograms}\compAInion licenses"; Filename: "{app}\licenses"
Name: "{autodesktop}\compAInion"; Filename: "{app}\build\Release\compAInion.exe"; WorkingDir: "{app}\build\Release"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; Flags: unchecked

[Run]
Filename: "{app}\build\Release\compAInion.exe"; Description: "Start compAInion"; WorkingDir: "{app}\build\Release"; \
  Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Created after installation: the downloaded speech model, API keys, logs and settings.
Type: filesandordirs; Name: "{app}\build"
; Python and Node write bytecode caches at run time; remove them so no folders are left behind.
Type: filesandordirs; Name: "{app}\tools"
Type: filesandordirs; Name: "{app}\runtime"
Type: dirifempty; Name: "{app}"

[Code]
var
  KeysPage: TInputQueryWizardPage;

procedure InitializeWizard;
begin
  KeysPage := CreateInputQueryPage(wpSelectTasks, 'API keys',
    'compAInion talks through two online services. Paste your own keys; they are saved only on this PC.',
    'DeepSeek (chat): platform.deepseek.com/api_keys' + #13#10 +
    'Fish Audio (voice): fish.audio/app/api-keys' + #13#10 + #13#10 +
    'You can leave these empty and add them later. On first launch compAInion also downloads the NVIDIA ' +
    'Parakeet speech model (about 650 MB, CC BY 4.0); it needs an internet connection once.');
  KeysPage.Add('DeepSeek API key:', True);
  KeysPage.Add('Fish Audio API key:', True);
end;

procedure SaveKey(const FileName, Value: String);
var
  Path: String;
begin
  if Trim(Value) = '' then Exit;
  Path := ExpandConstant('{app}\build\voice-chat\') + FileName;
  SaveStringToFile(Path, Trim(Value), False);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    SaveKey('deepseek.key', KeysPage.Values[0]);
    SaveKey('fish.key', KeysPage.Values[1]);
  end;
end;
