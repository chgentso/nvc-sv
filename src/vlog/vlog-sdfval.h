//
//  Copyright (C) 2026  Christos Gentsos
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#ifndef _VLOG_SDFVAL_H
#define _VLOG_SDFVAL_H

#include "prim.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Unified versioned binary encoding for per-instance SDF override records
// persisted on elaborated Verilog V_PORT_MAP / instance nodes across
// separate -e and -r invocations.
//
// Wire layout (host-endian, packed into a V_STRING number_t blob):
//   Header (12 bytes):
//     uint32_t magic;       // VLOG_SDFVAL_MAGIC ("SDFV")
//     uint8_t  version;     // VLOG_SDFVAL_VERSION (1)
//     uint8_t  reserved[3]; // 0
//     uint32_t nrecs;       // Number of records following
//
//   Record (16-byte header + N * 8-byte int64_t values):
//     uint8_t  kind;        // vlog_sdfval_kind_t
//     uint8_t  flags;       // VLOG_SDFVAL_F_* (F_UNIFORM set by encoder)
//     uint16_t present;     // Bitmask of present values (bits 0..11)
//     int32_t  target;      // Local V_PATH / V_TCHECK index, or -1
//     int32_t  dst_bit;     // Verilog bit index, or -1 for all bits
//     int32_t  src_bit;     // Verilog bit index, or -1 for all bits
//     int64_t  vals[N];     // N = 0 if present == 0, 1 if F_UNIFORM,
//                           // else popcount(present) in bit order
//

#define VLOG_SDFVAL_MAGIC    0x53444656u
#define VLOG_SDFVAL_VERSION  1u
#define VLOG_SDFVAL_MAX_VALS 12u

typedef enum {
   VLOG_SDFVAL_IOPATH = 1,   // Output module path delay override
   VLOG_SDFVAL_PULSE  = 2,   // Output PATHPULSE / PATHPULSEPERCENT
   VLOG_SDFVAL_DEVICE = 3,   // Output DEVICE delay override
   VLOG_SDFVAL_NET       = 4, // Input PORT / INTERCONNECT / NETDELAY
   VLOG_SDFVAL_TCHECK    = 5, // Timing-check limit override
   VLOG_SDFVAL_PATCH_UID = 6, // Target path-stage UID for delayed $sdf_annotate
} vlog_sdfval_kind_t;

#define VLOG_SDFVAL_F_INCREMENT (1u << 0)
#define VLOG_SDFVAL_F_PERCENT   (1u << 1)
#define VLOG_SDFVAL_F_UNIFORM   (1u << 7)

typedef enum {
   VLOG_SDFVAL_OK = 0,
   VLOG_SDFVAL_ERR_MAGIC,
   VLOG_SDFVAL_ERR_VERSION,
   VLOG_SDFVAL_ERR_TRUNCATED,
   VLOG_SDFVAL_ERR_KIND,
} vlog_sdfval_status_t;

typedef struct {
   uint8_t  kind;
   uint8_t  flags;
   uint16_t present;
   int32_t  target;
   int32_t  dst_bit;
   int32_t  src_bit;
   int64_t  vals[VLOG_SDFVAL_MAX_VALS];
} vlog_sdfval_rec_t;

uint8_t *vlog_sdfval_encode_buf(const vlog_sdfval_rec_t *recs, uint32_t nrecs,
                                size_t *out_len);
vlog_node_t vlog_sdfval_encode_node(const vlog_sdfval_rec_t *recs,
                                    uint32_t nrecs);

vlog_sdfval_status_t vlog_sdfval_decode_buf(const uint8_t *buf, size_t len,
                                            vlog_sdfval_rec_t **out_recs,
                                            uint32_t *out_nrecs);
bool vlog_sdfval_decode_node(vlog_node_t blob, vlog_sdfval_rec_t **out_recs,
                             uint32_t *out_nrecs);
bool vlog_sdfval_decode_map(vlog_node_t map, vlog_sdfval_rec_t **out_recs,
                            uint32_t *out_nrecs);
bool vlog_sdfval_decode_block(tree_t block, vlog_sdfval_rec_t **out_recs,
                              uint32_t *out_nrecs);

const char *vlog_sdfval_strerror(vlog_sdfval_status_t status);

#endif  // _VLOG_SDFVAL_H
