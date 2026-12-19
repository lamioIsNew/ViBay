@echo off
rem Build the viBay native module (vibay.asi) for viBay.
rem Uses the generic PhoneKit C ABI in ..\phonekit\phonekit_api.h.
rem Run from a Visual Studio x64 Native Tools Command Prompt, or set
rem VISE_SDK_INCLUDE to the VISE sdk\include directory (contains vise.h).
setlocal
if "%VISE_SDK_INCLUDE%"=="" set VISE_SDK_INCLUDE=..\third_party\vise\include
cd /d "%~dp0"
cl /nologo /O2 /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE /I"%VISE_SDK_INCLUDE%" /I. /I..\phonekit /c vibay_plugin.cpp ui_render.cpp
if errorlevel 1 exit /b 1
link /nologo /DLL /OUT:vibay.asi vibay_plugin.obj ui_render.obj user32.lib kernel32.lib d2d1.lib dwrite.lib windowscodecs.lib ole32.lib gdi32.lib
if errorlevel 1 exit /b 1
echo Built %CD%\vibay.asi
