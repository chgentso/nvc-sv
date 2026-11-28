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

#ifndef _SVSIM_RT_H
#define _SVSIM_RT_H

// Run-time side of --sv-engine=fast.  The kernel calls these from the
// same places as the rt_island_* functions (model.c, island.c); each hook
// is a no-op while the model has no svsim manager (rt_svsim_model_ref
// holds NULL), which is always the case until a lowered design registers
// a module descriptor.

#include "prim.h"
#include "rt/model.h"
#include "rt/defs.h"
#include "rt/structs.h"
#include "svsim/svsim.h"

typedef struct _rt_svsim_mgr rt_svsim_mgr_t;

// Kernel slots of a delta cycle (model_cycle_body)
typedef enum {
   SVSIM_SLOT_UPDATE,    // After signal updates, before processes: ASSIGN
                         // and CONNECT cones of changed inputs
   SVSIM_SLOT_PROCESS,   // After processes: COMB cones, then FF samples
   SVSIM_SLOT_NBA,       // NBA region: FF commits
} svsim_slot_t;

// A signal whose storage is owned by svsim carries SIG_F_ISLAND (so the
// existing call sites route into island.c) and SIG_F_SVSIM (so the
// island.c entry points forward to svsim)
static inline bool rt_svsim_owns(const rt_signal_t *s)
{
   return s != NULL && (s->shared.flags & SIG_F_SVSIM);
}

// Model (model.c)
rt_svsim_mgr_t **rt_svsim_model_ref(rt_model_t *m);
void rt_svsim_mgr_free(rt_svsim_mgr_t *mgr);

// Time zero (model.c reset_scope/reset loop)
void rt_svsim_reset(rt_model_t *m, rt_svsim_mgr_t *mgr);
bool rt_svsim_eval_reset(rt_model_t *m, rt_svsim_mgr_t *mgr, bool first,
                         bool *progress);
void rt_svsim_mark_reset_edges(rt_svsim_mgr_t *mgr);

// Delta cycle slots (model_cycle_body)
bool rt_svsim_eval(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot);
bool rt_svsim_has_dirty(rt_svsim_mgr_t *mgr);
bool rt_svsim_has_commits(rt_svsim_mgr_t *mgr);
void rt_svsim_commit(rt_model_t *m, rt_svsim_mgr_t *mgr);

// External access to svsim-owned signals (forwarded from island.c)
void rt_svsim_sync_to_signal(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count);
void rt_svsim_on_ext_deposit(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_on_observer_attached(rt_model_t *m, rt_signal_t *sig);
bool rt_svsim_put_bytes(rt_model_t *m, rt_signal_t *sig,
                        const uint8_t *bytes, uint32_t offset, uint32_t count,
                        bool is_force);
bool rt_svsim_put_packed(rt_model_t *m, rt_signal_t *sig, uint32_t msb_off,
                         uint32_t count, uint64_t a_val, uint64_t b_val,
                         uint32_t src_flags, bool is_force);
bool rt_svsim_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                uint32_t offset, uint32_t count);

// Registration from the lowered instance init code (wired to intrinsics
// when the lowering emits them).  x_svsim_module may be called by every
// instance with the same descriptor and returns the same module.  sigs
// holds the kernel signal of each local net (NULL for a temporary) and
// sig_offsets the offset of the net in it (NULL: all zero); local nets
// of different instances with the same signal and offset are one global
// net, so a port net collapsed onto its actual shares its storage.
// port_slots is an array of nports pointers that becomes ctx->slots.
void *x_svsim_module(const void *desc, size_t size);
void x_svsim_instance(void *module, svsim_inst_ctx_t *ctx,
                      sig_shared_t **sigs, const int32_t *sig_offsets,
                      uint64_t **port_slots);
void x_svsim_finish(void);

#endif  // _SVSIM_RT_H
