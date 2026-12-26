//
//  Copyright (C) 2022-2026 Nick Gasson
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

#ifndef _VLOG_PHASE_H
#define _VLOG_PHASE_H

#include "prim.h"
#include "cov/cov-api.h"
#include "mir/mir-unit.h"

void vlog_preprocess(text_buf_t *tb, bool precise);
void vlog_preprocess_reset(void);
vlog_node_t vlog_parse(void);
void vlog_set_default_timescale(uint64_t unit_fs, unsigned precision_log10);
void vlog_check(vlog_node_t v);
void vlog_dump(vlog_node_t v, int indent);
void vlog_simp(vlog_node_t mod);
vlog_node_t vlog_simp_format(vlog_node_t v);
void vlog_trans(vlog_node_t mod, tree_t out);
void vlog_lower_udp(mir_unit_t *mu, object_t *obj);

// Combinational and sequential tables svsim runs natively (vlog-udp.c)
#define VLOG_UDP_SVSIM_MAX_INPUTS 12
#define VLOG_UDP_SEQ_MAX_INPUTS   16
#define VLOG_UDP_SVSIM_WORDS(n) (((UINT64_C(1) << (n)) + 63) / 64)
struct _svsim_seq_row;
bool vlog_udp_svsim_ok(vlog_node_t body);
bool vlog_udp_is_seq(vlog_node_t body);
uint32_t vlog_udp_svsim_seq_inputs_used(vlog_node_t body);
uint32_t vlog_udp_svsim_seq_encode(vlog_node_t body,
                                   struct _svsim_seq_row *rows,
                                   bool *has_init, uint8_t *init_val,
                                   bool *has_level_row);
void vlog_udp_svsim_masks(vlog_node_t body, uint64_t *ones, uint64_t *unknown);
mir_value_t vlog_udp_svsim_value(mir_unit_t *mu, vlog_node_t body,
                                 const mir_value_t *ins);
void vlog_lower_block(mir_context_t *mc, ident_t parent, tree_t b);
bool vlog_try_leaf_desc(mir_context_t *mc, ident_t parent, tree_t b);
void vlog_set_interconnect_nettype(vlog_node_t decl, vlog_node_t nettype);
void vlog_note_iface_body(vlog_node_t body);
void vlog_find_multi_driver_nets_body(mir_context_t *mc, vlog_node_t body);
void vlog_lower_set_design(mir_context_t *mc, tree_t top);

// A variable read as its constant initial value as nothing writes it:
// a tool may not write it either
bool vlog_lower_is_const_var(vlog_node_t decl);
bool vlog_lower_is_href_inout(vlog_node_t decl);
bool vlog_lower_port_drives_actual(vlog_node_t mod, vlog_node_t port);

typedef struct _vlog_inst_lower vlog_inst_lower_t;

vlog_inst_lower_t *vlog_lower_instance_prepare(mir_context_t *mc,
                                               vlog_node_t body,
                                               ident_t parent,
                                               ident_t defer_parent,
                                               tree_t trans,
                                               cover_data_t *cover,
                                               cover_obj_t cscope,
                                               bool find_drivers,
                                               bool defer_shared);
bool vlog_lower_instance_needs_shared_resolve(const vlog_inst_lower_t *st);
void vlog_lower_instance_resolve_shared(vlog_inst_lower_t *st);
void vlog_lower_instance_emit(vlog_inst_lower_t *st);
void vlog_lower_instance_finish(vlog_inst_lower_t *st, ident_t parent_cloned);

// --2state=islands: the analysis vlog_lower_instance_prepare makes for the
// processes lowered later, for an instance loaded from persisted MIR
void vlog_lower_note_two_state(vlog_node_t body, tree_t trans);
void vlog_lower_instance(mir_context_t *mc, vlog_node_t body, ident_t parent,
                         tree_t trans, cover_data_t *cover, cover_obj_t cscope);
struct _vlog_island;

// Variant of an island function (speculative two-state, NVC_ISLAND_SPEC)
typedef enum {
   VLOG_ISLAND_SPEC_NONE,        // Four-state
   VLOG_ISLAND_SPEC_UNCHECKED,   // "$a": four-state state values are 0/1
   VLOG_ISLAND_SPEC_CHECKED,     // "$ah": loads check the unknown bits
} vlog_island_spec_t;

void vlog_lower_island_comb_fn(mir_context_t *mc, vlog_node_t body,
                               ident_t qual, ident_t sym,
                               const struct _vlog_island *isl,
                               const bool *fused_proc, const bool *report_proc,
                               bool is_shared, vlog_island_spec_t spec);
