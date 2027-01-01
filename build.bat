@echo off
setlocal enabledelayedexpansion

echo ===================================================
echo   Building Zero (Portable Standalone)
echo ===================================================

:: Check if cl.exe is already in PATH (e.g. GitHub Actions or Developer Command Prompt)
where cl.exe >nul 2>&1
if %errorlevel% equ 0 (
    echo [1/3] MSVC environment already configured in PATH.
    goto :compile_prep
)

:: Otherwise, locate vcvars64.bat dynamically using vswhere or standard locations
set "VS_VCVARS="
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" (
    for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" (
            set "VS_VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
)

if "!VS_VCVARS!"=="" (
    for %%e in (Community Professional Enterprise BuildTools) do (
        if exist "C:\Program Files\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvars64.bat" (
            set "VS_VCVARS=C:\Program Files\Microsoft Visual Studio\2022\%%e\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
)

if "!VS_VCVARS!"=="" (
    if exist "E:\Dev\w64devkit\bin\g++.exe" set "PATH=E:\Dev\w64devkit\bin;!PATH!"
    where g++.exe >nul 2>&1
    if !errorlevel! equ 0 (
        echo [1/3] GCC / MinGW environment detected in PATH.
        goto :compile_gcc
    )
    echo [ERROR] Could not find vcvars64.bat or g++.exe. Please run from Developer Command Prompt or install BuildTools.
    exit /b 1
)

echo [1/3] Initializing Visual Studio Build Environment (x64)...
call "!VS_VCVARS!" >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Failed to initialize MSVC environment.
    exit /b 1
)

:compile_prep

if not exist "bin" mkdir "bin"
if not exist "build" mkdir "build"
if exist "bin\Zero.exe" (
    del /f /q "bin\Zero.old" >nul 2>&1
    ren "bin\Zero.exe" "Zero.old" >nul 2>&1
)

echo [2/3] Compiling Application Resources and Manifest...
cd src
rc.exe /nologo /fo "..\build\app.res" app.rc
if errorlevel 1 (
    echo [ERROR] Resource compilation failed.
    cd ..
    exit /b 1
)
cd ..

echo [3/3] Compiling and Linking C++ Sources (Optimized /MT Standalone)...
set "CXX_STD=/std:c++23"
set "PROBE_CPP=%TEMP%\zero_cxx23_probe.cpp"
echo int main(){return 0;} > "!PROBE_CPP!"
cl.exe /nologo /Zs /std:c++23 "!PROBE_CPP!" 2>&1 | findstr /c:"D9002" >nul
if not errorlevel 1 (
    set "CXX_STD=/std:c++23preview"
    cl.exe /nologo /Zs /std:c++23preview "!PROBE_CPP!" 2>&1 | findstr /c:"D9002" >nul
    if not errorlevel 1 (
        set "CXX_STD=/std:c++latest"
    )
)
del /f /q "!PROBE_CPP!" >nul 2>&1
echo [Info] Using MSVC standard flag: !CXX_STD!
cl.exe /nologo /O2 /W3 /MT !CXX_STD! /EHsc /utf-8 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /GS /guard:cf /Gy ^
    /Fo"build\\" ^
    /Fe"bin\Zero.exe" ^
    src\main.cpp src\app_manager.cpp src\cleaner.cpp src\ui_leftovers_dlg.cpp src\ui_scan_dlg.cpp src\process_manager.cpp src\updater.cpp ^
    build\app.res ^
    /link /SUBSYSTEM:WINDOWS /MACHINE:X64 ^
    /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /OPT:REF /OPT:ICF /GUARD:CF ^
    user32.lib gdi32.lib gdiplus.lib comctl32.lib comdlg32.lib shell32.lib shlwapi.lib advapi32.lib ole32.lib dwmapi.lib uxtheme.lib psapi.lib version.lib iphlpapi.lib wininet.lib bcrypt.lib

if errorlevel 1 (
    echo [ERROR] Compilation failed.
    exit /b 1
)

goto :post_build

:compile_gcc
if not exist "bin" mkdir "bin"
if not exist "build" mkdir "build"
if exist "bin\Zero.exe" (
    del /f /q "bin\Zero.old" >nul 2>&1
    ren "bin\Zero.exe" "Zero.old" >nul 2>&1
)

echo [2/3] Compiling Application Resources with windres...
windres.exe -I src -i src/app.rc -o build/app.res.o -O coff
if errorlevel 1 (
    echo [ERROR] Resource compilation failed.
    exit /b 1
)

echo [3/3] Compiling and Linking C++ Sources with GCC (Optimized / Static Standalone)...
g++.exe -std=c++23 -O2 -mwindows -municode -static -ffunction-sections -fdata-sections -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -D_FORTIFY_SOURCE=2 ^
    -o "bin\Zero.exe" ^
    src\main.cpp src\app_manager.cpp src\cleaner.cpp src\ui_leftovers_dlg.cpp src\ui_scan_dlg.cpp src\process_manager.cpp src\updater.cpp ^
    build\app.res.o ^
    -Wl,--dynamicbase -Wl,--high-entropy-va -Wl,--nxcompat -Wl,--gc-sections -s ^
    -lcomctl32 -lcomdlg32 -lshell32 -lshlwapi -ladvapi32 -lole32 -ldwmapi -luxtheme -lgdiplus -lpsapi -lversion -liphlpapi -lwininet -lbcrypt -lws2_32 -loleaut32 -luuid -lgdi32 -luser32

if errorlevel 1 (
    echo [ERROR] Compilation failed.
    exit /b 1
)

:post_build
if exist "bin\Zero.old" del /f /q "bin\Zero.old" >nul 2>&1

:: Optional Authenticode signing (requires SIGN_CERT_PATH and SIGN_CERT_PASSWORD env vars)
if defined SIGN_CERT_PATH if defined SIGN_CERT_PASSWORD (
    where signtool.exe >nul 2>&1
    if !errorlevel! equ 0 (
        echo [Sign] Signing bin\Zero.exe with Authenticode certificate...
        signtool.exe sign /f "%SIGN_CERT_PATH%" /p "%SIGN_CERT_PASSWORD%" /fd sha256 /tr http://timestamp.digicert.com /td sha256 "bin\Zero.exe"
        if errorlevel 1 (
            echo [ERROR] Code signing failed.
            exit /b 1
        )
    ) else (
        echo [WARN] SIGN_CERT_PATH is set, but signtool.exe was not found in PATH. Skipping signing.
    )
)

echo.
echo ===================================================
echo   BUILD SUCCESSFUL!
echo   Executable generated at: bin\Zero.exe
echo ===================================================
dir "bin\Zero.exe"

exit /b 0
