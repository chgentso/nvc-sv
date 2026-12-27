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

#ifndef _SVSIM_RT_H
#define _SVSIM_RT_H

// Run-time side of --sv-engine=fast.  The kernel calls these from the
// same places as the rt_island_* functions (model.c, island.c); each hook
// is a no-op while the model has no svsim manager (rt_svsim_model_ref
// holds NULL), which is always the case until a lowered design registers
// a module descriptor.

#include "prim.h"
#include "diag.h"
#include "rt/model.h"
#include "rt/defs.h"
#include "rt/pathstage.h"
#include "rt/structs.h"
#include "svsim/svsim.h"

typedef struct _rt_svsim_mgr rt_svsim_mgr_t;
typedef struct _rt_svsim_module rt_svsim_module_t;

// A chunk function as the runtime calls it: generated code is reached
// through a trampoline that passes `aux` (e.g. the JIT function), test
// code directly.  Returns an svsim_result_t.
typedef int32_t (*svsim_chunk_fn_t)(void *aux, svsim_inst_ctx_t *ctx,
                                    uint32_t local, uint32_t mode);

// What svsim needs from the kernel.  NULL ops in rt_svsim_mgr_new select
// the model.c implementation; unit tests provide their own.
typedef struct {
   // Deposit the current value of global net `net` on its kernel signal
   void (*publish)(void *arg, rt_svsim_mgr_t *mgr, uint32_t net);
   // Same for element `elem` of a memory only (optional)
   void (*publish_elem)(void *arg, rt_svsim_mgr_t *mgr, uint32_t net,
                        uint32_t elem);
   // Ask for another delta cycle (a change in the NBA region)
   void (*request_delta)(void *arg);
   // A latency-0 settle made `passes` passes over a cycle: true if that
   // reaches the delta cycle limit (the kernel has reported it)
   bool (*iteration_limit)(void *arg, rt_svsim_mgr_t *mgr, unsigned passes);
} svsim_kernel_ops_t;

typedef struct {
   uint32_t nnets;
   uint32_t ncones;
   uint32_t ncomb;
   uint32_t ngroups;
   uint32_t arena_words;
   uint32_t ff_words;
   uint64_t visits;
   uint64_t ff_runs;    // FF cone samples
   uint64_t ff_skips;   // FF cones skipped on their edge (not armed)
   uint32_t slink_dn;   // P -> C slice-links
   uint32_t slink_up;   // C -> P slice-links
   uint32_t npub;       // Nets with SVSIM_NET_PUB
   uint32_t nwatched;   // Nets with kernel input watch attached
} rt_svsim_stats_t;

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
bool model_svsim_iteration_limit(rt_model_t *m, unsigned passes);
tlab_t *rt_svsim_model_tlab(rt_model_t *m);
void model_svsim_release(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                         uint32_t count);
void model_svsim_init_event(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                            int32_t count);
void model_svsim_stamp_t0(rt_model_t *m, rt_signal_t *s, uint32_t offset);
void model_svsim_t0_event(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                          uint32_t count);
uint64_t model_next_non_svsim_time(rt_model_t *m, rt_event_fn_t skip_fn,
                                   uint64_t stop_time);
void model_svsim_mt_set_now(rt_model_t *m, uint64_t now);
bool model_svsim_mt_force_stopped(const rt_model_t *m);
void watch_set_inline_svsim(rt_watch_t *w, bool enable);
void model_svsim_wake_sva_procs(rt_model_t *m, rt_proc_t **procs,
                                uint32_t count);
bool model_svsim_read_int_sig(rt_signal_t *sig);
void model_svsim_clear_int_sig(rt_signal_t *sig);
void rt_checker_verify_register_sva(rt_model_t *m, void *sva,
                                    bool disable_in_engine);
void rt_checker_verify_engine_sva(rt_model_t *m, void *sva, uint64_t leaves,
                                  int disable, bool quiet_skipped,
                                  bool quiet_state, bool pre_armed,
                                  bool post_armed, bool has_pass);
void rt_checker_verify_sva_step_end(rt_model_t *m);

// Manager and registration (svsim-rt.c)
rt_svsim_mgr_t *rt_svsim_mgr_new(rt_model_t *m, const svsim_kernel_ops_t *ops,
                                 void *ops_arg);
void rt_svsim_mgr_free(rt_svsim_mgr_t *mgr);
rt_svsim_module_t *rt_svsim_add_module(rt_svsim_mgr_t *mgr, const void *blob,
                                       size_t size);
void rt_svsim_module_set_chunk(rt_svsim_module_t *mod, uint32_t chunk,
                               svsim_chunk_fn_t fn, void *aux);
const svsim_desc_t *rt_svsim_module_desc(rt_svsim_module_t *mod);
void rt_svsim_add_instance(rt_svsim_mgr_t *mgr, rt_svsim_module_t *mod,
                           svsim_inst_ctx_t *ctx, sig_shared_t **sigs,
                           const int32_t *sig_offsets, uint64_t **port_slots);
