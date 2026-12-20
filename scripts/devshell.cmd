@echo off
setlocal
set "arch=x64"
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set "arch=arm64"
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set "arch=arm64"
set "vswhere=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%vswhere%" exit /b 1
rem VsDevCmd.bat itself runs vswhere.exe by name.
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
for /f "usebackq delims=" %%i in (`"%vswhere%" -latest -products * -property installationPath`) do set "vs=%%i"
if not defined vs exit /b 1
call "%vs%\Common7\Tools\VsDevCmd.bat" -no_logo -arch=%arch% -host_arch=%arch%
if errorlevel 1 exit /b 1
rem CMake must decode localized /showIncludes the same way Ninja does.
for /f "tokens=2 delims=:" %%c in ('chcp') do set "page=%%c"
if defined page chcp 65001 >nul
%*
set "result=%errorlevel%"
if defined page chcp %page% >nul
exit /b %result%
