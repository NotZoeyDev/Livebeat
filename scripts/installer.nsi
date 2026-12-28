; Livebeat's installer for one user, without administrator rights. scripts/package.ps1 runs it and gives
; VERSION, FILES (the folder to pack), REMOVE (a macro that deletes exactly those files again) and OUT.
Unicode true
ManifestDPIAware true
SetCompressor /SOLID lzma
RequestExecutionLevel user

!include LogicLib.nsh
!include MUI2.nsh
!include WinVer.nsh
!include x64.nsh
!include FileFunc.nsh
!include "${REMOVE}"

!define KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Livebeat"

Name "Livebeat"
OutFile "${OUT}"
BrandingText "Livebeat ${VERSION}"
InstallDir "$LOCALAPPDATA\Programs\Livebeat"
; An update goes where the last one went.
InstallDirRegKey HKCU "${KEY}" "InstallLocation"

VIProductVersion "${VERSION}.0"
VIAddVersionKey ProductName "Livebeat"
VIAddVersionKey FileDescription "Livebeat Setup"
VIAddVersionKey FileVersion "${VERSION}"
VIAddVersionKey ProductVersion "${VERSION}"
VIAddVersionKey LegalCopyright ""

!define MUI_ICON "${ICON}"
!define MUI_UNICON "${ICON}"
!define MUI_FINISHPAGE_RUN "$INSTDIR\Livebeat.exe"
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
    ${IfNot} ${RunningX64}
    ${OrIfNot} ${AtLeastWin10}
        MessageBox MB_ICONSTOP "Livebeat needs 64-bit Windows 10 or 11." /SD IDOK
        SetErrorLevel 2
        Quit
    ${EndIf}
FunctionEnd

; Windows does not let go of a program that runs, so nothing may change until it is closed.
!macro WAIT_CLOSED UN
Function ${UN}WaitClosed
    again:
    StrCpy $1 0
    look:
    IfFileExists "$INSTDIR\Livebeat.exe" 0 closed
    ClearErrors
    FileOpen $0 "$INSTDIR\Livebeat.exe" a
    IfErrors 0 free
    ; A virus scanner holds a new file for a moment too.
    IntOp $1 $1 + 1
    Sleep 300
    IntCmp $1 10 0 look
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Livebeat is still open, or an agent is using it. Close it and try again." /SD IDCANCEL IDRETRY again
    SetErrorLevel 2
    Abort "Livebeat is still open."
    free:
    FileClose $0
    closed:
FunctionEnd
!macroend
!insertmacro WAIT_CLOSED ""
!insertmacro WAIT_CLOSED "un."

Section
    Call WaitClosed
    !insertmacro REMOVE_OLD_NODES
    SetOutPath "$INSTDIR"
    File /r "${FILES}\*"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    CreateShortCut "$SMPROGRAMS\Livebeat.lnk" "$INSTDIR\Livebeat.exe"

    WriteRegStr HKCU "${KEY}" "DisplayName" "Livebeat"
    WriteRegStr HKCU "${KEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${KEY}" "Publisher" "Zoey"
    WriteRegStr HKCU "${KEY}" "DisplayIcon" "$INSTDIR\Livebeat.exe"
    WriteRegStr HKCU "${KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKCU "${KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegDWORD HKCU "${KEY}" "NoModify" 1
    WriteRegDWORD HKCU "${KEY}" "NoRepair" 1
    SectionGetSize 0 $0
    WriteRegDWORD HKCU "${KEY}" "EstimatedSize" $0
SectionEnd

Section Uninstall
    Call un.WaitClosed
    !insertmacro REMOVE_FILES
    ; Nodes the user built. Their sources stay.
    RMDir /r "$INSTDIR\target\nodes"
    RMDir "$INSTDIR\target"
    Delete "$INSTDIR\Uninstall.exe"
    Delete "$SMPROGRAMS\Livebeat.lnk"
    DeleteRegKey HKCU "${KEY}"
    SetOutPath "$TEMP"
    ; Only goes when it is empty: projects and nodes of the user's own stay.
    RMDir "$INSTDIR"
    ${If} ${FileExists} "$INSTDIR\*.*"
        MessageBox MB_ICONINFORMATION "Livebeat is gone. Your projects and settings are still in:$\n$\n$INSTDIR$\n$\nDelete that folder if you do not want them any more." /SD IDOK
    ${EndIf}
SectionEnd
