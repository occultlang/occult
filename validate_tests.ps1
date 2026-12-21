# validate_tests.ps1 - the Occult test suite on Windows
#
# The Windows counterpart of validate_tests.sh: the same test folders, the
# same conventions, run natively.
#   // EXPECT-FAIL         first line: the compiler must reject the file
#   // EXIT: n             what main returns (the low 8 bits, as on Linux)
#   // STDERR: text        a line that has to turn up on stderr
#   // STDOUT: text        (pe\) a line that has to turn up on stdout
#   // PLATFORM: linux     anywhere: the test makes Linux system calls; skipped
#
#   powershell -ExecutionPolicy Bypass -File validate_tests.ps1
#   $env:OCCULTC = 'C:\path\to\occultc.exe'   # to test another compiler
#
# Works in Windows PowerShell 5.1 and PowerShell 7.

Set-Location $PSScriptRoot
# Set-Location moves PowerShell, not the directory programs it starts begin in
[System.Environment]::CurrentDirectory = $PSScriptRoot

$ESC    = [char]27
$RED    = "$ESC[0;31m"
$GREEN  = "$ESC[0;32m"
$YELLOW = "$ESC[1;33m"
$NC     = "$ESC[0m"

$script:total   = 0
$script:passed  = 0
$script:failed  = 0
$script:skipped = 0
$script:failed_names = @()
$script:details      = @()

# ---- the compiler ----

$occultc = $env:OCCULTC
if (-not $occultc) {
    $occultc = @('build\Release\occultc.exe', 'build\occultc.exe') | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $occultc -or -not (Test-Path $occultc)) {
    Write-Host "${RED}Error: occultc.exe not found${NC} (looked in build\Release\ and build\; set OCCULTC to choose one)"
    exit 1
}
$occultc = (Resolve-Path $occultc).Path
Write-Host "Compiler: $occultc"
Write-Host ""

# occultc's own diagnostics all go to stderr and all carry one of these tags;
# its exit code is the program's, so it can't say on its own whether the
# compiler was happy
$DIAG = '\[ERROR\]|\[PARSE ERROR\]|\[LINT ERROR\]|\[IR ERR\]|\[OCCULTC\] (Parsing|Linting|Code generation) failed|\[OCCULTC\] (No main function|JIT execution crashed|Could not load)|\[-\] No input file'

# ---- helpers ----

function Pass([string]$name) {
    Write-Host "${GREEN}PASS${NC} $name"
    $script:total++
    $script:passed++
}

function Fail([string]$name, [string]$why) {
    Write-Host "${RED}FAIL${NC} $name ($why)"
    $script:total++
    $script:failed++
    $script:failed_names += $name
    $script:details += "${name}: $why"
}

function Skip([string]$what) {
    Write-Host "${YELLOW}SKIP${NC} $what"
    $script:skipped++
}

