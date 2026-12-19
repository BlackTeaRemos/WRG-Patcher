@echo off
setlocal

if not defined VCVARS ( echo set VCVARS env var to your vcvars32.bat & exit /b 1 )
if not exist "%VCVARS%" ( echo VCVARS not found: "%VCVARS%" & exit /b 1 )

call "%VCVARS%" >nul
if errorlevel 1 exit /b 1
pushd "%~dp0"
echo === version.dll ===
cl /nologo /O2 /LD /MT /EHsc /std:c++latest /D_CRT_SECURE_NO_WARNINGS /DWRG_RELEASE /I include ^
   src\patcher.cpp src\hook.cpp src\redirect.cpp src\overlay.cpp src\overlay_load.cpp ^
   src\manifest.cpp src\edat.cpp src\version_gate.cpp src\version_anchor.cpp src\plugin.cpp src\ipc.cpp ^
   src\mapdir.cpp src\tier.cpp src\revision.cpp src\version_shim.cpp src\ndf\memory\PreparationHeap.cpp ^
   /Fe:version.dll /link /DEF:src\version.def /OUT:version.dll
if errorlevel 1 ( echo PATCHER BUILD FAILED & popd & exit /b 1 )

if defined SDK (
    if not exist "%SDK%" ( echo SDK destination does not exist & popd & exit /b 1 )
    if not exist "%SDK%\assets\windows" mkdir "%SDK%\assets\windows"
    copy /Y "version.dll" "%SDK%\assets\windows\version.dll" >nul
    if errorlevel 1 ( echo SDK loader staging failed & popd & exit /b 1 )
)

del *.obj 2>nul
popd
exit /b 0
