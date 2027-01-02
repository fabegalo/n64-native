@echo off
rem Runs a command with the pinned LLVM first on PATH, inside a Visual Studio environment that
rem supplies only the Microsoft C++ library and Windows SDK. Run scripts\bootstrap_llvm.py first.
setlocal
set "arch=x64"
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set "arch=arm64"
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set "arch=arm64"
set "llvm=%~dp0..\.local\toolchains\llvm-23.1.7-windows-%arch%\bin"
for %%i in ("%llvm%") do set "llvm=%%~fi"
rem scripts\client.py installs a missing compiler itself. Nothing falls back to another one.
if not exist "%llvm%\clang-cl.exe" echo Pinned LLVM missing. Run: python scripts\bootstrap_llvm.py 1>&2
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" exit /b 1
rem VsDevCmd.bat itself runs vswhere.exe by name.
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -property installationPath`) do set "vs=%%i"
if not defined vs exit /b 1
call "%vs%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=%arch% -host_arch=%arch%
if errorlevel 1 exit /b 1
set "PATH=%llvm%;%PATH%"
set "CC=clang-cl"
set "CXX=clang-cl"
rem CMake must decode localized /showIncludes the same way Ninja does.
for /f "tokens=2 delims=:" %%c in ('chcp') do set "page=%%c"
if defined page chcp 65001 >nul
if /i "%~1"=="cmake" goto pinned
if /i "%~1"=="ctest" goto pinned
%*
goto done
:pinned
python -B "%~dp0bootstrap_cmake.py" --run %*
:done
set "result=%errorlevel%"
if defined page chcp %page% >nul
exit /b %result%
