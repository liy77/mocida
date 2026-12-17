# Hidden Windows working-set and idle-CPU comparison. No desktop or window lookup.
param(
    [string]$MuiDev = "$PSScriptRoot/../../mocida-rs/target/release/mui-dev.exe",
    [ValidateRange(1, 20)][int]$Rounds = 3,
    [ValidateSet("Studio", "Controls", "FieldSettings")][string]$Fixture = "Studio"
)
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'This comparison requires Windows.' }
$root = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
$exe = (Resolve-Path -LiteralPath $MuiDev).Path
if ([IO.Path]::GetFileName($exe) -ne 'mui-dev.exe') { throw 'Expected mui-dev.exe.' }
$work = Join-Path $root 'mui/examples'
$sample = switch ($Fixture) {
    'Studio' { 'native_studio.mui' }
    'Controls' { 'native_controls.mui' }
    'FieldSettings' { 'native_field_settings.mui' }
}
$inputs = @($exe, (Join-Path $work $sample))
if ($Fixture -eq 'Studio') {
    foreach ($asset in 'orbit.png', 'Orbitron-Medium.ttf') {
        $inputs += Join-Path $work "assets/native-studio/$asset"
    }
}
foreach ($name in 'mocida.dll', 'SDL3.dll', 'SDL3_image.dll', 'SDL3_ttf.dll') {
    $dll = Join-Path (Split-Path -Parent $exe) $name
    if (Test-Path -LiteralPath $dll) { $inputs += $dll }
}
$before = (Get-FileHash -LiteralPath $inputs).Hash -join ':'

function Measure-HostRun([string]$mode) {
    $info = [Diagnostics.ProcessStartInfo]::new($exe, $sample)
    $info.WorkingDirectory = $work
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($name in @($info.EnvironmentVariables.Keys)) {
        if ($name -match '^(MOCIDA_|MOCIDAD_|MUI_DEV_)') { $info.EnvironmentVariables.Remove($name) }
    }
    $info.EnvironmentVariables['MOCIDA_WINDOW_HIDDEN'] = '1'
    $info.EnvironmentVariables['MOCIDA_NO_CONSOLE'] = '1'
    $info.EnvironmentVariables['MOCIDA_UI_BACKEND'] = if ($mode -eq 'sdl') { 'sdl' } else { 'native' }

    Write-Verbose "Sampling $mode"
    $child = [Diagnostics.Process]::Start($info)
    try {
        # Discard logs. Only the reported backend is used as a readiness signal.
        $null = $child.StandardOutput.BaseStream.CopyToAsync([IO.Stream]::Null)
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $renderer = 'system controls'
        while ($true) {
            $line = $child.StandardError.ReadLineAsync()
            $left = 30000 - [int]$clock.ElapsedMilliseconds
            if ($left -le 0 -or !$line.Wait($left)) { throw "Timed out waiting for $mode." }
            if ($null -eq $line.Result) { throw "Host exited before reporting $mode." }
            if ($line.Result -match 'SDL renderer:\s*([\w-]+)') { $renderer = $Matches[1] }
            if ($line.Result -match 'mui-dev: ui-backend=(\w+)') { $actual = $Matches[1]; break }
        }
        if ($actual -ne $mode) { throw "Expected $mode, got $actual." }
        $null = $child.StandardError.BaseStream.CopyToAsync([IO.Stream]::Null)
        Start-Sleep -Seconds 2
        $child.Refresh()
        $start = $child.TotalProcessorTime
        Start-Sleep -Milliseconds 1000
        $child.Refresh()
        if ($child.HasExited) { throw "Host exited while sampling $mode." }
        [pscustomobject]@{
            Backend = $actual
            Renderer = $renderer
            WorkingSetMiB = $child.WorkingSet64 / 1MB
            IdleCpuMs = ($child.TotalProcessorTime - $start).TotalMilliseconds
        }
    } finally {
        # Stop only the disposable hidden process we started, never a matching name.
        try {
            if (!$child.HasExited) { $child.Kill() }
            if (!$child.WaitForExit(30000)) { throw 'Could not stop the test process.' }
            Write-Verbose "Stopped $mode test process"
        } finally { $child.Dispose() }
    }
}

# Warm both paths once. ABBA alternation gives two samples per path per round.
$null = Measure-HostRun win32
$null = Measure-HostRun sdl
$runs = foreach ($round in 1..$Rounds) {
    foreach ($mode in 'win32', 'sdl', 'sdl', 'win32') { Measure-HostRun $mode }
}
if ($before -ne ((Get-FileHash -LiteralPath $inputs).Hash -join ':')) {
    throw 'Inputs changed during the run. Rebuild and retry.'
}
foreach ($mode in 'win32', 'sdl') {
    $rows = @($runs | Where-Object Backend -EQ $mode)
    $renderers = @($rows.Renderer | Sort-Object -Unique)
    if ($renderers.Count -ne 1) { throw "Renderer changed during $mode samples." }
    $ws = $rows.WorkingSetMiB | Sort-Object
    $cpu = $rows.IdleCpuMs | Sort-Object
    [pscustomobject]@{
        Fixture = $sample
        Backend = $mode
        Renderer = $renderers[0]
        Samples = $rows.Count
        MedianWorkingSetMiB = [Math]::Round(($ws[$Rounds - 1] + $ws[$Rounds]) / 2, 2)
        MedianIdleCpuMs = [Math]::Round(($cpu[$Rounds - 1] + $cpu[$Rounds]) / 2, 2)
    }
}
