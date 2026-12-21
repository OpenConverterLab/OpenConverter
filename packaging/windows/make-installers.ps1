# Copyright 2026 Jack Lau
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

param(
    [string]$PayloadDir = "OpenConverter_win64",
    [string]$OutputDir = "OpenConverter_win64_installers",
    [string]$Version = "",
    [string]$RepoRoot = "",
    [switch]$SkipInno,
    [switch]$SkipMsi
)

$ErrorActionPreference = "Stop"

function Get-FullDirectoryPath([string]$Path) {
    $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
    if ($full.Length -gt [System.IO.Path]::GetPathRoot($full).Length) {
        $full = $full.TrimEnd('\', '/')
    }
    return $full
}

function Get-DirectoryPrefix([string]$Path) {
    $separator = [string][System.IO.Path]::DirectorySeparatorChar
    if ($Path.EndsWith($separator)) { return $Path }
    return $Path + $separator
}

function Find-InnoCompiler {
    $command = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }

    foreach ($root in @(${env:ProgramFiles(x86)}, $env:ProgramFiles)) {
        if ($root) {
            $path = Join-Path $root "Inno Setup 6\ISCC.exe"
            if (Test-Path -LiteralPath $path -PathType Leaf) { return $path }
        }
    }
    throw "ISCC.exe not found. Install Inno Setup 6.3 or later."
}

function Find-WixBin {
    $candidates = @()
    if ($env:WIX) { $candidates += Join-Path $env:WIX "bin" }
    $command = Get-Command candle.exe -ErrorAction SilentlyContinue
    if ($command) { $candidates += Split-Path -Parent $command.Source }
    $pf86 = ${env:ProgramFiles(x86)}
    if ($pf86 -and (Test-Path -LiteralPath $pf86 -PathType Container)) {
        $candidates += Get-ChildItem -LiteralPath $pf86 -Filter "WiX Toolset v3*" -Directory |
            Sort-Object -Descending -Property {
                if ($_.Name -match 'v(\d+(?:\.\d+)*)') {
                    $wixVersion = $Matches[1] -as [version]
                    if ($wixVersion) { return $wixVersion }
                }
                [version]"0.0"
            } |
            ForEach-Object { Join-Path $_.FullName "bin" }
    }

    foreach ($bin in $candidates) {
        if (!$bin) { continue }
        if ((Test-Path -LiteralPath (Join-Path $bin "heat.exe") -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $bin "candle.exe") -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $bin "light.exe") -PathType Leaf)) {
            return $bin
        }
    }
    throw "WiX heat.exe, candle.exe and light.exe not found. Install WiX Toolset 3.14."
}

function Assert-Installer([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf) -or (Get-Item -LiteralPath $Path).Length -eq 0) {
        throw "Missing or empty installer at $Path"
    }
    Write-Host "Created $Path"
}

if (!$RepoRoot) {
    $RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
}
$RepoRootFull = Get-FullDirectoryPath $RepoRoot
$PayloadDirFull = Get-FullDirectoryPath $PayloadDir
$OutputDirFull = Get-FullDirectoryPath $OutputDir

if (!(Test-Path -LiteralPath $PayloadDirFull -PathType Container) -or
    !(Test-Path -LiteralPath (Join-Path $PayloadDirFull "OpenConverter.exe") -PathType Leaf)) {
    throw "Expected a deployed OpenConverter.exe in $PayloadDirFull"
}

# Include the separator so sibling directories with a shared prefix are valid.
$payloadPrefix = Get-DirectoryPrefix $PayloadDirFull
$outputPrefix = Get-DirectoryPrefix $OutputDirFull
if ($outputPrefix.StartsWith($payloadPrefix, [StringComparison]::OrdinalIgnoreCase) -or
    $payloadPrefix.StartsWith($outputPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw "PayloadDir and OutputDir must be separate directories and cannot contain each other."
}

if (!$Version) {
    $cmake = Get-Content -LiteralPath (Join-Path $RepoRootFull "src\CMakeLists.txt") -Raw
    if ($cmake -notmatch 'project\(\s*OpenConverter\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)') {
        throw "Cannot read the OpenConverter version from src\CMakeLists.txt."
    }
    $Version = $Matches[1]
}
if ($Version -notmatch '^\d+\.\d+\.\d+(\.\d+)?$') {
    throw "Expected a version in major.minor.patch[.revision] format."
}
$parts = $Version.Split('.')
if ([int]$parts[0] -gt 255 -or [int]$parts[1] -gt 255 -or [int]$parts[2] -gt 65535) {
    throw "Version $Version exceeds the MSI limits of 255.255.65535."
}

$icon = Join-Path $RepoRootFull "src\resources\OpenConverter.ico"
$license = Join-Path $RepoRootFull "licenses\GPL-3.0.txt"
foreach ($file in @($icon, $license)) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing file $file" }
}
[System.IO.Directory]::CreateDirectory($OutputDirFull) | Out-Null

