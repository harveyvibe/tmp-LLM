; TempLLM per-user Windows installer (NSIS Modern UI 2)

!include "MUI2.nsh"
!include "FileFunc.nsh"

!ifndef APP_VERSION
  !define APP_VERSION "0.13.1"
!endif

!ifndef EXE_PATH
  !define EXE_PATH "${__FILEDIR__}\..\build\windows-msvc-release\TempLLM.exe"
!endif

!ifndef OUT_FILE
  !define OUT_FILE "${__FILEDIR__}\..\dist\TempLLM-v${APP_VERSION}-win64-setup.exe"
!endif

!define APP_NAME "TempLLM"
!define APP_PUBLISHER "TempLLM C++ Contributors"
!define APP_URL "https://github.com/harveyvibe/tmp-LLM"
!define APP_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\TempLLM"
!define APP_RUN_KEY "Software\Microsoft\Windows\CurrentVersion\Run"

Unicode true
SetCompressor /SOLID lzma

Name "${APP_NAME} ${APP_VERSION}"
OutFile "${OUT_FILE}"
InstallDir "$LOCALAPPDATA\TempLLM"
InstallDirRegKey HKCU "${APP_UNINST_KEY}" "InstallLocation"
RequestExecutionLevel user
BrandingText "${APP_NAME} v${APP_VERSION}"

VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey "ProductName" "${APP_NAME}"
VIAddVersionKey "CompanyName" "${APP_PUBLISHER}"
VIAddVersionKey "FileDescription" "${APP_NAME} Installer"
VIAddVersionKey "FileVersion" "${APP_VERSION}"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (c) 2026 ${APP_PUBLISHER}"

!define MUI_ICON "${__FILEDIR__}\..\src\resources\templlm.ico"
!define MUI_UNICON "${__FILEDIR__}\..\src\resources\templlm.ico"
!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_RUN "$INSTDIR\TempLLM.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${APP_NAME}"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${__FILEDIR__}\..\LICENSE"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

Section "${APP_NAME} (required)" SecMain
  SectionIn RO
  SetShellVarContext current
  SetOutPath "$INSTDIR"

  ; A running copy keeps its file locked. The new build knows how to close any version of it.
  InitPluginsDir
  File "/oname=$PLUGINSDIR\TempLLM.exe" "${EXE_PATH}"
  ExecWait '"$PLUGINSDIR\TempLLM.exe" --quit'

  File "/oname=TempLLM.exe" "${EXE_PATH}"
  File "${__FILEDIR__}\..\README.md"
  File "${__FILEDIR__}\..\LICENSE"
  File "${__FILEDIR__}\..\CHANGELOG.md"

  WriteUninstaller "$INSTDIR\Uninstall.exe"

  CreateDirectory "$SMPROGRAMS\TempLLM"
  CreateShortcut "$SMPROGRAMS\TempLLM\TempLLM.lnk" "$INSTDIR\TempLLM.exe" "" "$INSTDIR\TempLLM.exe" 0
  CreateShortcut "$SMPROGRAMS\TempLLM\Uninstall TempLLM.lnk" "$INSTDIR\Uninstall.exe"

  WriteRegStr HKCU "${APP_UNINST_KEY}" "DisplayName" "${APP_NAME}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "Publisher" "${APP_PUBLISHER}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "URLInfoAbout" "${APP_URL}"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "DisplayIcon" "$INSTDIR\TempLLM.exe,0"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${APP_UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${APP_UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${APP_UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${APP_UNINST_KEY}" "NoRepair" 1

  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKCU "${APP_UNINST_KEY}" "EstimatedSize" "$0"
SectionEnd

Section /o "Desktop shortcut" SecDesktop
  SetShellVarContext current
  CreateShortcut "$DESKTOP\TempLLM.lnk" "$INSTDIR\TempLLM.exe" "" "$INSTDIR\TempLLM.exe" 0
SectionEnd

Section /o "Launch TempLLM at sign-in" SecAutostart
  WriteRegStr HKCU "${APP_RUN_KEY}" "${APP_NAME}" '"$INSTDIR\TempLLM.exe" --background'
SectionEnd

LangString DESC_SecMain ${LANG_ENGLISH} "Install TempLLM executable, documentation, Start Menu shortcuts, and uninstaller."
LangString DESC_SecDesktop ${LANG_ENGLISH} "Create a shortcut to TempLLM on the Desktop."
LangString DESC_SecAutostart ${LANG_ENGLISH} "Automatically launch TempLLM when you sign in to Windows."

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} $(DESC_SecMain)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} $(DESC_SecDesktop)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAutostart} $(DESC_SecAutostart)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  SetShellVarContext current

  ExecWait '"$INSTDIR\TempLLM.exe" --quit'
  Delete "$INSTDIR\TempLLM.exe"
  Delete "$INSTDIR\README.md"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\CHANGELOG.md"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"

  Delete "$SMPROGRAMS\TempLLM\TempLLM.lnk"
  Delete "$SMPROGRAMS\TempLLM\Uninstall TempLLM.lnk"
  RMDir "$SMPROGRAMS\TempLLM"
  Delete "$DESKTOP\TempLLM.lnk"

  DeleteRegValue HKCU "${APP_RUN_KEY}" "${APP_NAME}"
  DeleteRegKey HKCU "${APP_UNINST_KEY}"
SectionEnd
