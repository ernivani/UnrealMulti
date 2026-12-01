@echo off
rem Updates the project, rebuilds the editor modules (C++), then opens the editor. Double-click it.
rem No need to open Visual Studio: it only uses its compiler, the way the editor does.
rem Never use Live Coding (Ctrl+Alt+F11) after pulling changes to this plugin: it crashes when classes change.
rem
rem Usage: update-and-launch.bat [path to the engine root]   default: C:\Program Files\Epic Games\UE_5.8
setlocal

set "ENGINE=%~1"
if "%ENGINE%"=="" set "ENGINE=C:\Program Files\Epic Games\UE_5.8"
rem Project root: three levels up from Plugins\ToolEditorWindow\Scripts
for %%I in ("%~dp0..\..\..") do set "ROOT=%%~fI"
set "PROJECT=%ROOT%\Tools.uproject"

if not exist "%ENGINE%\Engine\Build\BatchFiles\Build.bat" (
	echo Engine not found in "%ENGINE%". Pass its folder: update-and-launch.bat "D:\Epic Games\UE_5.8"
	pause & exit /b 1
)

tasklist /FI "IMAGENAME eq UnrealEditor.exe" 2>nul | find /I "UnrealEditor.exe" >nul
if not errorlevel 1 (
	echo Unreal Editor is open: close it first ^(save your work^), then run this again.
	pause & exit /b 1
)

echo === Getting the latest version
git -C "%ROOT%" pull --ff-only
if errorlevel 1 (
	echo git pull failed ^(local changes or conflict^): sort it out, then run this again.
	pause & exit /b 1
)

echo === Building the editor ^(a few minutes the first time, seconds after^)
call "%ENGINE%\Engine\Build\BatchFiles\Build.bat" ToolsEditor Win64 Development -Project="%PROJECT%" -WaitMutex
if errorlevel 1 (
	echo Build failed: send the messages above.
	pause & exit /b 1
)

echo === Opening the editor
start "" "%ENGINE%\Engine\Binaries\Win64\UnrealEditor.exe" "%PROJECT%"
endlocal
