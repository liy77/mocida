# Rebuild the Direct3D 12 equivalents of the Scene3D SPIR-V shaders.
$ErrorActionPreference = "Stop"
$hlsl = [IO.Path]::GetTempFileName()
try {
  foreach ($file in Get-ChildItem -LiteralPath $PSScriptRoot -Filter '*.spv' -File) {
    $stage = switch ([IO.Path]::GetExtension($file.BaseName)) {
      '.vert' { 'vs_6_0' }
      '.frag' { 'ps_6_0' }
      default { continue }
    }
    if (!$stage) { continue }
    $output = [IO.Path]::ChangeExtension($file.FullName, 'dxil')
    & spirv-cross $file.FullName --hlsl --shader-model 60 --output $hlsl
    if ($LASTEXITCODE) { throw "SPIRV-Cross failed for $file" }
    & dxc -T $stage -E main -O3 -Fo $output $hlsl
    if ($LASTEXITCODE) { throw "DXC failed for $file" }
  }
} finally {
  Remove-Item -LiteralPath $hlsl
}
