@echo off
rem Build the PhoneKit generic native module (phonekit.asi) for viBay.
rem Run from a Visual Studio x64 Native Tools Command Prompt, or set
rem VISE_SDK_INCLUDE to the VISE sdk\include directory (contains vise.h).
setlocal
if "%VISE_SDK_INCLUDE%"=="" set VISE_SDK_INCLUDE=..\third_party\vise\include
cd /d "%~dp0"
cl /nologo /O2 /std:c++20 /EHsc /MT /DUNICODE /D_UNICODE /I"%VISE_SDK_INCLUDE%" /I. /c phonekit.cpp
if errorlevel 1 exit /b 1
link /nologo /DLL /OUT:phonekit.asi phonekit.obj user32.lib kernel32.lib
if errorlevel 1 exit /b 1
echo Built %CD%\phonekit.asi
