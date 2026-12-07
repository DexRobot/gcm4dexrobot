# GCM4DexRobot for Windows

## Developing client applications

Setup installs `include/grcm_ipc.h`, `lib/grcm_ipc_client.lib`,
`share/grcm_ipc_client/gcm_ipc.proto`, and a CMake package under
`lib/cmake/grcm_ipc_client`. Configure your project with
`-DCMAKE_PREFIX_PATH="C:/Program Files/DexRobot/GCM4DexRobot"`, then use:

```cmake
find_package(grcm_ipc_client CONFIG REQUIRED)
target_link_libraries(my_client PRIVATE grcm_ipc_client::grcm_ipc_client)
```

Alternatively set `grcm_ipc_client_DIR` to the installed package directory.
The target supplies the include directory and import library automatically.
Keep the installed application directory on PATH when running your client,
or deploy the matching `grcm_ipc_client.dll` beside your executable.

Install the x64 Microsoft Visual C++ runtime and install Npcap separately from
its official distribution. GCM does not include Npcap installers, drivers,
runtime DLLs or SDK payloads.

Run `setup.exe` as administrator. **Add GCM4DexRobot as service** is checked
by default; uncheck it for application-only installation. Select one or more dedicated physical Ethernet adapters from the checklist.
Setup always replaces `[global] interfaces` with these destination-machine
selections, including during upgrades; unrelated settings are retained.
Setup registers automatic startup but does not start hardware communication.

Programs install to `%ProgramFiles%\DexRobot\GCM4DexRobot`. Configuration and
service logs are under `%ProgramData%\DexRobot\GCM`. Existing configuration is
preserved on reinstall/uninstall.

Open **GCM Configuration Editor** from the Start menu. Review the inventory,
strict identity validation and the System interface list before starting the
master. The editor requests administrator privileges through UAC. Its service group
shows current state, PID, account and command, and provides Start/Stop.
System inspection requires stopping any existing GCM server/service;
the editor owns and cleans up its temporary inspection process. **Save** on the
System page writes `[global] interfaces`; restart the service to apply changes.

Start/stop `GCM4DexRobot` using Windows Services or elevated PowerShell:

```powershell
Start-Service GCM4DexRobot
Get-Service GCM4DexRobot
Stop-Service GCM4DexRobot
```

Start **GCM Client Console** to discover active interface/device groups. SDO
and PDO tools can affect hardware; review values before issuing commands.

For console use, stop the service first and supply the installed config:

```powershell
.\GCM4DexRobot.exe --ipc-config "$env:ProgramData\DexRobot\GCM\config\gcm4dr.windows.ini"
```

Use `-i '\Device\NPF_{GUID}'` to override the saved interface list. Qt runtime
DLLs and `platforms/qwindows.dll` must remain beside the GUI applications.
Npcap DLLs must not be copied into this directory or redistributed with GCM.

Service stderr/stdout logs are `service-stderr.log` and `service-stdout.log`
under the ProgramData directory. Application logs are in its `log` subdirectory.
Close connected clients before restarting a server whose mappings they retain.
Service IPC permits authenticated local users to read data and submit commands.

Use Windows Installed Apps to uninstall; configuration is retained. The current
installer is unsigned. See `LICENSE.md` and `third-party-notices` in the install
directory. See [development tutorials](development-tutorials.md) for building
from source and [release workflow](releasing-workflow.md) for packaging.

The GUI reads the installed INI automatically. **Edit** beside `device_config`
opens its inventory; **Apply to GCM** copies the inventory path back to the
master configuration, which must then be saved. Configuration files are writable
by local Users; service IPC allows authenticated local users to submit commands.

For diagnostics, list physical NICs with `GCM4DexRobot.exe --list-interfaces`.
`-t -i '\Device\NPF_{GUID}'` checks local link and capture access without sending
EtherCAT frames; it does not establish that an EtherCAT slave is present.
Service RUNNING means the host is running, not that all device groups reached OP.
Close clients retaining shared memory before restarting the master.

## Client SDK installed by setup.exe

The installer includes the client DLL at the application root, the import
library in `lib/`, the public header in `include/dexrobot/`, the protobuf schema
in `share/dexrobot/proto/gcm_ipc.proto`, and the CMake package in
`lib/cmake/grcm_ipc_client/`. Package paths are relative to the actual install
location, including a user-selected directory.

```cmake
find_package(grcm_ipc_client 1.0 CONFIG REQUIRED)
target_link_libraries(your_app PRIVATE grcm_ipc_client::grcm_ipc_client)
# GRCM_IPC_SCHEMA and grcm_ipc_client_SCHEMA identify the installed .proto.
```

Set `CMAKE_PREFIX_PATH` to the installed GCM directory, or set
`grcm_ipc_client_DIR` to its `lib/cmake/grcm_ipc_client` directory. The installed
SDK is the x64 Release build; ensure compatible compiler/runtime settings and
make the installed DLL discoverable at application runtime.
