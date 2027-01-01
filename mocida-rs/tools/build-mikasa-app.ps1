# Builds a Mikasa program with a MocidaUI interface into one executable, through LLVM.
#
#   build-mikasa-app.ps1 app.mika app.exe [-Gui] [-Features image,db]
#
# Locations come from the environment: MIKASA_SOURCE, MOCIDA_LIB_DIR and, for the webview,
# MOCIDA_WEBVIEW2_NUGET_DIR.
param(
    [Parameter(Mandatory)][string]$Source,
    [Parameter(Mandatory)][string]$Output,
    [switch]$Gui,
    [string[]]$Features = @('services')
)
$ErrorActionPreference = 'Stop'
foreach ($name in 'MIKASA_SOURCE', 'MOCIDA_LIB_DIR') {
    if (![Environment]::GetEnvironmentVariable($name)) { throw "Set $name." }
}
$Source = (Resolve-Path $Source).Path
$Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
& (Join-Path $PSScriptRoot 'use-local-mikasa.ps1')

Push-Location $env:MIKASA_SOURCE
cargo build --release -p mikasa-managed
Pop-Location
if ($LASTEXITCODE) { throw 'The Mikasa compiler did not build.' }
$targets = if ($env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR } else { Join-Path $env:MIKASA_SOURCE 'target' }

$workspace = Split-Path $PSScriptRoot
$hostTarget = Join-Path $workspace 'mui-managed/target/llvm'
Push-Location $workspace
$env:CARGO_PROFILE_RELEASE_OPT_LEVEL = 'z'
$env:CARGO_PROFILE_RELEASE_LTO = 'fat'
$env:CARGO_PROFILE_RELEASE_CODEGEN_UNITS = '1'
cargo rustc --release --manifest-path mui-managed/Cargo.toml --lib --crate-type staticlib `
    --target-dir $hostTarget --no-default-features --features ($Features -join ',')
Pop-Location
if ($LASTEXITCODE) { throw 'The MocidaUI host library did not build.' }

$cargoHome = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $HOME '.cargo' }
$dirs = @($env:MOCIDA_LIB_DIR)
$windows = Get-ChildItem (Join-Path $cargoHome 'registry/src') -Recurse -Filter windows.0.52.0.lib |
    Where-Object FullName -match 'x86_64_msvc' | Select-Object -First 1
if ($windows) { $dirs += $windows.DirectoryName }
if ($env:MOCIDA_WEBVIEW2_NUGET_DIR) {
    $loader = Get-ChildItem $env:MOCIDA_WEBVIEW2_NUGET_DIR -Recurse -Filter WebView2LoaderStatic.lib |
        Where-Object FullName -match 'x64' | Select-Object -First 1
    if ($loader) { $dirs += $loader.DirectoryName }
}
$libraries = @('mocida_native', 'mocida_native_scene3d', 'windows.0.52.0') + (
    'shell32 gdi32 user32 kernel32 d3d12 d3dcompiler shlwapi comctl32 ole32 oleaut32 uuid shcore ' +
    'advapi32 dwmapi windowscodecs msimg32 dwrite d2d1 d3d11 dxgi imm32 version winmm setupapi ' +
    'mfplat mfreadwrite mfuuid mf opengl32 secur32 ntdll cfgmgr32 credui dcomp synchronization ' +
    'winspool legacy_stdio_definitions bcrypt userenv ws2_32 dbghelp' -split ' ')
if ($loader) { $libraries += 'WebView2LoaderStatic' }
$arguments = @($dirs | ForEach-Object { "-L$_" }) + @($libraries | ForEach-Object { "-l$_" })
if ($Gui) { $arguments += '-Wl,/SUBSYSTEM:WINDOWS', '-Wl,/ENTRY:mainCRTStartup' }
# The host uses the version 6 common controls, which a program has to ask for.
$arguments += '-Wl,/MANIFEST:EMBED', "-Wl,/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'"

$env:MIKASA_LINK_ARGS = $arguments -join ';'
$env:MIKASA_RT_INIT = 'mikasa_ui_register'
$env:MIKASA_RT_LIB = Join-Path $hostTarget 'release/mui_managed.lib'
& (Join-Path $targets 'release/mikasa-managed.exe') build-llvm $Source $Output
if ($LASTEXITCODE) { throw 'The program did not build.' }
"$Output  $((Get-Item $Output).Length) bytes"
