# Fix - crush on change equip

Source code for the SKSE plugin distributed on [Nexus Mods](https://www.nexusmods.com/skyrimspecialedition/mods/201287). The 1.0.5 installer offers two game-specific DLLs:

| Source directory | Skyrim | SKSE | DLL code version | Status |
| --- | --- | --- | --- | --- |
| `src/1.6.1170` | Steam 1.6.1170 | 2.2.8 | 1.0.0 | Previously accepted in game |
| `src/1.7.104` | Steam 1.7.104 | 2.3.1, Address Library V5 | 1.0.1 | Built and tested offline; game tested, as reported by the mod author |

The plugin guards borrowed inventory `ExtraDataList` references while the inventory menu updates after equipment changes. The original crash log showed `EXCEPTION_ACCESS_VIOLATION` at `SkyrimSE.exe+0155024` on Skyrim 1.6.1170. That address is specific to the old executable and is not a signature for 1.7.104. The specific writer responsible for the original invalid reference was not proven.

## Build

Requires Windows x64, Visual Studio with C++ support, CMake 3.26+, CommonLibSSE NG, DirectXTK, and the corresponding SKSE and Address Library headers/resources. MinHook is included under `vendor/minhook` with its license.

From PowerShell, run one of:

```powershell
./src/1.6.1170/Build.ps1 -DependencyPrefix 'C:/path/to/vcpkg_installed/x64-windows-static'
./src/1.7.104/Build.ps1 -DependencyPrefix 'C:/path/to/vcpkg_installed/x64-windows-static'
```

`Build.ps1` configures, builds and runs the three CTest groups. The build output is under the selected version's `build-native/package/Release/SKSE/Plugins`. The two source directories are separate because their SKSE runtime declarations differ. Do not substitute the 1.6.1170 DLL on 1.7.104 or vice versa.

This repository contains source and tests, not game executables, Address Library binaries, crash logs or packaged DLLs. The installer archive is distributed separately on Nexus Mods. No hash of a library is used as a runtime compatibility condition.

## Third-party code

`vendor/minhook` is MinHook by Tsuda Kageyu; its `LICENSE.txt` includes the Hacker Disassembler Engine notice for Vyacheslav Patkov. CommonLibSSE NG, spdlog, fmt, DirectXTK, DirectXMath and rapidcsv are build dependencies or transitive dependencies and are not vendored here. This repository does not grant a separate license for the original plugin code.