mir_unit_t *vlog_lower_island_comb_unit(mir_context_t *mc, vlog_node_t body,
                                        ident_t qual, ident_t sym,
                                        const struct _vlog_island *isl,
                                        const bool *fused_proc,
                                        const bool *report_proc,
                                        bool is_shared,
                                        vlog_island_spec_t spec);
mir_unit_t *vlog_lower_island_ff_unit(mir_context_t *mc, vlog_node_t body,
                                      ident_t qual, ident_t sym,
                                      const struct _vlog_island *isl,
                                      uint32_t domain_idx,
                                      const bool *fused_proc,
                                      const bool *report_proc, bool is_shared,
                                      vlog_island_spec_t spec);
void vlog_lower_island_reset_comb_fn(mir_context_t *mc, vlog_node_t body,
                                     ident_t qual, ident_t sym,
                                     const struct _vlog_island *isl,
                                     const bool *fused_proc,
                                     const bool *report_proc, bool is_shared);
void vlog_lower_island_ff_fn(mir_context_t *mc, vlog_node_t body,
                             ident_t qual, ident_t sym,
                             const struct _vlog_island *isl,
                             uint32_t domain_idx, const bool *fused_proc,
                             const bool *report_proc, bool is_shared,
                             vlog_island_spec_t spec);
bool vlog_always_is_static_wait(vlog_node_t v);
mir_unit_t *vlog_lower_island_report_pred_unit(mir_context_t *mc,
                                               vlog_node_t body,
                                               ident_t qual, ident_t sym,
                                               const struct _vlog_island *isl,
                                               uint32_t proc_idx,
                                               bool is_shared);

struct _island_ccone;
struct _island_sig;

// Configuration for standalone C-cone leaf-mask / disable / history lowering
// (shared front end for islands and svsim runtimes).
typedef struct {
   const struct _vlog_island  *isl;
   const struct _island_ccone *ccone;
   const void                 *extra_sigs;    // optional [nextra_sigs] island_sig_t
   uint32_t                    nextra_sigs;
   const uint32_t             *live_a_off;    // [nsigs + nextra_sigs] optional live a_off
   const uint32_t             *live_b_off;    // [nsigs + nextra_sigs] optional live b_off
   const uint32_t             *shadow_a_off;  // [nsigs + nextra_sigs] optional shadow a_off
   const uint32_t             *shadow_b_off;  // [nsigs + nextra_sigs] optional shadow b_off
   const uint32_t             *hist_a_off;    // [ccone->nhists] optional history a_off
   const uint32_t             *hist_b_off;    // [ccone->nhists] optional history b_off
} vlog_ccone_eval_cfg_t;

// Lower a C-cone evaluation function:
//   int64_t sym(void *ctx, uint8_t *live_state, uint8_t *shadow_state,
//               uint8_t *hist_state, uint64_t *out_buf)
// Returns the packed leaf mask; when out_buf != NULL writes
// out_buf[0] = leaf_mask, out_buf[1] = unk_mask, out_buf[2] = disable_now.
mir_unit_t *vlog_lower_island_ccone_eval_unit(mir_context_t *mc,
                                              vlog_node_t body,
                                              ident_t qual, ident_t sym,
                                              const vlog_ccone_eval_cfg_t *cfg,
                                              bool is_shared);

// Lower a C-cone history initialiser for $past/$rose/$fell/$stable/$changed:
//   int64_t sym(void *ctx, uint8_t *shadow_state, uint8_t *hist_state)
mir_unit_t *vlog_lower_island_ccone_hist_init_unit(
   mir_context_t *mc, vlog_node_t body, ident_t qual, ident_t sym,
   const vlog_ccone_eval_cfg_t *cfg, bool is_shared);

// Lower a C-cone async disable predicate check (for disable_in_engine):
//   int64_t sym(void *ctx, uint8_t *live_state) -> 0 or 1
mir_unit_t *vlog_lower_island_ccone_disable_unit(
   mir_context_t *mc, vlog_node_t body, ident_t qual, ident_t sym,
   const vlog_ccone_eval_cfg_t *cfg, bool is_shared);