svsim_inst_ctx_t *rt_svsim_add_own_instance(rt_svsim_mgr_t *mgr,
                                            rt_svsim_module_t *mod,
                                            sig_shared_t **sigs,
                                            const int32_t *sig_offsets);
bool rt_svsim_finish_now(rt_svsim_mgr_t *mgr);

// Mark exit (same as x_svsim_mark, for C cones)
void rt_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local);

// Ingress: the kernel changed the value of global net g (a and b hold
// nwords * nelems words).  `blocking` is true outside the update phase
// (a process or the NBA region wrote the input).
void rt_svsim_ingress(rt_svsim_mgr_t *mgr, uint32_t g, const uint64_t *a,
                      const uint64_t *b, bool blocking);
void rt_svsim_input_watch(rt_model_t *m, rt_watch_t *w);

// Delta cycle limit: hints naming the active cones
void rt_svsim_limit_hints(rt_svsim_mgr_t *mgr, diag_t *d);

// Introspection
uint32_t rt_svsim_net_id(svsim_inst_ctx_t *ctx, uint32_t local);
void rt_svsim_net_value(rt_svsim_mgr_t *mgr, uint32_t g, uint64_t *a,
                        uint64_t *b);
uint32_t rt_svsim_cone_rank(rt_svsim_mgr_t *mgr, svsim_inst_ctx_t *ctx,
                            uint32_t local_cone);
void rt_svsim_get_stats(rt_svsim_mgr_t *mgr, rt_svsim_stats_t *st);

// Unit-test entry points for the unified delayed-update queue & min-heap
void rt_svsim_delay_sched_test(rt_svsim_mgr_t *mgr, uint32_t g, uint8_t bits,
                               uint64_t now, int64_t after, int64_t reject);
bool rt_svsim_delay_next_due(const rt_svsim_mgr_t *mgr, uint64_t *when_out);
void rt_svsim_delay_pop_due(rt_svsim_mgr_t *mgr, uint64_t now);

// Single-thread svsim-only time-step fast-forward (model_run)
rt_event_fn_t rt_svsim_timeout_fn(void);
uint64_t rt_svsim_next_due(const rt_svsim_mgr_t *mgr);
bool rt_svsim_next_due_touches_kernel(const rt_svsim_mgr_t *mgr);
void rt_svsim_disarm_timeout(rt_svsim_mgr_t *mgr);
void rt_svsim_rearm_timeout(rt_svsim_mgr_t *mgr);
bool rt_svsim_take_tc_violated(rt_svsim_mgr_t *mgr);
bool rt_svsim_can_fast_forward(const rt_svsim_mgr_t *mgr);
void rt_svsim_run_until(rt_model_t *m, rt_svsim_mgr_t *mgr, uint64_t t_limit);
bool rt_svsim_ok(const rt_svsim_mgr_t *mgr);

// Time zero (model.c reset_scope/reset loop)
void rt_svsim_adopt_stages(rt_model_t *m, rt_svsim_mgr_t *mgr);
void rt_svsim_adopt_tchecks(rt_model_t *m, rt_svsim_mgr_t *mgr);
void rt_svsim_prune_unused_pub(rt_svsim_mgr_t *mgr);
void rt_svsim_mt_init(rt_model_t *m, rt_svsim_mgr_t *mgr);
bool rt_svsim_mt_active(rt_model_t *m, rt_svsim_mgr_t *mgr);
bool rt_svsim_mt_advance(rt_model_t *m, rt_svsim_mgr_t *mgr,
                         uint64_t stop_time);
void rt_svsim_eval_tchecks(rt_model_t *m, rt_svsim_mgr_t *mgr,
                           uint64_t now, uint32_t iter);
void rt_svsim_reset(rt_model_t *m, rt_svsim_mgr_t *mgr);
bool rt_svsim_eval_reset(rt_model_t *m, rt_svsim_mgr_t *mgr, bool first,
                         bool *progress);
void rt_svsim_mark_reset_edges(rt_svsim_mgr_t *mgr);
void rt_svsim_stamp_t0(rt_svsim_mgr_t *mgr);

// Hosted path/net stage bridge (model.c <-> svsim-rt.c)
uint32_t model_path_stage_count(const rt_model_t *m);
void model_path_stage_info(const rt_model_t *m, uint32_t idx,
                           rt_path_stage_info_t *out);
void model_path_stage_src_info(const rt_model_t *m, uint32_t stage_idx,
                               uint32_t src_idx, rt_signal_t **sig,
                               uint32_t *offset, uint32_t *count,
                               uint64_t *last_event);
void model_path_stage_set_hosted(rt_model_t *m, uint32_t idx, bool hosted);
void model_path_stage_attach_kernel(rt_model_t *m, uint32_t idx);
void model_path_stage_replay_val(rt_model_t *m, uint32_t idx, uint64_t now,
                                 uint8_t nv);
