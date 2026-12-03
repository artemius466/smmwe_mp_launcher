!include "common.nsh"

CRCCheck off
SilentInstall silent
RequestExecutionLevel user

Var RuntimeMutex

Function .onInit
  !insertmacro check64BitAndSetRegView
FunctionEnd

Section
  ReadEnvStr $0 "LOCALAPPDATA"
  ${If} $0 == ""
    StrCpy $0 "$LOCALAPPDATA"
  ${EndIf}
  StrCpy $INSTDIR "$0\SMMWE Multiplayer Launcher\runtime\${UNPACK_DIR_NAME}"

  # Serialize extraction when two copies of this executable start together.
  System::Call 'kernel32::CreateMutexW(p0, i0, w "Local\SMMWE-MP-${UNPACK_DIR_NAME}") p .r1'
  ${If} $1 == 0
    SetErrorLevel 1
    Quit
  ${EndIf}
  StrCpy $RuntimeMutex $1
  System::Call 'kernel32::WaitForSingleObject(p $RuntimeMutex, i 120000) i .r2'
  ${If} $2 != 0
  ${AndIf} $2 != 128
    System::Call 'kernel32::CloseHandle(p $RuntimeMutex)'
    SetErrorLevel 1
    Quit
  ${EndIf}

  IfFileExists "$INSTDIR\ready" 0 extract
  IfFileExists "$INSTDIR\${APP_EXECUTABLE_FILENAME}" 0 extract
  IfFileExists "$INSTDIR\resources\app\package.json" launch extract

  extract:
    Delete "$INSTDIR\ready"
    ClearErrors
    SetOutPath "$INSTDIR"
    File /r "${APP_DIR_64}\*.*"
    IfErrors extractionFailed
    FileOpen $0 "$INSTDIR\ready" w
    IfErrors extractionFailed
    FileClose $0

  launch:
    System::Call 'kernel32::ReleaseMutex(p $RuntimeMutex)'
    System::Call 'kernel32::CloseHandle(p $RuntimeMutex)'
    System::Call 'kernel32::SetEnvironmentVariableW(w "PORTABLE_EXECUTABLE_DIR", w "$EXEDIR")'
    SetOutPath "$INSTDIR"
    ${StdUtils.GetAllParameters} $R0 0
    ClearErrors
    ExecWait '"$INSTDIR\${APP_EXECUTABLE_FILENAME}" $R0' $0
    IfErrors launchFailed
    SetErrorLevel $0
    Quit

  extractionFailed:
    System::Call 'kernel32::ReleaseMutex(p $RuntimeMutex)'
    System::Call 'kernel32::CloseHandle(p $RuntimeMutex)'

  launchFailed:
    SetErrorLevel 1
SectionEnd