// A chunk function of --sv-engine=fast (svsim/svsim.h): one case per cone,
// each cone the island processes it covers, over the svsim flat state
typedef struct {
   const struct _vlog_island *isl;
   const uint32_t *sig_net;     // [isl->nsigs] local net or UINT32_MAX
   const int32_t  *sig_slot;    // [isl->nsigs] port slot or -1
   const int32_t  *sig_mem;     // [isl->nsigs] memory slot or -1
   const uint32_t *sig_word;    // [isl->nsigs] word offset in the block
   const bool     *sig_multi;   // [isl->nsigs] NBA-assigned more than once
   const bool     *sig_unmarked;  // [isl->nsigs] SVSIM_NET_UNMARKED
   uint32_t        plane_off;   // Context: byte offset of plane_delta
   uint32_t        next_off;    // Context: byte offset of next_delta
   uint32_t        ff_plane_off; // Context: byte offset of ff_plane_delta
   uint32_t        mark_all_off;  // Context: byte offset of mark_all
   uint32_t        slot_off;    // Context: byte offset of slot offsets
   uint32_t        next_slot_off; // Context: byte offset of A' slot offsets
   uint32_t        mems_off;    // Context: byte offset of mems
   uint32_t        dirty_off;   // Context: byte offsets of dirty_rel,
   uint32_t        run_base_off;  // run_base and run_end
   uint32_t        run_end_off;   // (SVSIM_MODE_RUN)
   uint32_t        ncones;
   const uint32_t *cone_local;  // [ncones] case label
   const uint32_t *cone_first;  // [ncones + 1] into procs
   const uint32_t *procs;       // Island processes, evaluation order
   const bool     *cone_fast;   // [ncones] with a 2-state variant
   const uint32_t *restore_first;  // [ncones + 1] into restore
   const uint32_t *restore;     // Island signals the 2-state variant puts
                                // back before it returns a deopt code
} vlog_svsim_chunk_t;

void vlog_lower_svsim_chunk(mir_context_t *mc, vlog_node_t body, ident_t qual,
                            ident_t sym, const vlog_svsim_chunk_t *chunk);
bool vlog_svsim_stmt_unique(vlog_node_t stmt);

void vlog_cover_block(vlog_node_t body, cover_data_t *db, cover_obj_t cs);
void vlog_cover_bind(vlog_node_t body, cover_data_t *db, cover_obj_t cs);
void vlog_cover_design_units(tree_t top, cover_data_t *db);
void vlog_cover_set_db(cover_data_t *db);
bool vlog_cover_bind_unit(vlog_node_t unit, ident_t name);
bool vlog_cover_unit_has_subr(ident_t name, vlog_node_t subr);
bool vlog_cover_tag(ident_t body, vlog_node_t v, cover_item_kind_t kind,
                    uint32_t *tag);
bool vlog_cover_expr_bins(vlog_node_t v, cover_flags_t bin_flags[4],
                          int *nbins, const char **name);
bool vlog_cover_toggle(ident_t body, vlog_node_t decl, uint32_t *tag,
                       unsigned *count);
bool vlog_cover_is_body(ident_t name);
bool vlog_cover_wants_stmt(vlog_node_t s);
ident_t vlog_cover_scope_name(vlog_node_t v, int nth);
void vlog_lower_const_funcs(mir_context_t *mc, vlog_node_t inst);
mir_unit_t *vlog_lower_thunk(mir_context_t *mc, ident_t parent, vlog_node_t v);
vlog_node_t vlog_new_instance(vlog_node_t mod, vlog_node_t inst, ident_t id);
vlog_node_t vlog_new_instance_shared(vlog_node_t mod, vlog_node_t inst,
                                     ident_t id, uint64_t runtime_mask);
uint64_t vlog_module_runtime_params(vlog_node_t mod);
bool vlog_is_runtime_const(vlog_node_t v);
void vlog_set_instance_scope(ident_t dotted);
void vlog_set_instance_time(int64_t ival);
bool vlog_bind_is_selective(vlog_node_t mod);
vlog_node_t vlog_generate_instance(vlog_node_t v, vlog_node_t genvar,
                                   int32_t value, ident_t prefix);
vlog_node_t vlog_generate_shared(vlog_node_t v, vlog_node_t genvar,
                                 ident_t prefix);
// The module instance INST of LIST is bound to, or the one all its
// instances are bound to when INST is NULL (NULL if not known)
typedef vlog_node_t (*vlog_find_mod_fn_t)(vlog_node_t list, vlog_node_t inst,
                                          void *ctx);
bool vlog_gen_shareable(vlog_node_t loop, vlog_find_mod_fn_t find_mod,
                        void *find_ctx, const char **why, vlog_node_t *where);
