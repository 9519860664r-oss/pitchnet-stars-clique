; PitchNet Stars Clique Edition: Windows installer (Inno Setup 6).
;
; Build the Release configuration first, then:
;   ISCC.exe packaging\windows\PitchNetStarsClique.iss
; The installer lands in Output\.

#define MyAppName "PitchNet Stars Clique Edition"
#define MyAppShortName "PitchNet"
#define MyAppVersion "1.1.0"
#define MyAppPublisher "Stars Clique"
#define MyAppURL "https://github.com/9519860664r-oss/pitchnet-stars-clique"
#define MyPluginName "PitchNet (by Stars Clique)"
#define MyKeyName "PitchNet Key (by Stars Clique)"
; The name before 1.1. Same plug-in ID, so the two must never be installed
; side by side.
#define OldPluginName "PitchNet (Stars Clique ver)"
#define MyAppExeName "PitchNet (by Stars Clique).exe"

; Both targets are required by the full installer. Refuse stale standalone
; binaries and use the exact VST3 model set for the shared Windows folder.
#define AppRelease "build\PitchNet_artefacts\Release"
#define VstBundle "build\PitchNetPlugin_artefacts\Release\VST3\" + MyPluginName + ".vst3"
#define VstWin VstBundle + "\Contents\x86_64-win"
#define KeyBundle "build\PitchNetKey_artefacts\Release\VST3\" + MyKeyName + ".vst3"
#define BundleModels VstBundle + "\Contents\Resources\models"
#define RepoFile(str Rel) AddBackslash(SourcePath) + "..\..\" + Rel
#define HasModel(str Rel) FileExists(RepoFile(BundleModels + "\" + Rel))
#if GetVersionNumbersString(RepoFile(AppRelease + "\" + MyAppExeName)) != MyAppVersion + ".0"
  #error Rebuild the Release standalone executable for this version.
#endif
#if GetVersionNumbersString(RepoFile(VstWin + "\" + MyPluginName + ".vst3")) != MyAppVersion + ".0"
  #error Rebuild the Release VST3 for this version.
#endif
#if GetSHA256OfFile(RepoFile(AppRelease + "\onnxruntime.dll")) != GetSHA256OfFile(RepoFile(VstWin + "\onnxruntime.dll"))
  #error The standalone and VST3 ONNX Runtime binaries must match.
#endif
#if GetVersionNumbersString(RepoFile(KeyBundle + "\Contents\x86_64-win\" + MyKeyName + ".vst3")) != MyAppVersion + ".0"
  #error Rebuild the PitchNet Key VST3 for this version.
#endif
#if !FileExists(RepoFile(VstBundle + "\Contents\Resources\moduleinfo.json"))
  #error Missing VST3 module information.
#endif
#if !HasModel("cent_table.bin") || !HasModel("mel_filterbank.bin") || !HasModel("fcpe.onnx") || !HasModel("pc_nsf_hifigan.onnx")
  #error Missing a required PitchNet model in the VST3 bundle.
#endif
#if !HasModel("GAME\encoder.onnx") || !HasModel("GAME\segmenter.onnx") || !HasModel("GAME\estimator.onnx") || !HasModel("GAME\config.json") || !HasModel("GAME\bd2dur.onnx") || !HasModel("GAME\dur2bd.onnx")
  #error Missing a required GAME file in the VST3 bundle.
#endif

; The old-project utility runs only when the user opens it. Build it from
; source for every installer, including VST3-only releases.
#define FLCompiler GetEnv("WINDIR") + "\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
#if !FileExists(FLCompiler)
  #error .NET Framework 4 C# compiler not found.
#endif
#if Exec(FLCompiler, "/nologo /target:winexe /optimize+ /codepage:65001 /win32icon:..\..\build\PitchNet_artefacts\JuceLibraryCode\icon.ico /out:..\..\build\PitchNetFLProject.exe PitchNetFLProject.cs", SourcePath, 1, 0) != 0
  #error Could not build the FL Studio project utility.
#endif

