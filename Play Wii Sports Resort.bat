@echo off
rem Play Wii Sports Resort: double-click. Starts the game; the first time (or if it
rem isn't built yet) it builds it first, which takes a while.
setlocal
rem pushd, not cd: cmd can't make a network folder (\\server\share) its current
rem folder, and the build script wasn't found from one; pushd maps a drive letter.
pushd "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "tools\build-rp.ps1" -Game wiisportsresort -Play %*
if errorlevel 1 (
    echo.
    echo The build stopped. The message above says where; copy it.
    pause
)
popd
