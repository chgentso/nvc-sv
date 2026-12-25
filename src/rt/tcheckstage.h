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

#ifndef _RT_TCHECKSTAGE_H
#define _RT_TCHECKSTAGE_H

#include "prim.h"
#include "rt/defs.h"

#include <stdint.h>
#include <stddef.h>

// Edge kinds for timing-check events (matches V_EVENT_* semantics)
enum {
   RT_TC_EDGE_LEVEL   = 0,  // Any event on the watched signal/slice
   RT_TC_EDGE_POSEDGE = 1,  // 4-state posedge on bit
   RT_TC_EDGE_NEGEDGE = 2,  // 4-state negedge on bit
   RT_TC_EDGE_EDGE    = 3,  // 4-state posedge or negedge on bit
};

// Simple C timing-check condition kinds (evaluated on event without watching)
enum {
   RT_TC_COND_NONE     = 0,  // Always true
   RT_TC_COND_FALSE    = 1,  // Always false (check inert)
   RT_TC_COND_BIT_MASK = 2,  // (masks[0] >> val(sigs[0])) & 1
   RT_TC_COND_AND      = 3,  // Conjunction of nargs 1-bit masked literals
   RT_TC_COND_OR       = 4,  // Disjunction of nargs 1-bit masked literals
   RT_TC_COND_EQ_SIG   = 5,  // 1-bit signal comparison (nargs = op 0..3)
};

// Comparison sub-ops for RT_TC_COND_EQ_SIG
enum {
   RT_TC_EQ_LOG  = 0,  // a == b  (false if either is x/z)
   RT_TC_EQ_CASE = 1,  // a === b
   RT_TC_NE_LOG  = 2,  // a != b  (false if either is x/z)
   RT_TC_NE_CASE = 3,  // a !== b
};

#define RT_TC_MAX_LITS 6
#define RT_TC_NO_SLOT  UINT16_MAX

// Compact condition descriptor (24 bytes)
typedef struct {
   uint8_t  kind;                   // RT_TC_COND_*
   uint8_t  nargs;                  // AND/OR: 2..RT_TC_MAX_LITS; EQ_SIG: RT_TC_*
   uint8_t  masks[RT_TC_MAX_LITS];  // 4-bit 4-state value masks (bit v = 0,1,z,x)
   uint16_t sigs[RT_TC_MAX_LITS];   // Indices into stage->sigs[]
} rt_tcheck_cond_t;

// Immutable shared Shape binary blob layout (8-byte aligned):
//   rt_tcheck_shape_hdr_t  hdr;
//   rt_tcheck_entry_desc_t entries[hdr.nchecks];
//   rt_tcheck_sig_desc_t   sdescs[hdr.nsigs];

typedef struct {
   uint32_t nchecks;
   uint32_t nsigs;
   uint32_t nslots;
   uint32_t flags;
} rt_tcheck_shape_hdr_t;

typedef struct {
   uint8_t          kind;           // vlog_tcheck_kind_t (V_TCHECK_*)
   uint8_t          ev0_edge;       // RT_TC_EDGE_* (ref or stamp)
   uint8_t          ev1_edge;       // RT_TC_EDGE_* (data or check)
   uint8_t          has_notifier;   // 1 if ntf_sig is valid
   uint16_t         ev0_sig;        // Index into stage->sigs[]
   uint16_t         ev1_sig;        // Index into stage->sigs[]
   uint16_t         ntf_sig;        // Index into stage->sigs[]
   uint16_t         lim0_slot;      // Slot index or RT_TC_NO_SLOT
   uint16_t         lim1_slot;      // Slot index or RT_TC_NO_SLOT
   uint16_t         ev0_dsig;       // Delayed copy of ev0_sig or RT_TC_NO_SLOT
   uint16_t         ev1_dsig;       // Delayed copy of ev1_sig or RT_TC_NO_SLOT
   uint16_t         dly0_slot;      // Delay of ev0_sig slot or RT_TC_NO_SLOT
   uint16_t         dly1_slot;      // Delay of ev1_sig slot or RT_TC_NO_SLOT
   uint16_t         pad;
   int64_t          lim0_const;     // Constant limit 0 in fs (setup for sh/rr)
   int64_t          lim1_const;     // Constant limit 1 in fs (hold/thr)
   int64_t          dly0_const;     // Constant delay of ev0_sig in fs
   int64_t          dly1_const;     // Constant delay of ev1_sig in fs
   int64_t          prec;           // Time precision of the check in fs
   rt_tcheck_cond_t ev0_cond;       // &&& condition on ev0
   rt_tcheck_cond_t ev1_cond;       // &&& condition on ev1
   rt_tcheck_cond_t ts_cond;        // IEEE 1800 31.9.2 timestamp condition
   rt_tcheck_cond_t tc_cond;        // IEEE 1800 31.9.2 timecheck condition
} rt_tcheck_entry_desc_t;

typedef struct {
   uint8_t is_vhdl;
   uint8_t is_watched;
   uint8_t pad[2];
} rt_tcheck_sig_desc_t;

void *x_tcheck_stage_new(const void *shape, size_t shape_size,
                         const int64_t *slots);
void x_tcheck_stage_add_sig(void *stage, uint32_t idx, sig_shared_t *sig,
                            uint32_t offset, uint32_t count);
void x_tcheck_stage_set_locus(void *stage, uint32_t idx, object_t *where);
void x_tcheck_stage_finish(void *stage);
bool x_tcheck_initial_bit(const sig_shared_t *ss, uint32_t offset,
                          bool is_vhdl);

// Hosted timing-check bridge (model.c <-> svsim-rt.c)
uint32_t model_tcheck_stage_count(const rt_model_t *m);
void model_tcheck_stage_info(const rt_model_t *m, uint32_t idx,
                             const rt_tcheck_shape_hdr_t **shdr,
                             const rt_tcheck_entry_desc_t **entries,
                             const rt_tcheck_sig_desc_t **sdescs);
void model_tcheck_stage_sig_info(const rt_model_t *m, uint32_t idx,
                                 uint32_t sidx, rt_signal_t **sig,
                                 uint32_t *offset, uint32_t *count);
bool model_tcheck_stage_check_info(const rt_model_t *m, uint32_t idx,
                                   uint32_t cidx, int64_t *lim0, int64_t *lim1,
                                   int64_t *dly0, int64_t *dly1,
                                   uint16_t *ev0, uint16_t *ev1);
void model_tcheck_stage_attach_kernel(rt_model_t *m, uint32_t idx);
void model_tcheck_report_violation(rt_model_t *m, uint32_t stage_idx,
                                   uint32_t check_idx, int64_t stamp,
                                   int64_t limit);

#endif  // _RT_TCHECKSTAGE_H
