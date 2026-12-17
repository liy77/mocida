# Downstream native acceptance: Range Lab

Range Lab is a fictional settings menu and camera preview, not a game port. It uses one [MUI document](../../mui/examples/native_downstream_acceptance.mui) and the same local PNG, Orbitron TTF and OBJ in both backends.

Run on Windows with the full SDL `mui-dev.exe` and the standalone `mui-native.exe` built with `standalone-native,native-scene3d`. Prefer building both from the same revision. The verifier records hashes of binaries, SDL runtime DLLs, source and assets, checks that inputs stayed unchanged and copies the source/assets to a temporary directory.

```powershell
py -3 mocida/tools/verify-downstream-acceptance.py `
  --sdl path/to/mui-dev.exe --native path/to/mui-native.exe `
  --pe-inspector "C:/Program Files/LLVM/bin/llvm-readobj.exe" `
  --artifacts build/range-lab-evidence
```

`--pe-inspector` verifies direct PE imports include USER32/D3D12 and no SDL or mocida.dll dependency. It defaults to `llvm-readobj` on PATH if available. `--artifacts` is optional and needs Pillow to validate SDL's internal frame readbacks. The output folder must be new or empty.

## What passes

Both hidden applications start with the default state. The test changes camera yaw, selects the next tab, reveals a clipped calibration button by scrolling, applies that action, edits the profile to `Árvore 7` and applies the profile. It checks every intermediate state, including the final state:

```text
STATE: Árvore 7 | tab 1 | yaw 12 | calibrated 1 | applied 1
```

The SDL driver uses the existing SDL event-script path. The Win32 driver sends messages only to HWNDs belonging to the process it starts. It verifies that the calibration button moves into its actual viewport before sending the click, and that Windows' Unicode edit updates the model. The harness does not use the desktop pointer, focus, clipboard, screen capture or global input injection. Selection uses a click in SDL and an arrow key in Win32; scrolling uses SDL's wheel handler and the Win32 scrollbar command. These are equivalent actions, not identical hardware event streams.

The strict launcher is also run against three isolated copies, each omitting one of the PNG, TTF or OBJ. Each missing input must fail before the UI mounts rather than silently substituting a default asset.

SDL's capture checks that the authored image is nonblank and camera motion changes pixels inside the mesh viewport. The standalone native probe separately requires actual D3D12 submissions for both an initial frame and a changed camera frame. The existing native Canvas tests cover pixels and clipping directly; this fixture mounts Canvas alongside the scene. It does not compare native versus SDL scene pixels: a hidden Win32 `PrintWindow` returned success but only a flat color in both asset and 3D regions. No such unusable native screenshot is published as a comparison.

## What is not covered

No persistent preferences, save/load, audio output, project or game access, physics, production lighting/shadows, GPU throughput, or end-to-end visual parity. The “Audio” tab label is just a setting category; profile settings are in-memory signals. Windows is the only automation driver here. The generic native component and renderer platform suites still own Linux/macOS verification.
