@echo off
rem Starts Signum comms (the network without the HF modems) and opens its GUI in the browser.
rem Edit the --call line first: your call sign. Close this window (or press Ctrl+C) to stop it.
rem Settings and keys: %APPDATA%\signum   State (chat, sync, schedules): %LOCALAPPDATA%\signum
rem The folder the sync keeps in step with a station is %USERPROFILE%\Signum-sync\<CALL> (see README-windows.txt).
cd /d "%~dp0"
start "" http://127.0.0.1:8770/
signum-comms.exe --call N0CALL --sync-dir "%USERPROFILE%\Signum-sync" %*
pause
