@echo off
setlocal

set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" exit /b 1

call "%VCVARS%" >nul
if errorlevel 1 exit /b 1

set "QT_DIR=C:\Qt\6.12.1\msvc2022_64"
set "CMAKE=C:\Qt\Tools\CMake_64\bin\cmake.exe"
set "NINJA=C:\Qt\Tools\Ninja\ninja.exe"
set "WINDEPLOYQT=%QT_DIR%\bin\windeployqt.exe"

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
set "BUILD_DIR=%ROOT%\build"
set "DIST_DIR=%ROOT%\dist"
set "LIMESUITE_DIR=%ROOT%\third_party\LimeSuite"
set "LIMESUITE_PATCH=%ROOT%\patches\limesuite-ftd3xxwu.patch"

if not exist "%LIMESUITE_DIR%\CMakeLists.txt" (
    echo Cloning LimeSuite v23.11.0...
    git clone --depth 1 --branch v23.11.0 https://github.com/myriadrf/LimeSuite.git "%LIMESUITE_DIR%"
    if errorlevel 1 exit /b 1
    if exist "%LIMESUITE_PATCH%" (
        echo Applying WinUSB D3XX patch to LimeSuite...
        git -C "%LIMESUITE_DIR%" apply "%LIMESUITE_PATCH%"
        if errorlevel 1 exit /b 1
    )
)

"%CMAKE%" -S "%ROOT%" -B "%BUILD_DIR%" -G Ninja ^
    -DCMAKE_MAKE_PROGRAM="%NINJA%" ^
    -DCMAKE_BUILD_TYPE=Release ^
    -DCMAKE_PREFIX_PATH="%QT_DIR%"
if errorlevel 1 exit /b 1

"%CMAKE%" --build "%BUILD_DIR%" --target LimeTV900 --parallel
if errorlevel 1 exit /b 1

if not exist "%DIST_DIR%" mkdir "%DIST_DIR%"
copy /Y "%BUILD_DIR%\LimeTV900.exe" "%DIST_DIR%\LimeTV900.exe" >nul
copy /Y "%BUILD_DIR%\FTD3XXWU.dll" "%DIST_DIR%\FTD3XXWU.dll" >nul

"%WINDEPLOYQT%" --release --no-translations --no-opengl-sw --no-system-d3d-compiler --dir "%DIST_DIR%" "%DIST_DIR%\LimeTV900.exe"
if errorlevel 1 exit /b 1

echo.
echo === Build ^& Standalone Deployment Succeeded ===
echo Standalone folder: %DIST_DIR%
dir /B "%DIST_DIR%"
endlocal
