; SPDX-License-Identifier: MIT
[Setup]
AppId=Wind-Lang.Compiler
AppName=Wind
AppVersion={#WindVersion}
AppPublisher=DZ-RED
AppPublisherURL=https://github.com/dz-red/Wind-Lang
SetupIconFile={#BrandDir}\wind.ico
WizardImageFile={#BrandDir}\wizard.bmp
WizardSmallImageFile={#BrandDir}\wizard-small.bmp
WizardStyle=modern
DisableWelcomePage=no
AppCopyright=Copyright (c) DZ-RED and Wind contributors
UninstallDisplayIcon={app}\bin\wind.exe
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

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[CustomMessages]
english.TypesTask=Show the .wnd icon when no default is set
russian.TypesTask=Показывать иконку .wnd, если тип файлов ещё не настроен
english.Toolchain=Install MSYS2 UCRT64 GCC or Clang and Boehm GC for Wind programs. For wndpkg install curl, libarchive, cjson and openssl in UCRT64. See the installation guide.
russian.Toolchain=Для сборки программ установите GCC или Clang из MSYS2 UCRT64 и Boehm GC. Для wndpkg установите curl, libarchive, cjson и openssl в UCRT64. Команды приведены в руководстве.
english.OpenGuide=Open the installation and C toolchain guide
russian.OpenGuide=Открыть руководство по установке и настройке компилятора C

english.PathFailed=Setup could not verify the current user PATH. In Windows, search for "Edit environment variables for your account", edit the user variable Path, and add this directory as a new entry: %1. Then reopen your terminal application.
russian.PathFailed=Не удалось проверить PATH текущего пользователя. Найдите в Windows «Изменение переменных среды текущего пользователя», откройте пользовательскую переменную Path и добавьте отдельной строкой: %1. Затем заново откройте приложение терминала.
english.PathRemoveFailed=Setup could not remove this entry from your user Path: %1. Remove only that entry using "Edit environment variables for your account".
russian.PathRemoveFailed=Не удалось удалить из пользовательской переменной Path запись %1. Откройте «Изменение переменных среды текущего пользователя» и удалите только эту запись.
english.ReopenTerminal=Close and reopen your terminal application before running wind. Shells launched from old terminals inherit their old PATH.
russian.ReopenTerminal=Перед запуском wind полностью закройте и заново откройте приложение терминала. Оболочки, запущенные из старого терминала, наследуют его PATH.

[Tasks]
Name: filetypes; Description: "{cm:TypesTask}"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#InnoLicense}"; DestDir: "{app}\share\licenses\wind"; DestName: "Inno-Setup.txt"; Flags: ignoreversion
Source: "..\file-types\windows\wind.ico"; DestDir: "{app}\share\wind\icons"; Flags: ignoreversion

[Run]
Filename: "{app}\share\doc\wind\INSTALL.md"; Description: "{cm:OpenGuide}"; Flags: postinstall shellexec skipifsilent unchecked; Languages: english
Filename: "{app}\share\doc\wind\INSTALL.ru.md"; Description: "{cm:OpenGuide}"; Flags: postinstall shellexec skipifsilent unchecked; Languages: russian

[Registry]
Root: HKCU; Subkey: "Software\Classes\WindLang.Source"; ValueType: string; ValueData: "Wind source text"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKCU; Subkey: "Software\Classes\WindLang.Source\DefaultIcon"; ValueType: string; ValueData: """{app}\share\wind\icons\wind.ico"",0"; Flags: uninsdeletevalue uninsdeletekeyifempty

[Code]
const
  EnvironmentKey = 'Environment';
  NativeCurrentUser = -2147483647;
  WindKey = 'Software\Wind-Lang\Compiler';
  ClassesKey = 'Software\Classes\';
  ExplorerFileExts = 'Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\';

procedure InitializeWizard();
begin
  WizardForm.WelcomeLabel2.Caption := WizardForm.WelcomeLabel2.Caption + #13#10#13#10 + CustomMessage('Toolchain');
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpFinished then
    WizardForm.FinishedLabel.Caption := WizardForm.FinishedLabel.Caption + #13#10#13#10 + CustomMessage('ReopenTerminal');
end;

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
end;

procedure RemoveOldCopy(const Path, LF, CRLF: String);
var
  Digest: String;
begin
  if not FileExists(Path) then Exit;
  Digest := GetSHA256OfFile(Path);
  if (Digest = LF) or (Digest = CRLF) then DeleteFile(Path);
end;

procedure UpgradeFileTypes();
var
  Key, Icon, Current, Old: String;
begin
  Key := ClassesKey + 'WindLang.Binding';
  Icon := ExpandConstant('{app}\share\wind\icons\windbind.ico');
  if RegQueryStringValue(HKCU, Key + '\DefaultIcon', '', Current) and
     (CompareText(Current, '"' + Icon + '",0') = 0) then begin
    RegDeleteValue(HKCU, Key + '\DefaultIcon', '');
    RegDeleteKeyIfEmpty(HKCU, Key + '\DefaultIcon');
    if RegQueryStringValue(HKCU, Key, '', Current) and (Current = 'WindBind binding text') then
      RegDeleteValue(HKCU, Key, '');
    RegDeleteKeyIfEmpty(HKCU, Key);
  end;
  RemoveOwnedExtensionValue('.windbind', '');
  RemoveOwnedExtensionValue('.windbind', 'PerceivedType');
  RemoveOldCopy(Icon, '88302a6102b4d679e64cbdfcbd3d4ccd829617059af2ec8d05397883a743f61b', '');
  Old := ExpandConstant('{app}\share\wind\examples\ffi\bindings');
  RemoveOldCopy(Old + '\math.windbind', '6b5e56861b81a70fa4388886b796e614b6683219b9ae48438bee152495ec573f', 'e21444a96b1971102bf7b172e3a06690fd4f1b1ba54a80ede9c601e1fa0206de');
  RemoveOldCopy(Old + '\zlib.windbind', '5383dc849be87670119ffe604e4483f1180297254cce9bd65bd1633a511b4297', '7304d51e016783234a460823688a6673f3781b40b52041b2354acaa1c53b0fd2');
end;

function GetRegistryPathType(Root: Integer; const Key, Name: String; Flags: LongWord;
  var Kind: LongWord; Data: LongWord; var Size: LongWord): Longint;
  external 'RegGetValueW@advapi32.dll stdcall';

function ExpandPathVariables(const Input: String; var Buffer: String; Size: LongWord): LongWord;
  external 'ExpandEnvironmentStringsW@kernel32.dll stdcall';

function ReadUserPath(var Value: String; var Kind: LongWord): Boolean;
var
  Size: LongWord;
  Code: Longint;
begin
  Value := '';
  Kind := 0;
  Size := 0;
  { RRF_NOEXPAND | RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ }
  Code := GetRegistryPathType(NativeCurrentUser, EnvironmentKey, 'Path', $10000006, Kind, 0, Size);
  if Code = 2 then begin
    Kind := 0;
    Result := True;
  end else begin
    Result := (Code = 0) and RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Value);
    if not Result then Log(Format('Could not read user PATH (registry status %d)', [Code]));
  end;
end;

function NormalPath(Value: String; ExpandVariables: Boolean): String;
var
  Buffer: String;
  Count: LongWord;
begin
  Value := Trim(Value);
  if Length(Value) >= 2 then
    if (Value[1] = '"') and (Value[Length(Value)] = '"') then
      Value := Copy(Value, 2, Length(Value) - 2);
  if ExpandVariables and (Pos('%', Value) > 0) then begin
    Count := ExpandPathVariables(Value, Buffer, 0);
    if (Count > 0) and (Count <= 32768) then begin
      SetLength(Buffer, Count);
      Count := ExpandPathVariables(Value, Buffer, Count);
      if (Count > 0) and (Count <= Length(Buffer)) then Value := Copy(Buffer, 1, Count - 1);
    end;
  end;
  StringChangeEx(Value, '/', #92, True);
  while Length(Value) > 3 do begin
    if Value[Length(Value)] <> #92 then Break;
    Delete(Value, Length(Value), 1);
  end;
  Result := Value;
end;

function FindPathEntry(const Value, Entry: String; Kind: LongWord; Normalize: Boolean;
  var Start, Finish: Integer): Boolean;
var
  Left, Right: Integer;
  Part: String;
begin
  Result := False;
  Left := 1;
  while Left <= Length(Value) do begin
    Right := Left;
    while Right <= Length(Value) do begin
      if Value[Right] = ';' then Break;
      Right := Right + 1;
    end;
    Part := Copy(Value, Left, Right - Left);
    if Normalize then Part := NormalPath(Part, Kind = 2);
    if (Normalize and (CompareText(Part, Entry) = 0)) or
       (not Normalize and (Part = Entry)) then begin
      Start := Left;
      Finish := Right;
      Result := True;
    end;
    Left := Right + 1;
  end;
end;

function WithoutOwnedPath(Value, Owned: String; Kind: LongWord): String;
var
  Start, Finish: Integer;
begin
  if FindPathEntry(Value, Owned, Kind, False, Start, Finish) then begin
    { При равных записях убираем последнюю: установщик дописывает её в конец. }
    if Start > 1 then Start := Start - 1
    else if Finish <= Length(Value) then Finish := Finish + 1;
    Delete(Value, Start, Finish - Start);
  end;
  Result := Value;
end;

function StoreUserPath(const Original, Updated: String; OriginalKind, UpdatedKind: LongWord): Boolean;
var
  Actual: String;
  ActualKind: LongWord;
begin
  Result := False;
  if not ReadUserPath(Actual, ActualKind) or (Actual <> Original) or (ActualKind <> OriginalKind) then Exit;
  case UpdatedKind of
    0: Result := RegDeleteValue(HKCU, EnvironmentKey, 'Path');
    1: Result := RegWriteStringValue(HKCU, EnvironmentKey, 'Path', Updated);
    2: Result := RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Updated);
  end;
  if Result then
    Result := ReadUserPath(Actual, ActualKind) and (Actual = Updated) and (ActualKind = UpdatedKind);
end;

procedure PathWarning(const Name, Entry: String);
var
  MessageText: String;
begin
  MessageText := FmtMessage(CustomMessage(Name), [Entry]);
  Log(MessageText);
  SuppressibleMsgBox(MessageText, mbError, MB_OK, IDOK);
end;

procedure RemoveOwnedPath();
var
  Current, Owned, Updated: String;
  Kind, NewKind, Created: LongWord;
begin
  if not RegQueryStringValue(HKCU, WindKey, 'PathEntry', Owned) then Exit;
  if not ReadUserPath(Current, Kind) then begin
    PathWarning('PathRemoveFailed', Owned);
    Exit;
  end;
  Updated := WithoutOwnedPath(Current, Owned, Kind);
  NewKind := Kind;
  if (Updated = '') and RegQueryDWordValue(HKCU, WindKey, 'PathCreated', Created) and (Created = 1) then
    NewKind := 0;
  if (Updated <> Current) and not StoreUserPath(Current, Updated, Kind, NewKind) then begin
    PathWarning('PathRemoveFailed', Owned);
    Exit;
  end;
  RegDeleteValue(HKCU, WindKey, 'PathEntry');
  RegDeleteValue(HKCU, WindKey, 'PathCreated');
  RegDeleteKeyIfEmpty(HKCU, WindKey);
end;

function InstallUserPath(const BinDir: String): Boolean;
var
  Current, Updated, Owned: String;
  Kind, NewKind, Created: LongWord;
  Start, Finish: Integer;
  Found, HadOwner: Boolean;
begin
  Result := False;
  if Pos(';', BinDir) > 0 then Exit;
  if not ReadUserPath(Current, Kind) then Exit;
  HadOwner := RegQueryStringValue(HKCU, WindKey, 'PathEntry', Owned);
  if not RegQueryDWordValue(HKCU, WindKey, 'PathCreated', Created) then Created := 0;
  Updated := Current;
  if HadOwner and (CompareText(NormalPath(Owned, False), NormalPath(BinDir, False)) <> 0) then
    Updated := WithoutOwnedPath(Current, Owned, Kind);
  Found := FindPathEntry(Updated, NormalPath(BinDir, False), Kind, True, Start, Finish);
  if not Found then begin
    if Updated <> '' then Updated := Updated + ';';
    Updated := Updated + BinDir;
  end;
  NewKind := Kind;
  if Kind = 0 then NewKind := 2;
  if (NewKind = 2) and not Found and (Pos('%', BinDir) > 0) then Exit;
  if Length(Updated) >= 32767 then Exit;
  if (Updated <> Current) and not StoreUserPath(Current, Updated, Kind, NewKind) then Exit;
  if not Found then begin
    if Kind = 0 then Created := 1;
    if RegWriteStringValue(HKCU, WindKey, 'PathEntry', BinDir) and
       RegWriteDWordValue(HKCU, WindKey, 'PathCreated', Created) then Result := True
    else begin
      StoreUserPath(Updated, Current, NewKind, Kind);
      if HadOwner then RegWriteStringValue(HKCU, WindKey, 'PathEntry', Owned)
      else RegDeleteValue(HKCU, WindKey, 'PathEntry');
    end;
  end else begin
    if HadOwner and not FindPathEntry(Updated, Owned, NewKind, False, Start, Finish) then begin
      RegDeleteValue(HKCU, WindKey, 'PathEntry');
      RegDeleteValue(HKCU, WindKey, 'PathCreated');
      RegDeleteKeyIfEmpty(HKCU, WindKey);
    end;
    Result := True;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  BinDir: String;
begin
  if CurStep <> ssPostInstall then Exit;
  UpgradeFileTypes();
  if WizardIsTaskSelected('filetypes') then RegisterExtension('.wnd', 'WindLang.Source')
  else RemoveOwnedExtensions();
  BinDir := AddBackslash(ExpandConstant('{app}')) + 'bin';
  if not InstallUserPath(BinDir) then PathWarning('PathFailed', BinDir);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then RemoveOwnedExtensions();
  if CurUninstallStep = usPostUninstall then RemoveOwnedPath();
end;
