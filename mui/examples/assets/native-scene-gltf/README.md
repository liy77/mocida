# Native Scene3D glTF fixtures

These original test assets contain one indexed quad with four float XYZ positions,
four normalized UV pairs and six unsigned 16-bit indices. The Root/Card node
hierarchy exercises composed translation and scale.

- external.gltf uses the local card.bin and a 2×2 opaque RGBA PNG with a
  percent-encoded space in its URI.
- embedded.glb embeds the same geometry and an RGBA PNG, reflects the child
  transform, and uses BLEND with a material alpha factor of 0.8.

Both declare KHR_materials_unlit. These are renderer fixtures, not third-party
models or screenshots.
