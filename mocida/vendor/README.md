# SDL and USB input on Windows

The Windows build uses the unmodified [SDL 3.4.22 release archive](https://github.com/libsdl-org/SDL/releases/tag/release-3.4.22) in this directory. The SHA-256 check and build-tree adaptation are in SDL3.cmake. See SDL3-LICENSE.txt for the zlib license.

The engine keeps its own D3D12 depth and PBR renderer from SDL/src/render/direct3d12. The build copies that backend into the extracted tree and maps the previous sampler address field to SDL 3.4. Mocida uses matching U and V modes. The original archive is untouched. The older source tree remains available with MOCIDA_MODERN_GAMEPADS=OFF.

Windows x64 builds link dynamically to [libusb 1.0.30](https://github.com/libusb/libusb/releases/tag/v1.0.30). The header, import library, README and replaceable DLL are from the official VS2022 MS64 distribution (7z SHA-256 7fb1dfec805b97983763d7d0ae244320da12add1003d4249c96cc4d586398c79). The unmodified source archive is libusb-1.0.30.tar.bz2 (SHA-256 fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf). Keep libusb-1.0.dll with SDL3.dll and distribute the license in libusb/COPYING and corresponding source.

Gamepad signals are connected for device presence, active for the last input method, model for the device label, kind for the button layout, name for the SDL name and leftTrigger for a held left trigger. A first meaningful input on another controller selects it. Switch 2 needs USB access through libusb on this SDL release. Steam Input or driver emulation can expose a different controller identity.
