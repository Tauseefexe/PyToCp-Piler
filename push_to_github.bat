@echo off
rem push_to_github.bat - sync this snapshot into a clone, then commit and push.
rem Run from the extracted package folder, or from the root of a Git clone.
rem The script never force-pushes and requires explicit SYNC/PUSH confirmations.

setlocal EnableExtensions EnableDelayedExpansion
set "EXPECTED_REMOTE=https://github.com/Tauseefexe/PyToCp-Piler.git"
set "DEFAULT_CLONE=%USERPROFILE%\Documents\GitHub\PyToCp-Piler"
set "COMMIT_MESSAGE=Update PyToCp-Piler with latest Python 3.15.2 work"
if not "%~2"=="" set "COMMIT_MESSAGE=%~2"

for %%S in ("%~dp0.") do set "SOURCE_ROOT=%%~fS"
if /I "%~1"=="--help" goto :usage
if not exist "%SOURCE_ROOT%\src\compiler\codegen.cpp" (
    echo ERROR: This does not look like a PyToCp-Piler source folder:
    echo   %SOURCE_ROOT%
    echo Expected src\compiler\codegen.cpp beside this batch file.
    exit /b 2
)
where git >nul 2>nul
if errorlevel 1 (
    echo ERROR: Git was not found on PATH. Install Git for Windows and retry.
    exit /b 1
)
where powershell.exe >nul 2>nul
if errorlevel 1 (
    echo ERROR: Windows PowerShell is required for safe path checks.
    exit /b 1
)
powershell.exe -NoProfile -Command "$root=[IO.Path]::GetFullPath($env:SOURCE_ROOT).TrimEnd([char]92); $rootGit=Join-Path $root '.git'; $nested=Get-ChildItem -LiteralPath $root -Force -Recurse -Filter '.git' -ErrorAction SilentlyContinue | Where-Object { $_.FullName -ine $rootGit }; if ($nested) { exit 1 }; exit 0" >nul 2>nul
if errorlevel 1 (
    echo ERROR: A nested Git clone exists inside the source folder.
    echo Remove the accidental clone folder, such as "i", then run this again.
    exit /b 2
)

rem If no target path was given and this script is already in the clone root,
rem use that clone. Otherwise ask for an existing clone path or create one.
set "TARGET_DIR="
if not "%~1"=="" (
    set "TARGET_INPUT=%~1"
    set "ABSOLUTE_PATH="
    if "!TARGET_INPUT:~1,2!"==":\" set "ABSOLUTE_PATH=1"
    if "!TARGET_INPUT:~0,2!"=="\\" set "ABSOLUTE_PATH=1"
    if not defined ABSOLUTE_PATH (
        echo ERROR: Give a full Windows path, such as C:\Users\you\Documents\GitHub\PyToCp-Piler.
        exit /b 2
    )
    for %%T in ("!TARGET_INPUT!") do set "TARGET_DIR=%%~fT"
) else (
    for /f "delims=" %%G in ('git -C "%SOURCE_ROOT%" rev-parse --show-toplevel 2^>nul') do set "SOURCE_GIT_ROOT=%%G"
    if defined SOURCE_GIT_ROOT (
        for %%G in ("!SOURCE_GIT_ROOT!") do set "SOURCE_GIT_ROOT=%%~fG"
        if /I "!SOURCE_GIT_ROOT!"=="!SOURCE_ROOT!" set "TARGET_DIR=!SOURCE_ROOT!"
    )
)

if not defined TARGET_DIR (
    echo.
    echo No Git clone was detected beside this package.
    echo Enter a FULL path to an existing clone, or just press Enter for the default:
    set /p "TARGET_INPUT=Clone folder [press Enter for default]: "
    if not defined TARGET_INPUT (
        set "TARGET_INPUT=%DEFAULT_CLONE%"
        echo Using default: !TARGET_INPUT!
    ) else (
        echo The selected folder must be outside the extracted source folder.
    )
    set "ABSOLUTE_PATH="
    if "!TARGET_INPUT:~1,2!"==":\" set "ABSOLUTE_PATH=1"
    if "!TARGET_INPUT:~0,2!"=="\\" set "ABSOLUTE_PATH=1"
    if not defined ABSOLUTE_PATH (
        echo ERROR: That is not a full path. Press Enter for the default, or enter a full path.
        exit /b 2
    )
    for %%T in ("!TARGET_INPUT!") do set "TARGET_DIR=%%~fT"
)

rem Never clone/copy into the package folder or one of its parents/children.
if /I not "!SOURCE_ROOT!"=="!TARGET_DIR!" (
    where powershell.exe >nul 2>nul
    if errorlevel 1 (
        echo ERROR: PowerShell is required for a safety check on the selected path.
        exit /b 2
    )
    powershell.exe -NoProfile -Command "$s=[IO.Path]::GetFullPath($env:SOURCE_ROOT).TrimEnd([char]92); $t=[IO.Path]::GetFullPath($env:TARGET_DIR).TrimEnd([char]92); if ($t.StartsWith($s+'\',[System.StringComparison]::OrdinalIgnoreCase) -or $s.StartsWith($t+'\',[System.StringComparison]::OrdinalIgnoreCase)) { exit 1 }; exit 0" >nul 2>nul
    if errorlevel 1 (
        echo ERROR: The clone folder must be outside the extracted source folder.
        echo Press Enter for the default folder shown above, or enter a different full path.
        exit /b 2
    )
)