void rt_svsim_stage_stats(const rt_svsim_mgr_t *mgr,
                          uint32_t *hosted_path, uint32_t *hosted_net,
                          uint64_t *cbs_path, uint64_t *cbs_net,
                          uint64_t *tx_sched, uint64_t *tx_cancel,
                          uint64_t *tx_mature, uint64_t *tx_after0,
                          uint64_t *tx_deep, uint32_t *max_depth);

// Delta cycle slots (model_cycle_body)
bool rt_svsim_eval(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot);
bool rt_svsim_eval_finish(rt_model_t *m, rt_svsim_mgr_t *mgr,
                          svsim_slot_t slot);
void rt_svsim_set_update_loop(rt_svsim_mgr_t *mgr, bool active);
bool rt_svsim_has_dirty(rt_svsim_mgr_t *mgr);
bool rt_svsim_has_commits(rt_svsim_mgr_t *mgr);
void rt_svsim_commit(rt_model_t *m, rt_svsim_mgr_t *mgr);
void rt_svsim_commit_finish(rt_model_t *m, rt_svsim_mgr_t *mgr);
bool rt_svsim_has_ccone_pend(rt_svsim_mgr_t *mgr);
void rt_svsim_eval_ccones(rt_model_t *m, rt_svsim_mgr_t *mgr);
void rt_svsim_flush_cover(rt_svsim_mgr_t *mgr);

// External access to svsim-owned signals (forwarded from island.c)
void rt_svsim_sync_to_signal(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_mem_unrelease(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count);
void rt_svsim_on_ext_deposit(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_on_observer_attached(rt_model_t *m, rt_signal_t *sig);
void rt_svsim_on_hier_bound(rt_model_t *m, rt_signal_t *sig);
// By-name access from a run-time tool to a net DECL of the instance
// SCOPE that the access plan hides: KERNEL if its kernel signal holds the
// value (as it does for every signal svsim does not own, after a sync),
// ARENA with *G if only svsim holds it, DEAD if no cone computes it
typedef enum {
   SVSIM_HDL_KERNEL,
   SVSIM_HDL_ARENA,
   SVSIM_HDL_DEAD,
} svsim_hdl_t;

svsim_hdl_t rt_svsim_hdl_net(rt_model_t *m, rt_scope_t *scope,
                             vlog_node_t decl, uint32_t *g);
void rt_svsim_hdl_read(rt_model_t *m, uint32_t g, uint32_t offset,
                       uint32_t count, uint8_t *bytes);
void rt_svsim_hdl_deposit(rt_model_t *m, uint32_t g, uint32_t offset,
                          uint32_t count, const uint8_t *bytes);
bool rt_svsim_put_bytes(rt_model_t *m, rt_signal_t *sig,
                        const uint8_t *bytes, uint32_t offset, uint32_t count,
                        bool is_force);
bool rt_svsim_put_packed(rt_model_t *m, rt_signal_t *sig, uint32_t msb_off,
                         uint32_t count, uint64_t a_val, uint64_t b_val,
                         uint32_t src_flags, bool is_force);
bool rt_svsim_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                uint32_t offset, uint32_t count);
void rt_svsim_release_now(rt_model_t *m, rt_signal_t *sig);

// Direct 64-bit bridge hooks for svcore <-> svsim boundary bypass
bool rt_svsim_sig_has_any_net(rt_svsim_mgr_t *mgr, rt_signal_t *sig);
bool rt_svsim_bridge_lookup(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                            int32_t off, uint32_t width,
                            bool require_unowned_input, uint32_t *g_out);
bool rt_svsim_bridge_write_ab(rt_svsim_mgr_t *mgr, uint32_t g,
                              const uint64_t *a, const uint64_t *b,
                              uint32_t width, uint32_t nwords, bool src_2s);
void rt_svsim_bridge_iter(rt_svsim_mgr_t *mgr,
                          void (*cb)(rt_signal_t *sig, uint32_t g,
                                     uint32_t width, uint32_t nwords,
                                     bool two_state, void *arg),
                          void *arg);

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

// Registration from generated code: x_svsim_inst_new allocates the
// context of an instance (with the port slot offsets after it), x_svsim_bind
// gives the kernel signal of a local net (local SVSIM_NONE: the generate-
// local net named after the path of the signal's scope below the
// instance, see svsim_net_desc_t.name; other signals are ignored) and
// x_svsim_chunk a chunk function as a closure over the instance context
void *x_svsim_inst_new(void *module);
void x_svsim_bind(void *ctx, uint32_t local, sig_shared_t *ss,
                  int32_t offset);
void x_svsim_chunk(void *ctx, uint32_t chunk, ffi_closure_t *closure);

#endif  // _SVSIM_RT_H
