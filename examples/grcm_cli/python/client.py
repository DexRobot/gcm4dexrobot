#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Licensing notice updated December 3, 2026: Apache-2.0 client SDK scope.
# Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#
# See LICENSE.md for project scope and LICENSES/Apache-2.0.txt for the text.
#
# Date: Nov 30th, 2026
# Author: Zuo, Ruoyu
#

"""Linux public C ABI + protobuf example; no output writes unless requested."""
import argparse
import ctypes as C
from ctypes.util import find_library
import time
import gcm_ipc_pb2

class Frame(C.Structure):
    _fields_ = [('sequence', C.c_uint64), ('timestamp_us', C.c_int64),
                ('wkc', C.c_uint32), ('input_length', C.c_uint16),
                ('output_length', C.c_uint16), ('inputs', C.c_uint8 * 1024),
                ('outputs', C.c_uint8 * 512)]

class Output(C.Structure):
    _fields_ = [('slave_mask', C.c_uint64), ('output_length', C.c_uint16),
                ('reserved', C.c_uint16), ('outputs', C.c_uint8 * 512)]

class Request(C.Structure):
    _fields_ = [('slave', C.c_uint16), ('index', C.c_uint16),
                ('subindex', C.c_uint8), ('read', C.c_uint8),
                ('complete_access', C.c_uint8), ('reserved', C.c_uint8),
                ('data_length', C.c_uint16), ('data', C.c_uint8 * 256)]

class Response(C.Structure):
    _fields_ = [('request_sequence', C.c_uint64), ('timestamp_us', C.c_int64),
                ('status', C.c_int32), ('native_code', C.c_int32),
                ('slave', C.c_uint16), ('index', C.c_uint16),
                ('subindex', C.c_uint8), ('read', C.c_uint8),
                ('data_length', C.c_uint16), ('data', C.c_uint8 * 256)]

def check(rc):
    if rc != 0:
        raise RuntimeError(f'GCM result={rc}; reopen after server/group reconnect')

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--library', default=find_library('grcm_ipc_client') or 'libgrcm_ipc_client.so')
    p.add_argument('--group', help='omit to open primary group')
    p.add_argument('--slave', type=int, default=1)
    p.add_argument('--sdo-index', type=lambda x: int(x, 0), default=0x6041)
    p.add_argument('--subindex', type=int, default=0)
    p.add_argument('--sdo-write', help='explicit SDO download hex bytes; default is read')
    p.add_argument('--pdo-write', help='explicit complete selected-slave output slice, hex bytes')
    a = p.parse_args()
    if not 1 <= a.slave <= 64 or not 0 <= a.sdo_index <= 65535 or not 0 <= a.subindex <= 255:
        p.error('invalid slave/index/subindex')
    lib = C.CDLL(a.library)
    signatures = {
        'open': [C.POINTER(C.c_void_p)],
        'open_group': [C.POINTER(C.c_void_p), C.c_char_p],
        'close': [C.c_void_p],
        'get_descriptor': [C.c_void_p, C.POINTER(C.c_void_p), C.POINTER(C.c_size_t)],
        'free': [C.c_void_p], 'pdo_latest': [C.c_void_p, C.POINTER(Frame)],
        'pdo_write': [C.c_void_p, C.POINTER(Output)],
        'sdo_transfer': [C.c_void_p, C.POINTER(Request), C.POINTER(Response), C.c_uint32],
    }
    for name, args in signatures.items():
        fn = getattr(lib, 'grcm_client_' + name)
        fn.argtypes = args
        fn.restype = None if name in ('close', 'free') else C.c_int
    handle = C.c_void_p()
    check(lib.grcm_client_open_group(C.byref(handle), a.group.encode()) if a.group
          else lib.grcm_client_open(C.byref(handle)))
    try:
        ptr, size = C.c_void_p(), C.c_size_t()
        check(lib.grcm_client_get_descriptor(handle, C.byref(ptr), C.byref(size)))
        try:
            descriptor = gcm_ipc_pb2.SegmentDescriptor.FromString(C.string_at(ptr, size.value))
        finally:
            lib.grcm_client_free(ptr)
        if descriptor.abi_version != 1 or descriptor.data_layout_version != 6:
            raise RuntimeError('example supports ABI 1 / data layout 6 only')
        print(descriptor)
        slave = next(s for s in descriptor.slaves if s.slave == a.slave)
        frame = Frame()
        deadline = time.monotonic() + 2
        while True:
            rc = lib.grcm_client_pdo_latest(handle, C.byref(frame))
            if rc != 7 or time.monotonic() >= deadline:
                check(rc)
                break
            time.sleep(.01)
        if frame.input_length > 1024 or frame.output_length > 512:
            raise RuntimeError('invalid frame length')
        end = slave.input_offset + slave.input_length
        if end > frame.input_length:
            raise RuntimeError('slave input slice exceeds frame')
        print('PDO', frame.sequence, 'WKC', frame.wkc,
              'slave input:', bytes(frame.inputs[slave.input_offset:end]).hex(' '))
        if a.pdo_write is not None:
            data = bytes.fromhex(a.pdo_write)
            if len(data) != slave.output_length or slave.output_offset + len(data) > frame.output_length:
                raise ValueError('provide exactly the mapped slave output length')
            output = Output()
            output.slave_mask = 1 << (a.slave - 1)
            output.output_length = frame.output_length
            output.outputs[:] = frame.outputs[:]
            output.outputs[slave.output_offset:slave.output_offset + len(data)] = data
            check(lib.grcm_client_pdo_write(handle, C.byref(output)))
            print('PDO enqueued; verify device feedback')
        req, res = Request(), Response()
        req.slave, req.index, req.subindex = a.slave, a.sdo_index, a.subindex
        req.read = int(a.sdo_write is None)
        if a.sdo_write is not None:
            data = bytes.fromhex(a.sdo_write)
            if len(data) > 256:
                raise ValueError('SDO payload exceeds 256 bytes')
            req.data_length = len(data)
            req.data[:len(data)] = data
        check(lib.grcm_client_sdo_transfer(handle, C.byref(req), C.byref(res), 1000))
        if res.status != 1 or res.data_length > 256:
            raise RuntimeError(f'SDO status={res.status}, native={res.native_code}')
        print('SDO:', bytes(res.data[:res.data_length]).hex(' '))
    finally:
        lib.grcm_client_close(handle)

if __name__ == '__main__':
    main()
