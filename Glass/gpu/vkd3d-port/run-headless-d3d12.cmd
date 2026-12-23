@echo off
setlocal EnableExtensions

rem Headless, fail-closed J414s Vulkan -> vkd3d-proton execution ladder.
rem Every executable and DLL is resolved from this bundle.  No registry writes,
rem display surface, AppleDisplay dependency, or presentation are involved.

set "ROOT=%~dp0"
if exist "%ROOT%bin\d3dprobe-arm64.exe" (
    set "ARCH=arm64"
) else if exist "%ROOT%bin\d3dprobe-x64.exe" (
    set "ARCH=x64"
) else (
    echo J414S_D3D12_SMOKE_FAIL stage=preflight reason=missing-probes
    exit /b 2
)

if not defined NTASI_GPU_EVIDENCE_DIR set "NTASI_GPU_EVIDENCE_DIR=%TEMP%\j414s-gpu-evidence"
if not exist "%NTASI_GPU_EVIDENCE_DIR%" mkdir "%NTASI_GPU_EVIDENCE_DIR%"
if not exist "%NTASI_GPU_EVIDENCE_DIR%" (
    echo J414S_D3D12_SMOKE_FAIL stage=preflight reason=evidence-directory
    exit /b 2
)

set "VK_DRIVER_FILES=%ROOT%icd\asahi_icd.json"
set "VK_LOADER_DEBUG=error,warn"
set "VKD3D_DEBUG=warn"
set "VKD3D_SHADER_DEBUG=warn"

call :run icd "%ROOT%bin\icdprobe-%ARCH%.exe" "%ROOT%bin\vulkan_asahi.dll"
if errorlevel 1 exit /b %errorlevel%
call :run vulkan "%ROOT%bin\vkprobe-%ARCH%.exe"
if errorlevel 1 exit /b %errorlevel%
call :run d3d12-device "%ROOT%bin\d3dprobe-%ARCH%.exe" --d3d12-only
if errorlevel 1 exit /b %errorlevel%
call :run d3d12-compute "%ROOT%bin\d3dcompute-%ARCH%.exe" "%ROOT%shaders\01_cs_buffer_add.dxil"
if errorlevel 1 exit /b %errorlevel%

echo J414S_D3D12_SMOKE_PASS arch=%ARCH%
exit /b 0

:run
set "STAGE=%~1"
echo J414S_D3D12_SMOKE_BEGIN stage=%STAGE% arch=%ARCH%
if "%~3"=="" (
    "%~2" >"%NTASI_GPU_EVIDENCE_DIR%\%STAGE%.log" 2>&1
) else (
    "%~2" "%~3" >"%NTASI_GPU_EVIDENCE_DIR%\%STAGE%.log" 2>&1
)
set "RC=%errorlevel%"
type "%NTASI_GPU_EVIDENCE_DIR%\%STAGE%.log"
if not "%RC%"=="0" (
    echo J414S_D3D12_SMOKE_FAIL stage=%STAGE% rc=%RC%
    exit /b %RC%
)
echo J414S_D3D12_SMOKE_OK stage=%STAGE%
exit /b 0
