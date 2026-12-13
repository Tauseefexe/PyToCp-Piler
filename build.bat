@echo off
rem build.bat - builds PyToCp-Piler itself on Windows.
rem
rem Compiler selection: explicit CXX, then GCC/MinGW g++, LLVM clang++,
rem then MSVC cl.exe, then an interactive path prompt. MSVC should be run from
rem a Visual Studio Developer Command Prompt so its headers and linker are set up.
rem
rem Requirements: a C++23-capable GCC, Clang, or MSVC toolchain.
rem Usage:
rem   build.bat                     builds build\pytocppiler.exe
rem   build.bat examples\basics.py  builds, then runs PyToCp-Piler on the file
rem
rem PyToCp-Piler accepts .py files only. .mx/.max are reserved for the future
rem Max language and are rejected by this project.

setlocal EnableExtensions EnableDelayedExpansion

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
    "!COMPILER!" /Bv >nul 2>nul
    if errorlevel 1 (
        echo ERROR: MSVC was found, but its C++ environment is not initialized.
        echo Run build.bat from a Visual Studio Developer Command Prompt.
        exit /b 1
    )
) else (
    "!COMPILER!" --version >nul 2>nul
    if errorlevel 1 (
        echo ERROR: compiler "!COMPILER!" could not be executed.
        exit /b 1
    )
)

set "SRC=src\compiler\lexer.cpp src\compiler\parser.cpp src\compiler\codegen.cpp src\cli\main.cpp"
set "OPT_GNU=-O2"
set "OPT_MSVC=/O2"
if defined PYTOCPILER_QUICK (
    set "OPT_GNU=-O0"
    set "OPT_MSVC=/Od"
)
if not exist build mkdir build

if /I "!COMPILER_KIND!"=="MSVC" (
    echo ==^> Building PyToCp-Piler ^(MSVC, !OPT_MSVC!^) ...
    "!COMPILER!" /nologo /std:c++latest /EHsc /W4 !OPT_MSVC! /Iinclude %SRC% /Febuild\pytocppiler.exe
) else if /I "!COMPILER_KIND!"=="CLANGCL" (
    echo ==^> Building PyToCp-Piler ^(Clang-CL, !OPT_MSVC!^) ...
    "!COMPILER!" /nologo /std:c++latest /EHsc /W4 !OPT_MSVC! /Iinclude %SRC% /Febuild\pytocppiler.exe
) else if /I "!COMPILER_KIND!"=="GCC" (
    echo ==^> Building PyToCp-Piler ^(GCC, !OPT_GNU!^) ...
    rem MinGW-w64's libstdc++ puts std::print/std::println in libstdc++exp.
    "!COMPILER!" -std=c++23 -Wall -Wextra !OPT_GNU! -Iinclude %SRC% -o build\pytocppiler.exe -lstdc++exp
) else (
    echo ==^> Building PyToCp-Piler ^(Clang, !OPT_GNU!^) ...
    "!COMPILER!" -std=c++23 -Wall -Wextra !OPT_GNU! -Iinclude %SRC% -o build\pytocppiler.exe
)
if errorlevel 1 (
    echo Build FAILED.
    exit /b 1
)
echo Built: build\pytocppiler.exe

if "%~1"=="" (
    echo.
    echo No input file given - only PyToCp-Piler was built.
    echo Run "build.bat path\to\file.py" to transpile, compile, and run a Python file.
    echo .mx and .max inputs are intentionally reserved for the future Max language.
    exit /b 0
)
if not exist "%~1" (
    echo ERROR: input file "%~1" not found.
    exit /b 1
)
echo.
build\pytocppiler.exe run "%~1"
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
