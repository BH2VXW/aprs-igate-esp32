@echo off
REM Build and run the firmware's codec self test on the PC.
REM
REM The ax25.cpp / afsk.cpp / aprs_is.cpp / selftest.cpp sources are compiled
REM UNCHANGED -- only the Arduino API is replaced by tools/host/host_shim.h.
REM That makes this a real test of the code that runs on the radio.
setlocal
cd /d "%~dp0..\.."

set CL="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\cl.exe"

if not exist "%CL%" (
  echo MSVC cl.exe not found at %CL%
  exit /b 1
)

%CL% /nologo /EHsc /std:c++17 /O2 /DHOST_BUILD /Iinclude /Itools/host ^
  tools\host\host_main.cpp tools\host\host_shim.cpp ^
  src\ax25.cpp src\afsk.cpp src\aprs_is.cpp src\selftest.cpp ^
  /Fe:tools\host\host_selftest.exe || exit /b 1

echo.
tools\host\host_selftest.exe
