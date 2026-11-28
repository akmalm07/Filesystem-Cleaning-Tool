@echo off
setlocal

echo 1. Visual Studio 2022
echo 2. GNU Make
echo 3. Visual Studio 2026
choice /C 123 /N /M "Select a generator: "
set "selection=%errorlevel%"
set "generator="
if "%selection%"=="1" set "generator=vs2022"
if "%selection%"=="2" set "generator=gmake"
if "%selection%"=="3" set "generator=vs2026"
if not defined generator exit /b 1

pushd "%~dp0.." || exit /b 1
call premake5 %generator%
set "result=%errorlevel%"
popd
exit /b %result%
