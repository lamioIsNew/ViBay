@echo off
rem Build the offline viBay UI preview tool (ui_preview.exe) from ui_render.cpp + ui_preview.cpp.
rem No VISE SDK is required and no local absolute paths are hard-coded.
rem Run from a Visual Studio x64 Native Tools Command Prompt, or from anywhere: the script
rem auto-detects vcvars64.bat through vswhere.exe when cl.exe is not on PATH.
rem Usage:  native\phonekit\build_ui_preview.cmd
rem         build\ui_preview\ui_preview.exe   (run from the repository root)
setlocal enabledelayedexpansion
cd /d "%~dp0"

where cl >nul 2>nul
if errorlevel 1 (
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" (
        for /f "usebackq delims=" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
    )
    if not defined VSPATH (
        echo ERROR: cl.exe not found. Run from an x64 Native Tools Command Prompt for Visual Studio.
        exit /b 1
    )
    if not exist "!VSPATH!\VC\Auxiliary\Build\vcvars64.bat" (
        echo ERROR: vcvars64.bat not found under "!VSPATH!".
        exit /b 1
    )
    call "!VSPATH!\VC\Auxiliary\Build\vcvars64.bat" >nul
    if errorlevel 1 (
        echo ERROR: failed to initialise the Visual Studio x64 environment.
        exit /b 1
    )
)

set "OUTDIR=build\ui_preview"
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

cl /nologo /O2 /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE /W3 /permissive- /c ui_render.cpp /Fo:"%OUTDIR%\ui_render.obj"
if errorlevel 1 exit /b 1
cl /nologo /O2 /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE /W3 /permissive- /c ui_preview.cpp /Fo:"%OUTDIR%\ui_preview.obj"
if errorlevel 1 exit /b 1
link /nologo /OUT:"%OUTDIR%\ui_preview.exe" "%OUTDIR%\ui_render.obj" "%OUTDIR%\ui_preview.obj" d2d1.lib dwrite.lib windowscodecs.lib ole32.lib user32.lib gdi32.lib
if errorlevel 1 exit /b 1
echo Built %CD%\%OUTDIR%\ui_preview.exe
echo Run from the repository root: native\phonekit\build\ui_preview\ui_preview.exe