if (!$SkipInno) {
    $iscc = Find-InnoCompiler
    $issPath = Join-Path $PSScriptRoot "OpenConverter.iss"
    & $iscc "/DMyAppVersion=$Version" "/DPayloadDir=$PayloadDirFull" "/DRepoRoot=$RepoRootFull" "/DOutputDir=$OutputDirFull" $issPath
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }
    Assert-Installer (Join-Path $OutputDirFull "OpenConverter_win64_Setup.exe")
}

if (!$SkipMsi) {
    $bin = Find-WixBin
    $heat = Join-Path $bin "heat.exe"
    $candle = Join-Path $bin "candle.exe"
    $light = Join-Path $bin "light.exe"
    $mainWxs = Join-Path $PSScriptRoot "OpenConverter.wxs"
    $msiOutput = Join-Path $OutputDirFull "OpenConverter_win64.msi"
    $tempDir = Join-Path ([System.IO.Path]::GetTempPath()) ([System.IO.Path]::GetRandomFileName())
    New-Item -ItemType Directory -Path $tempDir | Out-Null
    try {
        $harvestedWxs = Join-Path $tempDir "HarvestedFiles.wxs"
        $mainWixobj = Join-Path $tempDir "OpenConverter.wixobj"
        $harvestedWixobj = Join-Path $tempDir "HarvestedFiles.wixobj"
        $licenseRtf = Join-Path $tempDir "GPL-3.0.rtf"

        # WixUI needs RTF. Preserve the license's indentation and line breaks.
        $lines = [System.IO.File]::ReadAllText($license) -split "\r?\n"
        $escaped = foreach ($line in $lines) {
            $line.Replace('\', '\\').Replace('{', '\{').Replace('}', '\}')
        }
        # codespell:off
        $rtfText = '{\rtf1\ansi\ansicpg1252\deff0{\fonttbl{\f0\fnil\fcharset0 Courier New;}}\viewkind4\uc1\pard\f0\fs18 ' +
            ($escaped -join "\par`r`n") + '}'
        # codespell:on
        [System.IO.File]::WriteAllText($licenseRtf, $rtfText, [System.Text.Encoding]::ASCII)

        & $heat dir $PayloadDirFull -cg HarvestedFiles -dr INSTALLFOLDER -ag -srd -sreg -scom -nologo -var var.PayloadDir -out $harvestedWxs
        if ($LASTEXITCODE -ne 0) { throw "Heat failed with exit code $LASTEXITCODE" }

        & $candle -nologo -arch x64 "-dProductVersion=$Version" "-dPayloadDir=$PayloadDirFull" "-dRepoRoot=$RepoRootFull" "-dLicenseRtf=$licenseRtf" -out $mainWixobj $mainWxs
        if ($LASTEXITCODE -ne 0) { throw "Candle failed for $mainWxs with exit code $LASTEXITCODE" }
        & $candle -nologo -arch x64 "-dProductVersion=$Version" "-dPayloadDir=$PayloadDirFull" "-dRepoRoot=$RepoRootFull" "-dLicenseRtf=$licenseRtf" -out $harvestedWixobj $harvestedWxs
        if ($LASTEXITCODE -ne 0) { throw "Candle failed for $harvestedWxs with exit code $LASTEXITCODE" }

        & $light -nologo -spdb -ext WixUIExtension -cultures:en-us -out $msiOutput $mainWixobj $harvestedWixobj
        if ($LASTEXITCODE -ne 0) { throw "Light failed with exit code $LASTEXITCODE" }
        Assert-Installer $msiOutput
    } finally {
        Remove-Item -LiteralPath $tempDir -Recurse -Force
    }
}
