# EtherCAT Slave Information (ESI) files

Place the vendor ESI XML files here (or point `[esi] path` in
`/etc/dexrobot/gcm4dr.ini` at another file or directory). The bundled DexHand
editions (`DexHand021Pro.xml`, `DexHand021Pro_V1.1.xml`) are installed here
from `proto/`.

At startup the master reads the `[esi]` configuration and, for every slave
whose vendor ID is `1` (`DexRobot`):

- looks for a `<Device><Type ProductCode="..." RevisionNo="...">Name</Type>`
  entry whose vendor id, ProductCode and RevisionNo all match the EEPROM;
- if no entry is exactly equal, maps the EEPROM identity to the entry whose
  `<Type>` text equals the slave's SII device name. When several editions
  share that name, the one agreeing on the most numeric fields wins. This
  keeps older and newer ESI editions usable while they disagree;
- fails startup with `DEV_TYPE_MISMATCH` if neither an exact nor a name-based
  match is found (and the ESI describes this vendor);
- records both identities in `SegmentDescriptor.slaves[]`: the actual
  `vendor_id`/`product_id`/`revision`, and the declared
  `esi_vendor_id`/`esi_product_id`/`esi_revision` plus `device_type` and
  `identity_mapped`.

`required=1` makes an unreadable ESI path a startup error as well. With
`required=0` (the default) a missing path only produces a warning and product
codes are not validated.

`cmake --install` copies `*.xml` and `*.esi` files from this directory to
`/etc/dexrobot/esi`.
