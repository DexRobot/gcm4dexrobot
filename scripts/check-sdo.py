# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
# This software is dual-licensed under GPLv3 and a commercial license.
# See LICENSE.md and LICENSES/GPL-3.0.txt for license information.

"""Read-only Windows hardware SDO/mapping check through the public IPC DLL."""
import argparse
import ctypes as ct
import json
from pathlib import Path
import struct
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--dll', default='build/windows/bin/Release/grcm_ipc_client.dll')
parser.add_argument('--group', default='DexHand021Pro')
parser.add_argument('--slaves', default='1,2,3,4')
args = parser.parse_args()
api = ct.CDLL(str(Path(args.dll).resolve()))
api.grcm_client_open_group.argtypes = [ct.POINTER(ct.c_void_p), ct.c_char_p]
api.grcm_client_sdo_transfer.argtypes = [ct.c_void_p, ct.c_void_p, ct.c_void_p, ct.c_uint32]
api.grcm_client_close.argtypes = [ct.c_void_p]
api.grcm_client_pdo_latest.argtypes = [ct.c_void_p, ct.c_void_p]
handle = ct.c_void_p()
if api.grcm_client_open_group(ct.byref(handle), args.group.encode()) != 0:
    raise SystemExit('Cannot attach to group; start the server first.')
latencies = []
wkc_counts = {}
last_sequence = None


def sample_pdo():
    global last_sequence
    frame = ct.create_string_buffer(8192)
    if api.grcm_client_pdo_latest(handle, frame) == 0:
        sequence, _, wkc = struct.unpack_from('<QqI', frame.raw)
        if sequence != last_sequence:
            wkc_counts[wkc] = wkc_counts.get(wkc, 0) + 1
            last_sequence = sequence


def read(slave, index, subindex):
    request = ct.create_string_buffer(
        struct.pack('<HHBBBBH', slave, index, subindex, 1, 0, 0, 0) + bytes(256))
    response = ct.create_string_buffer(1024)
    start = time.perf_counter()
    result = api.grcm_client_sdo_transfer(handle, request, response, 5000)
    latencies.append((time.perf_counter() - start) * 1000)
    status, native = struct.unpack_from('<ii', response.raw, 16)
    if result != 0 or status != 1:
        raise RuntimeError(f'slave {slave} {index:#06x}:{subindex}: '
                           f'IPC={result}, status={status}, native={native}')
    length = struct.unpack_from('<H', response.raw, 30)[0]
    if length > 256:
        raise RuntimeError('Invalid response length')
    sample_pdo()
    return int.from_bytes(response.raw[32:32 + length], 'little')


try:
    mappings = {}
    slaves = [int(value) for value in args.slaves.split(',')]
    for slave in slaves:
        entries = 0
        for assignment in (0x1C12, 0x1C13):
            count = read(slave, assignment, 0)
            if count > 255:
                raise RuntimeError('Invalid PDO assignment count')
            for subindex in range(1, count + 1):
                mapping = read(slave, assignment, subindex)
                field_count = read(slave, mapping, 0)
                if field_count > 255:
                    raise RuntimeError('Invalid PDO mapping count')
                for field in range(1, field_count + 1):
                    read(slave, mapping, field)
                    entries += 1
        mappings[slave] = entries
    for _ in range(10):
        for slave in slaves:
            read(slave, 0x1000, 0)
    print(json.dumps({'successful_reads': len(latencies),
                      'max_latency_ms': max(latencies),
                      'mapping_entries': mappings,
                      'sampled_wkc_during_reads': wkc_counts}, indent=2))
finally:
    api.grcm_client_close(handle)
