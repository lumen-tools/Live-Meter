; Live Meter Setup: installs Live Meter in Program Files with UIAccess, so the overlay shows above fullscreen games.
; Live Meter.exe (as the portable one) starts LiveMeterUIAccess.exe through the shell, or shows the meter itself if
; Windows refuses. Built by build-setup.sh.
Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma

!define APPNAME   "Live Meter"
!define UNINSTKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Live Meter"
!define CERTNAME  "CN=Live Meter local signing (lumen-tools)"

!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"

Name "${APPNAME}"
OutFile "..\build\Live Meter Setup.exe"
InstallDir "$PROGRAMFILES64\${APPNAME}"
RequestExecutionLevel admin
BrandingText "${APPNAME} ${VERSION}"
VIProductVersion "${VERSION}.0"
VIAddVersionKey "ProductName" "${APPNAME}"
VIAddVersionKey "FileDescription" "${APPNAME} Setup"
VIAddVersionKey "FileVersion" "${VERSION}"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "LegalCopyright" "MIT"

!define MUI_ICON   "..\assets\app.ico"
!define MUI_UNICON "..\assets\app.ico"
!define MUI_FINISHPAGE_RUN
!define MUI_FINISHPAGE_RUN_TEXT "Start Live Meter"
!define MUI_FINISHPAGE_RUN_FUNCTION StartApp
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "${APPNAME} requires 64-bit Windows 10 or 11."
    Abort
  ${EndIf}
  SetRegView 64
FunctionEnd

Function un.onInit
  SetRegView 64
FunctionEnd

; Started through Explorer: as the signed-in user, not as administrator.
Function StartApp
  Exec '"$WINDIR\explorer.exe" "$INSTDIR\Live Meter.exe"'
FunctionEnd

Section "Install"
  SetShellVarContext current
  nsExec::Exec 'taskkill /F /IM "Live Meter.exe" /IM "LiveMeterUIAccess.exe"'
  Pop $0

  SetOutPath "$INSTDIR"
  File "..\build\setup\Live Meter.exe"
  File "..\build\setup\LiveMeterUIAccess.exe"
  File "..\LICENSE"

  ; This build's certificate (its private key no longer exists): trusted, Windows grants UIAccess to the signed
  ; LiveMeterUIAccess.exe. An earlier version's certificate is removed.
  InitPluginsDir
  SetOutPath "$PLUGINSDIR"
  File "..\build\setup\Live-Meter-signing.cer"
  nsExec::ExecToLog `powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem Cert:\LocalMachine\Root,Cert:\LocalMachine\TrustedPublisher | Where-Object { $$_.Subject -eq '${CERTNAME}' } | Remove-Item; Import-Certificate -FilePath '$PLUGINSDIR\Live-Meter-signing.cer' -CertStoreLocation Cert:\LocalMachine\Root | Out-Null; Import-Certificate -FilePath '$PLUGINSDIR\Live-Meter-signing.cer' -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null"`
  Pop $0
  SetOutPath "$INSTDIR"

  CreateShortcut "$SMPROGRAMS\${APPNAME}.lnk" "$INSTDIR\Live Meter.exe"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayName" "${APPNAME}"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINSTKEY}" "Publisher" "lumen-tools"
  WriteRegStr HKLM "${UNINSTKEY}" "DisplayIcon" "$INSTDIR\Live Meter.exe"
  WriteRegStr HKLM "${UNINSTKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKLM "${UNINSTKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKLM "${UNINSTKEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKLM "${UNINSTKEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINSTKEY}" "NoRepair" 1
  WriteRegDWORD HKLM "${UNINSTKEY}" "EstimatedSize" 800
SectionEnd

Section "Uninstall"
  SetShellVarContext current
  nsExec::Exec 'taskkill /F /IM "Live Meter.exe" /IM "LiveMeterUIAccess.exe"'
  Pop $0
  nsExec::ExecToLog `powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem Cert:\LocalMachine\Root,Cert:\LocalMachine\TrustedPublisher | Where-Object { $$_.Subject -eq '${CERTNAME}' } | Remove-Item"`
  Pop $0
  ; The autostart entry, if it points at this installation
  ReadRegStr $0 HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "Live Meter"
  StrLen $1 "$INSTDIR"
  StrCpy $2 $0 $1 1
  ${If} $2 == "$INSTDIR"
    DeleteRegValue HKCU "Software\Microsoft\Windows\CurrentVersion\Run" "Live Meter"
  ${EndIf}
  DeleteRegKey HKLM "${UNINSTKEY}"
  Delete "$SMPROGRAMS\${APPNAME}.lnk"
  RMDir /r /REBOOTOK "$INSTDIR"
SectionEnd
