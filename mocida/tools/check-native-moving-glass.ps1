# Verify the fixture using only messages to our own hidden process.
# No desktop pointer movement or screen capture.
param([Parameter(Mandatory = $true)][string]$Executable)

$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class MoveProbe {
    [StructLayout(LayoutKind.Sequential)] public struct Rect {public int Left,Top,Right,Bottom;}
    private delegate bool EnumProc(IntPtr w, IntPtr unused);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumProc callback, IntPtr unused);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern int GetClassName(IntPtr w,StringBuilder name,int count);
    public static IntPtr FindFixture(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((window, unused) => {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (pid != owner) return true;
            var name = new StringBuilder(128);
            if (GetClassName(window, name, name.Capacity) == 0 ||
                name.ToString() != "Mocida.Native.Controls.v1") return true;
            found = window;
            return false;
        }, IntPtr.Zero);
        return found;
    }
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr w,out uint pid);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr w,int id);
    [DllImport("user32.dll",EntryPoint="SendMessageW",CharSet=CharSet.Unicode)] public static extern IntPtr SendMessageText(IntPtr w,uint msg,IntPtr n,StringBuilder s);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr w,out Rect r);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr w);
    [DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr w,uint msg,IntPtr wp,IntPtr lp);
    public static IntPtr Pack(int x,int y){return new IntPtr(x&65535 | (y&65535)<<16);}
}
"@
function Read-Label([IntPtr]$w) {
    $text = [Text.StringBuilder]::new(64)
    $null = [MoveProbe]::SendMessageText($w,13,[IntPtr]64,$text)
    $text.ToString()
}
$exe = (Resolve-Path -LiteralPath $Executable).Path
$sample = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../mui/examples/native_moving_glass.mui')).Path
$previous = $env:MOCIDA_WINDOW_HIDDEN
$env:MOCIDA_WINDOW_HIDDEN = '1'
$process = Start-Process $exe -ArgumentList @('"' + $sample + '"') -WindowStyle Hidden -PassThru
$window = [IntPtr]::Zero
try {
    for ($i=0; $i -lt 50 -and $window -eq [IntPtr]::Zero -and !$process.HasExited; ++$i) {
        $window = [MoveProbe]::FindFixture([uint32]$process.Id)
        if ($window -eq [IntPtr]::Zero) { Start-Sleep -Milliseconds 100 }
    }
    [uint32]$ownedPid = 0
    if ($window -ne [IntPtr]::Zero) { $null = [MoveProbe]::GetWindowThreadProcessId($window, [ref]$ownedPid) }
    if ($ownedPid -ne $process.Id) { $window = [IntPtr]::Zero; throw 'Could not find our hidden application window' }
    $glass = [MoveProbe]::GetDlgItem($window,106)
    $area = [MoveProbe]::GetDlgItem($window,107)
    $label = [MoveProbe]::GetDlgItem($window,108)
    foreach ($element in @($glass,$area,$label)) {if ($element -eq [IntPtr]::Zero){throw 'Missing native component'}}
    $scale = [MoveProbe]::GetDpiForWindow($window) / 96.0
    $first = Read-Label $label
    if ($first -ne 'Lens: 14,38') { throw "Unexpected initial label $first" }
    $start = [MoveProbe+Rect]::new(); $end = [MoveProbe+Rect]::new()
    $null = [MoveProbe]::GetWindowRect($glass,[ref]$start)
    $null = [MoveProbe]::SendMessage($area,513,[IntPtr]1,[MoveProbe]::Pack(60*$scale,35*$scale))
    $null = [MoveProbe]::SendMessage($area,512,[IntPtr]1,[MoveProbe]::Pack(195*$scale,57*$scale))
    $mid = Read-Label $label
    if ($mid -notmatch '^Lens: (148|149|150),(59|60|61)$') { throw "Wrong captured drag: $mid" }
    $null = [MoveProbe]::GetWindowRect($glass,[ref]$end)
    if ($end.Left -le $start.Left + 120*$scale -or $end.Top -le $start.Top + 16*$scale) { throw 'The native lens did not move with its signal label' }
    $null = [MoveProbe]::SendMessage($area,512,[IntPtr]1,[MoveProbe]::Pack(610*$scale,560*$scale))
    $clipped = Read-Label $label
    if ($clipped -notmatch '^Lens: (289|290|291),82$') {throw "Wrong clipped drag: $clipped"}
    $null = [MoveProbe]::SendMessage($area,514,[IntPtr]0,[MoveProbe]::Pack(70*$scale,35*$scale))
    $null = [MoveProbe]::SendMessage($area,512,[IntPtr]0,[MoveProbe]::Pack(20*$scale,20*$scale))
    if ((Read-Label $label) -ne $clipped) { throw 'Capture survived release' }
    "$first -> $mid -> $clipped; same HWND moved, release stopped updates"
}
finally {
    if ($window -ne [IntPtr]::Zero) { $null = [MoveProbe]::SendMessage($window,16,[IntPtr]0,[IntPtr]0) }
    if (!$process.WaitForExit(5000)) { Stop-Process -InputObject $process }
    $env:MOCIDA_WINDOW_HIDDEN = $previous
}
