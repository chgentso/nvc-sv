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

#ifndef _VLOG_ISLAND_LOWER_H
#define _VLOG_ISLAND_LOWER_H

#include "prim.h"
#include "hash.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-phase.h"

typedef struct {
   uint32_t *write_sigs;
   uint32_t  n_write_sigs;
   uint32_t  n_fused_ff;
   uint32_t  n_report_live;
   uint32_t *report_procs;
   ident_t   ff_sym;
   ident_t   ff_sym_a;     // Speculative variants (NVC_ISLAND_SPEC)
   ident_t   ff_sym_ah;
   char     *ff_key;
   bool      shared;
   bool      emit_fn;
} vlog_island_dom_m3_t;

typedef struct {
   bool      live;
   bool      disable_in_engine;  // Effective engine-disable (scalar, const, or expr)
   int32_t   dis_sig_idx;        // 1-bit disable sig index in isl->sigs[], or -1
   uint32_t *hist_a_off;         // [cc->nhists]
   uint32_t *hist_b_off;         // [cc->nhists]
   uint32_t  hist_bytes;
   ident_t   eval_sym;
   char     *eval_key;
   bool      eval_shared;
   bool      emit_eval;
   ident_t   hist_init_sym;
   char     *hist_init_key;
   bool      hist_init_shared;
   bool      emit_hist_init;
   ident_t   dis_eval_sym;
   char     *dis_eval_key;
   bool      dis_eval_shared;
   bool      emit_dis_eval;
} vlog_island_ccone_m5_t;

typedef struct {
   const vlog_island_t    *isl;
   bool                   *fused_proc;     // [isl->nprocs]
   bool                   *report_proc;    // [isl->nprocs]
   uint32_t               *report_proc_id; // [isl->nprocs] module-wide 1-based id
   uint32_t                n_fused_comb;
   uint32_t                n_fused_ff;
   uint32_t                n_report_live;
   uint32_t                n_report_dead;
   uint32_t               *comb_report_procs; // [n_comb_report_live] proc indices
   uint32_t                n_comb_report_live;
   vlog_island_ccone_m5_t *ccones;         // [isl->nccones]
   uint32_t                n_ccone_live;
   uint32_t               *shadow_a_off;   // [isl->nsigs]
   uint32_t               *shadow_b_off;   // [isl->nsigs]
   uint32_t               *shadow_sigs;    // [n_shadow_sigs]
   vlog_node_t            *shadow_sampled_decls; // [n_shadow_sigs]
   uint32_t                n_shadow_sigs;
   uint32_t                shadow_bytes;
   bool                   *sig_in;         // [isl->nsigs]
   bool                   *sig_out;        // [isl->nsigs]
   bool                   *sig_comb_w;     // [isl->nsigs]
   bool                   *sig_comb_r;     // [isl->nsigs]
   bool                   *sig_ext_w;      // [isl->nsigs]
   bool                   *sig_proc_w;     // [isl->nsigs]
   bool                   *sig_late;       // [isl->nsigs]
   vlog_island_dom_m3_t   *doms;           // [isl->ndomains]
   ident_t                 eval_sym;
   char                   *comb_key;
   bool                    comb_shared;
   bool                    emit_comb;
   ident_t                 reset_eval_sym;
   char                   *reset_comb_key;
   bool                    reset_comb_shared;
   bool                    emit_reset_comb;
   bool                    skip_sv_reset;
   bool                    spec;           // Speculative two-state variants
   ident_t                 eval_sym_a;
   ident_t                 eval_sym_ah;
   bool                   *sig_spec_fb;    // [isl->nsigs] RT_ISIG_SPEC_FB
} vlog_island_m2_t;

typedef struct {
   vlog_island_plan_t *plan;
   vlog_island_m2_t   *islands;            // [plan->nislands]
   hset_t             *fused_stmts;
   hset_t             *owned_ccone_stmts;  // Claimed C-cone V_ALWAYS stmts
   hset_t             *owned_helper_stmts; // Claimed replaceable helper stmts
   uint32_t           *claimed_helper_ids; // Safe helper proc_ids to claim
   uint32_t            n_claimed_helper_ids;
   unsigned            refs;               // Deferred speculative variants + 1
   bool                needs_shared_resolve;
} vlog_island_lower_ctx_t;

