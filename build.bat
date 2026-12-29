@echo off
rem NewEngine one-click build. Double-click this file, or run: build.bat
rem Builds ONLY the game, with 4 parallel compilers max.
rem (Plain "cmake --build build -j" = unlimited compilers = out of memory.)
setlocal
cd /d "%~dp0"

if not exist "build\CMakeCache.txt" (
    echo Configuring...
    cmake -S . -B build -G "MinGW Makefiles"
    if errorlevel 1 goto :fail
)

echo Building NewEngine with -j4...
cmake --build build -j4 --target NewEngine
if errorlevel 1 goto :fail

echo.
echo BUILD OK: %CD%\build\NewEngine.exe
echo Run it from your CoD4 game folder so it finds zone\english\lobby_assets.ff
echo Then paste me any errors and the "character:" log line.
pause
exit /b 0

:fail
echo.
echo BUILD FAILED. Copy the FIRST error lines above and paste them to Muse.
pause
exit /b 1
