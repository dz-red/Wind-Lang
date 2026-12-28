# SPDX-License-Identifier: MIT
param([Parameter(Mandatory)][string]$Setup, [Parameter(Mandatory)][string]$Version, [string]$PreviousSetup, [string]$PreviousVersion = '2.0.0', [switch]$PreviousWithoutPath)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if (Test-Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Wind-Lang.Compiler_is1') {
    throw 'Run the installer smoke test in a fresh Windows user profile'
}
$registry = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
$raw = [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames
$pathKind = [Microsoft.Win32.RegistryValueKind]::ExpandString
$original = $registry.GetValue('Path', $null, $raw)
if ($null -ne $original) { $originalKind = $registry.GetValueKind('Path') }
$processPath = $env:Path
$python = if ($env:WIND_TEST_PYTHON) { $env:WIND_TEST_PYTHON } else { (Get-Command python).Source }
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
    $script:lastSetupLog = Join-Path $env:RUNNER_TEMP 'wind-installer-last.log'
    $result = Start-Process -FilePath $Path -Wait -PassThru -ArgumentList "$Arguments /LOG=`"$lastSetupLog`""
    if ($result.ExitCode -ne 0) { throw "$Path exited with $($result.ExitCode)" }
}

function Assert-UserPath($Expected) {
    $actual = $registry.GetValue('Path', $null, $raw)
    if ($actual -cne $Expected) {
        if (Test-Path $lastSetupLog) {
            Select-String -LiteralPath $lastSetupLog -Pattern 'user PATH|current user PATH|RegGetValue|Exception' | Write-Host
        }
        throw "Unexpected raw user PATH '$actual'; expected '$Expected'"
    }
}

Add-Type @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Security.Principal;
public static class WindTestEnvironment {
    [DllImport("userenv.dll", SetLastError=true)]
    private static extern bool CreateEnvironmentBlock(out IntPtr env, IntPtr token, bool inherit);
    [DllImport("userenv.dll")]
    private static extern bool DestroyEnvironmentBlock(IntPtr env);
    public static string FreshPath() {
        using (var user = WindowsIdentity.GetCurrent()) {
            IntPtr env;
            if (!CreateEnvironmentBlock(out env, user.Token, false))
                throw new Win32Exception(Marshal.GetLastWin32Error());
            try {
                for (IntPtr at = env;;) {
                    string value = Marshal.PtrToStringUni(at);
                    if (value.Length == 0) return "";
                    if (value.StartsWith("Path=", StringComparison.OrdinalIgnoreCase))
                        return value.Substring(5);
                    at = IntPtr.Add(at, (value.Length + 1) * sizeof(char));
                }
            } finally { DestroyEnvironmentBlock(env); }
        }
    }
}
'@

function Test-FreshTerminals($Wind) {
    $work = Join-Path $env:RUNNER_TEMP 'wind-path-shell'
    New-Item -ItemType Directory -Force $work | Out-Null
    'console.print(42)' | Set-Content -Encoding ascii (Join-Path $work 'demo.wnd')
    @'
$ErrorActionPreference = 'Stop'
if ((Get-Command wind.exe).Source -ne $env:WIND_TEST_BIN) { exit 10 }
if ((wind --version) -ne "Wind $env:WIND_TEST_VERSION" -or $LASTEXITCODE) { exit 11 }
wind check demo.wnd
if ($LASTEXITCODE) { exit 12 }
wind build --wgc --cc=gcc demo.wnd
if ($LASTEXITCODE) { exit 13 }
if ((wind run --wgc --cc=gcc demo.wnd) -notcontains '42' -or $LASTEXITCODE) { exit 14 }
'@ | Set-Content -Encoding utf8 (Join-Path $work 'test.ps1')
    @'
@echo off
for /f "delims=" %%i in ('where wind') do if /I not "%%i"=="%WIND_TEST_BIN%" exit /b 10
wind --version | findstr /x /c:"Wind %WIND_TEST_VERSION%" > nul || exit /b 11
wind check demo.wnd || exit /b 12
wind build --wgc --cc=gcc demo.wnd || exit /b 13
wind run --wgc --cc=gcc demo.wnd | findstr /x /c:"42" > nul || exit /b 14
'@ | Set-Content -Encoding ascii (Join-Path $work 'test.cmd')
    $bash = @'
set -eu
cd "$(cygpath -u "$WIND_TEST_WORK")"
wind_bin="$(command -v wind)"
test "$(cygpath -aw "${wind_bin%.exe}.exe")" = "$WIND_TEST_BIN"
test "$(wind --version | tr -d '\r')" = "Wind $WIND_TEST_VERSION"
wind check demo.wnd
wind build --wgc --cc=gcc demo.wnd
test "$(wind run --wgc --cc=gcc demo.wnd | tr -d '\r')" = 42
'@
    [IO.File]::WriteAllText((Join-Path $work 'test.sh'), $bash.Replace("`r`n", "`n") + "`n")
    $oldSystem = $env:MSYSTEM
    $oldPathType = $env:MSYS2_PATH_TYPE
    Push-Location $work
    try {
        $env:Path = "$([WindTestEnvironment]::FreshPath());$env:MSYS2_ROOT\ucrt64\bin"
        $env:WIND_TEST_BIN = $Wind
        $env:WIND_TEST_VERSION = $Version
        $env:WIND_TEST_WORK = $work
        & (Join-Path $PSHOME 'pwsh.exe') -NoProfile -ExecutionPolicy Bypass -File ./test.ps1
        if ($LASTEXITCODE) { throw 'PowerShell PATH smoke failed' }
        Write-Host 'Fresh PowerShell: version, check, build, run passed'
        & $env:ComSpec /d /c test.cmd
        if ($LASTEXITCODE) { throw 'CMD PATH smoke failed' }
        Write-Host 'Fresh CMD: version, check, build, run passed'
        $env:MSYSTEM = 'UCRT64'
        $env:MSYS2_PATH_TYPE = 'inherit'
        & "$env:MSYS2_ROOT\usr\bin\bash.exe" --login -c 'bash "$(cygpath -u "$WIND_TEST_WORK")/test.sh"'
        if ($LASTEXITCODE) { throw 'MSYS2 PATH smoke failed' }
        Write-Host 'Fresh MSYS2 UCRT64: version, check, build, run passed'
    } finally {
        Pop-Location
        $env:Path = $processPath
        $env:MSYSTEM = $oldSystem
        $env:MSYS2_PATH_TYPE = $oldPathType
        Remove-Item Env:WIND_TEST_BIN, Env:WIND_TEST_VERSION, Env:WIND_TEST_WORK -ErrorAction SilentlyContinue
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
    Invoke-Installer $Setup "$silent /LANG=russian /DIR=`"$prefix`""
    Assert-UserPath "$baseline;$bin"
    Assert-DocumentIcons
    foreach ($ext in $types.Keys) { Assert-ClassValue $ext '' $null }
    if ($env:Path -cne $processPath) { throw 'Setup changed the already-open shell' }
    if (Get-Command wind.exe -ErrorAction SilentlyContinue) { throw 'The old shell can already find Wind' }
    Test-FreshTerminals (Join-Path $bin 'wind.exe')
    $env:Path = "$([WindTestEnvironment]::FreshPath());$env:MSYS2_ROOT\ucrt64\bin;$processPath"
    $wind = (Get-Command wind.exe).Source
    if ($wind -ne (Join-Path $bin 'wind.exe')) { throw 'Unexpected Wind on PATH' }
    if ((wind.exe --version) -ne "Wind $Version") { throw 'Unexpected Wind version' }
    if ((& (Join-Path $bin 'wndpkg.exe') --version) -ne "wndpkg (Wind $Version)") { throw 'Unexpected manager version' }
    if (!(Test-Path (Join-Path $prefix 'share/licenses/wind/Inno-Setup.txt'))) { throw 'Missing Inno Setup license' }
    & $python packaging/smoke.py $wind gcc --boehm
    Remove-Wind
    $env:Path = $processPath
    Assert-UserPath $baseline
    if ([WindTestEnvironment]::FreshPath().Split(';') -contains $bin) { throw 'Fresh shell PATH retained the uninstalled entry' }

    $equivalent = '"' + $bin.Replace('\', '/') + '/"'
    $registry.SetValue('Path', "$baseline;$equivalent", [Microsoft.Win32.RegistryValueKind]::String)
    Invoke-Installer $Setup "$silent /DIR=`"$prefix`""
    Assert-UserPath "$baseline;$equivalent"
    if ($registry.GetValueKind('Path') -ne 'String') { throw 'PATH value type changed' }
    Remove-Wind
    Assert-UserPath "$baseline;$equivalent"

    $env:WIND_TEST_DIR = $prefix
    try {
        $expandedEntry = '%WIND_TEST_DIR%\bin'
        $registry.SetValue('Path', "$baseline;$expandedEntry", $pathKind)
        Invoke-Installer $Setup "$silent /DIR=`"$prefix`""
        Assert-UserPath "$baseline;$expandedEntry"
        Remove-Wind
        Assert-UserPath "$baseline;$expandedEntry"
    } finally { Remove-Item Env:WIND_TEST_DIR -ErrorAction SilentlyContinue }

    $registry.SetValue('Path', "$baseline;", $pathKind)
    foreach ($pass in 1..2) {
        Invoke-Installer $Setup "$silent /DIR=`"$prefix`""
        Assert-UserPath "$baseline;;$bin"
    }
    $registry.SetValue('Path', "$baseline;;$bin;C:\WindTestAfterInstall", $pathKind)
    Remove-Wind
    Assert-UserPath "$baseline;;C:\WindTestAfterInstall"

    $registry.DeleteValue('Path', $false)
    Invoke-Installer $Setup "$silent /DIR=`"$prefix`""
    Assert-UserPath $bin
    Remove-Wind
    Assert-UserPath $null

    $registry.SetValue('Path', 17, [Microsoft.Win32.RegistryValueKind]::DWord)
    Invoke-Installer $Setup "$silent /LANG=english /DIR=`"$prefix`""
    Assert-UserPath 17
    if (!(Select-String -Quiet -LiteralPath $lastSetupLog -Pattern 'could not verify the current user PATH')) {
        throw 'Missing actionable PATH failure message'
    }
    Remove-Wind
    Assert-UserPath 17
    $registry.SetValue('Path', $baseline, $pathKind)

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
        $oldTasks = if ($PreviousWithoutPath) { 'filetypes' } else { 'addtopath,filetypes' }
        Invoke-Installer $PreviousSetup "$silent /TASKS=$oldTasks /DIR=`"$prefix`""
        if ((& (Join-Path $bin 'wind.exe') --version) -ne "Wind $PreviousVersion") { throw 'Unexpected previous version' }
        if ($PreviousWithoutPath) { Assert-UserPath $baseline } else { Assert-UserPath "$baseline;$bin" }
    }
    foreach ($pass in 1..2) {
        Invoke-Installer $Setup "$silent /TASKS=filetypes /DIR=`"$prefix`""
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
    Assert-UserPath $baseline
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
