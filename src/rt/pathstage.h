//
//  Copyright (C) 2026  Nick Gasson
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

#ifndef _RT_PATHSTAGE_H
#define _RT_PATHSTAGE_H

#include "prim.h"
#include "rt/defs.h"

#include <stdint.h>
#include <stddef.h>

// Unpacked strong-strength mask for Verilog net values (matches ST_STRONG)
#define RT_PD_ST_STRONG  0xd8u

// 12-value transition indices (IEEE 1800-2017 Table 30-2 / 30.5.2)
enum {
   RT_PD_01 = 0,
   RT_PD_10 = 1,
   RT_PD_0Z = 2,
   RT_PD_Z1 = 3,
   RT_PD_1Z = 4,
   RT_PD_Z0 = 5,
   RT_PD_0X = 6,
   RT_PD_X1 = 7,
   RT_PD_1X = 8,
   RT_PD_X0 = 9,
   RT_PD_XZ = 10,
   RT_PD_ZX = 11,
   RT_PD_COUNT = 12,
};

// Stage kinds (R5)
enum {
   RT_PD_KIND_PORT = 0,  // Output port module path stage (IOPATH / DEVICE)
   RT_PD_KIND_NET  = 1,  // Input port / interconnect net delay stage (PORT / INTERCONNECT)
};

// Flags on rt_path_shape_hdr_t (structural, shared across instances: R1)
#define RT_PD_SHAPE_ALL_FULL      (1u << 0)  // All paths reach all output bits identically
#define RT_PD_SHAPE_HAS_COND      (1u << 1)  // At least one conditional path
#define RT_PD_SHAPE_HAS_IFNONE    (1u << 2)  // At least one ifnone path
#define RT_PD_SHAPE_HAS_STAMPS    (1u << 3)  // At least one edge-sensitive path
#define RT_PD_SHAPE_LATE_INIT     (1u << 4)  // Created after instance init (reads locals)

// Flags on rt_path_vals_hdr_t (per-instance value slice: R1, R2, R3)
#define RT_PD_VALS_UNIFORM_TRANS  (1u << 0)  // Every entry has d[0] == ... == d[11]
#define RT_PD_VALS_ALL_SAME_DLY   (1u << 1)  // Every entry has identical delay & reject
#define RT_PD_VALS_UNIFORM_REJECT (1u << 2)  // Every entry has identical reject limit
#define RT_PD_VALS_HAS_ZERO_DLY   (1u << 3)  // At least one entry has d == 0
#define RT_PD_VALS_ALL_ZERO       (1u << 4)  // All entries have d == 0 (inert)
#define RT_PD_VALS_PER_INST       (1u << 5)  // Entries indexed by inst_idx (else path_idx)

// Value class tags (R2: distinct int64 fs values per entry)
enum {
   RT_PD_CLASS_1  = 1,   // 1 value: all 12 transitions equal v[0]
   RT_PD_CLASS_2  = 2,   // 2 values: (rise, fall) per Table 30-2
   RT_PD_CLASS_3  = 3,   // 3 values: (rise, fall, turnoff)
   RT_PD_CLASS_6  = 6,   // 6 values: (01, 10, 0z, z1, 1z, z0)
   RT_PD_CLASS_12 = 12,  // 12 values: all 12 transitions explicit
};

// Path condition kinds
enum {
   RT_PD_COND_NONE   = 0,  // Unconditional
   RT_PD_COND_IFNONE = 1,  // ifnone (enabled iff no competing conditional path is enabled)
   RT_PD_COND_THUNK  = 2,  // General condition: bit cond_arg of cond_thunk() return value
   RT_PD_COND_BIT1   = 3,  // Fast C: 1-bit src[cond_arg] !== 1'b0
   RT_PD_COND_BIT0   = 4,  // Fast C: 1-bit src[cond_arg] !== 1'b1 (~a or !a)
   RT_PD_COND_AND    = 5,  // Fast C: 2..6-literal 1-bit AND (cond_arg = count)
};

#define RT_PD_MAX_AND_LITS 6

// Immutable shared Shape binary blob layout (8-byte aligned, R1/R4/R5/R6):
//   rt_path_shape_hdr_t  hdr;
//   rt_path_shape_path_t paths[hdr.npaths];
//   rt_path_stamp_desc_t stamps[hdr.nstamps];
//   rt_path_bit_desc_t   bits[(hdr.flags & RT_PD_SHAPE_ALL_FULL) ? 1 : hdr.width];
//   rt_path_inst_t       insts[hdr.ninsts];
//   uint16_t             ifnone_peers[hdr.npeers];

