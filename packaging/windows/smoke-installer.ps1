# SPDX-License-Identifier: MIT
param([Parameter(Mandatory)][string]$Setup, [Parameter(Mandatory)][string]$Version)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$registry = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
$raw = [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames
$pathKind = [Microsoft.Win32.RegistryValueKind]::ExpandString
$original = $registry.GetValue('Path', $null, $raw)
if ($null -ne $original) { $originalKind = $registry.GetValueKind('Path') }
$processPath = $env:Path
$prefix = Join-Path $env:RUNNER_TEMP 'Wind installed'
$bin = Join-Path $prefix 'bin'
$baseline = '%LOCALAPPDATA%\Wind test sentinel'
$silent = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'

function Invoke-Installer($Path, $Arguments) {
    $result = Start-Process -FilePath $Path -Wait -PassThru -ArgumentList $Arguments
    if ($result.ExitCode -ne 0) { throw "$Path exited with $($result.ExitCode)" }
}

function Assert-UserPath($Expected) {
    if ($registry.GetValue('Path', $null, $raw) -cne $Expected) {
        throw "Unexpected raw user PATH; expected '$Expected'"
    }
}

function Remove-Wind {
    Invoke-Installer (Join-Path $prefix 'unins000.exe') $silent
    foreach ($path in @('bin/wind.exe', 'share/wind/runtime/hosted.c', 'share/licenses/wind/Inno-Setup.txt')) {
        if (Test-Path (Join-Path $prefix $path)) { throw "Installer left $path behind" }
    }
}

try {
    $registry.SetValue('Path', $baseline, $pathKind)
    Invoke-Installer $Setup "$silent /TASKS=addtopath /DIR=`"$prefix`""
    Assert-UserPath "$baseline;$bin"
    $env:Path = "$bin;$env:MSYS2_ROOT\ucrt64\bin;$processPath"
    $wind = (Get-Command wind.exe).Source
    if ($wind -ne (Join-Path $bin 'wind.exe')) { throw 'Unexpected Wind on PATH' }
    if ((wind.exe --version) -ne "Wind $Version") { throw 'Unexpected Wind version' }
    if (!(Test-Path (Join-Path $prefix 'share/licenses/wind/Inno-Setup.txt'))) { throw 'Missing Inno Setup license' }
    python packaging/smoke.py $wind gcc --boehm
    Remove-Wind
    Assert-UserPath $baseline

    $registry.SetValue('Path', "$baseline;$bin", $pathKind)
    Invoke-Installer $Setup "$silent /TASKS=addtopath /DIR=`"$prefix`""
    Assert-UserPath "$baseline;$bin"
    Remove-Wind
    Assert-UserPath "$baseline;$bin"

    $registry.SetValue('Path', $baseline, $pathKind)
    Invoke-Installer $Setup "$silent /MERGETASKS=!addtopath /DIR=`"$prefix`""
    Assert-UserPath $baseline
    Remove-Wind
    Assert-UserPath $baseline
} finally {
    if ($null -eq $original) { $registry.DeleteValue('Path', $false) }
    else { $registry.SetValue('Path', $original, $originalKind) }
    $registry.Dispose()
    $env:Path = $processPath
}
