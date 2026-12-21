# Builds occultc and installs it with the standard library, then puts it on PATH.
#
#   .\install.ps1               into %LOCALAPPDATA%\Programs\Occult, on your PATH
#   .\install.ps1 -System       into %ProgramFiles%\Occult, on everyone's PATH (as administrator)
#   .\install.ps1 -Prefix DIR   into DIR, on your PATH
#   .\install.ps1 -Uninstall    removes it again (with the same -System/-Prefix)
#
# occultc.exe and std\ go side by side: occultc finds std\ beside itself.
param(
    [switch]$System,
    [string]$Prefix,
    [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

if (-not $Prefix) {
    if ($System) { $Prefix = Join-Path $env:ProgramFiles 'Occult' }
    else { $Prefix = Join-Path $env:LOCALAPPDATA 'Programs\Occult' }
}
$Prefix = [IO.Path]::GetFullPath($Prefix)

if ($System) {
    $principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw '-System needs a PowerShell started as administrator'
    }
    $envKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
}
else {
    $envKey = 'HKCU:\Environment'
}

# adds or removes $dir in the stored PATH, leaving %VARIABLES% in it unexpanded
function Update-StoredPath([string]$dir, [bool]$add) {
    $stored = (Get-Item $envKey).GetValue('Path', '', 'DoNotExpandEnvironmentNames')
    $parts = @($stored -split ';' | Where-Object { $_ -and ($_.TrimEnd('\') -ne $dir.TrimEnd('\')) })
    if ($add) { $parts += $dir }
    Set-ItemProperty -Path $envKey -Name Path -Value ($parts -join ';') -Type ExpandString

    # tell Explorer, so terminals opened from now on see the change
    if (-not ('OccultInstall.Env' -as [type])) {
        Add-Type -Namespace OccultInstall -Name Env -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)]
public static extern IntPtr SendMessageTimeout(IntPtr hWnd, uint msg, UIntPtr wParam, string lParam, uint flags, uint timeout, out UIntPtr result);
'@
    }
    $result = [UIntPtr]::Zero
    [void][OccultInstall.Env]::SendMessageTimeout([IntPtr]0xffff, 0x1A, [UIntPtr]::Zero, 'Environment', 2, 5000, [ref]$result)
}

if ($Uninstall) {
    Remove-Item (Join-Path $Prefix 'occultc.exe') -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $Prefix 'std') -Recurse -Force -ErrorAction SilentlyContinue
    # the folder may still hold tome; it stays on PATH until it is empty
    if ((Test-Path $Prefix) -and -not (Get-ChildItem $Prefix -Force)) {
        Remove-Item $Prefix -Force
        Update-StoredPath $Prefix $false
    }
    Write-Host "Removed occultc from $Prefix"
    exit 0
}

if (-not (Test-Path 'std\stdio.occ')) {
    throw 'std\ is empty; run: git submodule update --init'
}

& cmd /c build.bat
if ($LASTEXITCODE -ne 0) { throw 'build.bat failed' }
$built = @('build\Release\occultc.exe', 'build\occultc.exe') | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $built) { throw 'build.bat finished but occultc.exe was not found under build\' }

Write-Host "Installing into $Prefix..."
New-Item -ItemType Directory -Force -Path $Prefix | Out-Null
$std = Join-Path $Prefix 'std'
if (Test-Path $std) { Remove-Item $std -Recurse -Force }
Copy-Item $built (Join-Path $Prefix 'occultc.exe') -Force
Copy-Item 'std' $std -Recurse
Remove-Item (Join-Path $std '.git') -Recurse -Force -ErrorAction SilentlyContinue

# a program outside the repository, to check the stdlib is found
$check = Join-Path ([IO.Path]::GetTempPath()) ("occult-install-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $check | Out-Null
try {
    Set-Content -Path (Join-Path $check 'check.occ') -Value "import stdio from std;`nfn main() i64 {`n    std::printf(`"ok\n`");`n    return 0;`n}`n" -NoNewline
    $out = (& (Join-Path $Prefix 'occultc.exe') (Join-Path $check 'check.occ') | Out-String).Trim()
    if ($out -ne 'ok') { throw "the installed occultc did not run a test program: $out" }
}
finally {
    Remove-Item $check -Recurse -Force
}

Update-StoredPath $Prefix $true
if (-not (($env:Path -split ';') -contains $Prefix)) { $env:Path = "$env:Path;$Prefix" }
Write-Host "Installed occultc to $Prefix\occultc.exe"
Write-Host "It is on your PATH now; terminals opened before this need restarting to see it."
