; SPDX-License-Identifier: MIT
[Setup]
AppId=Wind-Lang.Compiler
AppName=Wind
AppVersion={#WindVersion}
DefaultDirName={localappdata}\Programs\Wind
DisableProgramGroupPage=yes
DisableStartupPrompt=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
ChangesEnvironment=yes
ChangesAssociations=yes
LicenseFile={#StageDir}\share\licenses\wind\LICENSE
OutputDir={#ArtifactDir}
OutputBaseFilename=wind-{#WindVersion}-windows-x86_64-setup
Compression=lzma2
SolidCompression=yes

[Tasks]
Name: addtopath; Description: "Add Wind's bin directory to the current user's PATH"; Flags: unchecked
Name: filetypes; Description: "Show Wind document icons for .wnd and .windbind if no default is set (no app is assigned)"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#InnoLicense}"; DestDir: "{app}\share\licenses\wind"; DestName: "Inno-Setup.txt"; Flags: ignoreversion
Source: "..\file-types\windows\wind.ico"; DestDir: "{app}\share\wind\icons"; Flags: ignoreversion
Source: "..\file-types\windows\windbind.ico"; DestDir: "{app}\share\wind\icons"; Flags: ignoreversion

[Registry]
Root: HKCU; Subkey: "Software\Classes\WindLang.Source"; ValueType: string; ValueData: "Wind source text"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "Software\Classes\WindLang.Source\DefaultIcon"; ValueType: string; ValueData: """{app}\share\wind\icons\wind.ico"",0"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "Software\Classes\WindLang.Binding"; ValueType: string; ValueData: "WindBind binding text"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "Software\Classes\WindLang.Binding\DefaultIcon"; ValueType: string; ValueData: """{app}\share\wind\icons\windbind.ico"",0"; Flags: uninsdeletevalue uninsdeletekeyifempty

[Code]
const
  EnvironmentKey = 'Environment';
  WindKey = 'Software\Wind-Lang\Compiler';
  ClassesKey = 'Software\Classes\';
  ExplorerFileExts = 'Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\';

function SetOwnedExtensionValue(const Extension, Name, Value: String): Boolean;
var
  Marker: String;
begin
  Result := False;
  Marker := Extension + Name;
  if RegValueExists(HKCU, ClassesKey + Extension, Name) then Exit;
  if RegWriteStringValue(HKCU, WindKey, Marker, Value) then begin
    Result := RegWriteStringValue(HKCU, ClassesKey + Extension, Name, Value);
    if Result then Exit;
    RegDeleteValue(HKCU, WindKey, Marker);
    RegDeleteKeyIfEmpty(HKCU, WindKey);
  end;
  Log('Could not register Wind file type value ' + Extension + ' ' + Name);
end;

procedure RegisterExtension(const Extension, ProgID: String);
begin
  if RegValueExists(HKCR, Extension, '') or
     RegValueExists(HKCU, ClassesKey + Extension, '') or
     RegValueExists(HKLM, ClassesKey + Extension, '') or
     RegKeyExists(HKCU, ExplorerFileExts + Extension + '\UserChoice') then Exit;
  if SetOwnedExtensionValue(Extension, '', ProgID) and
     not RegValueExists(HKLM, ClassesKey + Extension, 'PerceivedType') then
    SetOwnedExtensionValue(Extension, 'PerceivedType', 'text');
end;

procedure RemoveOwnedExtensionValue(const Extension, Name: String);
var
  Current, Key, Marker, Owned: String;
begin
  Marker := Extension + Name;
  if not RegQueryStringValue(HKCU, WindKey, Marker, Owned) then Exit;
  Key := ClassesKey + Extension;
  if RegQueryStringValue(HKCU, Key, Name, Current) and (Current = Owned) then begin
    if not RegDeleteValue(HKCU, Key, Name) then begin
      Log('Could not remove Wind file type value ' + Extension + ' ' + Name);
      Exit;
    end;
    RegDeleteKeyIfEmpty(HKCU, Key);
  end;
  RegDeleteValue(HKCU, WindKey, Marker);
  RegDeleteKeyIfEmpty(HKCU, WindKey);
end;

procedure RemoveOwnedExtensions();
begin
  RemoveOwnedExtensionValue('.wnd', '');
  RemoveOwnedExtensionValue('.wnd', 'PerceivedType');
  RemoveOwnedExtensionValue('.windbind', '');
  RemoveOwnedExtensionValue('.windbind', 'PerceivedType');
end;

function PathWithout(const Value, Entry: String; var Found: Boolean): String;
var
  Rest, Part: String;
  Delimiter: Integer;
  First: Boolean;
begin
  Result := '';
  Found := False;
  First := True;
  Rest := Value;
  repeat
    Delimiter := Pos(';', Rest);
    if Delimiter = 0 then Part := Rest
    else begin
      Part := Copy(Rest, 1, Delimiter - 1);
      Delete(Rest, 1, Delimiter);
    end;
    if CompareText(Part, Entry) = 0 then Found := True
    else begin
      if not First then Result := Result + ';';
      Result := Result + Part;
      First := False;
    end;
  until Delimiter = 0;
end;

procedure RemoveOwnedPath();
var
  Current, Owned, Updated: String;
  Found: Boolean;
begin
  if not RegQueryStringValue(HKCU, WindKey, 'PathEntry', Owned) then Exit;
  if RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Current) then begin
    Updated := PathWithout(Current, Owned, Found);
    if Found and not RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Updated) then begin
      Log('Could not remove Wind from the current user PATH');
      Exit;
    end;
  end;
  RegDeleteValue(HKCU, WindKey, 'PathEntry');
  RegDeleteKeyIfEmpty(HKCU, WindKey);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Current, BinDir, Owned, Unused: String;
  Found: Boolean;
begin
  if CurStep <> ssPostInstall then Exit;
  if WizardIsTaskSelected('filetypes') then begin
    RegisterExtension('.wnd', 'WindLang.Source');
    RegisterExtension('.windbind', 'WindLang.Binding');
  end else RemoveOwnedExtensions();
  BinDir := ExpandConstant('{app}\bin');
  if not WizardIsTaskSelected('addtopath') then begin
    RemoveOwnedPath();
    Exit;
  end;
  if RegQueryStringValue(HKCU, WindKey, 'PathEntry', Owned) and
     (CompareText(Owned, BinDir) <> 0) then RemoveOwnedPath();
  if not RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Current) then Current := '';
  Unused := PathWithout(Current, BinDir, Found);
  if Found then Exit;
  if Current <> '' then Current := Current + ';';
  if RegWriteStringValue(HKCU, WindKey, 'PathEntry', BinDir) then begin
    if not RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Current + BinDir) then begin
      RegDeleteValue(HKCU, WindKey, 'PathEntry');
      Log('Could not add Wind to the current user PATH');
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then RemoveOwnedExtensions();
  if CurUninstallStep = usPostUninstall then RemoveOwnedPath();
end;
