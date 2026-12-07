# General EtherCAT Master for DexRobot products

Copyright (C) 2025 - 2027 DexRobot CO., LTD. China

## Licensing options and scope

Except for the Apache-2.0 client SDK and example paths listed below, DexRobot's original
code in this project is available under two alternative licensing paths:
GNU GPL version 3 or a separate commercial license from DexRobot. Individual file notices and third-party licenses must also be
observed. This notice does not relicense third-party code or grant rights that
DexRobot does not hold.

## License scope by path

| Paths / deliverables | License |
| --- | --- |
| GCM server and GUI application code, except the shared SDK files below | GPLv3 or a separate DexRobot commercial agreement |
| `server/GrcmIpcClient.cxx` | Apache-2.0 |
| `server/GCMServerRWMem.cxx`, `server/GCMServerRWMem.hxx` | Apache-2.0; shared client/server IPC implementation |
| `server/GrcmEsiExport.cxx`, `server/GrcmEsiExport.hxx` | Apache-2.0 |
| `server/GrcmIpcConfig.hxx` | Apache-2.0 |
| `common/InterfaceIdentity.hxx`, `common/platform_ipc.hxx` | Apache-2.0 |
| `include/grcm_ipc.h`, `proto/gcm_ipc.proto` | Apache-2.0 |
| `packaging/grcm_ipc_clientConfig.cmake.in`, `packaging/windows/grcm_ipc_clientTargets.cmake.in` | Apache-2.0 |
| `libgrcm_ipc_client` built from the listed SDK sources | Apache-2.0, subject to applicable platform/runtime dependency terms |
| `examples/grcm_cli/python/`, `examples/grcm_cli/java/` (DexRobot-authored files only) | Apache-2.0; third-party/generated dependency code retains its applicable terms |
| `examples/tools/client/*.json` (DexRobot-authored example schemas) | Apache-2.0 |
| Other DexRobot-owned files not listed above | Existing GPLv3 / commercial default unless individually stated otherwise |
| `contrib/` and other third-party components | Their own licenses; no relicensing by this table |

### Apache-2.0 client SDK exception to the default scope

The listed client SDK and example files are licensed under the Apache License, Version 2.0,
not under the default GPLv3/commercial choice. The complete license is in
[LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt). This is a separate permissive
license scope, not a GPL linking exception.

You may link an independently developed proprietary application to this client
library and distribute it under your own terms, including through static or
dynamic linking where technically available, provided you comply with
Apache-2.0 and all applicable dependency licenses. Linking this Apache-2.0 SDK
alone does not require publication of the application's source code or a
DexRobot commercial license. Preserve required notices, provide the license,
mark modified files as required, and retain applicable NOTICE attributions.
Apache-2.0 includes a limited patent license and termination provisions; it does
not grant trademark rights.

The server and GUI remain GPLv3/commercial applications even though they reuse
Apache-2.0 IPC code. Their combined distributions must satisfy their applicable
license and third-party requirements. This SDK grant does not cover copying or
linking other GPL-covered server/GUI code into a proprietary application, and
does not grant commercial SOEM rights. Existing releases retain their original
license grants; this change applies to the files as distributed with this notice.

For implementation boundaries and unresolved provenance/release checks, see
[the client SDK licensing analysis](docs/licensing-client-sdk.md).

## GNU GPL version 3

For the GPL licensing path of DexRobot-owned code, GPLv3 means version 3
only (`GPL-3.0-only`), not version 3 or any later version. The separate
commercial licensing path remains available as described below.

You may use, modify, and redistribute the GPL-covered project code under the
terms of the GNU General Public License, version 3. The complete license text
is included in [LICENSES/GPL-3.0.txt](LICENSES/GPL-3.0.txt), and is also available
from the [GNU website](https://www.gnu.org/licenses/gpl-3.0.html).

GPLv3 permits commercial use and sale. Commercial use alone does not require
purchasing a commercial license. When conveying covered software, you must
comply with the applicable GPLv3 requirements, including preserving notices,
providing the license, and making Corresponding Source available as required
by the license. The license text governs; this summary does not replace it.

GPL-covered software is provided without warranty to the extent permitted by
applicable law, as described in GPLv3 sections 15 and 16.

## Commercial license

A separate commercial license may be available for uses that cannot meet the
GPLv3 requirements, with support and maintenance options subject to agreement.
Contact **info@dex-robot.com** to discuss the scope and terms of a DexRobot
commercial license. Commercial rights are granted only under the applicable
agreement; this notice is not itself a commercial license.

## Third-party components

Third-party components retain their own copyright notices and license terms.
A DexRobot commercial license does not automatically provide commercial rights
to those components. Check the versions and components included in your build
and distribution, and preserve their required notices and license texts.

In particular, the bundled SOEM component has its own GPLv3/commercial licensing
options. See [contrib/soem/LICENSE.md](contrib/soem/LICENSE.md). If your use of
SOEM requires a commercial license, contact **sales@rt-labs.com** separately;
a DexRobot commercial license does not replace SOEM authorization.

Other dependencies, including Qt, Protobuf, and platform-specific packet-capture
components when used, are governed by their respective licenses. This project
notice does not waive or supersede their requirements.
