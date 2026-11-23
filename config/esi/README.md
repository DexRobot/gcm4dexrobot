# EtherCAT Slave Information (ESI) files

These files are **retained for a future revision**. The current server does
not load ESI XML: all slave identity, RevisionNo and expected-count
declarations come from `devices.ini`.

The files are kept here so a later revision can re-enable ESI-based
validation without repackaging them. `cmake --install` copies `*.xml` and
`*.esi` files from this directory to `/etc/dexrobot/esi`.

## Future use (not active now)

When ESI loading is re-enabled, the parser supports:

- a `<Device><Type ProductCode="..." RevisionNo="...">Name</Type>` entry;
- exact vendor/product/revision matching, or SII-name mapping in non-strict
  mode;
- recording the declared identity and `declared_source = "esi"` in the
  descriptor.

The `[esi]` section in `/etc/dexrobot/gcm4dr.ini` (`path`, `required`) is
reserved for that future use and is currently ignored.
