# Run from the extracted folder with install-mui-windows.ps1 -Runtime .\mui-native.exe
[CmdletBinding()]
param([string]$Runtime = (Join-Path $PSScriptRoot 'mui-native.exe'), [switch]$Unregister, [switch]$OpenDefaults)
$ErrorActionPreference = 'Stop'
$dir = Join-Path $env:LOCALAPPDATA 'Programs\MocidaUI'
$app = Join-Path $dir 'MocidaUI.exe'
$hostPath = Join-Path $dir 'mui-native.exe'
$classes = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Software\Classes')
$ext = $classes.CreateSubKey('.mui')
$prog = 'MocidaUI.Document'
$appKey = 'Applications\MocidaUI.exe'
$command = '"' + $app + '" "%1"'
function Set-MocidaClassValue([string]$Path,[string]$Name,[string]$Value) {
    $key = $classes.CreateSubKey($Path)
    try { $key.SetValue($Name,$Value,[Microsoft.Win32.RegistryValueKind]::String) }
    finally { $key.Close() }
}
$cu = [Microsoft.Win32.Registry]::CurrentUser
$registered = $cu.CreateSubKey('Software\RegisteredApplications')
$capPath = 'Software\MocidaUI\Capabilities'
$pathsKey = 'Software\Microsoft\Windows\CurrentVersion\App Paths\MocidaUI.exe'
if ($Unregister) {
    if ($registered.GetValue('MocidaUI') -eq $capPath) {
        $registered.DeleteValue('MocidaUI',$false)
        $cu.DeleteSubKeyTree($capPath,$false)
    }
    $appPath = $cu.OpenSubKey($pathsKey)
    if ($appPath) {
        $own = $appPath.GetValue('') -eq $app
        $appPath.Close()
        if ($own) { $cu.DeleteSubKeyTree($pathsKey,$false) }
    }
    if ($ext.GetValue('') -eq $prog) { $ext.DeleteValue('', $false) }
    $choices = $ext.OpenSubKey('OpenWithProgids',$true)
    if ($choices) { $choices.DeleteValue($prog,$false); $choices.Close() }
    foreach ($path in @($appKey,$prog)) {
        $key = $classes.OpenSubKey("$path\shell\open\command")
        if ($key) {
            $match = $key.GetValue('') -eq $command
            $key.Close()
            if ($match) { $classes.DeleteSubKeyTree($path,$false) }
        }
    }
} else {
    $source = (Get-Item -LiteralPath $Runtime).FullName
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    if ($source -ne $hostPath) { Copy-Item -LiteralPath $source -Destination $hostPath -Force }
    foreach ($notice in @('LICENSE.md','Rune-MIT.txt')) {
        $file = Join-Path (Split-Path -Parent $source) $notice
        if ((Test-Path -LiteralPath $file) -and ($file -ne (Join-Path $dir $notice))) {
            Copy-Item -LiteralPath $file -Destination $dir -Force
        }
    }
    if (!(Test-Path -LiteralPath $app)) {
        $launcher = @'
using System;
using System.Diagnostics;
using System.IO;
using System.Windows.Forms;
[assembly: System.Reflection.AssemblyTitle("MocidaUI")]
[assembly: System.Reflection.AssemblyProduct("MocidaUI")]
class MocidaLauncher {
    [STAThread] static int Main(string[] args) {
        try {
            if (args.Length != 1 || !String.Equals(Path.GetExtension(args[0]), ".mui", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Selecione um documento .mui para abrir.");
            string file = Path.GetFullPath(args[0]);
            using (FileStream f = File.OpenRead(file)) {
                if (f.ReadByte() == 77 && f.ReadByte() == 90)
                    throw new InvalidDataException("O arquivo \u00e9 um recurso bin\u00e1rio do Windows.");
            }
            var info = new ProcessStartInfo(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "mui-native.exe"), "\"" + file + "\"");
            info.WorkingDirectory = Path.GetDirectoryName(file);
            info.UseShellExecute = false;
            info.CreateNoWindow = true;
            info.RedirectStandardError = true;
            using (var p = Process.Start(info)) {
                string message = p.StandardError.ReadToEnd();
                p.WaitForExit();
                if (p.ExitCode != 0) throw new Exception(message.Length > 0 ? message : "Falha ao abrir o documento.");
            }
            return 0;
        } catch(Exception ex) {
            MessageBox.Show(ex.Message, "MocidaUI", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return 1;
        }
    }
}
'@
        Add-Type -Language CSharp -TypeDefinition $launcher -ReferencedAssemblies System.Windows.Forms -OutputAssembly $app -OutputType WindowsApplication
    }
    $previous = [Microsoft.Win32.Registry]::ClassesRoot.OpenSubKey('.mui')
    $choice = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.mui\UserChoice')
    if ((!$previous -or !$previous.GetValue('')) -and (!$choice -or !$choice.GetValue('ProgId'))) {
        $ext.SetValue('', $prog)
    }
    Set-MocidaClassValue $prog '' 'MocidaUI'
    Set-MocidaClassValue "$prog\DefaultIcon" '' ('"' + $app + '",0')
    Set-MocidaClassValue "$prog\shell\open\command" '' $command
    Set-MocidaClassValue $appKey 'FriendlyAppName' 'MocidaUI'
    Set-MocidaClassValue "$appKey\SupportedTypes" '.mui' ''
    Set-MocidaClassValue "$appKey\shell\open\command" '' $command
    Set-MocidaClassValue '.mui\OpenWithProgids' $prog ''
    Set-MocidaClassValue "$prog\Application" 'ApplicationName' 'MocidaUI'
    Set-MocidaClassValue "$prog\Application" 'ApplicationIcon' ('"' + $app + '",0')
    Set-MocidaClassValue "$prog\shell" '' 'open'
    Set-MocidaClassValue "$appKey\DefaultIcon" '' ('"' + $app + '",0')
    $appPath = $cu.CreateSubKey($pathsKey)
    $appPath.SetValue('', $app)
    $appPath.Close()
    $caps = $cu.CreateSubKey($capPath)
    $caps.SetValue('ApplicationName','MocidaUI')
    $caps.SetValue('ApplicationDescription','MocidaUI - Runtime de interfaces .mui')
    $caps.SetValue('ApplicationIcon',('"' + $app + '",0'))
    $types = $caps.CreateSubKey('FileAssociations')
    $types.SetValue('.mui',$prog)
    $types.Close()
    $caps.Close()
    $registered.SetValue('MocidaUI',$capPath)
    Write-Output $app
}
$registered.Close()
$ext.Close()
$classes.Close()
Add-Type -Namespace Mocida -Name ShellChange -MemberDefinition '[System.Runtime.InteropServices.DllImport("shell32.dll")] public static extern void SHChangeNotify(int id, uint flags, System.IntPtr a, System.IntPtr b);'
[Mocida.ShellChange]::SHChangeNotify(0x08000000,0,[IntPtr]::Zero,[IntPtr]::Zero)

if ($OpenDefaults -and !$Unregister) {
    Start-Process -WindowStyle Normal -FilePath 'ms-settings:defaultapps?registeredAppUser=MocidaUI'
}
