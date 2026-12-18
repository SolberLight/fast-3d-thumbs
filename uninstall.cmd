@echo off
rem Removes fast3dthumbs and restores the thumbnail handler that was there before.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0fast3dthumbs.ps1" uninstall
pause
