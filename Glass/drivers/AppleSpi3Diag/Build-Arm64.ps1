# SPDX-License-Identifier: MIT
param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Debug",
    [string]$ArtifactDirectory = (Join-Path $PSScriptRoot "artifacts")
)

$ErrorActionPreference = "Stop"
$project = Join-Path $PSScriptRoot "AppleSpi3Diag.vcxproj"

if (-not (Get-Command msbuild.exe -ErrorAction SilentlyContinue)) {
    throw "msbuild.exe was not found. Run this from a Visual Studio Developer Command Prompt with the Windows 11 WDK installed."
}

& msbuild.exe $project "/t:Clean;Build" /m `
    /p:Configuration=$Configuration `
    /p:Platform=ARM64 `
    /p:SignMode=TestSign
if ($LASTEXITCODE -ne 0) {
    throw "ARM64 driver build failed with exit code $LASTEXITCODE"
}

$outputs = Get-ChildItem -Path $PSScriptRoot -Recurse -File |
    Where-Object {
        $_.FullName -notlike "$ArtifactDirectory*" -and
        $_.BaseName -eq "AppleSpi3Diag" -and
        $_.Extension -in ".sys", ".inf", ".cat", ".cer"
    } |
    Sort-Object LastWriteTime -Descending

$requiredExtensions = ".sys", ".inf", ".cat"
foreach ($extension in $requiredExtensions) {
    if (-not ($outputs | Where-Object Extension -eq $extension)) {
        throw "The WDK build did not produce an AppleSpi3Diag$extension file"
    }
}

Remove-Item -Path $ArtifactDirectory -Recurse -Force -ErrorAction SilentlyContinue
New-Item -Path $ArtifactDirectory -ItemType Directory | Out-Null

foreach ($extension in $requiredExtensions + ".cer") {
    $source = $outputs | Where-Object Extension -eq $extension | Select-Object -First 1
    if ($source) {
        Copy-Item -Path $source.FullName -Destination $ArtifactDirectory
    }
}

$inf = Join-Path $ArtifactDirectory "AppleSpi3Diag.inf"
if (Get-Command infverif.exe -ErrorAction SilentlyContinue) {
    & infverif.exe /w $inf
    if ($LASTEXITCODE -ne 0) {
        throw "InfVerif failed with exit code $LASTEXITCODE"
    }
}

Get-ChildItem -Path $ArtifactDirectory -File |
    Sort-Object Name |
    ForEach-Object {
        $hash = Get-FileHash -Path $_.FullName -Algorithm SHA256
        "{0}  {1}" -f $hash.Hash.ToLowerInvariant(), $_.Name
    } | Set-Content -Path (Join-Path $ArtifactDirectory "SHA256SUMS.txt") -Encoding Ascii

Write-Host "ARM64 driver package ready at $ArtifactDirectory"
Get-Content (Join-Path $ArtifactDirectory "SHA256SUMS.txt")
