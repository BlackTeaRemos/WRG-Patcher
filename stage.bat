@echo off
setlocal
set "SRC=%~dp0"

if not defined GAME ( echo set GAME env var to your Wargame Red Dragon install dir & exit /b 1 )
if not exist "%GAME%" ( echo GAME dir not found: %GAME% & exit /b 1 )

call "%SRC%build_msvc.cmd"
if errorlevel 1 exit /b 1
copy /Y "%SRC%version.dll" "%GAME%\version.dll" >nul
if errorlevel 1 ( echo COPY version FAILED & exit /b 1 )
echo staged version.dll -> %GAME%
endlocal
