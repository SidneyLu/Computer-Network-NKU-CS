@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
msbuild "%~dp0Reliable.sln" /restore /p:Configuration=Release /p:Platform=x64 /m /v:m || exit /b 1
echo.
echo Sender:   %~dp0bin\sender\rdt_sender.exe
echo Receiver: %~dp0bin\receiver\rdt_receiver.exe
echo Loopback: %~dp0bin\loopback\rdt_loopback.exe
