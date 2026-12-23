; KRQL 설치 프로그램. 직접 컴파일하지 않고 CMake의 installer 대상으로 만든다.
; 필요한 정의: AppVersion, BinDir(실행 파일이 있는 폴더)

#define AppId "{7C0B5C0E-3B0A-4E0B-9C61-5D1F7B8A2E43}"
#define UninstallKey "Software\Microsoft\Windows\CurrentVersion\Uninstall\" + AppId + "_is1"

[Setup]
AppId={{#AppId}
AppName=KRQL
AppVersion={#AppVersion}
AppVerName=KRQL {#AppVersion}
AppPublisher=wnstn4896
AppPublisherURL=https://github.com/wnstn4896/KRQL
VersionInfoVersion={#AppVersion}
; 현재 사용자에게만 설치하므로 관리자 권한이 필요 없다.
PrivilegesRequired=lowest
DefaultDirName={userpf}\KRQL
DisableDirPage=yes
DisableProgramGroupPage=yes
MinVersion=10.0.18362
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
ChangesEnvironment=yes
; 실행 중인 krql을 대신 끝내지 않는다. 아래 코드가 끝내 달라고 알린다.
CloseApplications=no
SetupIconFile=krql.ico
UninstallDisplayIcon={app}\krql.exe
UninstallDisplayName=KRQL
WizardStyle=modern
SolidCompression=yes
OutputBaseFilename=KRQL-{#AppVersion}-setup

[Languages]
Name: "korean"; MessagesFile: "compiler:Languages\Korean.isl"

[Tasks]
Name: "path"; Description: "터미널에서 krql, krql-check, krql-wal을 바로 쓸 수 있게 PATH에 추가"
Name: "desktop"; Description: "바탕 화면에 바로 가기 만들기"; Flags: unchecked

[Dirs]
; 데이터베이스가 있는 폴더이므로 제거할 때 지우지 않는다.
Name: "{userdocs}\KRQL"; Flags: uninsneveruninstall

[Files]
Source: "{#BinDir}\krql.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\krql-check.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\krql-wal.exe"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\KRQL"; Filename: "{app}\krql.exe"; WorkingDir: "{userdocs}\KRQL"
Name: "{userdesktop}\KRQL"; Filename: "{app}\krql.exe"; WorkingDir: "{userdocs}\KRQL"; Tasks: desktop

[Code]
const
  EnvironmentKey = 'Environment';
  UninstallKey = '{#UninstallKey}';
  // 우리가 PATH에 추가했는지 적어 둔다. 사용자가 직접 추가한 것은 지우지 않는다.
  PathAddedValue = 'KRQL: PathAdded';

var
  PathWasAdded: Boolean;

function ReadPath: String;
begin
  if not RegQueryStringValue(HKCU, EnvironmentKey, 'Path', Result) then
    Result := '';
end;

// 값이 비면 처음에 없던 것이므로 지운다.
function WritePath(const Value: String): Boolean;
begin
  if Value = '' then
    Result := RegDeleteValue(HKCU, EnvironmentKey, 'Path')
  else
    Result := RegWriteExpandStringValue(HKCU, EnvironmentKey, 'Path', Value);
end;

// PATH에서 Folder가 시작하는 위치. 없으면 0
function FindInPath(const Value, Folder: String): Integer;
begin
  Result := Pos(';' + Uppercase(Folder) + ';', ';' + Uppercase(Value) + ';');
end;

function WithFolder(const Value, Folder: String): String;
begin
  if Value = '' then
    Result := Folder
  else if Value[Length(Value)] = ';' then
    Result := Value + Folder + ';'
  else
    Result := Value + ';' + Folder;
end;

function WithoutFolder(const Value, Folder: String): String;
var
  At: Integer;
begin
  Result := Value;
  At := FindInPath(Value, Folder);
  if At = 0 then
    exit;
  Delete(Result, At, Length(Folder));
  // 남은 구분자 하나를 지운다. 뒤에 없으면 맨 끝에 있던 것이므로 앞의 것을 지운다.
  if At <= Length(Result) then
    Delete(Result, At, 1)
  else if At > 1 then
    Delete(Result, At - 1, 1);
end;

// 실행 중인 프로그램의 파일은 쓰기로 열 수 없다.
function IsRunning(const FileName: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if not FileExists(FileName) then
    exit;
  try
    Stream := TFileStream.Create(FileName, fmOpenReadWrite or fmShareExclusive);
    Stream.Free;
  except
    Result := True;
  end;
end;

// 모두 끝났으면 True. 사용자가 취소하거나 물을 수 없으면 False
function WaitUntilClosed: Boolean;
var
  Folder: String;
begin
  Folder := ExpandConstant('{app}');
  while IsRunning(Folder + '\krql.exe') or IsRunning(Folder + '\krql-check.exe') or
        IsRunning(Folder + '\krql-wal.exe') do
    if SuppressibleMsgBox('KRQL이 실행 중입니다. KRQL을 끝낸 뒤 [다시 시도]를 누르세요.',
                          mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY then
    begin
      Result := False;
      exit;
    end;
  Result := True;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not WaitUntilClosed then
    Result := 'KRQL이 실행 중이라 설치하지 않았습니다. 바뀐 것은 없습니다.';
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Folder, Value: String;
begin
  Folder := ExpandConstant('{app}');
  if CurStep = ssInstall then
    PathWasAdded := RegValueExists(HKCU, UninstallKey, PathAddedValue);
  if CurStep = ssPostInstall then
  begin
    Value := ReadPath;
    if WizardIsTaskSelected('path') then
    begin
      if FindInPath(Value, Folder) = 0 then
      begin
        PathWasAdded := WritePath(WithFolder(Value, Folder));
        if not PathWasAdded then
          SuppressibleMsgBox('PATH에 추가하지 못했습니다. KRQL은 시작 메뉴에서 쓸 수 있습니다.',
                             mbError, MB_OK, IDOK);
      end;
    end
    else if PathWasAdded then
    begin
      WritePath(WithoutFolder(Value, Folder));
      PathWasAdded := False;
    end;
    // 설치 정보와 함께 지워진다.
    if PathWasAdded then
      RegWriteStringValue(HKCU, UninstallKey, PathAddedValue, '1');
  end;
end;

function InitializeUninstall: Boolean;
begin
  Result := WaitUntilClosed;
  PathWasAdded := RegValueExists(HKCU, UninstallKey, PathAddedValue);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Data: String;
begin
  if (CurUninstallStep = usUninstall) and PathWasAdded then
    WritePath(WithoutFolder(ReadPath, ExpandConstant('{app}')));
  Data := ExpandConstant('{userdocs}\KRQL');
  if (CurUninstallStep = usPostUninstall) and DirExists(Data) then
    SuppressibleMsgBox('데이터베이스와 백업은 지우지 않았습니다. 필요 없으면 직접 지우세요.' +
                       Chr(13) + Chr(10) + Data, mbInformation, MB_OK, IDOK);
end;
