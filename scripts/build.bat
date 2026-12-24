@echo off
setlocal
set "ROOT=%~dp0.."
if "%LC_OUT%"=="" set "LC_OUT=build"
pushd "%ROOT%"
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build-incremental.ps1 || (popd & exit /b 1)
"%LC_OUT%\LightConvert-tests.exe" || (popd & exit /b 1)
popd
echo BUILD_OK
