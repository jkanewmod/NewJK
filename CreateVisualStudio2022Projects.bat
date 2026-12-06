@REM Create OpenJK projects for Visual Studio 2022 using CMake
@echo off
for %%X in (cmake.exe) do (set FOUND=%%~$PATH:X)
if not defined FOUND (
	echo CMake was not found on your system. Please make sure you have installed CMake
	echo from http://www.cmake.org/ and cmake.exe is installed to your system's PATH
	echo environment variable.
	echo.
	pause
	exit /b 1
) else (
	echo Found CMake!
)
set FOUND=
for %%X in (nasm.exe) do (set FOUND=%%~$PATH:X)
if not defined FOUND (
	echo NASM was not found: JPEG loading will use the slower C code. Install it from
	echo https://www.nasm.us/ and add it to PATH, or pass -D CMAKE_ASM_NASM_COMPILER=...
	echo.
)
if not exist build\nul (mkdir build)
pushd build
cmake -G "Visual Studio 17 2022" -A Win32 -D CMAKE_INSTALL_PREFIX=../install ..
popd
pause