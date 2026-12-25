# SPDX-License-Identifier: MIT
param([Parameter(Mandatory)][string]$Setup, [Parameter(Mandatory)][string]$Version, [string]$PreviousSetup, [string]$PreviousVersion = '2.0.0')

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$registry = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
$raw = [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames
$pathKind = [Microsoft.Win32.RegistryValueKind]::ExpandString
$original = $registry.GetValue('Path', $null, $raw)
if ($null -ne $original) { $originalKind = $registry.GetValueKind('Path') }
$processPath = $env:Path
$prefix = Join-Path $env:RUNNER_TEMP 'Wind тест installed'
$bin = Join-Path $prefix 'bin'
$baseline = '%LOCALAPPDATA%\Wind test sentinel'
$silent = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
$classes = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Classes', $true)
$types = @{
    '.wnd' = @{ ProgID = 'WindLang.Source'; Icon = 'wind.ico' }
}
$sentinel = 'WindTest.ExistingEditor'

function Set-ExtensionValue($Extension, $Name, $Value) {
    $key = $classes.CreateSubKey($Extension)
    try { $key.SetValue($Name, $Value) } finally { $key.Dispose() }
}

function Assert-ClassValue($Key, $Name, $Expected) {
    $actual = [Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\Software\Classes\$Key", $Name, $null)
    if ($actual -cne $Expected) { throw "Unexpected value '$actual' for $Key [$Name]" }
}

function Assert-DocumentIcons {
    foreach ($type in $types.Values) {
        $icon = Join-Path $prefix "share\wind\icons\$($type.Icon)"
        if (!(Test-Path -LiteralPath $icon)) { throw "Missing icon $icon" }
        $id = $type.ProgID
        Assert-ClassValue "$id\DefaultIcon" '' "`"$icon`",0"
        $shell = $classes.OpenSubKey("$id\shell")
        if ($null -ne $shell) { $shell.Dispose(); throw "Unexpected shell verbs for $id" }
    }
}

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
    foreach ($path in @('bin/wind.exe', 'bin/wndpkg.exe', 'share/wind/runtime/hosted.c', 'share/licenses/wind/Inno-Setup.txt')) {
        if (Test-Path (Join-Path $prefix $path)) { throw "Installer left $path behind" }
    }
    foreach ($type in $types.Values) {
        if (Test-Path (Join-Path $prefix "share/wind/icons/$($type.Icon)")) { throw "Installer left $($type.Icon) behind" }
        $key = $classes.OpenSubKey($type.ProgID)
        if ($null -ne $key) { $key.Dispose(); throw "Installer left $($type.ProgID) behind" }
    }
}

try {
    foreach ($ext in $types.Keys) {
        if (Test-Path "Registry::HKEY_CLASSES_ROOT\$ext") { throw "Test needs an unused extension: $ext" }
    }
    $registry.SetValue('Path', $baseline, $pathKind)
    Invoke-Installer $Setup "$silent /LANG=russian /TASKS=addtopath /DIR=`"$prefix`""
    Assert-UserPath "$baseline;$bin"
    Assert-DocumentIcons
    foreach ($ext in $types.Keys) { Assert-ClassValue $ext '' $null }
    $env:Path = "$bin;$env:MSYS2_ROOT\ucrt64\bin;$processPath"
    $wind = (Get-Command wind.exe).Source
    if ($wind -ne (Join-Path $bin 'wind.exe')) { throw 'Unexpected Wind on PATH' }
    if ((wind.exe --version) -ne "Wind $Version") { throw 'Unexpected Wind version' }
    if ((& (Join-Path $bin 'wndpkg.exe') --version) -ne "wndpkg (Wind $Version)") { throw 'Unexpected manager version' }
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

    Invoke-Installer $Setup "$silent /TASKS=filetypes /DIR=`"$prefix`""
    foreach ($ext in $types.Keys) {
        Assert-ClassValue $ext '' $types[$ext].ProgID
        Assert-ClassValue $ext 'PerceivedType' 'text'
    }
    Remove-Wind
    foreach ($ext in $types.Keys) {
        Assert-ClassValue $ext '' $null
        Assert-ClassValue $ext 'PerceivedType' $null
    }

    Set-ExtensionValue '.wnd' '' $sentinel
    Set-ExtensionValue '.windbind' 'WindTestSentinel' 'keep'
    Set-ExtensionValue '.windbind' 'PerceivedType' 'document'
    if ($PreviousSetup) {
        Invoke-Installer $PreviousSetup "$silent /TASKS=addtopath,filetypes /DIR=`"$prefix`""
        if ((& (Join-Path $bin 'wind.exe') --version) -ne "Wind $PreviousVersion") { throw 'Unexpected previous version' }
        Assert-UserPath "$baseline;$bin"
    }
    foreach ($pass in 1..2) {
        Invoke-Installer $Setup "$silent /TASKS=addtopath,filetypes /DIR=`"$prefix`""
        if ((& (Join-Path $bin 'wind.exe') --version) -ne "Wind $Version") { throw 'Unexpected upgraded version' }
        Assert-UserPath "$baseline;$bin"
        Assert-DocumentIcons
        Assert-ClassValue '.wnd' '' $sentinel
        Assert-ClassValue '.windbind' '' $null
        Assert-ClassValue 'WindLang.Binding\DefaultIcon' '' $null
        foreach ($old in @('icons/windbind.ico','examples/ffi/bindings/math.windbind','examples/ffi/bindings/zlib.windbind')) {
            if (Test-Path (Join-Path $prefix "share/wind/$old")) { throw "Obsolete file: $old" }
        }
        Assert-ClassValue '.windbind' 'PerceivedType' 'document'
    }
    Invoke-Installer $Setup "$silent /MERGETASKS=!filetypes /DIR=`"$prefix`""
    Assert-ClassValue '.windbind' '' $null
    Invoke-Installer $Setup "$silent /TASKS=filetypes /DIR=`"$prefix`""
    Assert-ClassValue '.windbind' '' $null
    Remove-Wind
    Assert-ClassValue '.wnd' '' $sentinel
    Assert-ClassValue '.windbind' '' $null
    Assert-ClassValue '.windbind' 'WindTestSentinel' 'keep'
    Assert-ClassValue '.windbind' 'PerceivedType' 'document'

    Invoke-Installer $Setup "$silent /TASKS=filetypes /DIR=`"$prefix`""
    Set-ExtensionValue '.windbind' '' $sentinel
    Remove-Wind
    Assert-ClassValue '.windbind' '' $sentinel
} finally {
    foreach ($ext in @('.wnd', '.windbind')) {
        $key = $classes.OpenSubKey($ext, $true)
        if ($null -ne $key) {
            if ($key.GetValue('') -ceq $sentinel) { $key.DeleteValue('') }
            if ($key.GetValue('WindTestSentinel') -ceq 'keep') { $key.DeleteValue('WindTestSentinel') }
            if ($ext -eq '.windbind' -and $key.GetValue('PerceivedType') -ceq 'document') { $key.DeleteValue('PerceivedType') }
            $empty = $key.ValueCount -eq 0 -and $key.SubKeyCount -eq 0
            $key.Dispose()
            if ($empty) { $classes.DeleteSubKey($ext) }
        }
    }
    $classes.Dispose()
    if ($null -eq $original) { $registry.DeleteValue('Path', $false) }
    else { $registry.SetValue('Path', $original, $originalKind) }
    $registry.Dispose()
    $env:Path = $processPath
}
