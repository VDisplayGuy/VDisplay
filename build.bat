@echo off
setlocal enabledelayedexpansion

REM === VDisplay build script ===
REM Compiles the IddCx driver DLL without WDK MSBuild integration.

cd /d "%~dp0"

REM ----------------------------------------------------------------
REM 1. Find Visual Studio (vcvars64)
REM ----------------------------------------------------------------
set "VCVARS="
set "VS_X86=C:\Program Files (x86)\Microsoft Visual Studio"
for %%v in (18 17) do (
    for %%e in (Community Professional Enterprise BuildTools) do (
        if exist "E:\Program Files\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=E:\Program Files\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
            goto :found_vs
        )
        if exist "C:\Program Files\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=C:\Program Files\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
            goto :found_vs
        )
        if exist "!VS_X86!\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" (
            set "VCVARS=!VS_X86!\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
            goto :found_vs
        )
    )
)
echo ERROR: Visual Studio not found. Install VS 2019+ with C++ workload.
exit /b 1
:found_vs

REM vcvars64.bat breaks with delayed expansion — call it in a child cmd
cmd /c "call "!VCVARS!"" >nul 2>&1
REM That won't propagate env vars. Instead, endlocal, call, re-setlocal.
endlocal & set "VCVARS=%VCVARS%"
call "%VCVARS%" >nul 2>&1
setlocal enabledelayedexpansion

REM ----------------------------------------------------------------
REM 2. Find Windows SDK
REM ----------------------------------------------------------------
set "SDK="
if exist "E:\Program Files (x86)\Windows Kits\10\Include" set "SDK=E:\Program Files (x86)\Windows Kits\10"
if "!SDK!"=="" if exist "C:\Program Files (x86)\Windows Kits\10\Include" set "SDK=C:\Program Files (x86)\Windows Kits\10"
if "!SDK!"=="" (
    echo ERROR: Windows SDK not found.
    exit /b 1
)

REM Find latest SDK version — use !SDK! to avoid (x86) breaking blocks
set "SDKVER="
for /f "delims=" %%d in ('dir /b /ad /on "!SDK!\Include" 2^>nul') do (
    if exist "!SDK!\Include\%%d\um\windows.h" set "SDKVER=%%d"
)
if "!SDKVER!"=="" (
    echo ERROR: No SDK version found in !SDK!\Include
    exit /b 1
)

REM ----------------------------------------------------------------
REM 3. Find WDK NuGet package (WDF + IddCx headers/libs)
REM ----------------------------------------------------------------
if "!WDK!"=="" (
    REM Search for WDK NuGet in user packages directories
    REM Supports both dotnet layout (lowercase/versioned subdir) and nuget.exe layout (version in folder name)
    for %%r in ("%USERPROFILE%" "E:\Windows.old\Users\washi") do (
        if "!WDK!"=="" (
            REM nuget.exe layout: packages/Microsoft.Windows.WDK.x64.VERSION/c/
            for /f "delims=" %%p in ('dir /b /ad "%%~r\.nuget\packages\Microsoft.Windows.WDK.x64.*" 2^>nul') do (
                if exist "%%~r\.nuget\packages\%%p\c\Include\wdf\umdf\2.15" set "WDK=%%~r\.nuget\packages\%%p\c"
            )
            REM dotnet layout: packages/microsoft.windows.wdk.x64/VERSION/c/
            for /f "delims=" %%v in ('dir /b /ad /on "%%~r\.nuget\packages\microsoft.windows.wdk.x64" 2^>nul') do (
                if exist "%%~r\.nuget\packages\microsoft.windows.wdk.x64\%%v\c\Include\wdf\umdf\2.15" set "WDK=%%~r\.nuget\packages\microsoft.windows.wdk.x64\%%v\c"
            )
        )
    )
)
if "!WDK!"=="" (
    echo ERROR: WDK NuGet package not found.
    echo   Install: nuget install Microsoft.Windows.WDK.x64
    echo   Or set WDK=path\to\extracted\c folder
    exit /b 1
)

echo [Build] SDK=!SDK! [!SDKVER!]
echo [Build] WDK=!WDK!

REM ----------------------------------------------------------------
REM 4. Set include/lib paths
REM ----------------------------------------------------------------
set "WDF_INC=!WDK!\Include\wdf\umdf\2.15"
set "IDDCX_INC=!WDK!\Include\!SDKVER!\um\iddcx\1.2"
set "KM_INC=!WDK!\Include\!SDKVER!\km"
set "SHARED_INC=!SDK!\Include\!SDKVER!\shared"
set "UM_INC=!SDK!\Include\!SDKVER!\um"

set "WDF_LIB=!WDK!\Lib\wdf\umdf\x64\2.15"
set "IDDCX_LIB=!WDK!\Lib\!SDKVER!\um\x64\iddcx\1.2"
set "SDK_LIB=!SDK!\Lib\!SDKVER!\um\x64"
set "WDK_LIB=!WDK!\Lib\!SDKVER!\um\x64"

REM ----------------------------------------------------------------
REM 5. Compile — use %vars% since they're set in this setlocal scope
REM ----------------------------------------------------------------
cl /nologo /W4 /O2 /EHa /std:c++17 /LD /MD ^
    /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A000000 ^
    /DUMDF_DRIVER /D_UNICODE /DUNICODE ^
    /DIDDCX_VERSION_MAJOR=1 /DIDDCX_VERSION_MINOR=2 /DIDDCX_MINIMUM_VERSION_REQUIRED=2 ^
    /I"!WDF_INC!" ^
    /I"!IDDCX_INC!" ^
    /I"!KM_INC!" ^
    /I"!SHARED_INC!" ^
    /I"!UM_INC!" ^
    Driver.cpp ^
    /Fe:VDisplay.dll ^
    /link /DLL ^
    /LIBPATH:"!WDF_LIB!" /LIBPATH:"!IDDCX_LIB!" ^
    /LIBPATH:"!SDK_LIB!" ^
    /LIBPATH:"!WDK_LIB!" ^
    WdfDriverStubUm.lib iddcxstub.lib ^
    OneCoreUAP.lib avrt.lib d3d11.lib dxgi.lib ole32.lib uuid.lib user32.lib advapi32.lib ^
    ws2_32.lib ntdllp.lib

if "!errorlevel!"=="0" (
    echo.
    echo === Build OK: VDisplay.dll ===
    del /q Driver.obj VDisplay.exp VDisplay.lib 2>nul
) else (
    echo.
    echo Build FAILED.
    exit /b 1
)

endlocal
