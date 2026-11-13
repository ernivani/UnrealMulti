@echo off
rem Runs the Collab Presence automation tests in a headless editor (no GPU needed).
rem Usage: run-tests.bat <path to UnrealEngine root> <path to .uproject>
set ENGINE=%~1
set PROJECT=%~2
set LOG=%TEMP%\collab-tests.log

"%ENGINE%\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "%PROJECT%" -ExecCmds="Automation RunTests Collab" -TestExit="Automation Test Queue Empty" -unattended -nullrhi -nosplash -nopause -nosound -stdout -FullStdOutLogOutput > "%LOG%" 2>&1

findstr /C:"Test Completed" /C:"Expected" "%LOG%"
findstr /C:"Result={Fail}" "%LOG%" >nul && (echo FAILED, full log: %LOG% & exit /b 1)
echo All Collab tests passed.
