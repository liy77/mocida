# Builds against the Mikasa checkout named by MIKASA_SOURCE instead of GitHub.
# Writes .cargo/config.toml here, which Git ignores; cargo reads it when it runs inside mocida-rs.
$ErrorActionPreference = 'Stop'
$source = $env:MIKASA_SOURCE
if (!$source -or !(Test-Path (Join-Path $source 'crates/mikasa-syntax/Cargo.toml'))) {
    throw 'Set MIKASA_SOURCE to your Mikasa checkout.'
}
$root = (Resolve-Path $source).Path -replace '\\', '/'
$config = Join-Path (Split-Path $PSScriptRoot) '.cargo/config.toml'
New-Item -ItemType Directory -Force (Split-Path $config) | Out-Null
$lines = @('[patch."https://github.com/liy77/mikasa"]')
foreach ($crate in 'mikasa-syntax', 'mui-syntax', 'mikasa-managed') {
    $lines += "$crate = { path = `"$root/crates/$crate`" }"
}
Set-Content $config $lines
"Mikasa: $root"
