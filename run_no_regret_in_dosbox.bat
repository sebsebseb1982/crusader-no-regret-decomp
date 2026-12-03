@echo off
setlocal

set "GAME_DIR=%~dp0data"
if not exist "%GAME_DIR%\REGRET.EXE" (
    echo No Regret was not found in "%GAME_DIR%".
    echo Copy the game files into the data folder first.
    pause
    exit /b 1
)

set "ISO_NAME=Crusader_No_Regret.iso"
set "ISO_DIR=%~dp0isos"
if not exist "%ISO_DIR%\%ISO_NAME%" set "ISO_DIR=%~dp0iso"
if not exist "%ISO_DIR%\%ISO_NAME%" (
    echo No Regret ISO was not found in "%~dp0isos" or "%~dp0iso".
    pause
    exit /b 1
)
set "ISO_FILE=%ISO_DIR%\%ISO_NAME%"

set "DOSBOX=%ProgramFiles(x86)%\DOSBox-0.74-3\DOSBox.exe"
if not exist "%DOSBOX%" set "DOSBOX=%ProgramFiles%\DOSBox-0.74-3\DOSBox.exe"
if not exist "%DOSBOX%" set "DOSBOX=%ProgramFiles%\DOSBox\DOSBox.exe"
if not exist "%DOSBOX%" (
    where.exe DOSBox.exe >nul 2>nul
    if errorlevel 1 (
        echo DOSBox was not found. Install DOSBox or add DOSBox.exe to PATH.
        pause
        exit /b 1
    )
    set "DOSBOX=DOSBox.exe"
)

start "" /D "%GAME_DIR%" "%DOSBOX%" -c "mount c %GAME_DIR%" -c "imgmount d %ISO_FILE% -t iso" -c "c:" -c "REGRET.EXE"
