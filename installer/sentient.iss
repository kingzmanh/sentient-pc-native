; Sentient - PC native: installer
; Build: ISCC installer\sentient.iss   (output: installer\Output\Sentient-PC-Native-Setup.exe; make release)
; The player supplies their own copy of the game: the CD image (.iso / .cue / .bin) or WINSENT.EXE
; on the disc or in a copied folder.  Setup has the game copy it into the game folder
; (Sentient.exe --import, src/rt/import.c) the way the game's own Windows installer did.
; No game data is in the installer.
; Silent install: Sentient-PC-Native-Setup.exe /VERYSILENT /GAMECOPY="C:\path\SENTIENTPC.cue"

#define AppName "Sentient - PC native"
#define AppVersion "1.0"

[Setup]
AppId={{9E3C2A71-5B4D-4F86-A1C2-5E17D0C0A101}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher=kingzmanh
DefaultDirName={autopf}\Sentient - PC native
DefaultGroupName=Sentient - PC native
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputBaseFilename=Sentient-PC-Native-Setup
SetupIconFile=..\build\game.ico
UninstallDisplayIcon={app}\Sentient.exe
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
DisableProgramGroupPage=yes

[Tasks]
Name: desktopicon; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"

[Files]
Source: "..\Sentient.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Sentient"; Filename: "{app}\Sentient.exe"
Name: "{group}\Read me"; Filename: "{app}\README.md"
Name: "{group}\Uninstall"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Sentient"; Filename: "{app}\Sentient.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Sentient.exe"; Description: "Play Sentient now"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; the game folder (built from your CD) stays: nothing the game wrote in it is lost; the runtime's logs go
Type: files; Name: "{app}\sentient.log"
Type: files; Name: "{app}\sentient.ini"
Type: files; Name: "{app}\sentient_registry.txt"
Type: files; Name: "{app}\sentient_rec_*.txt"
Type: files; Name: "{app}\record_ffmpeg.log"
Type: filesandordirs; Name: "{app}\shots"

[Code]
var
  CopyPage: TInputFileWizardPage;

function InitializeSetup: Boolean;
begin
  Result := True;
  { a silent install must be told where the game is, or it stops here }
  if WizardSilent and not FileExists(ExpandConstant('{param:GAMECOPY|}')) then begin
    Log('Silent install needs /GAMECOPY= pointing at the Sentient CD image or WINSENT.EXE.');
    Result := False;
  end;
end;

procedure InitializeWizard;
begin
  CopyPage := CreateInputFilePage(wpSelectDir,
    'Your copy of the game',
    'The game runs from your own Sentient PC CD.',
    'Pick the CD image (.iso, .cue or .bin), or WINSENT.EXE on the disc or in a folder with a copy of the disc. ' +
    'The CD is copied into the game folder during setup (about 450 MB), so it is never needed again.');
  CopyPage.Add('Sentient CD image or WINSENT.EXE:', 'Sentient CD (*.iso;*.cue;*.bin;WINSENT.EXE)|*.iso;*.cue;*.bin;WINSENT.EXE|All files|*.*', '.iso');
  CopyPage.Values[0] := ExpandConstant('{param:GAMECOPY|}');
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = CopyPage.ID then begin
    Log('Game copy: [' + CopyPage.Values[0] + ']');
    if not FileExists(CopyPage.Values[0]) then begin
      MsgBox('Please pick your Sentient CD image, or WINSENT.EXE on the disc or in a copied folder.', mbError, MB_OK);
      Result := False;
    end;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
  App: String;
begin
  if CurStep = ssPostInstall then begin
    App := ExpandConstant('{app}');
    WizardForm.StatusLabel.Caption := 'Copying the game from your CD...';
    if not Exec(App + '\Sentient.exe', '--import "' + CopyPage.Values[0] + '"', App, SW_HIDE, ewWaitUntilTerminated, Code) or (Code <> 0) then
      MsgBox('The game could not be copied from that file (see sentient.log).' + #13#10 +
             'The game will ask for your CD again when it starts.', mbError, MB_OK);
  end;
end;
