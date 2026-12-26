@echo off
rem quickbuild.bat - wrapper for build.bat using -O0 for a faster developer build.
rem The resulting PyToCp-Piler executable runs slower than the normal -O3 native build;
rem use this only while editing the compiler itself, not for everyday use or benchmarks.
rem Compiler discovery and manual-path prompting are identical to build.bat.

setlocal
set "PYTOCPILER_QUICK=1"
call "%~dp0build.bat" %*
exit /b %errorlevel%
