@echo off
rem build.bat - builds PyToCp-Piler itself on Windows.
rem
rem Compiler selection: explicit CXX, then GCC/MinGW g++, LLVM clang++,
rem then MSVC cl.exe, then an interactive path prompt. MSVC should be run from
rem a Visual Studio Developer Command Prompt so its headers and linker are set up.
rem
rem Requirements: a C++23-capable GCC, Clang, or MSVC toolchain.
rem Usage:
rem   build.bat                            maximum local-speed build
rem   build.bat --portable                  architecture-neutral optimized build
rem   build.bat examples\basics.py         builds, then runs on the file
rem   build.bat --portable examples\basics.py  portable build, then run on the file
rem
rem PyToCp-Piler accepts .py files only. .mx/.max are reserved for the future
rem Max language and are rejected by this project.

setlocal EnableExtensions EnableDelayedExpansion

set "INPUT_FILE=%~1"
set "PORTABLE_BUILD="
if /I "%~1"=="--portable" (
    set "PORTABLE_BUILD=1"
    set "INPUT_FILE=%~2"
)

set "COMPILER="
set "COMPILER_KIND="
if defined CXX (
    set "COMPILER=%CXX%"
    call :classify_compiler
    if not defined COMPILER_KIND (
        echo WARNING: CXX did not identify as GCC, Clang, or MSVC; searching PATH.
        set "COMPILER="
    )
)

if not defined COMPILER (
    where g++ >nul 2>nul
    if not errorlevel 1 (
        set "COMPILER=g++"
        set "COMPILER_KIND=GCC"
    )
)
if not defined COMPILER (
    where clang++ >nul 2>nul
    if not errorlevel 1 (
        set "COMPILER=clang++"
        set "COMPILER_KIND=CLANG"
    )
)
if not defined COMPILER (
    where clang-cl.exe >nul 2>nul
    if not errorlevel 1 (
        set "COMPILER=clang-cl.exe"
        set "COMPILER_KIND=CLANGCL"
    )
)
if not defined COMPILER (
    where cl.exe >nul 2>nul
    if not errorlevel 1 (
        set "COMPILER=cl.exe"
        set "COMPILER_KIND=MSVC"
    )
)

if not defined COMPILER (
    echo No GCC, Clang, or MSVC compiler was found on PATH.
    set /p "COMPILER=Enter the full path to a C++23 compiler (blank cancels): "
    if not defined COMPILER (
        echo Cancelled: no compiler selected.
        exit /b 1
    )
    call :classify_compiler
)
if not defined COMPILER_KIND (
    echo ERROR: could not identify "!COMPILER!" as GCC, Clang, or MSVC.
    echo For MSVC, run this script from a Visual Studio Developer Command Prompt.
    exit /b 1
)

echo Selected !COMPILER_KIND! compiler: !COMPILER!
if /I "!COMPILER_KIND!"=="MSVC" (
    set "MSVC_PROBE=%TEMP%\pytocppiler-msvc-probe-%RANDOM%"
    >"!MSVC_PROBE!.cpp" echo int pytocppiler_msvc_probe;
    "!COMPILER!" /nologo /std:c++latest /c /TP "!MSVC_PROBE!.cpp" /Fo"!MSVC_PROBE!.obj"
    if errorlevel 1 (
        del /q "!MSVC_PROBE!.cpp" "!MSVC_PROBE!.obj" >nul 2>nul
        echo ERROR: MSVC was found, but its C++ environment is not initialized.
        echo Run build.bat from a Visual Studio Developer Command Prompt.
        exit /b 1
    )
    del /q "!MSVC_PROBE!.cpp" "!MSVC_PROBE!.obj" >nul 2>nul
) else (
    "!COMPILER!" --version >nul 2>nul
    if errorlevel 1 (
        echo ERROR: compiler "!COMPILER!" could not be executed.
        exit /b 1
    )
)

set "SRC=src\compiler\lexer.cpp src\compiler\parser.cpp src\compiler\codegen.cpp src\cli\main.cpp"
rem Default is maximum sane local-speed build; native ISA binaries are not portable.
set "OPT_GCC=-O3 -march=native -mtune=native -flto -funroll-loops"
set "OPT_CLANG=-O3 -march=native -mtune=native -funroll-loops"
set "OPT_CLANGCL=/O2 /clang:-O3 /clang:-march=native /clang:-funroll-loops"
set "OPT_MSVC=/O2 /GL /Gy /Gw"
set "LINK_MSVC=/link /LTCG /OPT:REF"
set "BUILD_PROFILE=native local-only"
if defined PORTABLE_BUILD (
    set "OPT_GCC=-O2 -flto"
    set "OPT_CLANG=-O2"
    set "OPT_CLANGCL=/O2"
    set "OPT_MSVC=/O2 /GL /Gy /Gw"
    set "BUILD_PROFILE=portable"
)
if defined PYTOCPILER_QUICK (
    set "OPT_GCC=-O0"
    set "OPT_CLANG=-O0"
    set "OPT_CLANGCL=/Od"
    set "OPT_MSVC=/Od"
    set "LINK_MSVC="
    set "BUILD_PROFILE=quick"
)
if not exist build mkdir build

