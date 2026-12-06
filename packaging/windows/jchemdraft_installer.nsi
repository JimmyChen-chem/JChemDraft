; SPDX-FileCopyrightText: 2026 Jimmy Chen
; SPDX-License-Identifier: GPL-3.0-or-later
; JChemDraft Windows (x86_64) installer — built by packaging/build_windows.py
; Required defines: STAGE_DIR, ICON_FILE, OUT_FILE, APP_VERSION
Unicode True
SetCompressor /SOLID lzma

!include "MUI2.nsh"

!define APP_NAME "JChemDraft"
!define APP_PUBLISHER "Jimmy Chen"
!define APP_EXE "jchemdraft.exe"

Name "${APP_NAME} ${APP_VERSION}"
OutFile "${OUT_FILE}"
InstallDir "$LOCALAPPDATA\Programs\JChemDraft"
InstallDirRegKey HKCU "Software\JChemDraft" "InstallDir"
RequestExecutionLevel user

!define MUI_ABORTWARNING
!define MUI_ICON "${ICON_FILE}"
!define MUI_UNICON "${ICON_FILE}"
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Launch JChemDraft"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "SimpChinese"
!insertmacro MUI_LANGUAGE "English"

VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey "ProductName" "JChemDraft"
VIAddVersionKey "CompanyName" "${APP_PUBLISHER}"
VIAddVersionKey "FileDescription" "JChemDraft Chemical Structure Studio Setup (x86_64)"
VIAddVersionKey "FileVersion" "${APP_VERSION}.0"
VIAddVersionKey "ProductVersion" "${APP_VERSION}"
VIAddVersionKey "LegalCopyright" "Copyright (C) 2026 Jimmy Chen (GPL-3.0-or-later)"

Section "JChemDraft" SecMain
    SectionIn RO
    SetOutPath "$INSTDIR"
    File /r "${STAGE_DIR}\*.*"

    WriteRegStr HKCU "Software\JChemDraft" "InstallDir" "$INSTDIR"

    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "DisplayName" "JChemDraft ${APP_VERSION}"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "DisplayVersion" "${APP_VERSION}"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "Publisher" "${APP_PUBLISHER}"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "DisplayIcon" "$INSTDIR\${APP_EXE},0"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "UninstallString" "$\"$INSTDIR\Uninstall.exe$\""
    WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "NoModify" 1
    WriteRegDWORD HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft" "NoRepair" 1

    WriteRegStr HKCU "Software\Classes\.cdxml" "" "JChemDraft.CDXML"
    WriteRegStr HKCU "Software\Classes\JChemDraft.CDXML" "" "JChemDraft Chemical Drawing (.cdxml)"
    WriteRegStr HKCU "Software\Classes\JChemDraft.CDXML\DefaultIcon" "" "$INSTDIR\${APP_EXE},0"
    WriteRegStr HKCU "Software\Classes\JChemDraft.CDXML\shell\open\command" "" "$\"$INSTDIR\${APP_EXE}$\" $\"%1$\""

    WriteUninstaller "$INSTDIR\Uninstall.exe"

    CreateDirectory "$SMPROGRAMS\JChemDraft"
    CreateShortcut "$SMPROGRAMS\JChemDraft\JChemDraft.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
    CreateShortcut "$SMPROGRAMS\JChemDraft\Uninstall JChemDraft.lnk" "$INSTDIR\Uninstall.exe"
    CreateShortcut "$DESKTOP\JChemDraft.lnk" "$INSTDIR\${APP_EXE}" "" "$INSTDIR\${APP_EXE}" 0
SectionEnd

Section "Uninstall"
    Delete "$DESKTOP\JChemDraft.lnk"
    RMDir /r "$SMPROGRAMS\JChemDraft"

    ; Remove only JChemDraft's own files and bundled runtime subdirectories, never arbitrary user data in $INSTDIR.
    Delete "$INSTDIR\${APP_EXE}"
    Delete "$INSTDIR\Uninstall.exe"
    Delete "$INSTDIR\qt.conf"
    Delete "$INSTDIR\qt6.conf"
    Delete "$INSTDIR\jchemdraft.ico"
    Delete "$INSTDIR\LICENSE"
    Delete "$INSTDIR\THIRD_PARTY_LICENSES.md"
    Delete "$INSTDIR\SOURCE-AVAILABILITY.md"
    Delete "$INSTDIR\*.dll"
    RMDir /r "$INSTDIR\LICENSES"
    RMDir /r "$INSTDIR\tools"
    RMDir /r "$INSTDIR\platforms"
    RMDir /r "$INSTDIR\imageformats"
    RMDir /r "$INSTDIR\iconengines"
    RMDir /r "$INSTDIR\styles"
    RMDir /r "$INSTDIR\tls"
    RMDir /r "$INSTDIR\generic"
    RMDir /r "$INSTDIR\networkinformation"
    ; Non-recursive RMDir deletes $INSTDIR only if it is completely empty.
    RMDir "$INSTDIR"

    DeleteRegKey HKCU "Software\Classes\JChemDraft.CDXML"
    DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\JChemDraft"
    DeleteRegKey HKCU "Software\JChemDraft"
SectionEnd
