@echo off
echo Compiling for Windows...

:: 检查是否有 g++ (MinGW)
where g++ >nul 2>nul
if %ERRORLEVEL% EQU 0 (
    echo Found g++, compiling with MinGW...
    g++ -std=c++17 -O2 -Wall -I. sender.cpp -o sender.exe -lws2_32 -pthread
    if %ERRORLEVEL% NEQ 0 ( echo Compilation of sender failed! && exit /b 1 )
    g++ -std=c++17 -O2 -Wall -I. receiver.cpp -o receiver.exe -lws2_32 -pthread
    if %ERRORLEVEL% NEQ 0 ( echo Compilation of receiver failed! && exit /b 1 )
    echo Done!
    exit /b 0
)

:: 检查是否有 cl (MSVC)
where cl >nul 2>nul
if %ERRORLEVEL% EQU 0 (
    echo Found cl, compiling with MSVC...
    cl /EHsc /O2 /I. sender.cpp /Fe:sender.exe ws2_32.lib
    cl /EHsc /O2 /I. receiver.cpp /Fe:receiver.exe ws2_32.lib
    echo Done!
    exit /b 0
)

echo Error: No C++ compiler (g++ or cl) found in PATH.
echo Please install MinGW or Visual Studio C++ Build Tools.
pause
