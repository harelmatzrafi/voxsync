; VoxSync installer for Windows (64-bit): puts VoxSync.vst3 (with ARA) in the standard VST3 folder.
;   makensis /DVERSION=1.0.0 /DBUNDLE=<path to VoxSync.vst3> /DOUT=<installer .exe> installer\windows\VoxSync.nsi
; Running it again updates; "VoxSync" in Settings > Apps uninstalls.

Unicode true
!include "MUI2.nsh"
!include "x64.nsh"

!ifndef VERSION
  !define VERSION "1.0.0"
!endif
!define NAME "VoxSync"
!define PUBLISHER "Harel Matzrafi"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\VoxSync"

Name "${NAME} ${VERSION}"
OutFile "${OUT}"
InstallDir "$PROGRAMFILES64\VoxSync"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
BrandingText "${NAME} ${VERSION}"

!define MUI_ABORTWARNING
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${LICENSE_FILE}"
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TEXT "VoxSync is installed in the VST3 folder:$\r$\n$COMMONFILES64\VST3$\r$\n$\r$\nRescan plugins in your DAW to find it. In DAWs with ARA (Cubase, Studio One, Reaper and others) it can read clips straight from the timeline."
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "VoxSync needs 64-bit Windows."
    Abort
  ${EndIf}
  SetRegView 64
FunctionEnd

Section "VoxSync"
  ; an older copy is removed first, so nothing from it is left behind
  RMDir /r "$COMMONFILES64\VST3\VoxSync.vst3"
  SetOutPath "$COMMONFILES64\VST3\VoxSync.vst3"
  File /r "${BUNDLE}\*.*"

  SetOutPath "$INSTDIR"
  File "/oname=LICENSE (AGPL-3.0).txt" "${LICENSE_FILE}"
  File "/oname=About VoxSync.txt" "${ABOUT_FILE}"
  WriteUninstaller "$INSTDIR\Uninstall.exe"

  WriteRegStr HKLM "${UNINST_KEY}" "DisplayName" "${NAME}"
  WriteRegStr HKLM "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKLM "${UNINST_KEY}" "Publisher" "${PUBLISHER}"
  WriteRegStr HKLM "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKLM "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKLM "${UNINST_KEY}" "NoRepair" 1
SectionEnd

Function un.onInit
  SetRegView 64
FunctionEnd

Section "Uninstall"
  RMDir /r "$COMMONFILES64\VST3\VoxSync.vst3"
  Delete "$INSTDIR\LICENSE (AGPL-3.0).txt"
  Delete "$INSTDIR\About VoxSync.txt"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
  DeleteRegKey HKLM "${UNINST_KEY}"
SectionEnd
