@echo off
rem SPDX-License-Identifier: MIT
rem Build the AppleMcaAudio catalog from the already-embed-signed .sys.
setlocal
set STAGE=%~dp0
pushd "%STAGE%package" || exit /b 1
"%STAGE%makecat\makecat.exe" -v AppleMcaAudio.cdf
if errorlevel 1 ( popd & exit /b 1 )
popd
exit /b 0
