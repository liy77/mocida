param([Parameter(Mandatory)][string]$Title, [Parameter(Mandatory)][int]$TestProcessId)
$ErrorActionPreference = "Stop"
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class MocidaTestWindow {
    [DllImport("user32", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string name);
    [DllImport("user32")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
    [DllImport("user32")] public static extern IntPtr GetDlgItem(IntPtr dlg, int id);
    [DllImport("user32", CharSet = CharSet.Unicode)] public static extern IntPtr SendMessageTimeout(
        IntPtr hwnd, uint msg, UIntPtr param, string text, uint flags, uint timeout, out UIntPtr result);
    [DllImport("user32", CharSet = CharSet.Unicode, EntryPoint = "SendMessageTimeoutW")]
    public static extern IntPtr ReadMessage(IntPtr hwnd, uint msg, UIntPtr param,
        StringBuilder text, uint flags, uint timeout, out UIntPtr result);
}
'@
$deadline = [DateTime]::UtcNow.AddSeconds(8)
do {
    $hwnd = [MocidaTestWindow]::FindWindow("Mocida.Native.Controls.v1", $Title)
    if ($hwnd -ne [IntPtr]::Zero) {
        $owner = 0
        [void][MocidaTestWindow]::GetWindowThreadProcessId($hwnd, [ref]$owner)
        if ($owner -ne $TestProcessId) { throw "Test window PID does not match" }
        $edit = [MocidaTestWindow]::GetDlgItem($hwnd, 101)
        $button = [MocidaTestWindow]::GetDlgItem($hwnd, 102)
        $label = [MocidaTestWindow]::GetDlgItem($hwnd, 100)
        $tabs = [MocidaTestWindow]::GetDlgItem($hwnd, 103)
        if ($edit -ne [IntPtr]::Zero -and $button -ne [IntPtr]::Zero -and $label -ne [IntPtr]::Zero -and $tabs -ne [IntPtr]::Zero) { break }
    }
    Start-Sleep -Milliseconds 35
} while ([DateTime]::UtcNow -lt $deadline)
if (!$edit -or !$button -or !$label -or !$tabs) { throw "Native fixture controls not found" }
$reply = [UIntPtr]::Zero
$typed = [string]::Concat("Caf", [char]0x00E9, " ", [char]0x6771, [char]0x4EAC, [char]0x90FD)
if ([MocidaTestWindow]::SendMessageTimeout($edit, 0x000c, [UIntPtr]::Zero, $typed, 2, 2000, [ref]$reply) -eq [IntPtr]::Zero) {
    throw "Native edit did not accept UTF-16 text"
}
$rendered = [Text.StringBuilder]::new(256)
if ([MocidaTestWindow]::ReadMessage($label, 0x000d, ([UIntPtr]::new([uint32]256)), $rendered, 2, 2000, [ref]$reply) -eq [IntPtr]::Zero -or
    $rendered.ToString() -cne "Echo $typed") {
    throw "JavaScript input listener did not update the actual native label"
}
# WM_KEYDOWN, VK_RIGHT on the real native tab control.
if ([MocidaTestWindow]::SendMessageTimeout($tabs, 0x0100, ([UIntPtr]::new([uint32]0x27)), $null, 2, 2000, [ref]$reply) -eq [IntPtr]::Zero) {
    throw "Native tabs did not accept the right-arrow key"
}
if ([MocidaTestWindow]::SendMessageTimeout($button, 0x00f5, [UIntPtr]::Zero, $null, 2, 2000, [ref]$reply) -eq [IntPtr]::Zero) {
    throw "Native button did not accept BM_CLICK"
}
