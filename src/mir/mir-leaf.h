//
//  Copyright (C) 2025-2026  Nick Gasson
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

#ifndef _MIR_LEAF_H
#define _MIR_LEAF_H

#include "prim.h"
#include "rt/pathstage.h"

#include <stdbool.h>
#include <stdint.h>

#define LEAF_RES_NONE 0xffu
#define LEAF_MAX_ARGS 62u

#define LEAF_STAGE_NET          0u
#define LEAF_STAGE_PORT         1u
#define LEAF_STAGE_KIND_MASK    0x7fu
#define LEAF_STAGE_F_ERR_NE_REJ 0x80u

typedef enum {
   LEAF_PORT_ALIAS = 0,
   LEAF_PORT_LOCAL = 1,
   LEAF_PORT_LINK  = 2,
} leaf_port_kind_t;

typedef enum {
   LEAF_F_GEN_SHARED   = (1u << 0),
   LEAF_F_PARAM_SHARED = (1u << 1),
   LEAF_F_SDF_TCHECK   = (1u << 2),
} leaf_desc_flags_t;

typedef struct {
   ident_t pkg_name;
   ident_t var_name;
} leaf_res_fn_t;

typedef struct {
   uint8_t  kind;          // leaf_port_kind_t
   uint8_t  hops;          // ALIAS: ancestor hops (1 = immediate parent)
   uint8_t  res_idx;       // LOCAL/LINK: index into res_fns[] or LEAF_RES_NONE
   uint8_t  link_dir;      // LINK: direction tag
   uint8_t  init_val;      // LOCAL/LINK: initial scalar value byte
   uint8_t  elem_size;     // LOCAL/LINK: element size in bytes
   uint16_t slot;          // ALIAS: var slot in ancestor's linktab
   uint16_t wrap_decl_idx; // LOCAL/LINK: index in tree_decl(block, i)
   uint16_t pad;
   uint32_t sig_flags;     // LOCAL/LINK: sig_flags_t
   int32_t  bit_offset;    // ALIAS: const bit offset; LOCAL/LINK: signal count
   uint32_t link_idx;      // LINK: index into leaf_link_t[]
} leaf_port_t;

typedef struct {
   uint64_t starts;
   uint64_t const_mask;
   uint64_t const_a;
   uint64_t const_b;
   uint32_t part_base;     // index into leaf_part_t[]
   uint16_t nparts;
   uint16_t width;
} leaf_link_t;

typedef struct {
   uint8_t  hops;
   uint8_t  pad;
   uint16_t slot;
   int32_t  bit_offset;
} leaf_part_t;

typedef struct {
   uint16_t port_idx;
   uint16_t pad;
   uint32_t off;
   uint32_t cnt;
} leaf_stage_src_t;

typedef struct {
   uint32_t blob_off;        // 8-byte aligned byte offset in shape_blobs[]
   uint32_t blob_size;       // raw byte size of rt_path_shape_hdr_t + arrays
   uint32_t src_base;        // index into stage_srcs[]
   uint16_t nsrcs;
   uint16_t pad;
} leaf_stage_shape_t;

typedef struct {
   uint8_t  kind;            // LEAF_STAGE_{NET,PORT} | LEAF_STAGE_F_ERR_NE_REJ
   uint8_t  dst_hops;        // ancestor hops for watched (NET) or dst (PORT)
   uint16_t port_idx;        // cell port index
   uint16_t shape_idx;       // index into stage_shapes[]
   uint16_t dst_slot;        // ancestor slot for watched (NET) or dst (PORT)
   int32_t  dst_bit_offset;  // ancestor bit_offset
   uint32_t val_off;         // offset into cvals.u32[]
} leaf_stage_t;

typedef struct {
   ident_t  qual;            // tree_ident(hier)
   ident_t  body_name;       // shared MIR_UNIT_INSTANCE name
   uint32_t port_base;       // index into leaf_port_t[]
   uint16_t nports;          // 0 for generate blocks
   uint16_t flags;           // leaf_desc_flags_t
   uint32_t param_vec2_mask; // bit i = 1 if runtime param i is MIR_TYPE_VEC2
   uint32_t stage_base;      // index into leaf_stage_t[]
   uint32_t tcheck_off;      // index into tcheck_slots[] (if LEAF_F_SDF_TCHECK)
   uint16_t nstages;
   uint16_t pad;
} leaf_desc_t;

typedef struct _mir_leaf_table {
   leaf_desc_t        *descs;
   uint32_t            ndescs;
   uint32_t            max_descs;

   leaf_port_t        *ports;
   uint32_t            nports;
   uint32_t            max_ports;

   leaf_link_t        *links;
   uint32_t            nlinks;
   uint32_t            max_links;

   leaf_part_t        *parts;
   uint32_t            nparts;
   uint32_t            max_parts;

   leaf_res_fn_t      *res_fns;
   uint32_t            nres_fns;
   uint32_t            max_res_fns;

   leaf_stage_t       *stages;
   uint32_t            nstages;
   uint32_t            max_stages;

   leaf_stage_shape_t *stage_shapes;
   uint32_t            nstage_shapes;
   uint32_t            max_stage_shapes;

   uint8_t            *shape_blobs;
   uint32_t            shape_blobs_len;
   uint32_t            max_shape_blobs;

   leaf_stage_src_t   *stage_srcs;
   uint32_t            nstage_srcs;
   uint32_t            max_stage_srcs;

   rt_pd_cval_pool_t   cvals;

   int64_t            *tcheck_slots;
   uint32_t            ntcheck_slots;
   uint32_t            max_tcheck_slots;

   // Direct-mapped dedup cache for tcheck_slots: (off + 1), parallel len
   uint32_t           *tcheck_cache_off;
   uint32_t           *tcheck_cache_len;
   uint32_t            tcheck_cache_cap;

   // Open-addressed hash table: qual -> index + 1 in descs[] (0 = empty)
   uint32_t           *htab;
   uint32_t            htab_cap;
} mir_leaf_table_t;

bool mir_leaf_desc_enabled(void);

mir_leaf_table_t *mir_get_leaf_table(mir_context_t *mc);
void mir_release_leaf_table(mir_context_t *mc);
const leaf_desc_t *mir_get_leaf_desc(mir_context_t *mc, ident_t qual);
bool mir_has_leaf_desc(mir_context_t *mc, ident_t qual);

uint8_t mir_leaf_intern_res_fn(mir_context_t *mc, ident_t pkg_name,
                               ident_t var_name);
uint32_t mir_leaf_add_link(mir_context_t *mc, const leaf_link_t *link,
                           const leaf_part_t *parts, uint16_t nparts);
bool mir_leaf_intern_stage_shape(mir_context_t *mc, const void *blob,
                                 uint32_t blob_size,
                                 const leaf_stage_src_t *srcs, uint16_t nsrcs,
                                 uint16_t *idx_out);
uint32_t mir_leaf_add_cval(mir_context_t *mc,
                           const rt_path_vals_hdr_t *vhdr,
                           const rt_path_val_entry_t *ventries,
                           const int64_t *vpool);
uint32_t mir_leaf_intern_tcheck_slots(mir_context_t *mc,
                                      const int64_t *slots, uint32_t nslots);
void mir_leaf_put_desc(mir_context_t *mc, const leaf_desc_t *desc,
                       const leaf_port_t *ports, uint16_t nports,
                       const leaf_stage_t *stages, uint16_t nstages);
void mir_leaf_table_rebuild_index(mir_leaf_table_t *lt);

#endif  // _MIR_LEAF_H
