; Inno Setup script for The 7th Guest (CD-i) recomp.
; Build it with tools\package.ps1, which passes:
;   /DAppVersion=1.0.0  /DSourceDir=<staged files>  /O<output folder>
;
; The program is portable: it keeps saves, quicksaves, settings and its log
; in its own folder. So it installs per user (no administrator rights) into a
; folder the user can write to, and the installer asks where the disc image
; is and records that in t7g.ini next to the program.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\dist\stage\T7G-Recomp"
#endif

[Setup]
AppId={{6B7C2E4A-3F1D-4C8E-9A57-7E2B1D5C0A93}
AppName=The 7th Guest (CD-i Recomp)
AppVersion={#AppVersion}
AppVerName=The 7th Guest (CD-i Recomp) {#AppVersion}
AppPublisher=7th Guest CD-i recomp project
; a plain, user-writable folder (not Program Files, not AppData): the game
; keeps its saves and settings next to itself
DefaultDirName={sd}\Games\The 7th Guest CD-i Recomp
DefaultGroupName=The 7th Guest (CD-i Recomp)
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputBaseFilename=T7G-Recomp-{#AppVersion}-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
UninstallDisplayIcon={app}\t7g.exe

[Files]
Source: "{#SourceDir}\t7g.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#SourceDir}\README.txt"; DestDir: "{app}"; Flags: ignoreversion isreadme
Source: "{#SourceDir}\THIRD_PARTY_NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[Dirs]
Name: "{app}\saves"

[Icons]
Name: "{group}\The 7th Guest"; Filename: "{app}\t7g.exe"; WorkingDir: "{app}"
Name: "{group}\Read me"; Filename: "{app}\README.txt"
Name: "{group}\Uninstall The 7th Guest (CD-i Recomp)"; Filename: "{uninstallexe}"
Name: "{autodesktop}\The 7th Guest"; Filename: "{app}\t7g.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Run]
Filename: "{app}\t7g.exe"; WorkingDir: "{app}"; Description: "Play The 7th Guest now"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; the program's own files; saves\ is left in place unless the user deletes it
Type: files; Name: "{app}\t7g.ini"
Type: filesandordirs; Name: "{app}\saves\update"

[Code]
var
  RomPage: TInputDirWizardPage;

function IniPath(): String;
begin
  Result := ExpandConstant('{app}\t7g.ini');
end;

{ value of key=... in our key=value .ini, or '' }
function IniGet(const FileName, Key: String): String;
var
  Lines: TArrayOfString;
  I: Integer;
begin
  Result := '';
  if LoadStringsFromFile(FileName, Lines) then
    for I := 0 to GetArrayLength(Lines) - 1 do
      if CompareText(Copy(Lines[I], 1, Length(Key) + 1), Key + '=') = 0 then
        Result := Copy(Lines[I], Length(Key) + 2, MaxInt);
end;

procedure IniSet(const FileName, Key, Value: String);
var
  Lines, Kept: TArrayOfString;
  I, N: Integer;
begin
  N := 0;
  if LoadStringsFromFile(FileName, Lines) then
    for I := 0 to GetArrayLength(Lines) - 1 do
      if CompareText(Copy(Lines[I], 1, Length(Key) + 1), Key + '=') <> 0 then
      begin
        SetArrayLength(Kept, N + 1);
        Kept[N] := Lines[I];
        N := N + 1;
      end;
  SetArrayLength(Kept, N + 1);
  Kept[N] := Key + '=' + Value;
  SaveStringsToFile(FileName, Kept, False);
end;

function HasDiscImage(const Dir: String): Boolean;
var
  F: TFindRec;
begin
  Result := False;
  if FindFirst(AddBackslash(Dir) + '*.cue', F) then
  begin
    Result := True;
    FindClose(F);
  end
  else if FindFirst(AddBackslash(Dir) + '*.bin', F) then
  begin
    Result := True;
    FindClose(F);
  end;
end;

procedure InitializeWizard();
begin
  RomPage := CreateInputDirPage(wpSelectDir,
    'Game disc image',
    'Where is your copy of The 7th Guest?',
    'The game itself is not included. Select the folder that holds your disc image of ' +
    'The 7th Guest (USA, disc 1) for Philips CD-i: a .cue file and its .bin file ' +
    '(raw 2352-byte sectors).' + #13#10#13#10 +
    'The image stays where it is; only its location is recorded, in t7g.ini.',
    False, '');
  RomPage.Add('Disc image folder:');
end;

procedure CurPageChanged(CurPageID: Integer);
var
  Prev: String;
begin
  if (CurPageID = RomPage.ID) and (RomPage.Values[0] = '') then
  begin
    { reinstall or upgrade: offer the folder recorded last time }
    Prev := IniGet(ExpandConstant('{app}\t7g.ini'), 'rom');
    if Prev <> '' then
      RomPage.Values[0] := Prev;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = RomPage.ID then
  begin
    if (RomPage.Values[0] = '') or not DirExists(RomPage.Values[0]) then
    begin
      MsgBox('Please select the folder that holds your disc image.', mbError, MB_OK);
      Result := False;
    end
    else if not HasDiscImage(RomPage.Values[0]) then
      Result := MsgBox('No .cue or .bin file was found in that folder.' + #13#10#13#10 +
                       'Use it anyway? (The game asks again at start-up if it cannot find the image.)',
                       mbConfirmation, MB_YESNO) = IDYES;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
    IniSet(IniPath(), 'rom', RomPage.Values[0]);
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := MemoDirInfo + NewLine + NewLine +
            'Disc image folder:' + NewLine + Space + RomPage.Values[0] + NewLine + NewLine +
            MemoGroupInfo + NewLine + NewLine + MemoTasksInfo;
end;