void vlog_fold(vlog_node_t mod, mir_context_t *mc, jit_t *j);
void vlog_fold_set_preserve_stmts(bool on);
vlog_node_t vlog_rebuild_sensitivity(vlog_node_t mod, vlog_node_t body,
                                     const loc_t *loc, bool is_comb);
void vlog_lint(vlog_node_t unit);
void vlog_lint_partial(vlog_node_t unit);
void vlog_lint_design(vlog_node_t mod);
void vlog_lint_port(vlog_node_t port, vlog_node_t value, const loc_t *loc);
void vlog_set_fold_context(mir_context_t *mc, jit_t *j);
void vlog_lower_forget_context(void);
void vlog_recover_scope(mir_context_t *mc, ident_t name);
void vlog_lower_set_elaborating(bool on);
void vlog_lower_set_elab_only(bool on);
vlog_node_t vlog_nettype_of(vlog_node_t decl);

typedef struct {
   ident_t     name;
   vlog_node_t node;
} vlog_persist_named_t;

typedef struct {
   ident_t  root;
   ident_t  stmt;
   uint32_t proc_id;
} vlog_persist_engine_proc_t;

typedef struct {
   ident_t qual;
   ident_t parent;
} vlog_persist_gen_parent_t;

typedef struct {
   vlog_persist_named_t       *classes;
   unsigned                    nclasses;
   ident_t                    *scopes;
   unsigned                    nscopes;
   vlog_persist_named_t       *spec_scopes;
   unsigned                    nspec_scopes;
   vlog_persist_named_t       *iface_bodies;
   unsigned                    niface_bodies;
   vlog_node_t                *multi_driver_nets;
   unsigned                    nmulti_driver_nets;
   vlog_node_t                *assigned_nets;
   unsigned                    nassigned_nets;
   vlog_node_t                *forced_decls;
   unsigned                    nforced_decls;
   vlog_node_t                *scanned_driver_bodies;
   unsigned                    nscanned_driver_bodies;
   vlog_node_t                *checked_input_mods;
   unsigned                    nchecked_input_mods;
   vlog_node_t                *driven_input_ports;
   unsigned                    ndriven_input_ports;
   vlog_persist_engine_proc_t *engine_procs;
   unsigned                    nengine_procs;
   vlog_persist_gen_parent_t  *gen_parents;
   unsigned                    ngen_parents;
} vlog_persist_state_t;

// Persisted callback IDs 32..34 belong to the VHDL deferred units
// (mir-persist.c): no Verilog callback may use one of them
#define VLOG_PERSIST_CB_VHDL_FIRST 32
#define VLOG_PERSIST_CB_VHDL_LAST  34

int vlog_lower_persist_cb_id(mir_lower_fn_t fn);
mir_lower_fn_t vlog_lower_persist_cb_fn(int id);
void vlog_lower_export_persist_state(mir_context_t *mc,
                                     vlog_persist_state_t *out);
void vlog_lower_free_persist_state(vlog_persist_state_t *st);
void vlog_lower_import_persist_state(mir_context_t *mc,
                                     const vlog_persist_state_t *st);
vlog_node_t vlog_virtual_spec(vlog_node_t type);
bool vlog_virtual_unresolved(vlog_node_t type);
typedef vlog_node_t (*vlog_port_body_fn_t)(vlog_node_t port, void *ctx);
bool vlog_resolve_iface_params(vlog_node_t body, vlog_port_body_fn_t fn,
                               void *ctx);
ident_t vlog_instance_key(vlog_node_t mod, vlog_node_t body);
void vlog_load_binds(lib_t lib, object_t **tops, int ntops);
bool vlog_bind_has_hier_ref(vlog_node_t mod);
void vlog_resolve_method(vlog_node_t call);
void vlog_set_dpi_stubs(const char *path);

// The classes of the design, for debuggers: the class that an object with
// this $vid belongs to, the name of the unit that is the context of its
// objects, the name of the variable in that context that holds a property,
// the same for a static property in the context of the namespace unit given
// by vlog_class_home, and the name of the class as $typename shows it
vlog_node_t vlog_class_by_id(uint64_t vid);
bool vlog_class_known(vlog_node_t c);
vlog_node_t vlog_class_any(void);
ident_t vlog_class_unit(vlog_node_t c);
ident_t vlog_class_slot(vlog_node_t owner, vlog_node_t decl);
ident_t vlog_class_static(vlog_node_t c, ident_t name);
ident_t vlog_class_home(vlog_node_t c);
bool vlog_class_typename(vlog_node_t c, text_buf_t *tb, bool qualified);

#endif  // _VLOG_PHASE_H
