/**
 * SPDX-License-Identifier: Apache-2.0
 * Licensing notice updated December 3, 2026: Apache-2.0 client SDK scope.
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * See LICENSE.md for project scope and LICENSES/Apache-2.0.txt for the text.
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
 * Discovery uses fixed System V keys derived from strings with FNV-1a
 * 32-bit, masked to 31 bits so they stay positive:
 *
 *   GRCM_IPC_KEY       primary device-group segment (legacy single segment)
 *   GRCM_REGISTRY_KEY  registry listing every active device-group segment
 *
 * A data segment starts with grcm_shm_prefix, followed by a serialized
 * dexrobot.ipc.SegmentDescriptor protobuf (see the installed .proto).
 * The registry segment is a grcm_registry; it maps group names to the data
 * segment keys so clients can open a specific device group.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* FNV-1a32("DexRobotRocks") & 0x7fffffff. */
#define GRCM_IPC_KEY 0x6E406BC0u

/* FNV-1a32("DexRobotRocksRegistry") & 0x7fffffff. */
#define GRCM_REGISTRY_KEY 0x580A4C67u

/* Bytes 'G','R','C','M' read as a little-endian uint32. */
#define GRCM_SHM_MAGIC 0x4D435247u
/* Bytes 'G','R','C','G' read as a little-endian uint32. */
#define GRCM_REGISTRY_MAGIC 0x47435247u
#define GRCM_IPC_ABI_VERSION 1u
/* Increment when the slot/queue layout changes. */
#define GRCM_IPC_DATA_LAYOUT_VERSION 7u

#define GRCM_MAX_SLAVES 16u
#define GRCM_MAX_PDO_INPUT_BYTES 1024u
#define GRCM_MAX_PDO_OUTPUT_BYTES 512u
#define GRCM_MAX_SDO_DATA_BYTES 256u

/* ---- FoE (Firmware over EtherCAT) -------------------------------------- */
/*
 * FoE image data is not carried in this segment. The client creates a
 * memory-mapped source (memfd or file), fills it, and tells the server where
 * to read it. Only the request/progress control block lives in the segment.
 */
#define GRCM_MAX_FOE_PATH 256u
#define GRCM_MAX_FOE_FILENAME 64u
#define GRCM_MAX_FOE_DETAIL 128u
#define GRCM_MAX_FOE_IMAGE_BYTES (16u * 1024u * 1024u)
#define GRCM_FOE_DEFAULT_FILENAME "firmware.bin"

#define GRCM_FOE_STATE_FREE 0u
#define GRCM_FOE_STATE_QUEUED 1u
#define GRCM_FOE_STATE_RUNNING 2u
#define GRCM_FOE_STATE_DONE 3u
#define GRCM_FOE_STATE_FAILED 4u

#define GRCM_FOE_SOURCE_MEMFD 0u /* /proc/<pid>/fd/<n> */
#define GRCM_FOE_SOURCE_FILE 1u  /* /dev/shm/... */

#define GRCM_MAX_GROUPS 16u
#define GRCM_MAX_GROUP_NAME 64u

