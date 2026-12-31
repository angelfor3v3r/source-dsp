# Builds the VST3, the CLAP or both, and copies them to the folders that DAWs scan. Only the copy needs admin rights.
param(
    [ValidateSet('windows-x64-release', 'windows-x64-debug')]
    [string]$Preset = 'windows-x64-release',
    [ValidateSet('Both', 'VST3', 'CLAP')]
    [string]$Format = 'Both',
    [switch]$CopyOnly
)

$ErrorActionPreference = 'Stop'

# A terminal that was started from PowerShell 7 can make Windows PowerShell look for `Get-FileHash` in the wrong version of this module.
Import-Module (Join-Path $PSHOME 'Modules\Microsoft.PowerShell.Utility')

$hasVst3     = $Format -ne 'CLAP'
$hasClap     = $Format -ne 'VST3'
$root        = Split-Path -Parent $PSScriptRoot
$config      = if ($Preset -eq 'windows-x64-debug') { 'Debug' } else { 'Release' }
$bundle      = Join-Path $root "build\$Preset\VST3\$config\source-dsp.vst3"
$vst3Folder  = Join-Path $env:CommonProgramFiles 'VST3'
$destination = Join-Path $vst3Folder 'source-dsp.vst3'
$library     = 'Contents\x86_64-win\source-dsp.vst3'
$clap        = Join-Path $root "build\$Preset\CLAP\source-dsp.clap"
$clapFolder  = Join-Path $env:CommonProgramFiles 'CLAP'
$clapCopy    = Join-Path $clapFolder 'source-dsp.clap'

if ($CopyOnly) {
    # This runs elevated in its own window, so the exit code is the only way to report back.
    try {
        if ($hasVst3) {
            New-Item -ItemType Directory -Path (Split-Path -Parent (Join-Path $destination $library)) -Force | Out-Null

            # If a DAW has it open, this fails before the new layout ends up next to the old plugin.
            Copy-Item -LiteralPath (Join-Path $bundle $library) -Destination (Join-Path $destination $library) -Force
            Copy-Item -LiteralPath $bundle -Destination $vst3Folder -Recurse -Force
        }

        if ($hasClap) {
            New-Item -ItemType Directory -Path $clapFolder -Force | Out-Null
            Copy-Item -LiteralPath $clap -Destination $clapCopy -Force
        }
    }
    catch {
        exit 1
    }

    exit 0
}

$targets = @(if ($hasVst3) { 'source-dsp' }; if ($hasClap) { 'source-dsp-clap' })
$copies  = @(if ($hasVst3) { $destination }; if ($hasClap) { $clapCopy }) -join ' and '

Push-Location $root
try {
    cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw 'Configure failed.' }
    cmake --build --preset $Preset --target $targets
    if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }
}
finally {
    Pop-Location
}

$arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Preset $Preset -Format $Format -CopyOnly"
$copy      = Start-Process powershell.exe -Verb RunAs -WindowStyle Hidden -Wait -PassThru -ArgumentList $arguments
if ($copy.ExitCode -ne 0) {
    throw "Couldn't copy to $copies. If your DAW has the plugin loaded, close it and run this again."
}

if ($hasVst3) {
    foreach ($file in Get-ChildItem -LiteralPath $bundle -Recurse -File -Force) {
        $installed = $destination + $file.FullName.Substring($bundle.Length)
        if ((Get-FileHash -LiteralPath $file.FullName).Hash -ne (Get-FileHash -LiteralPath $installed).Hash) {
            throw "$installed doesn't match the build."
        }
    }
}

if ($hasClap -and (Get-FileHash -LiteralPath $clap).Hash -ne (Get-FileHash -LiteralPath $clapCopy).Hash) {
    throw "$clapCopy doesn't match the build."
}

Write-Host "Installed to $copies"
