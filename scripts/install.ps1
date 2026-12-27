# Builds the plugin and copies it to the VST3 and CLAP folders that DAWs scan. Only the copy needs admin rights.
param(
    [ValidateSet('windows-x64-release', 'windows-x64-debug')]
    [string]$Preset = 'windows-x64-release',
    [switch]$CopyOnly
)

$ErrorActionPreference = 'Stop'

# A terminal that was started from PowerShell 7 can make Windows PowerShell look for `Get-FileHash` in the wrong version of this module.
Import-Module (Join-Path $PSHOME 'Modules\Microsoft.PowerShell.Utility')

$root        = Split-Path -Parent $PSScriptRoot
$config      = if ($Preset -eq 'windows-x64-debug') { 'Debug' } else { 'Release' }
$bundle      = Join-Path $root "build\$Preset\VST3\$config\source-dsp.vst3"
$vst3Folder  = Join-Path $env:CommonProgramFiles 'VST3'
$destination = Join-Path $vst3Folder 'source-dsp.vst3'
$clap        = Join-Path $root "build\$Preset\CLAP\source-dsp.clap"
$clapFolder  = Join-Path $env:CommonProgramFiles 'CLAP'
$clapCopy    = Join-Path $clapFolder 'source-dsp.clap'

if ($CopyOnly) {
    # This runs elevated in its own window, so the exit code is the only way to report back.
    try {
        New-Item -ItemType Directory -Path $vst3Folder, $clapFolder -Force | Out-Null
        Copy-Item -LiteralPath $bundle -Destination $vst3Folder -Recurse -Force
        Copy-Item -LiteralPath $clap -Destination $clapCopy -Force
    }
    catch {
        exit 1
    }

    exit 0
}

Push-Location $root
try {
    cmake --preset $Preset
    if ($LASTEXITCODE -ne 0) { throw 'Configure failed.' }
    cmake --build --preset $Preset --target source-dsp source-dsp-clap
    if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }
}
finally {
    Pop-Location
}

$arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Preset $Preset -CopyOnly"
$copy      = Start-Process powershell.exe -Verb RunAs -WindowStyle Hidden -Wait -PassThru -ArgumentList $arguments
if ($copy.ExitCode -ne 0) {
    throw "Could not copy to $destination and $clapCopy. If your DAW has the plugin loaded, close it and run this again."
}

foreach ($file in Get-ChildItem -LiteralPath $bundle -Recurse -File -Force) {
    $installed = $destination + $file.FullName.Substring($bundle.Length)
    if ((Get-FileHash -LiteralPath $file.FullName).Hash -ne (Get-FileHash -LiteralPath $installed).Hash) {
        throw "$installed doesn't match the build."
    }
}

if ((Get-FileHash -LiteralPath $clap).Hash -ne (Get-FileHash -LiteralPath $clapCopy).Hash) {
    throw "$clapCopy doesn't match the build."
}

Write-Host "Installed to $destination and $clapCopy"
