/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

/*
 * Public C ABI for the GRCM shared-memory IPC.
 *
 * Third-party applications should use this header and the
 * libgrcm_ipc_client library; they do not need the server's C++ headers.
 *
 * Discovery uses a fixed System V key derived from the string
 * "DexRobotRocks" (FNV-1a 32-bit, masked to 31 bits so it stays positive).
 * The shared segment starts with grcm_shm_prefix, followed by a serialized
 * dexrobot.ipc.SegmentDescriptor protobuf (see the installed .proto).
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* FNV-1a32("DexRobotRocks") & 0x7fffffff. */
#define GRCM_IPC_KEY                 0x6E406BC0u

/* Bytes 'G','R','C','M' read as a little-endian uint32. */
#define GRCM_SHM_MAGIC               0x4D435247u
#define GRCM_IPC_ABI_VERSION         1u
/* Increment when the slot/queue layout changes. */
#define GRCM_IPC_DATA_LAYOUT_VERSION 5u

#define GRCM_MAX_SLAVES              16u
#define GRCM_MAX_PDO_INPUT_BYTES     1024u
#define GRCM_MAX_PDO_OUTPUT_BYTES    512u
#define GRCM_MAX_SDO_DATA_BYTES      256u

/* Public prefix at offset 0 of the segment. All fields little-endian. */
typedef struct grcm_shm_prefix
{
    uint32_t magic;                 /* GRCM_SHM_MAGIC */
    uint16_t abi_version;           /* GRCM_IPC_ABI_VERSION */
    uint16_t prefix_size;           /* sizeof(grcm_shm_prefix) */
    uint64_t segment_size;          /* requested size */
    uint32_t descriptor_offset;     /* sizeof(grcm_shm_prefix) */
    uint32_t descriptor_length;     /* serialized SegmentDescriptor length */
    uint32_t data_layout_version;   /* GRCM_IPC_DATA_LAYOUT_VERSION */
    uint32_t reserved;
} grcm_shm_prefix;

typedef enum grcm_result
{
    GRCM_OK            = 0,
    GRCM_ERR_ATTACH    = 1,
    GRCM_ERR_PROTOCOL  = 2,
    GRCM_ERR_QUEUE     = 3,
    GRCM_ERR_INVALID   = 4,
    GRCM_ERR_NOT_READY = 5,
    GRCM_ERR_INTERNAL  = 6,
    GRCM_NO_DATA       = 7,
    GRCM_ERR_TIMEOUT   = 8
} grcm_result;

/* Input PDO frame (slaves -> client). */
typedef struct grcm_pdo_frame
{
    uint64_t sequence;
    int64_t  timestamp_us;
    uint32_t wkc;
    uint16_t input_length;
    uint16_t output_length;
    uint8_t  inputs[GRCM_MAX_PDO_INPUT_BYTES];
    uint8_t  outputs[GRCM_MAX_PDO_OUTPUT_BYTES];
} grcm_pdo_frame;

/*
 * Output PDO command (client -> slaves).
 *
 * slave_mask selects the slaves whose output slices are updated; bit 0 is
 * slave 1. A zero mask means "all slaves". Clients fill the output image at
 * the same offsets described by the SegmentDescriptor's slave layout.
 */
typedef struct grcm_pdo_output
{
    uint64_t slave_mask;
    uint16_t output_length;
    uint16_t reserved;
    uint8_t  outputs[GRCM_MAX_PDO_OUTPUT_BYTES];
} grcm_pdo_output;

typedef struct grcm_sdo_request
{
    uint16_t slave;
    uint16_t index;
    uint8_t  subindex;
    uint8_t  read;              /* 0 = write/download, 1 = read/upload */
    uint8_t  complete_access;
    uint8_t  reserved;
    uint16_t data_length;
    uint8_t  data[GRCM_MAX_SDO_DATA_BYTES];
} grcm_sdo_request;

typedef struct grcm_sdo_response
{
    uint64_t request_sequence;
    int64_t  timestamp_us;
    int32_t  status;            /* 1 = ok, <0 = error */
    int32_t  native_code;
    uint16_t slave;
    uint16_t index;
    uint8_t  subindex;
    uint8_t  read;
    uint16_t data_length;
    uint8_t  data[GRCM_MAX_SDO_DATA_BYTES];
} grcm_sdo_response;

typedef struct grcm_client grcm_client_t;

/* Attach to the running server's segment using the fixed key. */
grcm_result grcm_client_open(grcm_client_t **client);
void        grcm_client_close(grcm_client_t *client);

/*
 * Returns a malloc'ed serialized dexrobot.ipc.SegmentDescriptor.
 * Free the buffer with grcm_client_free().
 */
grcm_result grcm_client_get_descriptor(grcm_client_t *client,
                                       uint8_t **data, size_t *size);
void        grcm_client_free(void *ptr);

/* Input PDO: next frame for a per-client cursor, or the newest frame. */
grcm_result grcm_client_pdo_next(grcm_client_t *client, uint64_t *cursor,
                                 grcm_pdo_frame *frame);
grcm_result grcm_client_pdo_latest(grcm_client_t *client,
                                   grcm_pdo_frame *frame);

/* Output PDO: enqueue a command frame (multi-producer, latest wins). */
grcm_result grcm_client_pdo_write(grcm_client_t *client,
                                  const grcm_pdo_output *output);

/*
 * Synchronous SDO transfer: enqueue the request and block until the server
 * has received the slave's response (or timeout_ms elapses). SDO is
 * non-real-time and only one transfer is in flight per client handle. The
 * server paces the mailbox through the PDO cycle, so a request may take
 * several milliseconds (use timeout_ms >= 50; 100 ms recommended).
 */
grcm_result grcm_client_sdo_transfer(grcm_client_t *client,
                                     const grcm_sdo_request *request,
                                     grcm_sdo_response *response,
                                     uint32_t timeout_ms);

/* Asynchronous variants, for callers that manage their own cursors. */
grcm_result grcm_client_sdo_push(grcm_client_t *client,
                                 const grcm_sdo_request *request,
                                 uint64_t *sequence);
grcm_result grcm_client_sdo_next(grcm_client_t *client, uint64_t *cursor,
                                 grcm_sdo_response *response);
int32_t     grcm_client_sdo_status(grcm_client_t *client, uint64_t sequence);

#ifdef __cplusplus
}
#endif
