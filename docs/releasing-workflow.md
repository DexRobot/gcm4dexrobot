# Releasing GCM4DexRobot

## Release artifacts

Publish versioned artifacts with `SHA256SUMS.txt`, release notes/known issues,
installation instructions and matching source. Build Linux packages separately
for each supported distribution/version and CPU architecture; a package built
on one distribution is not automatically compatible with another.

| Platform | End-user deliverables |
| --- | --- |
| Windows x64 | `setup.exe`, `README-Windows.md`, checksums and release notes |
| Debian/Ubuntu | `.deb`, checksums, installation instructions and release notes |
| RPM distributions | `.rpm`, checksums, installation instructions and release notes |
| Source | Versioned source archive including exact SOEM submodule contents, licenses, build/packaging scripts, schemas, examples and docs |

Optional Windows SDK: public `include/grcm_ipc.h`, matching
`grcm_ipc_client.dll` and import library `grcm_ipc_client.lib`,
`proto/gcm_ipc.proto`, client examples and API docs. This SDK is separate from
the current end-user installer.

## Windows build and package

Requirements: Visual Studio 2022 C++ x64 tools/SDK, CMake >=3.28, vcpkg Protobuf,
a matching Qt MSVC x64 kit and Inno Setup 6. Run from the repository root:

```powershell
./scripts/build-windows-setup.ps1
ctest --test-dir build/installer -C Release --output-on-failure
./scripts/check-no-npcap.ps1 -Root build/installer/bin/Release
Get-FileHash build/setup/setup.exe -Algorithm SHA256
```

The build script accepts `-QtRoot`, `-VcpkgRoot` and `-Compiler`. Rename/copy the
result to a versioned release directory without changing the build inputs.
Include `docs/README-Windows.md` beside the installer as `README-Windows.md`. Sign the installer using
your organization's signing process if available; the current output is unsigned.

The setup payload contains:

```text
GCM4DexRobot.exe
GCM4DRConfigGui.exe
GCMCliConsoleGUI.exe
GRCMShmClient.exe
grcm_ipc_client.dll
libprotobuf.dll, abseil_dll.dll
Qt6 runtime DLLs and deployed graphics dependencies
platforms/qwindows.dll, styles/*.dll
scripts/windows-service.ps1, scripts/install-service.ps1
LICENSE.md, third-party-notices/, docs/, README-Windows.md
```

Configuration is initialized under `%ProgramData%\DexRobot\GCM\config` from
`gcm4dr.windows.ini` and `devices.ini`; paths are generated on the destination,
not copied as developer-specific absolute paths. The service option is checked
by default and can be disabled. Setup enumerates physical Ethernet candidates.
Service registration does not immediately start hardware communication.

A portable ZIP needs the same executables/DLLs/plugin directories, configuration,
service scripts, docs and notices. Do not distribute test executables, PDB/build
caches, local logs, local hardware-test configurations or developer paths.

Npcap and the Microsoft Visual C++ x64 runtime are external prerequisites.
Never bundle `wpcap.dll`, `Packet.dll`, Npcap drivers/installers or Npcap SDK
payloads. Legacy WinPcap/libpcap files inside SOEM have their own notices and
must not be confused with Npcap. Run the payload audit on the final staged tree.

## Linux build and package

Install CMake >=3.28, a C++20 compiler, Protobuf compiler/development libraries,
and Qt Widgets development libraries for GUI builds. Debian packaging also
needs `dpkg-dev`; RPM packaging needs `rpm-build`. CPack ships with CMake.
Run on the target distribution as a normal build user:

```bash
VERSION=1.0.0 bash scripts/package-linux.sh deb
VERSION=1.0.0 bash scripts/package-linux.sh rpm
```

Environment overrides: `BUILD_DIR` (default `build/linux-release`) and
`OUTPUT_DIR` (default `build/packages`). Extra command-line arguments after
`deb`/`rpm` are passed to CMake, for example `-DGCM4DR_BUILD_GUI_TOOLS=OFF`.
The script configures/builds/tests, stages only GCM deliverables, runs CPack,
and writes format-specific SHA256 sums. It does not install the package or
vendor system Qt/Protobuf libraries. Dependencies are inferred from ELF binaries
by `dpkg-shlibdeps` or RPM automatic dependency generation.

Staged package layout:

```text
/usr/bin/gcm4dexrobot
/usr/bin/GRCMShmClient
/usr/bin/GRCMShmInfo
/usr/bin/gcm4dr-config-gui             # when Qt is built
/usr/bin/gcm-cli-console-gui           # when Qt is built
/usr/lib/dexrobot/libgrcm_ipc_client.so*
/usr/include/dexrobot/grcm_ipc.h
/usr/lib/pkgconfig/grcm_ipc_client.pc
/etc/dexrobot/gcm4dr.ini, devices.ini, *.ini.example
/etc/ld.so.conf.d/dexrobot.conf
/lib/systemd/system/gcm4dexrobot.service
/usr/share/dexrobot/proto/gcm_ipc.proto
/usr/share/applications/*.desktop      # when Qt is built
/usr/share/icons/hicolor/512x512/apps/dexrobot.png
/usr/share/doc/dexrobot/               # docs, GCM and SOEM licenses
```

The package script intentionally stages the unit under `/lib/systemd/system`
rather than the manual install's `/etc/systemd/system`. Editable INIs are Debian
conffiles / RPM `%config(noreplace)` files. Package hooks run `ldconfig` and reload
systemd; they do not enable/start the service. Removal stops/disables the service.
Review inventory and set `[global] interfaces` before enabling it:

```bash
sudo systemctl enable --now gcm4dexrobot.service
journalctl -u gcm4dexrobot.service -f
```

## Validation and publication

1. Start from the intended commit/tag, with exact submodules populated. Record
   compiler, dependency versions, platform and architecture.
2. Pass builds/tests and inspect package contents (`dpkg-deb --contents` or
   `rpm -qlp`). Check dependency metadata and confirm no test/build/Npcap payloads.
3. Test installation, upgrade preserving modified INIs, service start/stop,
   GUI launch, cross-session IPC, uninstall and reboot on clean target systems.
4. Test powered EtherCAT discovery, SDO reads/maps, PDO/WKC, reconnect and timing
   on supported NICs. Keep known limitations in the release notes.
5. Include actual applicable third-party notices and corresponding source/build
   materials for your chosen licensing route. Root `LICENSE.md` is a licensing
   overview; it is not a substitute for full license texts required by dependencies.
6. Generate checksums after signing/finalizing files. Publish matching sources,
   packages, instructions and release notes together.

Do not use a plain archive of a checkout with an empty SOEM gitlink as a complete
source release: include the exact submodule contents. Exclude `.git`, IDE metadata,
build trees, local credentials, screenshots/logs and machine-specific configuration.

Current validation limits: Windows installer compilation and payload auditing
are verified; clean-machine setup/uninstall/service acceptance still needs a
release test. Linux packaging requires full target-distribution builds and
package installation tests; shell/CPack checks alone do not establish readiness.