#define GRCM_GROUP_FREE 0u
#define GRCM_GROUP_ACTIVE 1u

    /* Public prefix at offset 0 of the segment. All fields little-endian. */
    typedef struct grcm_shm_prefix
    {
        uint32_t magic;               /* GRCM_SHM_MAGIC */
        uint16_t abi_version;         /* GRCM_IPC_ABI_VERSION */
        uint16_t prefix_size;         /* sizeof(grcm_shm_prefix) */
        uint64_t segment_size;        /* requested size */
        uint32_t descriptor_offset;   /* sizeof(grcm_shm_prefix) */
        uint32_t descriptor_length;   /* serialized SegmentDescriptor length */
        uint32_t data_layout_version; /* GRCM_IPC_DATA_LAYOUT_VERSION */
        uint32_t reserved;
    } grcm_shm_prefix;

    typedef enum grcm_result
    {
        GRCM_OK = 0,
        GRCM_ERR_ATTACH = 1,
        GRCM_ERR_PROTOCOL = 2,
        GRCM_ERR_QUEUE = 3,
        GRCM_ERR_INVALID = 4,
        GRCM_ERR_NOT_READY = 5,
        GRCM_ERR_INTERNAL = 6,
        GRCM_NO_DATA = 7,
        GRCM_ERR_TIMEOUT = 8
    } grcm_result;

    /* One active product-wise device-group segment in the registry (for example
     * "DexHand021Pro", not an individual EC slave). */
    typedef struct grcm_group_info
    {
        char name[GRCM_MAX_GROUP_NAME]; /* NUL-terminated group name */
        uint32_t key;                   /* System V key of the data segment */
        uint32_t state;                 /* GRCM_GROUP_FREE / _ACTIVE */
        uint64_t segment_size;
        uint32_t layout_version;
        uint32_t reserved;
        uint64_t generation; /* bumped on every (re)activation */
    } grcm_group_info;

    /* Registry header. `write_seq` is a seqlock: readers retry when it changes
     * or is odd. */
    typedef struct grcm_registry_header
    {
        uint32_t magic;    /* GRCM_REGISTRY_MAGIC */
        uint32_t version;  /* GRCM_IPC_ABI_VERSION */
        uint32_t capacity; /* GRCM_MAX_GROUPS */
        uint32_t count;    /* active entries */
        uint64_t segment_size;
        int32_t owner_pid;
        uint32_t reserved;
        uint64_t write_seq;
    } grcm_registry_header;

    typedef struct grcm_registry
    {
        grcm_registry_header header;
        grcm_group_info groups[GRCM_MAX_GROUPS];
    } grcm_registry;

    /* Input PDO frame (slaves -> client). */
    typedef struct grcm_pdo_frame
    {
        uint64_t sequence;
        int64_t timestamp_us;
        uint32_t wkc;
        uint16_t input_length;
        uint16_t output_length;
        uint8_t inputs[GRCM_MAX_PDO_INPUT_BYTES];
        uint8_t outputs[GRCM_MAX_PDO_OUTPUT_BYTES];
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
        uint8_t outputs[GRCM_MAX_PDO_OUTPUT_BYTES];
    } grcm_pdo_output;

    typedef struct grcm_sdo_request
    {
        uint16_t slave;
        uint16_t index;
        uint8_t subindex;
        uint8_t read; /* 0 = write/download, 1 = read/upload */
        uint8_t complete_access;
        uint8_t reserved;
        uint16_t data_length;
        uint8_t data[GRCM_MAX_SDO_DATA_BYTES];
    } grcm_sdo_request;

    typedef struct grcm_sdo_response
    {
        uint64_t request_sequence;
        int64_t timestamp_us;
        int32_t status; /* 1 = ok, <0 = error */
        int32_t native_code;
        uint16_t slave;
        uint16_t index;
        uint8_t subindex;
        uint8_t read;
        uint16_t data_length;
        uint8_t data[GRCM_MAX_SDO_DATA_BYTES];
    } grcm_sdo_response;

    /*
     * FoE write request. `source_path` points at a client-created mapping:
     *   GRCM_FOE_SOURCE_MEMFD: /proc/<client-pid>/fd/<fd> (memfd)
     *   GRCM_FOE_SOURCE_FILE : /dev/shm/<name>
     * The server opens the mapping read-only and sends [data_offset,
     * data_offset + data_length) through ecx_FOEwrite(). `filename` may be empty
     * to use GRCM_FOE_DEFAULT_FILENAME.
     */
    typedef struct grcm_foe_request
    {
        uint16_t slave;
        uint16_t reserved;
        uint32_t password;
        uint32_t timeout_ms;  /* overall transfer budget, 0 = default */
        uint64_t data_offset; /* offset inside the mapped source */
        uint64_t data_length;
        uint8_t source_kind; /* GRCM_FOE_SOURCE_* */
        uint8_t reserved2[3];
        char filename[GRCM_MAX_FOE_FILENAME];
        char source_path[GRCM_MAX_FOE_PATH];
    } grcm_foe_request;

    /* Progress/result snapshot; `state` uses GRCM_FOE_STATE_*. */
    typedef struct grcm_foe_progress
    {
        uint64_t request_sequence;
        uint64_t bytes_done;
        uint32_t state;
        uint32_t percent;    /* 0..100 */
        int32_t status;      /* 0 running; 1 ok; <0 error */
        int32_t native_code; /* SOEM result or -errno */
        uint16_t slave;
        uint16_t reserved;
        char detail[GRCM_MAX_FOE_DETAIL];
    } grcm_foe_progress;

    /* Called by grcm_client_foe_wait() whenever percent/state changes. */
    typedef void (*grcm_foe_progress_cb)(const grcm_foe_progress *progress, void *user);

    typedef struct grcm_client grcm_client_t;

    /* Attach to the primary device-group segment using GRCM_IPC_KEY. */
    grcm_result grcm_client_open(grcm_client_t **client);

    /*
     * Enumerate active device groups from the registry. `count` receives the
     * number of entries written (at most `capacity`). The list is a snapshot;
     * a group may disappear afterwards, so open() can still return
     * GRCM_ERR_NOT_READY.
     */
    grcm_result grcm_client_list_groups(grcm_group_info *groups, size_t capacity, size_t *count);

    /* Attach to the active segment for `group_name` (for example
     * "DexHand021Pro") using the registry. */
    grcm_result grcm_client_open_group(grcm_client_t **client, const char *group_name);

    /* Open an exact interface/product pair. The interface is the same NIC name
     * accepted by the server's -i option, avoiding ambiguity across buses. */
    grcm_result grcm_client_open_interface_group(grcm_client_t **client, const char *interface_name,
                                                 const char *product_name);

    void grcm_client_close(grcm_client_t *client);

    /*
     * Returns a malloc'ed serialized dexrobot.ipc.SegmentDescriptor.
     * Free the buffer with grcm_client_free().
     */
    grcm_result grcm_client_get_descriptor(grcm_client_t *client, uint8_t **data, size_t *size);
    void grcm_client_free(void *ptr);

    /* Input PDO: next frame for a per-client cursor, or the newest frame. */
    grcm_result grcm_client_pdo_next(grcm_client_t *client, uint64_t *cursor,
                                     grcm_pdo_frame *frame);
    grcm_result grcm_client_pdo_latest(grcm_client_t *client, grcm_pdo_frame *frame);

    /* Output PDO: enqueue a command frame (multi-producer, latest wins). */
    /* Sequence tokens are nonzero. A queued command has not yet been accepted.
     * status: 0 pending, 1 accepted, 2 rejected, 3 expired/overwritten.
     * rule is zero-based; UINT32_MAX means malformed command rather than a rule. */
    typedef struct grcm_pdo_write_result
    {
        uint32_t status, slave, rule, reserved;
        uint64_t rules_version;
        uint32_t output_length; /* Proposed group image on rejection; zero otherwise. */
        uint8_t outputs[GRCM_MAX_PDO_OUTPUT_BYTES];
    } grcm_pdo_write_result;

    /* state: 0 idle, 1 queued, 2 compiling, 3 applied, 4 failed. */
    typedef struct grcm_secure_rules_status
    {
        uint64_t sequence, active_version;
        uint32_t state, slave;
        char detail[256];
    } grcm_secure_rules_status;

    grcm_result grcm_client_pdo_write_tracked(grcm_client_t *client, const grcm_pdo_output *output,
                                              uint64_t *sequence);
    grcm_result grcm_client_pdo_write_result(grcm_client_t *client, uint64_t sequence,
                                             grcm_pdo_write_result *result);
    /* Reload only the service-owned secure-rules directory; no client path. */
    grcm_result grcm_client_secure_rules_reload(grcm_client_t *client, uint16_t slave,
                                                uint64_t *sequence);
    grcm_result grcm_client_secure_rules_status(grcm_client_t *client,
                                                grcm_secure_rules_status *status);

    grcm_result grcm_client_pdo_write(grcm_client_t *client, const grcm_pdo_output *output);

    /*
     * Synchronous SDO transfer: enqueue the request and block until the server
     * has received the slave's response (or timeout_ms elapses). SDO is
     * non-real-time and only one transfer is in flight per client handle. The
     * server paces the mailbox through the PDO cycle, so a request may take
     * several milliseconds (use timeout_ms >= 50; 100 ms recommended).
     */
    grcm_result grcm_client_sdo_transfer(grcm_client_t *client, const grcm_sdo_request *request,
                                         grcm_sdo_response *response, uint32_t timeout_ms);

    /* Asynchronous variants, for callers that manage their own cursors. */
    grcm_result grcm_client_sdo_push(grcm_client_t *client, const grcm_sdo_request *request,
                                     uint64_t *sequence);
    grcm_result grcm_client_sdo_next(grcm_client_t *client, uint64_t *cursor,
                                     grcm_sdo_response *response);
    int32_t grcm_client_sdo_status(grcm_client_t *client, uint64_t sequence);

    /*
     * FoE firmware write.
     *
     * The image is not copied through the segment. grcm_client_foe_write creates a
     * memfd, maps it, copies `data` into the mapping, and submits a request whose
     * source_path is /proc/<client-pid>/fd/<fd>. The server maps the same object
     * read-only and streams it to `slave` with ecx_FOEwrite(). The client keeps
     * the memfd open until the transfer completes.
     *
     * Only one FoE transfer per device group can be active at a time; a second
     * request returns GRCM_ERR_QUEUE until the first completes. There is no
     * abort: a client timeout leaves the server transfer running.
     */
    int grcm_client_foe_supported(grcm_client_t *client);

    /* Low-level asynchronous submit/poll. The caller owns the mmap source and
     * must keep it alive until the progress state becomes DONE/FAILED. */
    grcm_result grcm_client_foe_push(grcm_client_t *client, const grcm_foe_request *request,
                                     uint64_t *sequence);
    grcm_result grcm_client_foe_poll(grcm_client_t *client, uint64_t sequence,
                                     grcm_foe_progress *progress);
    grcm_result grcm_client_foe_wait(grcm_client_t *client, uint64_t sequence, uint32_t timeout_ms,
                                     grcm_foe_progress_cb progress_cb, void *user,
                                     grcm_foe_progress *result);

    /*
     * Convenience wrapper: create the memfd/mapping, submit, wait for completion,
     * and call progress_cb(0..100) when the percentage changes. `filename` may be
     * NULL/empty to use GRCM_FOE_DEFAULT_FILENAME. `timeout_ms` is the client wait
     * budget (0 = 30 s); it does not abort the server-side transfer.
     */
    grcm_result grcm_client_foe_write(grcm_client_t *client, uint16_t slave, uint32_t password,
                                      const char *filename, const void *data, size_t length,
                                      uint32_t timeout_ms, grcm_foe_progress_cb progress_cb,
                                      void *user, grcm_foe_progress *result);

    /*
     * Same wait semantics but the caller supplies a complete request (for example
     * an existing /dev/shm or /tmp mapping) and no memfd is created.
     */
    grcm_result grcm_client_foe_write_path(grcm_client_t *client, const grcm_foe_request *request,
                                           uint32_t timeout_ms, grcm_foe_progress_cb progress_cb,
                                           void *user, grcm_foe_progress *result);

    /*
     * Export ESI XML generated from the group's runtime IO map.
     *
     * grcm_client_export_esi_xml() writes one XML file per unique EC-slave type
     * (vendor/product/revision) in `directory`, creating the directory if needed.
     * The files describe the configured input/output slices; they are generated
     * descriptions, not the vendor's original ESI. `file_count` may be NULL.
     *
     * grcm_client_export_slave_esi_xml() returns one generated XML document in a
     * malloc'ed, NUL-terminated buffer for `slave`. Free it with
     * grcm_client_free().
     */
    grcm_result grcm_client_export_esi_xml(grcm_client_t *client, const char *directory,
                                           size_t *file_count);
    grcm_result grcm_client_export_slave_esi_xml(grcm_client_t *client, uint16_t slave, char **xml,
                                                 size_t *size);

#ifdef __cplusplus
}

#endif