typedef struct {
   uint32_t width;
   uint32_t npaths;
   uint32_t nsrcs;
   uint32_t nstamps;
   uint32_t ndsts;
   uint32_t ninsts;
   uint32_t npeers;
   uint32_t flags;
   uint32_t n_thunk_conds;
   uint8_t  kind;          // RT_PD_KIND_PORT or RT_PD_KIND_NET (R5)
   uint8_t  pad[3];
} rt_path_shape_hdr_t;

typedef struct {
   uint32_t vpath_idx;     // Stable V_PATH index in specify block (R4)
   uint32_t cond_kind;     // RT_PD_COND_*
   uint32_t cond_arg;      // THUNK: bit idx; BIT1/BIT0: src idx; AND: lit count
   uint32_t ifnone_lo;     // Start index in ifnone_peers[]
   uint32_t ifnone_cnt;    // Count of competing conditional paths
   uint16_t cond_srcs[RT_PD_MAX_AND_LITS]; // AND: source indices
   uint8_t  cond_invs[RT_PD_MAX_AND_LITS]; // AND: 1 if literal is inverted (~a/!a)
   uint8_t  pad[2];
} rt_path_shape_path_t;

typedef struct {
   uint32_t src_idx;
   uint8_t  posedge;       // 1 = posedge, 0 = negedge
   uint8_t  is_vhdl;       // 1 = VHDL std_logic encoding
   uint8_t  pad[2];
} rt_path_stamp_desc_t;

typedef struct {
   uint32_t start;
   uint32_t count;
} rt_path_bit_desc_t;

typedef struct {
   uint16_t path_idx;      // Index into shape->paths[]
   uint16_t src_idx;       // srcs[] index if !is_stamp, stamps[] index if is_stamp
   uint16_t dst_bit;       // Output bit index in V_PATH expansion (R4)
   uint16_t src_bit;       // Input bit index in V_PATH expansion (R4)
   uint8_t  is_stamp;
   uint8_t  pad[7];
} rt_path_inst_t;

// Per-instance Value Slice binary blob layout (8-byte aligned, R1/R2/R3/R6):
//   rt_path_vals_hdr_t  hdr;
//   rt_path_val_entry_t entries[hdr.nentries];
//   int64_t             val_pool[hdr.nvals];

typedef struct {
   uint32_t nentries;      // npaths (default) or ninsts (if RT_PD_VALS_PER_INST)
   uint32_t nvals;         // Total int64_t entries in val_pool[]
   uint32_t flags;         // RT_PD_VALS_*
   uint32_t pad;
   int64_t  uniform_d;     // Valid if RT_PD_VALS_ALL_SAME_DLY
   int64_t  uniform_r;     // Valid if RT_PD_VALS_UNIFORM_REJECT (-1 if none)
   int64_t  uniform_e;     // Error limit if uniform (-1 if none)
} rt_path_vals_hdr_t;

typedef struct {
   uint32_t val_off;       // Start index in val_pool[]
   uint8_t  vclass;        // RT_PD_CLASS_{1,2,3,6,12}
   uint8_t  has_zero;      // 1 if any transition delay == 0
   uint8_t  has_reject;    // 1 if reject >= 0
   uint8_t  has_error;     // 1 if error >= 0
   int64_t  reject;        // PATHPULSE$ reject limit in fs (-1 if none)
   int64_t  error;         // PATHPULSE$ error limit in fs (-1 if none)
} rt_path_val_entry_t;

void *x_path_stage_new(const void *shape, size_t shape_size,
                       const void *vals, size_t vals_size,
                       sig_shared_t *port_sig, uint32_t port_offset);
void x_path_stage_add_src(void *stage, uint32_t idx, sig_shared_t *sig,
                          uint32_t offset, uint32_t count);
void x_path_stage_add_dst(void *stage, uint32_t idx, sig_shared_t *sig,
                          uint32_t offset, uint32_t count);
void x_path_stage_set_cond(void *stage, void *closure);
void x_path_stage_finish(void *stage);

#endif  // _RT_PATHSTAGE_H