vlog_island_lower_ctx_t *vlog_island_lower_prepare(vlog_node_t body,
                                                   bool is_mixed,
                                                   mir_unit_t *inst_mu,
                                                   bool cover_counts,
                                                   bool assert_cover);
vlog_island_lower_ctx_t *vlog_island_lower_prepare_deferred(vlog_node_t body,
                                                            bool is_mixed,
                                                            mir_unit_t *inst_mu,
                                                            bool cover_counts,
                                                            bool assert_cover);
vlog_island_lower_ctx_t *vlog_island_lower_prepare_gen_ccones(vlog_node_t body,
                                                              mir_unit_t *inst_mu,
                                                              bool cover_counts,
                                                              bool defer_shared);
void vlog_island_lower_resolve_shared(vlog_island_lower_ctx_t *ctx,
                                      mir_context_t *mc, vlog_node_t body);
void vlog_island_lower_emit_init(vlog_island_lower_ctx_t *ctx,
                                 mir_unit_t *inst_mu, mir_value_t self);
void vlog_island_lower_emit_funcs(vlog_island_lower_ctx_t *ctx,
                                  mir_context_t *mc, vlog_node_t body,
                                  ident_t qual);
void vlog_island_lower_free(vlog_island_lower_ctx_t *ctx);
void vlog_island_lower_lazy_gen(bool allow);
void vlog_island_lower_eager_variants(bool eager);
bool vlog_island_lower_keep_arena(void);
bool vlog_island_lower_thread_kept_arena(void);
void vlog_island_lower_reset_thread_kept_arena(void);
void vlog_island_lower_forget(void);

// While set, the declarations in DECLS count as signals of the instance
// although their kernel signals are not made yet (svsim, --access)
void vlog_island_set_pending(hset_t *decls);

// Whether the island storage lowering supports process ip; sig_map maps
// each declaration to its island_sig_t (--sv-engine=fast uses the same
// lowering for its cones)
bool vlog_island_proc_lowerable(const vlog_island_t *isl,
                                const island_proc_t *ip, hash_t *sig_map,
                                mir_unit_t *inst_mu);

// Whether the dry-run predicate lowering supports an IPROC_REPORT process ip
bool vlog_island_report_lowerable(const vlog_island_t *isl,
                                  const island_proc_t *ip, hash_t *sig_map,
                                  mir_unit_t *inst_mu);

// Register an engine-eligible report/checker process of module body QUAL so
// its kernel process emits the __sv_engine_owned(scope, proc_id) check at
// reset.  PROC_ID is 1-based; returns 0 when STMT is not registered.
void vlog_island_register_engine_proc(mir_context_t *mc, ident_t qual,
                                      vlog_node_t stmt, uint32_t proc_id);
uint32_t vlog_island_engine_proc_id(mir_context_t *mc, ident_t qual,
                                    vlog_node_t stmt, int *hops_out);
void vlog_island_export_persist_state(mir_context_t *mc,
                                      vlog_persist_state_t *out);
void vlog_island_import_persist_state(mir_context_t *mc,
                                      const vlog_persist_state_t *st);

void vlog_island_register_gen_scope(mir_context_t *mc, ident_t qual,
                                    ident_t parent);
bool vlog_island_gen_stmt_fused(mir_context_t *mc, ident_t qual,
                                vlog_node_t stmt);
// A generate-scope statement of the body qual (the root of its generate
// scopes) that runs inside compiled code: the generate scope bodies skip
// it (--sv-engine=fast cones use this as the island lowering does)
void vlog_island_add_gen_fused(mir_context_t *mc, ident_t qual,
                               vlog_node_t orig);
// The body whose generate scope qual is, and how many scopes up it is
ident_t vlog_island_gen_root(mir_context_t *mc, ident_t qual, int *hops);
void vlog_island_emit_gen_local_attaches(mir_context_t *mc, mir_unit_t *mu,
                                         vlog_node_t body, ident_t qual,
                                         ident_t parent);

#endif  // _VLOG_ISLAND_LOWER_H
