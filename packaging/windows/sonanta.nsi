; Sonanta Windows installer (NSIS 3).
;
; Per-user install: no administrator rights required, installs to
; %LOCALAPPDATA%\Programs\Sonanta. The portable sonanta.exe remains the
; same single file; this installer only adds shortcuts, an uninstaller,
; an Add/Remove Programs entry and .mp3 file association.
;
; Build from the repository root:
;   makensis -NOCD packaging/windows/sonanta.nsi
; Override paths if needed:
;   makensis -NOCD /DEXE_PATH=build/Release/sonanta.exe /DOUTFILE=build/Sonanta-Setup.exe packaging/windows/sonanta.nsi

Unicode True
RequestExecutionLevel user
SetCompressor /SOLID lzma

!include "MUI2.nsh"
!include "LogicLib.nsh"

!define APP_NAME "Sonanta"
!define APP_VERSION "1.0.0"
!define APP_PUBLISHER "DCY"
!define APP_EXE "sonanta.exe"
!define PROG_ID "Sonanta.mp3"
!define UNINSTALL_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Sonanta"

!ifndef EXE_PATH
  !define EXE_PATH "build/sonanta.exe"
!endif
!ifndef OUTFILE
  !define OUTFILE "build/Sonanta-Setup.exe"
!endif

Name "${APP_NAME}"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\Sonanta"
InstallDirRegKey HKCU "Software\Sonanta" "InstallDir"
BrandingText ""
ShowInstDetails show
ShowUninstDetails show

VIProductVersion "1.0.0.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "CompanyName" "${APP_PUBLISHER}"
VIAddVersionKey "FileDescription" "Sonanta installer"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (c) 2026 Iqbal (DCY). MIT License."

!define MUI_ICON "assets/sonanta.ico"
!define MUI_UNICON "assets/sonanta.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Run Sonanta"
!define MUI_FINISHPAGE_LINK "Sonanta on GitHub"
!define MUI_FINISHPAGE_LINK_LOCATION "https://github.com/iqbalabdurrahmanmaulana-hub/sonanta"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "LICENSE"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_UNPAGE_FINISH

!insertmacro MUI_LANGUAGE "English"

Function .onInit
  SetShellVarContext current
FunctionEnd

Function un.onInit
  SetShellVarContext current
FunctionEnd

Section "Sonanta (required)" SecCore
  SectionIn RO
  SetOutPath "$INSTDIR"
  File "/oname=${APP_EXE}" "${EXE_PATH}"
  File "LICENSE"
  File "NOTICE"

  WriteUninstaller "$INSTDIR\Uninstall.exe"

  CreateDirectory "$SMPROGRAMS"
  CreateShortcut "$SMPROGRAMS\Sonanta.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0

  WriteRegStr HKCU "Software\Sonanta" "InstallDir" "$INSTDIR"
  WriteRegStr HKCU "Software\Sonanta" "Version" "${APP_VERSION}"

  ; Add/Remove Programs entry.
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "Publisher" "${APP_PUBLISHER}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "DisplayIcon" "$INSTDIR\${APP_EXE}"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINSTALL_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINSTALL_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "EstimatedSize" 1500
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINSTALL_KEY}" "NoRepair" 1
SectionEnd

Section "Desktop shortcut" SecDesktop
  CreateShortcut "$DESKTOP\Sonanta.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
SectionEnd

Section "MP3 file association" SecAssoc
  ; ProgId: makes Sonanta appear in "Open with" for .mp3 files.
  WriteRegStr HKCU "Software\Classes\${PROG_ID}" "" "Audio MP3"
  WriteRegStr HKCU "Software\Classes\${PROG_ID}" "FriendlyTypeName" "Audio MP3"
  WriteRegStr HKCU "Software\Classes\${PROG_ID}\DefaultIcon" "" "$INSTDIR\${APP_EXE},0"
  WriteRegStr HKCU "Software\Classes\${PROG_ID}\shell\open\command" "" '"$INSTDIR\${APP_EXE}" "%1"'
  WriteRegStr HKCU "Software\Classes\.mp3\OpenWithProgids" "${PROG_ID}" ""

  ; Capabilities + RegisteredApplications: makes Sonanta appear in
  ; Settings > Apps > Default apps. Windows 11 deliberately does not let
  ; installers force themselves as the default; the user picks Sonanta
  ; there once (see README).
  WriteRegStr HKCU "Software\Sonanta\Capabilities" "ApplicationName" "${APP_NAME}"
  WriteRegStr HKCU "Software\Sonanta\Capabilities" "ApplicationDescription" "Ultra-light MP3 player"
  WriteRegStr HKCU "Software\Sonanta\Capabilities" "ApplicationIcon" "$INSTDIR\${APP_EXE},0"
  WriteRegStr HKCU "Software\Sonanta\Capabilities\FileAssociations" ".mp3" "${PROG_ID}"
  WriteRegStr HKCU "Software\RegisteredApplications" "${APP_NAME}" "Software\Sonanta\Capabilities"

  ; Tell Explorer associations changed.
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'
SectionEnd

LangString DESC_SecCore ${LANG_ENGLISH} "The Sonanta player, a Start Menu shortcut, and the uninstaller."
LangString DESC_SecDesktop ${LANG_ENGLISH} "Put a Sonanta shortcut on the Desktop."
LangString DESC_SecAssoc ${LANG_ENGLISH} "Show Sonanta in 'Open with' and Default apps for .mp3 files (without forcing it as the default)."

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecCore} $(DESC_SecCore)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} $(DESC_SecDesktop)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAssoc} $(DESC_SecAssoc)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  Delete "$SMPROGRAMS\Sonanta.lnk"
  Delete "$DESKTOP\Sonanta.lnk"

  Delete "$INSTDIR\${APP_EXE}"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\NOTICE"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"

  ; File association + Default Apps registration.
  DeleteRegKey HKCU "Software\Classes\${PROG_ID}"
  DeleteRegValue HKCU "Software\Classes\.mp3\OpenWithProgids" "${PROG_ID}"
  DeleteRegValue HKCU "Software\RegisteredApplications" "${APP_NAME}"
  DeleteRegKey HKCU "Software\Sonanta\Capabilities"
  System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'

  DeleteRegKey HKCU "${UNINSTALL_KEY}"
  DeleteRegKey HKCU "Software\Sonanta"

  ; User settings (%APPDATA%\Sonanta: last folder, volume, shuffle/repeat)
  ; are kept by default. Only an interactive uninstall may delete them,
  ; and only if the user explicitly says yes.
  ${IfNot} ${Silent}
    MessageBox MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2 \
      "Also delete Sonanta settings (last folder, volume, shuffle/repeat) from %APPDATA%\Sonanta?$\n$\nChoose No to keep them for the next install." \
      IDYES delete_settings IDNO keep_settings
    delete_settings:
      RMDir /r "$APPDATA\Sonanta"
    keep_settings:
  ${EndIf}
SectionEnd
