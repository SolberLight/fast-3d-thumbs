@echo off
rem Installs fast3dthumbs for the current user (no admin). Extract the zip to a permanent folder first.
powershell -NoProfile -ExecutionPolicy Bypass -Command "Get-ChildItem -LiteralPath '%~dp0' -Recurse | Unblock-File; & '%~dp0fast3dthumbs.ps1' install"
echo.
echo Next: drag a folder with STL/3MF files onto refresh.cmd to regenerate its thumbnails.
pause