# one argument as the C runtime splits a command line
function Quote-Arg([string]$a) {
    if ($a -ne '' -and $a -notmatch '[\s"]') { return $a }
    $out = '"'
    $slashes = 0
    foreach ($c in $a.ToCharArray()) {
        if ($c -eq '\') { $slashes++ }
        elseif ($c -eq '"') { $out += ('\' * ($slashes * 2 + 1)) + '"'; $slashes = 0 }
        else { $out += ('\' * $slashes) + $c; $slashes = 0 }
    }
    return $out + ('\' * ($slashes * 2)) + '"'
}

# runs a program to the end or the timeout; stdout comes back as bytes too, for
# the tests that compare it byte for byte
function Invoke-Program([string]$exe, [string[]]$arguments, [int]$seconds = 10) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = (Get-Location).ProviderPath
    $psi.Arguments = (@($arguments) | Where-Object { $_ -ne $null } | ForEach-Object { Quote-Arg $_ }) -join ' '
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $out = New-Object System.IO.MemoryStream
    $outTask = $p.StandardOutput.BaseStream.CopyToAsync($out)
    $errTask = $p.StandardError.ReadToEndAsync()
    $timedOut = -not $p.WaitForExit($seconds * 1000)
    if ($timedOut) {
        try { $p.Kill() } catch { }
        $p.WaitForExit()
    }
    $null = $outTask.Wait(5000)
    $null = $errTask.Wait(5000)
    $bytes = $out.ToArray()
    $err = ''
    if ($errTask.IsCompleted) { $err = $errTask.Result }
    $code = 0
    if (-not $timedOut) { $code = $p.ExitCode }
    return [pscustomobject]@{
        Code     = $code
        TimedOut = $timedOut
        Out      = [System.Text.Encoding]::UTF8.GetString($bytes)
        OutBytes = $bytes
        Err      = $err
    }
}

# a crash ends a Windows process with an NTSTATUS code: 0xC00000xx for an
# error (0xC0000005, an access violation), 0x800000xx for a breakpoint or a
# guard page. The L suffix keeps these 64-bit in Windows PowerShell, where a
# plain 0xFFFFFFFF is -1.
function Is-Crash($r) {
    if ($r.TimedOut) { return $false }
    $u = [long]$r.Code -band 0xFFFFFFFFL
    return (($u -band 0xFFF00000L) -eq 0xC0000000L) -or (($u -band 0xFFFF0000L) -eq 0x80000000L)
}

function Crash-Text($r) {
    return ('crashed with 0x{0:X8}' -f ([long]$r.Code -band 0xFFFFFFFFL))
}

# main's value as Linux would report it, so `// EXIT:` lines mean one thing
function Low-Byte($r) {
    return ($r.Code -band 0xFF)
}

function Head-Lines([string]$path, [int]$n) {
    return @(Get-Content -LiteralPath $path -TotalCount $n -ErrorAction SilentlyContinue)
}

# `// EXIT: n` in the first `n` lines, or $null
function Want-Exit([string]$path, [int]$lines) {
    foreach ($line in (Head-Lines $path $lines)) {
        if ($line -match '^// EXIT: (\d+)') { return [int]$Matches[1] }
    }
    return $null
}

function Want-Lines([string]$path, [string]$tag, [int]$lines) {
    $want = @()
    foreach ($line in (Head-Lines $path $lines)) {
        if ($line.StartsWith("// ${tag}: ")) { $want += $line.Substring($tag.Length + 5) }
    }
    return $want
}

function Is-LinuxOnly([string]$path) {
    return [bool](Select-String -LiteralPath $path -Pattern '^// PLATFORM: linux' -Quiet)
}

function Temp-Path([string]$ext) {
    return Join-Path ([System.IO.Path]::GetTempPath()) ("occult_test_" + [guid]::NewGuid().ToString('N') + $ext)
}

function Remove-Quietly([string]$path) {
    if ($path -and (Test-Path -LiteralPath $path)) { Remove-Item -LiteralPath $path -Force -ErrorAction SilentlyContinue }
}

function Has-Line([string]$text, [string]$line) {
    return @($text -split "`r?`n") -contains $line
}

# builds `file` to a native .exe with `-o`, then runs it; $null if it didn't build
function Build-And-Run([string]$file, [string[]]$compile_flags, [string[]]$run_args, [int]$seconds = 10) {
    $exe = Temp-Path '.exe'
    $build = Invoke-Program $occultc (@($compile_flags) + @('-o', $exe, $file)) 60
    if ($build.Code -ne 0 -or -not (Test-Path -LiteralPath $exe)) {
        Remove-Quietly $exe
        return $null
    }
    $r = Invoke-Program $exe $run_args $seconds
    Remove-Quietly $exe
    return $r
}

# ---- tests\*.occ under the JIT ----

foreach ($f in (Get-ChildItem -Path 'tests\*.occ' | Sort-Object Name)) {
    $name = $f.Name
    if ($name -eq 'test.occ') { Skip "$name (known parser issues)"; continue }
    $first = @(Head-Lines $f.FullName 1)
    $expect_fail = ($first.Count -gt 0) -and ($first[0] -match 'EXPECT-FAIL')
    if (-not $expect_fail -and -not (Select-String -LiteralPath $f.FullName -Pattern 'fn main' -Quiet)) {
        Skip "$name (library, no main)"
        continue
    }
    if (Is-LinuxOnly $f.FullName) { Skip "$name (Linux only)"; continue }

    $r = Invoke-Program $occultc @($f.FullName) 5
    if ($expect_fail) {
        if (($r.Err -match $DIAG) -and $r.Code -ne 0 -and -not $r.TimedOut) { Pass "$name (rejected as expected)" }
        else { Fail $name 'expected a compile error' }
        continue
    }
    if ($r.Err -match $DIAG) {
        $first_errors = (@($r.Err -split "`r?`n") | Where-Object { $_ -match $DIAG } | Select-Object -First 2) -join ' '
        Fail $name "compilation error: $first_errors"
    }
    elseif ($r.TimedOut) { Fail $name 'timed out' }
    elseif (Is-Crash $r) { Fail $name (Crash-Text $r) }
    else {
        $want = Want-Exit $f.FullName 5
        if ($want -eq $null) { $want = 0 }
        if ((Low-Byte $r) -ne $want) { Fail $name "returned $(Low-Byte $r), expected $want" }
        else { Pass $name }
    }
}

# ---- asm\: PASS under the JIT and from -o; fail_* rejected ----

foreach ($f in (Get-ChildItem -Path 'tests\asm\*.occ' | Sort-Object Name)) {
    $name = "asm\$($f.Name)"
    if (Is-LinuxOnly $f.FullName) { Skip "$name (Linux only)"; continue }
    if ($f.Name -like 'fail_*') {
        $r = Invoke-Program $occultc @($f.FullName) 10
        if ($r.Code -ne 0 -and -not (Is-Crash $r)) { Pass $name } else { Fail $name 'should have been rejected' }
        continue
    }
    $jit = Invoke-Program $occultc @($f.FullName) 10
    $img = Build-And-Run $f.FullName @() @() 10
    if (-not (Has-Line $jit.Out 'PASS')) { Fail $name 'no PASS under the JIT' }
    elseif ($img -eq $null) { Fail $name '-o did not build' }
    elseif (-not (Has-Line $img.Out 'PASS')) { Fail $name 'no PASS from the -o build' }
    else { Pass $name }
}

# ---- cli\: argc and argv the same under the JIT (after --) and from -o ----

foreach ($f in (Get-ChildItem -Path 'tests\cli\*.occ' | Sort-Object Name)) {
    $name = "cli\$($f.Name)"
    if (Is-LinuxOnly $f.FullName) { Skip "$name (Linux only)"; continue }
    $jit = Invoke-Program $occultc @($f.FullName, '--', 'one', 'two', 'three') 10
    $img = Build-And-Run $f.FullName @() @('one', 'two', 'three') 10
    if (-not (Has-Line $jit.Out 'PASS')) { Fail $name 'no PASS under the JIT' }
    elseif ($img -eq $null) { Fail $name '-o did not build' }
    elseif (-not (Has-Line $img.Out 'PASS')) { Fail $name 'no PASS from the -o build' }
    else { Pass $name }
}

Skip 'jit\ (looks up libc functions; Linux)'

# ---- pe\: a PE32+ whose exit code is main's, and stdout reaches a pipe ----

foreach ($f in (Get-ChildItem -Path 'tests\pe\*.occ' | Sort-Object Name)) {
    $name = "pe\$($f.Name)"
    $want = Want-Exit $f.FullName 1
    $want_out = Want-Lines $f.FullName 'STDOUT' 6
    $r = Build-And-Run $f.FullName @('--format', 'coff') @() 10
    if ($r -eq $null) { Fail $name '--format coff -o did not build'; continue }
    if (Is-Crash $r) { Fail $name (Crash-Text $r); continue }
    $missing = @($want_out | Where-Object { -not $r.Out.Contains($_) })
    if ($want -ne $null -and (Low-Byte $r) -ne $want) { Fail $name "exit $(Low-Byte $r), wanted $want" }
    elseif ($missing.Count -gt 0) { Fail $name "stdout without '$($missing[0])'" }
    else { Pass "$name (exit $($r.Code))" }
}

# ---- reproducible output: the same source, the same bytes ----

foreach ($rel in @('tests\test_while.occ', 'tests\stdout\printf_c.occ', 'tests\object\globals_and_init.occ')) {
    if (-not (Test-Path $rel)) { continue }
    $name = "reproducible $(Split-Path $rel -Leaf)"
    $o1 = Temp-Path '.obj'
    $o2 = Temp-Path '.obj'
    $null = Invoke-Program $occultc @('-c', '--format', 'coff', '-o', $o1, $rel) 60
    $null = Invoke-Program $occultc @('-c', '--format', 'coff', '-o', $o2, $rel) 60
    if ((Test-Path $o1) -and (Test-Path $o2) -and (Get-Item $o1).Length -gt 0 -and
        (Get-FileHash $o1).Hash -eq (Get-FileHash $o2).Hash) { Pass $name }
    else { Fail $name 'two -c runs wrote different object files' }
    Remove-Quietly $o1
    Remove-Quietly $o2
}

# ---- stdout\: all of stdout, under the JIT and from -o, byte for byte ----

foreach ($f in (Get-ChildItem -Path 'tests\stdout\*.occ' | Sort-Object Name)) {
    $name = "stdout\$($f.Name)"
    if (Is-LinuxOnly $f.FullName) { Skip "$name (Linux only)"; continue }
    $expected = [System.IO.Path]::ChangeExtension($f.FullName, '.expected')
    $want = [Convert]::ToBase64String([System.IO.File]::ReadAllBytes($expected))
    $jit = Invoke-Program $occultc @($f.FullName) 20
    $img = Build-And-Run $f.FullName @() @() 20
    if ([Convert]::ToBase64String($jit.OutBytes) -ne $want) { Fail $name "stdout under the JIT differs from $(Split-Path $expected -Leaf)" }
    elseif ($img -eq $null) { Fail $name '-o did not build' }
    elseif ([Convert]::ToBase64String($img.OutBytes) -ne $want) { Fail $name "stdout from -o differs from $(Split-Path $expected -Leaf)" }
    else { Pass $name }
}

# ---- features\shared and features\windows: under the JIT and from -o ----

function Check-Run($r, $want, $want_err, [string]$how) {
    if ($r -eq $null) { return "$how did not build" }
    if ($r.TimedOut) { return "$how timed out" }
    if (Is-Crash $r) { return "$how $(Crash-Text $r)" }
    if ($want -ne $null -and (Low-Byte $r) -ne $want) { return "$how returned $(Low-Byte $r), expected $want" }
    foreach ($line in $want_err) {
        if (-not $r.Err.Contains($line)) { return "$how stderr lacks '$line'" }
    }
    return $null
}

function Run-Feature([System.IO.FileInfo]$f, [string]$dir) {
    $name = "$dir\$($f.Name)"
    if (Is-LinuxOnly $f.FullName) { Skip "$name (Linux only)"; return }
    $want = Want-Exit $f.FullName 1
    if ($want -eq $null) { $want = 0 }
    $want_err = Want-Lines $f.FullName 'STDERR' 8
    $why = Check-Run (Invoke-Program $occultc @($f.FullName) 20) $want $want_err 'the JIT run'
    if ($why -eq $null) { $why = Check-Run (Build-And-Run $f.FullName @() @() 20) $want $want_err 'the -o build' }
    if ($why -eq $null) { Pass $name } else { Fail $name $why }
}

foreach ($f in (Get-ChildItem -Path 'tests\features\shared\*.occ' | Sort-Object Name)) { Run-Feature $f 'features\shared' }
foreach ($f in (Get-ChildItem -Path 'tests\features\windows\*.occ' | Sort-Object Name)) { Run-Feature $f 'features\windows' }
Skip 'features\linux\ (Linux only)'

# ---- exit\: occultc and the -o build both exit with main's value ----

foreach ($f in (Get-ChildItem -Path 'tests\exit\*.occ' | Sort-Object Name)) {
    $name = "exit\$($f.Name)"
    if (Is-LinuxOnly $f.FullName) { Skip "$name (Linux only)"; continue }
    $want = Want-Exit $f.FullName 1
    $want_err = Want-Lines $f.FullName 'STDERR' 6
    $why = Check-Run (Invoke-Program $occultc @($f.FullName) 10) $want $want_err 'the JIT run'
    if ($why -eq $null) { $why = Check-Run (Build-And-Run $f.FullName @() @() 10) $want $want_err 'the -o build' }
    if ($why -eq $null) { Pass $name } else { Fail $name $why }
}

# ---- the parts that need Linux tools ----

Skip 'object\ (links ELF objects with cc)'
Skip 'coff\ (needs mingw-w64 and llvm-objdump; covered on Linux)'
Skip 'features\sharedlib_linux\ and features\sharedlib_windows\ (need a C compiler for their drivers)'
Skip 'asm crosscheck (needs GNU as)'
Skip 'build\*.sh (bash scripts; from Git Bash: OCCULTC=<occultc.exe> bash tests/build/<script>.sh)'

# ---- summary ----

Write-Host ""
Write-Host "========================================"
Write-Host "  Test Results Summary"
Write-Host "========================================"
Write-Host "Total tests:   $($script:total)"
Write-Host "Passed:        ${GREEN}$($script:passed)${NC}"
Write-Host "Failed:        ${RED}$($script:failed)${NC}"
Write-Host "Skipped:       ${YELLOW}$($script:skipped)${NC}"
Write-Host ""

if ($script:failed -gt 0) {
    Write-Host "========================================"
    Write-Host "  Failed Tests"
    Write-Host "========================================"
    foreach ($n in $script:failed_names) { Write-Host "${RED}x${NC} $n" }
    Write-Host ""
    Write-Host "========================================"
    Write-Host "  Error Details"
    Write-Host "========================================"
    foreach ($d in $script:details) { Write-Host $d; Write-Host "" }
    exit 1
}
Write-Host "${GREEN}All tests passed!${NC}"
exit 0
