# iOS port (experimental)

**State:** the app builds with Xcode's SDK. In the simulator it starts, brings up the renderer and sound, and stops where
the game asks for its data (`run-simulator.sh`). It has not run on a device or with the game's data. No game data is included: the app imports the player's own Campaign Disc 1.

## How it is built

| Part | Compiled as |
| --- | --- |
| `src/`, `port/sdk/*/*.cpp`, `port/probe/extra` (MS C++ ABI) | clang for `aarch64-pc-windows-msvc-elf` → bitcode → `ms-retarget` → llc, Mach-O |
| Host runtime, data conversion, renderer | clang for iOS → bitcode → `ms-retarget --host` → llc |
| `port/sdk/apple/ios/*.m` (UIKit, controllers, sound) | Xcode's clang |

`ms-retarget.cpp` and `platform_ios.h` say why. Vulkan runs on Metal through MoltenVK, bundled as a framework.

- **Without a Mac:** run the *iOS* workflow on GitHub and download `Halo3ODST-iOS`.
- **On a Mac:** the sources must be on a case-sensitive volume (Disk Utility: APFS, case-sensitive), as some headers'
  names differ only in case. Then
  `python3 port/build/ios/build.py --out build-ios --llvm <LLVM 22>/bin --moltenvk <…>/ios-arm64/MoltenVK.framework`
- **On any system,** all but the UIKit side: `python3 port/build/ios/build.py --out build-ios --check <zig>/lib`

## Installing

The `.ipa` is not signed. AltStore, SideStore or Sideloadly install it with a free Apple ID (it then has to be renewed
every seven days). The entitlements ask for a higher memory limit; a signing service may drop them.

With the secrets `SIDEFEED_URL` and `SIDEFEED_UPLOAD_KEY`, the workflow also publishes the app to a SideFeed server, which
SideStore installs and updates it from.

The app holds the Performance shaders, which `build.py` takes out of the project's Android release. At first start it asks
for the game: an ISO, or the folder an Xbox 360 makes when it installs the disc to a USB drive
(Game Details, Install): a file named with letters and digits, beside a folder of the same name ending in `.data`. Settings are in `halo3_odst.ini` and the log in `odst_log.txt`, both in the app's folder in Files.

## Not done

- Xbox Live (needs a TLS library), microphone, HD fonts, clipboard, controller vibration.
- Pipelines are not compiled ahead in the launcher as on Android, so expect hitches the first time something is drawn.
