#Requires -Version 5.1
<#
.SYNOPSIS
  Install (or remove) the obs-mouselog plugin in an OBS Studio installation.

.DESCRIPTION
  Accepts the zip produced by the GitHub Actions workflow, or an extracted
  folder that already contains obs-plugins/64bit and data/obs-plugins.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install.ps1 -Package .\obs-mouselog-windows-x64.zip -ObsRoot 'F:\obs\obs-studio'

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File .\install.ps1 -ObsRoot 'F:\obs\obs-studio' -Uninstall
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [string] $Package = '',

    [string] $ObsRoot = 'F:\obs\obs-studio',

    [switch] $Uninstall
)

$ErrorActionPreference = 'Stop'

function Get-ObsExecutable {
    param([string] $Root)
    $candidates = @(
        (Join-Path $Root 'bin\64bit\obs64.exe'),
        (Join-Path $Root 'bin\obs64.exe'),
        (Join-Path $Root 'obs64.exe')
    )
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate) { return $candidate }
    }
    return $null
}

$ObsRoot = (Resolve-Path -LiteralPath $ObsRoot).Path
$exe = Get-ObsExecutable -Root $ObsRoot
if (-not $exe) {
    throw "'$ObsRoot' does not look like an OBS install (bin\64bit\obs64.exe not found)."
}

$pluginDll = Join-Path $ObsRoot 'obs-plugins\64bit\obs-mouselog.dll'
$pluginData = Join-Path $ObsRoot 'data\obs-plugins\obs-mouselog'

if (Get-Process -Name obs64 -ErrorAction SilentlyContinue) {
    throw 'OBS is running. Close it completely before installing/uninstalling.'
}

if ($Uninstall) {
    if (Test-Path -LiteralPath $pluginDll) {
        Remove-Item -LiteralPath $pluginDll -Force
        Write-Host "Removed $pluginDll"
    }
    if (Test-Path -LiteralPath $pluginData) {
        Remove-Item -LiteralPath $pluginData -Recurse -Force
        Write-Host "Removed $pluginData"
    }
    Write-Host 'Uninstall complete.'
    exit 0
}

if ([string]::IsNullOrWhiteSpace($Package)) {
    throw 'Use -Package to point at the built zip or an extracted folder.'
}

$Package = (Resolve-Path -LiteralPath $Package).Path
$tempRoot = $null

try {
    if (Test-Path -LiteralPath $Package -PathType Leaf) {
        if ([IO.Path]::GetExtension($Package) -ne '.zip') {
            throw "Only .zip files or directories are supported: $Package"
        }
        $tempRoot = Join-Path ([IO.Path]::GetTempPath()) ('mouselog-' + [guid]::NewGuid().ToString('N'))
        Expand-Archive -LiteralPath $Package -DestinationPath $tempRoot -Force
        $sourceRoot = $tempRoot
    } else {
        $sourceRoot = $Package
    }

    $sourceDll = Get-ChildItem -LiteralPath $sourceRoot -Recurse -Filter 'obs-mouselog.dll' |
        Where-Object { $_.FullName -match 'obs-plugins[\\/]64bit' } |
        Select-Object -First 1

    if (-not $sourceDll -and $tempRoot) {
        $innerZip = Get-ChildItem -LiteralPath $tempRoot -File -Filter '*.zip' | Select-Object -First 1
        if ($innerZip) {
            $nested = Join-Path $tempRoot 'nested'
            Expand-Archive -LiteralPath $innerZip.FullName -DestinationPath $nested -Force
            $sourceRoot = $nested
            $sourceDll = Get-ChildItem -LiteralPath $sourceRoot -Recurse -Filter 'obs-mouselog.dll' |
                Where-Object { $_.FullName -match 'obs-plugins[\\/]64bit' } |
                Select-Object -First 1
        }
    }

    if (-not $sourceDll) {
        throw "obs-plugins\64bit\obs-mouselog.dll not found in $Package"
    }

    $sourceData = Get-ChildItem -LiteralPath $sourceRoot -Recurse -Directory -Filter 'obs-mouselog' |
        Where-Object { $_.FullName -match 'data[\\/]obs-plugins[\\/]obs-mouselog$' } |
        Select-Object -First 1
    if ($sourceData) { $sourceData = $sourceData.FullName }

    $targetDir = Split-Path -Parent $pluginDll
    New-Item -ItemType Directory -Force -Path $targetDir | Out-Null

    if (Test-Path -LiteralPath $pluginDll) {
        $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
        $backup = "$pluginDll.bak-$stamp"
        Copy-Item -LiteralPath $pluginDll -Destination $backup
        Write-Host "Backed up old plugin to $backup"
    }

    Copy-Item -LiteralPath $sourceDll.FullName -Destination $pluginDll -Force
    $pdb = [IO.Path]::ChangeExtension($sourceDll.FullName, '.pdb')
    if (Test-Path -LiteralPath $pdb) {
        Copy-Item -LiteralPath $pdb -Destination (Join-Path $targetDir 'obs-mouselog.pdb') -Force
    }

    if ($sourceData -and (Test-Path -LiteralPath $sourceData)) {
        if (Test-Path -LiteralPath $pluginData) {
            Remove-Item -LiteralPath $pluginData -Recurse -Force
        }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $pluginData) | Out-Null
        Copy-Item -LiteralPath $sourceData -Destination $pluginData -Recurse -Force
    }

    Write-Host ''
    Write-Host "Installed into $ObsRoot" -ForegroundColor Green
    Write-Host "  $pluginDll"
    Write-Host "  $pluginData"
    Write-Host 'Start OBS and open Docks -> MouseLog 1 kHz.'
}
finally {
    if ($tempRoot -and (Test-Path -LiteralPath $tempRoot)) {
        Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
