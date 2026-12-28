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

#ifndef _SVCORE_CORE_RT_H
#define _SVCORE_CORE_RT_H

#include "prim.h"
#include "ident.h"
#include "rt/model.h"
#include "rt/structs.h"
#include "svcore/core-ir.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct _rt_svcore_mgr rt_svcore_mgr_t;

typedef enum {
   SVCORE_SLOT_UPDATE,
   SVCORE_SLOT_PROCESS,
} svcore_slot_t;

typedef enum {
   SVCORE_BIND_INPUT       = 0,
   SVCORE_BIND_OUTPUT      = 1,
   SVCORE_BIND_MAT         = 2,
   SVCORE_BIND_PASSTHROUGH = 3,
   SVCORE_BIND_STATE       = 4,
} svcore_bind_kind_t;

// Descriptor serialization (build time -> embedded MIR const array)
void *svcore_build_desc(const core_region_t *r, size_t *out_size);

// Model accessor & watch helper (model.c)
rt_svcore_mgr_t **rt_svcore_model_ref(rt_model_t *m);
void watch_set_inline_svcore(rt_watch_t *w, bool enable);
bool rt_svcore_lookup_hier_sig(rt_model_t *m, const char *block_hier,
                               const char *decl_name,
                               rt_signal_t **sig_out, int32_t *off_out);
void rt_svcore_set_signal_register(rt_signal_t *sig, bool is_reg);
bool rt_svcore_publish_writable_signal(rt_model_t *m, rt_signal_t *sig,
                                       int32_t sig_off, const uint64_t *a,
                                       const uint64_t *b, const uint8_t *bytes,
                                       uint32_t width, uint32_t nwords,
                                       bool two_state, bool is_proc_var,
                                       bool *blocked_by_force_out);

// Nets which only the waveform dump reads are fed to it from the engine
// state.  Attached when the dump starts; a net leaves for good when any
// other user of its kernel signal appears (island.c entry points)
void rt_svcore_wave_attach(rt_model_t *m, wave_dumper_t *wd);
void rt_svcore_wave_detach(rt_model_t *m);
void rt_svcore_wdirect_leave(rt_model_t *m, rt_signal_t *sig);

// Direct 64-bit arena bridges (svcore <-> svcore and svcore <-> svsim)
void rt_svcore_bridge_teardown(rt_model_t *m, rt_signal_t *sig);
bool rt_svcore_bridge_write_ab(rt_model_t *m, rt_signal_t *sig,
                               uint32_t width, uint32_t nwords,
                               const uint64_t *a, const uint64_t *b,
                               bool src_2s);

// Lifecycle
void rt_svcore_mgr_free(rt_svcore_mgr_t *mgr);
void rt_svcore_print_stats(rt_svcore_mgr_t *mgr);

// Registration intrinsics (called from lowered block MIR via jit-intrin.c)
void *x_svcore_register(const void *desc_blob, size_t size);
void x_svcore_bind(void *reg_ptr, uint32_t kind, uint32_t idx,
                   sig_shared_t *ss, int32_t offset);
void *x_svcore_find_region(const char *root_name, size_t len);
void *x_svcore_register_shell(void);
void x_svcore_get_passthrough(void *reg_ptr, uint32_t idx,
                              sig_shared_t **ss_out, int32_t *off_out);
void x_svcore_get_mat(void *reg_ptr, uint32_t idx,
                      sig_shared_t **ss_out, int32_t *off_out);
void x_svcore_bind_sva(void *reg_ptr, uint32_t sva_idx, void *sva_ptr);

// Scope & hierarchical reference queries (reheat.c, ename.c)
bool rt_svcore_is_active_model(rt_model_t *m);
bool rt_svcore_lookup_block_sig(rt_model_t *m, tree_t block, ident_t decl_name,
                                rt_signal_t **sig_out, int32_t *off_out);
bool rt_svcore_is_root_scope(rt_model_t *m, rt_scope_t *s);
bool rt_svcore_scope_has_cutouts(rt_model_t *m, rt_scope_t *s);
bool rt_svcore_is_shell_scope(rt_model_t *m, rt_scope_t *s);
bool rt_svcore_is_vhdl_cutout_name(rt_model_t *m, const char *dotted);
void *rt_svcore_hier_var(rt_model_t *m, tree_t block, ident_t name);

// Inline input watch callback (model.c)
void rt_svcore_input_watch(rt_model_t *m, rt_watch_t *w);

// Time-zero reset hooks (model.c)
void rt_svcore_reset(rt_model_t *m, rt_svcore_mgr_t *mgr);
bool rt_svcore_eval_reset(rt_model_t *m, rt_svcore_mgr_t *mgr, bool first,
                          bool *progress);
void rt_svcore_mark_reset_edges(rt_svcore_mgr_t *mgr);

// Delta-cycle hooks (model.c)
bool rt_svcore_has_dirty(const rt_svcore_mgr_t *mgr);
bool rt_svcore_has_update_dirty(const rt_svcore_mgr_t *mgr);
bool rt_svcore_has_pending(const rt_svcore_mgr_t *mgr);
bool rt_svcore_has_commits(const rt_svcore_mgr_t *mgr);
bool rt_svcore_has_viols(const rt_svcore_mgr_t *mgr);
bool rt_svcore_has_sva_pend(const rt_svcore_mgr_t *mgr);
bool rt_svcore_eval(rt_model_t *m, rt_svcore_mgr_t *mgr, svcore_slot_t slot);
bool rt_svcore_commit(rt_model_t *m, rt_svcore_mgr_t *mgr);
void rt_svcore_eval_svas(rt_model_t *m, rt_svcore_mgr_t *mgr);
void rt_svcore_check_violations(rt_model_t *m, rt_svcore_mgr_t *mgr);

// VHDL Mode-B / core switching (model.c, island.c, core-rt.c)
void rt_svcore_attach_vhdl_mode_b(rt_model_t *m, rt_scope_t *root_scope,
                                  const char *root_name,
                                  tree_t *cutout_blocks, unsigned n_cutouts,
                                  tree_t *obs_procs, unsigned n_obs);
bool rt_svcore_has_vhdl_active(const rt_svcore_mgr_t *mgr);
bool rt_svcore_has_vhdl_tick(const rt_svcore_mgr_t *mgr);
uint64_t rt_svcore_vhdl_demote_seq(const rt_svcore_mgr_t *mgr);
void rt_svcore_vhdl_tick(rt_model_t *m, rt_svcore_mgr_t *mgr, bool settled);
void rt_svcore_vhdl_pre_island(rt_model_t *m, rt_svcore_mgr_t *mgr);
void rt_svcore_vhdl_on_sig_force(rt_model_t *m, rt_signal_t *sig);
void rt_svcore_vhdl_on_sig_write(rt_model_t *m, rt_signal_t *sig);
void rt_svcore_vhdl_on_observer_attached(rt_model_t *m, rt_signal_t *sig);
void rt_svcore_vhdl_on_observer_attached_from(rt_model_t *m, rt_signal_t *sig,
                                               const uint8_t *owner_mute);

#endif  // _SVCORE_CORE_RT_H