[Setup]
; Paths below are relative to the repository root.
SourceDir=..\..
OutputDir=Output
OutputBaseFilename=PitchNet-StarsClique-{#MyAppVersion}-Setup
AppId={{8F3C2B1E-6A4D-4E9B-9C57-5A1D2E7B3F90}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppURL}/issues
AppUpdatesURL={#MyAppURL}/releases
AppCopyright=PitchNet (C) Session Loops and contributors. Modifications (C) 2026 Goth Angel, Stars Clique. AGPLv3.
VersionInfoVersion={#MyAppVersion}
VersionInfoCompany={#MyAppPublisher}
VersionInfoDescription={#MyAppName} installer
DefaultDirName={commonpf64}\Stars Clique\PitchNet
DefaultGroupName=Stars Clique\PitchNet
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
MinVersion=10.0
SetupIconFile=build\PitchNet_artefacts\JuceLibraryCode\icon.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName}
WizardStyle=modern
WizardImageFile=packaging\windows\wizard-image.bmp
WizardSmallImageFile=packaging\windows\wizard-small.bmp
WizardImageStretch=yes
LicenseFile=LICENSE
InfoBeforeFile=NOTICE.md
Compression=lzma2/max
SolidCompression=yes
CloseApplications=yes
CloseApplicationsFilter=*.exe,*.dll,*.chm,*.vst3

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[CustomMessages]
english.CloseFL=Close FL Studio before installing or removing PitchNet.
russian.CloseFL=Перед установкой или удалением PitchNet закройте FL Studio.
english.OldLeft=The old version, "{#OldPluginName}", could not be removed because a program is using it. Close your DAW and run this setup again, or the DAW may keep loading the old one.
russian.OldLeft=Не удалось удалить старую версию «{#OldPluginName}»: она открыта в другой программе. Закройте DAW и запустите установку ещё раз, иначе DAW может загружать старую версию.
english.RepairFL=The Smart Disable setting for PitchNet has changed since the last installation. This can happen after opening an older FL Studio project.%n%nTurn off Allow smart disable for new PitchNet instances again? Other plug-ins and saved projects will stay unchanged.
russian.RepairFL=С прошлой установки настройка Smart Disable для PitchNet изменилась. Такое бывает после открытия старого проекта FL Studio.%n%nСнова выключить Allow smart disable для новых экземпляров PitchNet? Другие плагины и сохранённые проекты останутся без изменений.
english.ProfileError=Could not update the PitchNet profile in FL Studio. Close FL Studio and retry, or check Wrapper > Processing > Allow smart disable.
russian.ProfileError=Не удалось обновить настройки PitchNet в FL Studio. Закройте FL Studio и повторите попытку или проверьте Wrapper > Processing > Allow smart disable.

[Types]
Name: "full"; Description: "Plug-in and standalone app"
Name: "plugin"; Description: "VST3 plug-ins only"
Name: "custom"; Description: "Custom"; Flags: iscustom

[Components]
Name: "models"; Description: "Neural models (required)"; Types: full plugin custom; Flags: fixed
Name: "vst3"; Description: "VST3 plug-ins: PitchNet and PitchNet Key"; Types: full plugin custom
Name: "app"; Description: "Standalone app"; Types: full
Name: "docs"; Description: "User manuals (PDF, English and Russian)"; Types: full plugin custom

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Components: app; Flags: unchecked

[InstallDelete]
; The same plug-in under its old name.
Type: filesandordirs; Name: "{commoncf64}\VST3\Stars Clique\{#OldPluginName}.vst3"; Components: vst3
Type: files; Name: "{app}\{#OldPluginName}.exe"

[Files]
Source: "packaging\windows\PitchNetFLProfile.ps1"; DestDir: "{app}"; Components: vst3; Flags: ignoreversion
Source: "build\PitchNetFLProject.exe"; DestDir: "{app}"; Components: vst3; Flags: ignoreversion
Source: "tools\Open-FLCopyForV10Save.ps1"; DestDir: "{app}\tools"; Components: vst3; Flags: ignoreversion
; VST3 plug-in bundle
Source: "{#VstBundle}\*"; DestDir: "{commoncf64}\VST3\Stars Clique\{#MyPluginName}.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
; PitchNet Key: finds the key of the beat and sends it to PitchNet
Source: "{#KeyBundle}\*"; DestDir: "{commoncf64}\VST3\Stars Clique\{#MyKeyName}.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs

; Standalone app
Source: "{#AppRelease}\{#MyAppExeName}"; DestDir: "{app}"; Components: app; Flags: ignoreversion
Source: "{#AppRelease}\onnxruntime.dll"; DestDir: "{app}"; Components: app; Flags: ignoreversion

; Neural models: PitchNet looks for them here. Shared with the original
; PitchNet, so they are reference-counted rather than removed outright.
Source: "{#BundleModels}\*"; DestDir: "{commonappdata}\Session Loops\PitchNet\models"; Components: models; Flags: ignoreversion recursesubdirs createallsubdirs sharedfile uninsnosharedfileprompt

; Fonts used by the interface
Source: "Resources\fonts\Montserrat-Medium.ttf"; DestDir: "{commonfonts}"; FontInstall: "Montserrat Medium"; Components: vst3 app; Flags: onlyifdoesntexist uninsneveruninstall
Source: "Resources\fonts\Montserrat-Regular.ttf"; DestDir: "{commonfonts}"; FontInstall: "Montserrat"; Components: vst3 app; Flags: onlyifdoesntexist uninsneveruninstall

; Documents
Source: "docs\FL-STUDIO-SMART-DISABLE.md"; DestDir: "{app}\docs"; Components: vst3; Flags: ignoreversion
Source: "docs\FL-STUDIO-PROJECT-COMPATIBILITY.md"; DestDir: "{app}\docs"; Components: vst3; Flags: ignoreversion
Source: "docs\PitchNet-StarsClique-Manual-EN.pdf"; DestDir: "{app}\docs"; Components: docs; Flags: ignoreversion
Source: "docs\PitchNet-StarsClique-Manual-RU.pdf"; DestDir: "{app}\docs"; Components: docs; Flags: ignoreversion
Source: "LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "NOTICE.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "THIRD_PARTY_NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "THIRD_PARTY_MODELS.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "CC-BY-NC-SA-4.0.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "CHANGELOG.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\PitchNet - FL Studio Smart Disable"; Filename: "{app}\PitchNetFLProject.exe"; WorkingDir: "{app}"; Components: vst3
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; WorkingDir: "{app}"; Components: app
Name: "{group}\User manual (English)"; Filename: "{app}\docs\PitchNet-StarsClique-Manual-EN.pdf"; Components: docs
Name: "{group}\Руководство (русский)"; Filename: "{app}\docs\PitchNet-StarsClique-Manual-RU.pdf"; Components: docs
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\docs\PitchNet-StarsClique-Manual-EN.pdf"; Description: "Open the user manual"; Flags: postinstall shellexec skipifsilent unchecked; Components: docs; Languages: english
Filename: "{app}\docs\PitchNet-StarsClique-Manual-RU.pdf"; Description: "Открыть руководство пользователя"; Flags: postinstall shellexec skipifsilent unchecked; Components: docs; Languages: russian

[UninstallDelete]
Type: dirifempty; Name: "{commoncf64}\VST3\Stars Clique"
Type: dirifempty; Name: "{app}\docs"
Type: dirifempty; Name: "{app}\tools"
Type: dirifempty; Name: "{app}"
Type: dirifempty; Name: "{commonpf64}\Stars Clique"

[Code]
var
  FLProfileExitCode: Integer;

function GetCustomSetupExitCode(): Integer;
begin
  Result := FLProfileExitCode;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if WizardIsComponentSelected('vst3') and (FindWindowByClassName('TFruityLoopsMainForm') <> 0) then
    Result := CustomMessage('CloseFL');
end;

function ConfigureFL(Mode: String): Boolean;
var
  Args: String;
  Code: Integer;
  OK: Boolean;
begin
  Result := False;
  if CompareText(GetSHA256OfFile(ExpandConstant('{app}\PitchNetFLProfile.ps1')),
    '{#GetSHA256OfFile(SourcePath + "PitchNetFLProfile.ps1")}') <> 0 then begin
    SuppressibleMsgBox('PitchNet FL profile helper failed integrity verification.', mbError, MB_OK, IDOK);
    exit;
  end;
  Args := '-NoProfile -NonInteractive -ExecutionPolicy Bypass -File "' +
    ExpandConstant('{app}\PitchNetFLProfile.ps1') + '" -Mode ' + Mode;
  if Mode = 'Restore' then
    OK := Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'), Args, '', SW_HIDE, ewWaitUntilTerminated, Code)
  else
    OK := ExecAsOriginalUser(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'), Args, '', SW_HIDE, ewWaitUntilTerminated, Code);
  if OK and (Mode = 'Apply') and (Code = 22) then begin
    if (not WizardSilent) and
       (SuppressibleMsgBox(CustomMessage('RepairFL'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES) then
      Result := ConfigureFL('Repair')
    else begin
      Log('PitchNet FL Studio preference changed since previous setup. Left unchanged.');
      FLProfileExitCode := 22;
      Result := True;
    end;
    exit;
  end;
  Result := OK and (Code = 0);
  if not Result then begin
    Log('PitchNet FL profile ' + Mode + ' failed. Code ' + IntToStr(Code));
    SuppressibleMsgBox(CustomMessage('ProfileError'), mbError, MB_OK, IDOK);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsComponentSelected('vst3') then begin
    if not ConfigureFL('Apply') then FLProfileExitCode := 21;
    if DirExists(ExpandConstant('{commoncf64}\VST3\Stars Clique\{#OldPluginName}.vst3')) then
      SuppressibleMsgBox(CustomMessage('OldLeft'), mbError, MB_OK, IDOK);
  end;
end;

function InitializeUninstall(): Boolean;
begin
  Result := True;
  if FileExists(ExpandConstant('{app}\PitchNetFLProfile.ps1')) and
     (FindWindowByClassName('TFruityLoopsMainForm') <> 0) then begin
    SuppressibleMsgBox(CustomMessage('CloseFL'), mbError, MB_OK, IDOK);
    Result := False;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if (CurUninstallStep = usUninstall) and FileExists(ExpandConstant('{app}\PitchNetFLProfile.ps1')) then
    if not ConfigureFL('Restore') then RaiseException(CustomMessage('ProfileError'));
end;