rem Resolve the selected folder to the root of an existing clone.
set "GIT_ROOT="
for /f "delims=" %%G in ('git -C "%TARGET_DIR%" rev-parse --show-toplevel 2^>nul') do set "GIT_ROOT=%%G"
if not defined GIT_ROOT (
    echo No Git repository found at:
    echo   %TARGET_DIR%
    echo Cloning %EXPECTED_REMOTE% into that folder...
    for %%P in ("%TARGET_DIR%\..") do set "TARGET_PARENT=%%~fP"
    if not exist "!TARGET_PARENT!" (
        mkdir "!TARGET_PARENT!"
        if errorlevel 1 (
            echo ERROR: Could not create the parent folder for the clone.
            exit /b 1
        )
    )
    git clone "%EXPECTED_REMOTE%" "%TARGET_DIR%"
    if errorlevel 1 (
        echo ERROR: Clone failed. Check the path, network, and GitHub access.
        echo Existing non-empty folders are not deleted by this script.
        exit /b 1
    )
    for /f "delims=" %%G in ('git -C "%TARGET_DIR%" rev-parse --show-toplevel 2^>nul') do set "GIT_ROOT=%%G"
)
if not defined GIT_ROOT (
    echo ERROR: Could not resolve the cloned repository root.
    exit /b 1
)
for %%G in ("!GIT_ROOT!") do set "GIT_ROOT=%%~fG"
for %%T in ("%TARGET_DIR%") do set "TARGET_DIR=%%~fT"
if /I not "!GIT_ROOT!"=="!TARGET_DIR!" (
    echo ERROR: The selected folder is inside a Git repository, not its root.
    echo Git root: !GIT_ROOT!
    exit /b 2
)

set "COPY_NEEDED=1"
if /I "!SOURCE_ROOT!"=="!GIT_ROOT!" set "COPY_NEEDED=0"
if "!COPY_NEEDED!"=="1" (
    rem Refuse to overlay a dirty clone: preserve the user's local work first.
    set "DIRTY="
    for /f "delims=" %%S in ('git -C "!GIT_ROOT!" status --porcelain 2^>nul') do set "DIRTY=1"
    if defined DIRTY (
        echo ERROR: The selected clone has local changes.
        echo Commit, stash, or back them up before syncing this snapshot.
        git -C "!GIT_ROOT!" status --short
        exit /b 2
    )
)

set "BRANCH="
for /f "delims=" %%B in ('git -C "!GIT_ROOT!" branch --show-current 2^>nul') do set "BRANCH=%%B"
if not defined BRANCH (
    echo ERROR: The clone is in a detached-HEAD state. Check out the intended branch first.
    exit /b 2
)

set "REMOTE="
for /f "delims=" %%R in ('git -C "!GIT_ROOT!" remote get-url origin 2^>nul') do set "REMOTE=%%R"
if not defined REMOTE (
    echo No "origin" remote is configured.
    set /p "ADD_ORIGIN=Type ADD to use %EXPECTED_REMOTE% as origin, or press Enter to cancel: "
    if /I not "!ADD_ORIGIN!"=="ADD" (
        echo Cancelled without changing Git remotes.
        exit /b 1
    )
    git -C "!GIT_ROOT!" remote add origin "%EXPECTED_REMOTE%"
    if errorlevel 1 (
        echo ERROR: Could not add the origin remote.
        exit /b 1
    )
    set "REMOTE=%EXPECTED_REMOTE%"
)

echo.
echo Source snapshot: !SOURCE_ROOT!
echo Git repository:  !GIT_ROOT!
echo Branch:          !BRANCH!
echo Origin:          !REMOTE!
echo Expected:        %EXPECTED_REMOTE%
echo.
echo !REMOTE!| findstr /i /c:"github.com/Tauseefexe/PyToCp-Piler" /c:"github.com:Tauseefexe/PyToCp-Piler" >nul
if errorlevel 1 (
    echo WARNING: The configured origin does not match the expected repository.
    set /p "REMOTE_CONFIRM=Type REMOTE to continue with this origin, or press Enter to cancel: "
    if /I not "!REMOTE_CONFIRM!"=="REMOTE" (
        echo Cancelled. No files were synced, committed, or pushed.
        exit /b 1
    )
)
if "!COPY_NEEDED!"=="1" (
    echo This will copy the current source snapshot over the clone.
    echo Known obsolete paths from the prior layout will also be removed.
) else (
    echo The batch file is already in the clone root; it will stage the current working tree.
)
set /p "SYNC_CONFIRM=Type SYNC to continue, or press Enter to cancel: "
if /I not "!SYNC_CONFIRM!"=="SYNC" (
    echo Cancelled. No files were synced, committed, or pushed.
    exit /b 1
)

