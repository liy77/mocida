# Compile mocida Scene3D SPIR-V (Vulkan SDK glslangValidator).
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$glslang = "C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe"
if (!(Test-Path $glslang)) { throw "glslangValidator not found at $glslang" }

function Compile-Vert($name) {
  & $glslang -V -S vert "$here\$name.vert" -o "$here\$name.vert.spv" --quiet
  if ($LASTEXITCODE -ne 0) { throw "vert compile failed: $name" }
}
function Compile-Frag($name) {
  & $glslang -V -S frag "$here\$name.frag" -o "$here\$name.frag.spv" --quiet
  if ($LASTEXITCODE -ne 0) { throw "frag compile failed: $name" }
}

Compile-Vert "fullscreen"
Compile-Vert "mesh"
Compile-Frag "mesh"
Compile-Vert "mesh_material"
Compile-Frag "mesh_material"
Compile-Vert "mesh_material_revz"
Compile-Frag "mesh_material_revz"
Compile-Frag "scene_fxaa"
Compile-Frag "post_fx"
Compile-Frag "post_bloom_extract"
Compile-Frag "post_blur"
Compile-Frag "post_bloom_combine"
Compile-Frag "fsr1_easu"
Compile-Frag "fsr1_rcas"
Compile-Frag "decal_project"
Copy-Item "$here\fullscreen.vert.spv" "$here\fsr1_fullscreen.vert.spv" -Force
Write-Host "All Scene3D SPIR-V ready."
