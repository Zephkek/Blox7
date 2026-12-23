<p>
  <img src="win/studio7/studio7.png" width="72" align="right" alt="Studio7 logo">
  <img src="win/blox7/blox7.png" width="72" align="right" alt="Blox7 logo">
</p>

# Blox7 and Studio7

Roblox ended support for Windows 7 and 8.1 in January 2025. Blox7 gets them playing again by running the Android
version of Roblox as an ordinary Windows process. There is no emulator or virtual machine involved, and it works on
Windows XP x64, Vista, 10 and 11 too.

<p align="center">
  <img src="docs/windows7.jpg" alt="Roblox running on Windows 7 Ultimate">
</p>

<p align="center">
  <img src="docs/windowsxp.jpg" alt="Roblox running on Windows XP Professional x64 Edition">
</p>

<p align="center">
  <img src="docs/bedwars.jpg" width="32%" alt="BedWars">
  <img src="docs/shooter.png" width="32%" alt="yahu tactical shooter">
  <img src="docs/lobby.jpg" width="32%" alt="A murder mystery lobby">
</p>

Studio7 is the second program here, and it runs Roblox Studio on Windows Vista, 7, 8 and 8.1. It works on 10 and 11
too.

<p align="center">
  <img src="docs/studio7fanart.jpg" alt="Roblox Studio running on Windows 7">
</p>

## Download

Both are on the [latest release](https://github.com/Zephkek/Blox7/releases/latest) page, one exe each. You only need
to download them once, they update themselves.

Run `Blox7.exe` and press Play. The first start downloads Roblox (about 160 MB), then you sign in inside the Roblox
window. It needs 64-bit Windows XP SP2, Vista SP2 or newer, and a graphics card with Vulkan, OpenGL or DirectX 9.
The oldest cards that work are the GeForce 6, Radeon HD 2000 and Intel GMA X3000. On Vista the first start offers to
install Microsoft's Platform Update, and you don't need an extended kernel or VxKex.

Run `Studio7.exe` and press Install. It downloads Roblox Studio (about 570 MB). It needs 64-bit Windows Vista SP2, 7 SP1,
8, 8.1, 10 or 11, and on Vista it offers the Platform Update first, same as Blox7.

Both need the WebView2 Runtime for the sign-in page. On Windows Vista, 7, 8 and 8.1 they set up WebView2 109 by
themselves, and Blox7 does it on XP too. Studio7 also does it on 10 and 11 when WebView2 is missing, like on Tiny10
and other stripped-down copies.

Studio7 also runs on N editions of Windows, which come without the media features. Videos in Studio don't play
until those are added, and Studio7 offers to add them.

## Discord

There's a [Discord server](https://discord.gg/UnCqMfBW6A) for Blox7 and Studio7. Come by if something doesn't work,
or if you want to try test builds before they're released.

## The launchers

<p align="center">
  <img src="docs/launchers.png" alt="The Blox7 and Studio7 launchers, each above its settings window">
</p>

<p align="center">
  <img src="docs/ui-effects.png" width="32%" alt="Blox7's Effects settings">
  <img src="docs/ui-mods.png" width="32%" alt="Blox7's Mods settings">
  <img src="docs/ui-device.png" width="32%" alt="Blox7's Device settings">
</p>

## Building

The build runs on Windows. Blox7 needs Python 3, CMake, Ninja, the Android NDK r28c, llvm-mingw, the WebView2 SDK
and the AOSP bionic sources. The scripts look for these under `D:\toolchains`. Set `BLOX7_NDK`, `BLOX7_MINGW`,
`BLOX7_AOSP`, `BLOX7_DEPS_SRC` or `BLOX7_WEBVIEW2_SDK` if yours are somewhere else.

```bash
python win/tools/deps.py
python win/tools/build.py libc
python win/tools/build.py boot
python win/tools/build.py bridge-sources
python win/tools/build.py bridges
python win/tools/build.py webview
python win/tools/runtime-build.py
python win/tools/build.py blox7
```

Run them in that order. The last one writes `win/out/release/Blox7.exe` and needs the BearSSL 0.6 sources in
`bearssl` and the LZMA SDK 25.01 in `lzma` under `BLOX7_DEPS_SRC`. The Direct3D 9 renderer isn't in this repository,
your build works without it.

Studio7 is one step and doesn't need any of the steps above. It only needs llvm-mingw and, under `BLOX7_DEPS_SRC`,
the zlib sources in `zlib`, BearSSL 0.6 in `bearssl` and the LZMA SDK 25.01 in `lzma`.

```bash
python win/tools/build.py studio7
```

That writes `win/out/release/Studio7.exe`.

## License

Copyright 2026 Zeph, Apache 2.0, see [LICENSE](LICENSE). If you ship something with Blox7 or Studio7 code in it, the
[NOTICE](NOTICE) text and the copyright lines have to go with it, that's section 4 of the license. Bundled third-party
code keeps its own license. Blox7's Android runtime is based on [Mocktail](https://github.com/komaruworld/mocktail).

Blox7 and Studio7 are not affiliated with Roblox Corporation or Microsoft.