if "!COPY_NEEDED!"=="1" (
    echo Copying source files into the clone. Git history is not copied.
    robocopy "!SOURCE_ROOT!" "!GIT_ROOT!" /E /COPY:DAT /DCOPY:DAT /R:1 /W:1 ^
        /XD ".git" "!SOURCE_ROOT!\build" "!SOURCE_ROOT!\scratch" "!SOURCE_ROOT!\__pycache__" "!SOURCE_ROOT!\node_modules" "!SOURCE_ROOT!\.venv" "!SOURCE_ROOT!\docs\_site" ^
        /XF ".git" "*.zip" "*.exe" "*.o" "*.obj" "*.pdb" "*.dll" "*.so" "*.a" "*.pyc" "*.generated.cpp" "*.log" "*.out" "!SOURCE_ROOT!\examples\global_nonlocal" "!SOURCE_ROOT!\benchmark\bench"
    set "ROBOCOPY_CODE=!errorlevel!"
    if !ROBOCOPY_CODE! GEQ 8 (
        echo ERROR: Robocopy failed with exit code !ROBOCOPY_CODE!.
        exit /b 1
    )
)

rem Remove only known obsolete paths from the previous source layout.
for %%F in (
    "examples\demo.max"
    "examples\demo.mx"
    "include\ast.hpp"
    "include\codegen.hpp"
    "include\diagnostics.hpp"
    "include\lexer.hpp"
    "include\parser.hpp"
    "include\token.hpp"
    "maxtranspiler.zip"
    "src\codegen.cpp"
    "src\lexer.cpp"
    "src\main.cpp"
    "src\parser.cpp"
) do if exist "!GIT_ROOT!\%%~F" (
    echo Removing obsolete file: %%~F
    del /q "!GIT_ROOT!\%%~F"
    if errorlevel 1 (
        echo ERROR: Could not remove %%~F
        exit /b 1
    )
)

rem These are local archives/generated executables, not source files.
if exist "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload.zip" del /q "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload.zip"
if exist "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload-v2.zip" del /q "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload-v2.zip"
if exist "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload-v3.zip" del /q "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload-v3.zip"
if exist "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload-v4.zip" del /q "!GIT_ROOT!\PyToCp-Piler-GitHub-Upload-v4.zip"
if exist "!GIT_ROOT!\PyToCp-Piler.zip" del /q "!GIT_ROOT!\PyToCp-Piler.zip"
if exist "!GIT_ROOT!\examples\global_nonlocal" del /q "!GIT_ROOT!\examples\global_nonlocal"
if exist "!GIT_ROOT!\benchmark\bench" del /q "!GIT_ROOT!\benchmark\bench"

echo.
echo Current changes:
git -C "!GIT_ROOT!" status --short
echo.
echo Staging non-ignored changes...
git -C "!GIT_ROOT!" add -A
if errorlevel 1 (
    echo ERROR: git add failed.
    exit /b 1
)
git -C "!GIT_ROOT!" diff --cached --quiet
if errorlevel 2 (
    echo ERROR: Could not inspect the staged diff.
    exit /b 1
)
if not errorlevel 1 (
    echo No staged changes to commit.
    exit /b 0
)

echo.
echo Staged summary:
git -C "!GIT_ROOT!" diff --cached --stat
echo.
echo Review every staged change with: git -C "!GIT_ROOT!" diff --cached
echo The script will not force-push.
set /p "PUSH_CONFIRM=Type PUSH to commit and push to !REMOTE! on branch !BRANCH!: "
if /I not "!PUSH_CONFIRM!"=="PUSH" (
    echo Cancelled after staging. Nothing was committed or pushed.
    exit /b 1
)

git -C "!GIT_ROOT!" commit -m "!COMMIT_MESSAGE!"
if errorlevel 1 (
    echo ERROR: Commit failed. Check Git user.name/user.email and review the staged diff.
    exit /b 1
)
git -C "!GIT_ROOT!" push -u origin HEAD
if errorlevel 1 (
    echo ERROR: Push failed. The local commit is preserved; resolve authentication or
    echo remote-branch conflicts, then run "git -C !GIT_ROOT! push -u origin !BRANCH!".
    exit /b 1
)
echo.
echo Update pushed successfully to !REMOTE!.
exit /b 0

:usage
echo Usage:
echo   push_to_github.bat [absolute-path-to-clone] ["commit message"]
echo.
echo Run from the extracted PyToCp-Piler project folder. If no clone path is
echo provided, enter an existing clone path or press Enter to create one under:
echo   %DEFAULT_CLONE%
echo.
echo Requires Git for Windows and GitHub authentication configured on this PC.
exit /b 0
