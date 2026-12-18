@echo off
rem Regenerates cached STL/3MF thumbnails (recursive). Drag folders onto this file,
rem or run it with no arguments to refresh your Downloads folder.
if "%~1"=="" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0fast3dthumbs.ps1" refresh "%USERPROFILE%\Downloads"
) else (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0fast3dthumbs.ps1" refresh %*
)
pause