echo Build profile: !BUILD_PROFILE!
if /I "!COMPILER_KIND!"=="MSVC" (
    echo ==^> Building PyToCp-Piler ^(MSVC, !OPT_MSVC!^) ...
    "!COMPILER!" /nologo /std:c++latest /EHsc /W4 !OPT_MSVC! /Iinclude %SRC% /Febuild\pytocppiler.exe !LINK_MSVC!
) else if /I "!COMPILER_KIND!"=="CLANGCL" (
    echo ==^> Building PyToCp-Piler ^(Clang-CL, !OPT_CLANGCL!^) ...
    "!COMPILER!" /nologo /std:c++latest /EHsc /W4 !OPT_CLANGCL! /Iinclude %SRC% /Febuild\pytocppiler.exe
) else if /I "!COMPILER_KIND!"=="GCC" (
    echo ==^> Building PyToCp-Piler ^(GCC, !OPT_GCC!^) ...
    rem MinGW-w64's libstdc++ puts std::print/std::println in libstdc++exp.
    "!COMPILER!" -std=c++23 -Wall -Wextra !OPT_GCC! -Iinclude %SRC% -o build\pytocppiler.exe -lstdc++exp
) else (
    echo ==^> Building PyToCp-Piler ^(Clang, !OPT_CLANG!^) ...
    "!COMPILER!" -std=c++23 -Wall -Wextra !OPT_CLANG! -Iinclude %SRC% -o build\pytocppiler.exe
)
if errorlevel 1 (
    echo Build FAILED.
    exit /b 1
)
echo Built: build\pytocppiler.exe

if not defined INPUT_FILE (
    echo.
    echo No input file given - only PyToCp-Piler was built.
    echo Run "build.bat path\to\file.py" to transpile, compile, and run a Python file.
    echo Run "build.bat --portable" for an architecture-neutral compiler build.
    echo .mx and .max inputs are intentionally reserved for the future Max language.
    exit /b 0
)
if not exist "!INPUT_FILE!" (
    echo ERROR: input file "!INPUT_FILE!" not found.
    exit /b 1
)
echo.
build\pytocppiler.exe run "!INPUT_FILE!"
exit /b %errorlevel%

:classify_compiler
set "COMPILER_KIND="
for %%I in ("!COMPILER!") do set "COMPILER_NAME=%%~nxI"
if /I "!COMPILER_NAME!"=="cl" set "COMPILER_KIND=MSVC"
if /I "!COMPILER_NAME!"=="cl.exe" set "COMPILER_KIND=MSVC"
if /I "!COMPILER_NAME!"=="clang-cl" set "COMPILER_KIND=CLANGCL"
if /I "!COMPILER_NAME!"=="clang-cl.exe" set "COMPILER_KIND=CLANGCL"
if /I "!COMPILER_NAME!"=="g++" set "COMPILER_KIND=GCC"
if /I "!COMPILER_NAME!"=="g++.exe" set "COMPILER_KIND=GCC"
if /I "!COMPILER_NAME!"=="clang++" set "COMPILER_KIND=CLANG"
if /I "!COMPILER_NAME!"=="clang++.exe" set "COMPILER_KIND=CLANG"
if defined COMPILER_KIND exit /b 0
"!COMPILER!" --version 2>&1 | findstr /i /c:"clang" >nul
if not errorlevel 1 set "COMPILER_KIND=CLANG"
if defined COMPILER_KIND exit /b 0
"!COMPILER!" --version 2>&1 | findstr /i /c:"gcc" /c:"g++" /c:"gnu" >nul
if not errorlevel 1 set "COMPILER_KIND=GCC"
if defined COMPILER_KIND exit /b 0
"!COMPILER!" /Bv 2>&1 | findstr /i /c:"microsoft" /c:"optimizing compiler" >nul
if not errorlevel 1 set "COMPILER_KIND=MSVC"
exit /b 0
