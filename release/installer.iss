; 방구석오인페 (SingMode) installer - Inno Setup 6.
; Built by release/make_release.py, which stages the files and calls ISCC with
;   /DStage=<folder with the application, guide, third-party notices and LICENSE>  /DAppVersion=0.5.1

#ifndef Stage
  #error Stage is not defined (run release/make_release.py)
#endif
#ifndef AppVersion
  #define AppVersion "0.5.1"
#endif

#define SingModeAppId "{6C1E3A52-8E0B-4E3D-9B57-2F4A9C1D7E10}"

[Setup]
AppId={{#SingModeAppId}
AppName=방구석오인페
AppVersion={#AppVersion}
AppVerName=방구석오인페 {#AppVersion}
AppPublisher=SingMode
VersionInfoVersion={#AppVersion}
VersionInfoProductName=방구석오인페
VersionInfoDescription=방구석오인페 설치
DefaultDirName={autopf}\방구석오인페
DisableProgramGroupPage=yes
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=commandline
UsedUserAreasWarning=no
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
InfoBeforeFile=설치_안내.txt
UninstallDisplayName=방구석오인페
UninstallDisplayIcon={app}\방구석오인페.exe
CloseApplications=yes
RestartApplications=no
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
ShowLanguageDialog=no

[Languages]
Name: "korean"; MessagesFile: "compiler:Languages\Korean.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[InstallDelete]
Type: files; Name: "{app}\노래모드.exe"; Check: UpgradingLegacyInstall
Type: files; Name: "{autoprograms}\노래모드.lnk"; Check: UpgradingLegacyInstall
Type: files; Name: "{autodesktop}\노래모드.lnk"; Check: UpgradingLegacyInstall

[Files]
Source: "{#Stage}\방구석오인페.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\사용법.txt"; DestDir: "{app}"; Flags: ignoreversion isreadme
Source: "{#Stage}\오픈소스_고지.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Stage}\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\방구석오인페"; Filename: "{app}\방구석오인페.exe"
Name: "{autodesktop}\방구석오인페"; Filename: "{app}\방구석오인페.exe"; Tasks: desktopicon

[Run]
Filename: "https://vb-cable.com"; Description: "VB-CABLE 다운로드 페이지 열기 (VB-Audio, 기부형)"; Flags: postinstall shellexec skipifsilent unchecked runasoriginaluser; Check: CableNeeded
Filename: "{app}\방구석오인페.exe"; Description: "{cm:LaunchProgram,방구석오인페}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[Code]
const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#SingModeAppId}_is1';
  AppMutexes = 'juceAppLock_SingMode,Global\juceAppLock_SingMode';   { JUCE single-instance lock of SingMode }
  MMDev = 'SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\';
  PKeyDeviceDesc = '{a45c254e-df1c-4efd-8020-67d146a850e0},2';        { "CABLE Input" / "CABLE Output" }
  PKeyInterfaceName = '{b3f8fa53-0004-438e-9003-51a46e139bfc},6';     { "VB-Audio Virtual Cable" }
  CableService = 'SYSTEM\CurrentControlSet\Services\VBAudioVACMME';    { ServiceName in vbMmeCable64_win10.inf }

var
  CableAtStart: Boolean;

{ Match the previous installation in the same scope and destination. }
function UpgradingLegacyInstall: Boolean;
var
  PreviousDir, PreviousVersion: String;
  Version: Int64;
begin
  Result := False;
  if not RegQueryStringValue(HKA, UninstallKey, 'Inno Setup: App Path', PreviousDir) then Exit;
  if CompareText(AddBackslash(PreviousDir), AddBackslash(ExpandConstant('{app}'))) <> 0 then Exit;
  if not RegQueryStringValue(HKA, UninstallKey, 'DisplayVersion', PreviousVersion) then Exit;
  if not StrToVersion(PreviousVersion, Version) then Exit;
  Result := ComparePackedVersion(Version, PackVersionComponents(0, 5, 0, 0)) <= 0;
end;

{ an audio endpoint of VB-Cable that is not "not present" (active, disabled or unplugged all mean installed) }
function CableEndpoint(const Kind, Want: String): Boolean;
var
  Names: TArrayOfString;
  I: Integer;
  Key, Desc, Iface: String;
  State: Cardinal;
begin
  Result := False;
  if not RegGetSubkeyNames(HKLM64, MMDev + Kind, Names) then Exit;
  for I := 0 to GetArrayLength(Names) - 1 do begin
    Key := MMDev + Kind + '\' + Names[I];
    if not RegQueryDWordValue(HKLM64, Key, 'DeviceState', State) then Continue;
    if (State and 4) <> 0 then Continue;   { DEVICE_STATE_NOTPRESENT }
    if not RegQueryStringValue(HKLM64, Key + '\Properties', PKeyDeviceDesc, Desc) then Continue;
    if not RegQueryStringValue(HKLM64, Key + '\Properties', PKeyInterfaceName, Iface) then Iface := '';
    if (Pos(Uppercase(Want), Uppercase(Desc)) = 1) and (Pos('VB-AUDIO', Uppercase(Iface)) > 0) then begin
      Result := True;
      Exit;
    end;
  end;
end;

{ the driver service with its .sys still on disk (an uninstalled cable leaves no driver file) }
function CableDriver: Boolean;
var
  Img: String;
begin
  Result := False;
  if not RegQueryStringValue(HKLM64, CableService, 'ImagePath', Img) then Exit;
  if Pos('\??\', Img) = 1 then Delete(Img, 1, 4);
  StringChangeEx(Img, '\SystemRoot', ExpandConstant('{win}'), True);
  StringChangeEx(Img, '%SystemRoot%', ExpandConstant('{win}'), True);
  if Pos(':', Img) = 0 then Img := AddBackslash(ExpandConstant('{win}')) + Img;
  Result := FileExists(Img);
end;

function CableInstalled: Boolean;
var
  EpIn, EpOut, Drv: Boolean;
begin
  EpIn := CableEndpoint('Render', 'CABLE Input');
  EpOut := CableEndpoint('Capture', 'CABLE Output');
  Drv := CableDriver;
  Result := EpIn or EpOut or Drv;
  { (a [Code] line must not start with '[': ISPP reads it as a section tag) }
  Log(Format('VB-CABLE check: CABLE Input endpoint=%d, CABLE Output endpoint=%d, driver service+file=%d -> installed=%d', [
    Ord(EpIn), Ord(EpOut), Ord(Drv), Ord(Result)]));
end;

function CableNeeded: Boolean;
begin
  Result := not CableAtStart;
end;

function InitializeSetup: Boolean;
begin
  Result := True;
  if not WizardSilent then CableAtStart := CableInstalled;
  { a running 방구석오인페 anywhere (also a portable copy) holds the JUCE lock }
  if CheckForMutexes(AppMutexes) then begin
    if WizardSilent then
      Log('방구석오인페 is running (silent setup: files in use under {app} are handled by CloseApplications)')
    else
      while CheckForMutexes(AppMutexes) do
        if MsgBox('방구석오인페가 켜져 있습니다.' #13#10 '트레이(작업 표시줄 오른쪽 아래)의 방구석오인페 아이콘을 오른쪽 클릭 → [끝내기]로 끈 뒤 [확인]을 누르세요.' #13#10 '0.5.0 이하의 트레이 아이콘 이름은 “노래모드”입니다.',
                  mbInformation, MB_OKCANCEL) = IDCANCEL then begin
          Result := False;
          Exit;
        end;
  end;
end;

function InitializeUninstall: Boolean;
begin
  Result := True;
  if CheckForMutexes(AppMutexes) and not UninstallSilent then
    while CheckForMutexes(AppMutexes) do
      if MsgBox('방구석오인페가 켜져 있습니다. 트레이의 방구석오인페 아이콘을 오른쪽 클릭 → [끝내기]로 끈 뒤 [확인]을 누르세요.' #13#10 '0.5.0 이하의 트레이 아이콘 이름은 “노래모드”입니다.',
                mbInformation, MB_OKCANCEL) = IDCANCEL then begin
        Result := False;
        Exit;
      end;
end;
