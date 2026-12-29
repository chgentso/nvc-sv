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

#include "util.h"
#include "access.h"
#include "array.h"
#include "common.h"
#include "diag.h"
#include "formal/buchi.h"
#include "formal/sva-automaton.h"
#include "hash.h"
#include "ident.h"
#include "option.h"
#include "rt/sva.h"
#include "rt/sva-dfa.h"
#include "svcore/core-ir.h"
#include "vhdl/vhdl-core-lower.h"
#include "svsim/svsim.h"
#include "svsim/svsim-plan.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CORE_DEFAULT_MAX_UNROLL 256
#define CORE_MAX_FUNC_DEPTH     8

static core_design_t *current_design = NULL;

const char *core_op_name(core_op_t op)
{
   static const char *names[] = {
      [CORE_OP_CONST]       = "CONST",
      [CORE_OP_NET_RD]      = "NET_RD",
      [CORE_OP_MEM_RD]      = "MEM_RD",
      [CORE_OP_NOT]         = "NOT",
      [CORE_OP_LNOT]        = "LNOT",
      [CORE_OP_NEG]         = "NEG",
      [CORE_OP_ABS]         = "ABS",
      [CORE_OP_COERCE_2S]   = "COERCE_2S",
      [CORE_OP_TRI0]        = "TRI0",
      [CORE_OP_TRI1]        = "TRI1",
      [CORE_OP_RED_AND]     = "RED_AND",
      [CORE_OP_RED_OR]      = "RED_OR",
      [CORE_OP_RED_XOR]     = "RED_XOR",
      [CORE_OP_RED_NAND]    = "RED_NAND",
      [CORE_OP_RED_NOR]     = "RED_NOR",
      [CORE_OP_RED_XNOR]    = "RED_XNOR",
      [CORE_OP_ZEXT]        = "ZEXT",
      [CORE_OP_SEXT]        = "SEXT",
      [CORE_OP_AND]         = "AND",
      [CORE_OP_OR]          = "OR",
      [CORE_OP_XOR]         = "XOR",
      [CORE_OP_XNOR]        = "XNOR",
      [CORE_OP_ADD]         = "ADD",
      [CORE_OP_SUB]         = "SUB",
      [CORE_OP_MUL]         = "MUL",
      [CORE_OP_DIV]         = "DIV",
      [CORE_OP_MOD]         = "MOD",
      [CORE_OP_VMOD]        = "VMOD",
      [CORE_OP_SHL]         = "SHL",
      [CORE_OP_SHR]         = "SHR",
      [CORE_OP_ASHR]        = "ASHR",
      [CORE_OP_ROL]         = "ROL",
      [CORE_OP_ROR]         = "ROR",
      [CORE_OP_EQ]          = "EQ",
      [CORE_OP_NEQ]         = "NEQ",
      [CORE_OP_CEQ]         = "CEQ",
      [CORE_OP_CNEQ]        = "CNEQ",
      [CORE_OP_LT]          = "LT",
      [CORE_OP_LE]          = "LE",
      [CORE_OP_GT]          = "GT",
      [CORE_OP_GE]          = "GE",
      [CORE_OP_LAND]        = "LAND",
      [CORE_OP_LOR]         = "LOR",
      [CORE_OP_MUX_IF]      = "MUX_IF",
      [CORE_OP_TERNARY]     = "TERNARY",
      [CORE_OP_CASE_MATCH]  = "CASE_MATCH",
      [CORE_OP_CASE_SEL]    = "CASE_SEL",
      [CORE_OP_CASE_ARM]    = "CASE_ARM",
      [CORE_OP_CONST_LUT]   = "CONST_LUT",
      [CORE_OP_EXTRACT]     = "EXTRACT",
      [CORE_OP_DYN_EXTRACT] = "DYN_EXTRACT",
      [CORE_OP_CONCAT]      = "CONCAT",
      [CORE_OP_PART_INSERT] = "PART_INSERT",
      [CORE_OP_DYN_INSERT]  = "DYN_INSERT",
      [CORE_OP_FF]          = "FF",
      [CORE_OP_LATCH]       = "LATCH",
      [CORE_OP_MEM_WR]      = "MEM_WR",
      [CORE_OP_OPAQUE]      = "OPAQUE",
      [CORE_OP_GUARD]       = "GUARD",
   };
   return (unsigned)op < ARRAY_LEN(names) ? names[op] : "?";
}

static inline uint64_t width_mask64(uint32_t w)
{
   return w >= 64 ? UINT64_MAX : (w == 0 ? 0 : ((UINT64_C(1) << w) - 1));
}

void core_region_free(core_region_t *r)
{
   if (r == NULL)
      return;

   svcore_sched_free(r->sched);
   r->sched = NULL;
   free(r->desc_blob);
   r->desc_blob = NULL;
   r->desc_size = 0;
   svcore_bc_free_region(r);

   for (unsigned i = 0; i < r->nets.count; i++) {
      ACLEAR(r->nets.items[i].slice_wrs);
      free(r->nets.items[i].mem_init_a);
      free(r->nets.items[i].mem_init_b);
   }
   ACLEAR(r->blocks);
   ACLEAR(r->nets);
   ACLEAR(r->verts);
   ACLEAR(r->arg_pool);
   ACLEAR(r->const_a);
   ACLEAR(r->const_b);
   ACLEAR(r->memories);
   ACLEAR(r->ffs);
   ACLEAR(r->latches);
   ACLEAR(r->memwrs);
   ACLEAR(r->viols);
   ACLEAR(r->svas);
   ACLEAR(r->sva_hists);
   ACLEAR(r->opaques);
   ACLEAR(r->inputs);
   ACLEAR(r->outputs);
   ACLEAR(r->input_ports);
   ACLEAR(r->output_ports);
   for (unsigned i = 0; i < r->astars.count; i++)
      ACLEAR(r->astars.items[i].sens_nets);
   ACLEAR(r->astars);
   ACLEAR(r->mat_nets);
   ACLEAR(r->writables);
   for (unsigned i = 0; i < r->cutouts.count; i++)
      ACLEAR(r->cutouts.items[i].ports);
   ACLEAR(r->cutouts);
   ACLEAR(r->cutout_shells);
   ACLEAR(r->passthroughs);
   ACLEAR(r->ext_inputs);
   ACLEAR(r->init_pkgs);
   for (unsigned i = 0; i < r->obs_blocks.count; i++) {
      ACLEAR(r->obs_blocks.items[i].stmts);
      ACLEAR(r->obs_blocks.items[i].sva_indices);
      ACLEAR(r->obs_blocks.items[i].sva_decls);
      ACLEAR(r->obs_blocks.items[i].funcs);
      ACLEAR(r->obs_blocks.items[i].mat_indices);
   }
   ACLEAR(r->obs_blocks);
   ACLEAR(r->vhdl_in_binds);
   ACLEAR(r->vhdl_out_binds);
   ACLEAR(r->vhdl_mat_binds);
   ACLEAR(r->vhdl_state_binds);
   ACLEAR(r->vhdl_obs_procs);
   free(r);
}

static void core_design_free(core_design_t *d)
{
   if (d == NULL)
      return;

   if (d->root_map != NULL) hash_free(d->root_map);
   if (d->shell_map != NULL) hash_free(d->shell_map);
   if (d->cutout_map != NULL) hash_free(d->cutout_map);
   if (d->obs_map != NULL) hash_free(d->obs_map);
   ACLEAR(d->cutout_entries);
   ACLEAR(d->obs_entries);
   for (unsigned i = 0; i < d->regions.count; i++)
      core_region_free(d->regions.items[i]);
   ACLEAR(d->regions);
   free(d);
}

core_design_t *svcore_get_design(void)
{
   return current_design;
}

void svcore_release_region_graph(core_region_t *r)
{
   if (r == NULL)
      return;

   ACLEAR(r->verts);
   ACLEAR(r->arg_pool);
   ACLEAR(r->const_a);
   ACLEAR(r->const_b);
   ACLEAR(r->memories);
   ACLEAR(r->ffs);
   ACLEAR(r->latches);
   ACLEAR(r->memwrs);
   ACLEAR(r->viols);
   ACLEAR(r->svas);
   ACLEAR(r->sva_hists);
   for (unsigned i = 0; i < r->astars.count; i++)
      ACLEAR(r->astars.items[i].sens_nets);
   ACLEAR(r->astars);
}

void svcore_release_sched(core_design_t *d)
{
   if (d == NULL)
      return;

   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      if (r != NULL && r->sched != NULL) {
         svcore_sched_free(r->sched);
         r->sched = NULL;
      }
   }
}

static hash_t *obs_sva_proc_map = NULL;
static hset_t *reheated_region_roots = NULL;
static hset_t *reheated_cutout_shells = NULL;

void svcore_register_obs_sva(ident_t proc_sym, uint32_t sva_idx)
{
   if (obs_sva_proc_map == NULL)
      obs_sva_proc_map = hash_new(64);
   hash_put(obs_sva_proc_map, proc_sym, (void *)(uintptr_t)(sva_idx + 1u));
}

uint32_t svcore_lookup_obs_sva(ident_t proc_sym)
{
   if (obs_sva_proc_map == NULL || proc_sym == NULL)
      return UINT32_MAX;
   uintptr_t v = (uintptr_t)hash_get(obs_sva_proc_map, proc_sym);
   return v > 0 ? (uint32_t)(v - 1u) : UINT32_MAX;
}

void svcore_reset(void)
{
   core_design_free(current_design);
   current_design = NULL;
   if (obs_sva_proc_map != NULL) {
      hash_free(obs_sva_proc_map);
      obs_sva_proc_map = NULL;
   }
   if (reheated_region_roots != NULL) {
      hset_free(reheated_region_roots);
      reheated_region_roots = NULL;
   }
   if (reheated_cutout_shells != NULL) {
      hset_free(reheated_cutout_shells);
      reheated_cutout_shells = NULL;
   }
}

bool svcore_is_enabled(cover_data_t *cover)
{
   if (vhdl_core_is_enabled(cover))
      return true;
   const int engine = opt_get_int(OPT_SV_ENGINE);
   return (engine == SV_ENGINE_CORE || engine == SV_ENGINE_AUTO)
      && opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER
      && opt_get_int(OPT_ISLAND_FAST)
      && cover == NULL
      && !opt_get_int(OPT_DEBUG_STMTS)
      && !access_is_full(NULL);
}

bool svcore_region_is_active(const core_region_t *r)
{
   return r != NULL && r->opaques.count == 0
      && (r->desc_built || (r->sched != NULL && !r->sched->failed));
}

static void svcore_ensure_active_maps(core_design_t *d)
{
   if (d == NULL || d->root_map != NULL)
      return;

   d->root_map   = hash_new(MAX(16u, d->regions.count * 2));
   d->shell_map  = hash_new(16);
   d->cutout_map = hash_new(16);
   d->obs_map    = hash_new(16);

   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      if (!svcore_region_is_active(r))
         continue;
      hash_put(d->root_map, r->root_block, r);
      for (unsigned j = 0; j < r->cutout_shells.count; j++)
         hash_put(d->shell_map, r->cutout_shells.items[j], r);
      for (unsigned j = 0; j < r->cutouts.count; j++) {
         core_cutout_entry_t e = { .region = r, .cutout_idx = j };
         APUSH(d->cutout_entries, e);
      }
      for (unsigned j = 0; j < r->obs_blocks.count; j++) {
         core_obs_entry_t e = { .region = r, .obs_idx = j };
         APUSH(d->obs_entries, e);
      }
   }
   for (unsigned i = 0; i < d->cutout_entries.count; i++) {
      core_cutout_entry_t *e = &(d->cutout_entries.items[i]);
      hash_put(d->cutout_map, e->region->cutouts.items[e->cutout_idx].block, e);
   }
   for (unsigned i = 0; i < d->obs_entries.count; i++) {
      core_obs_entry_t *e = &(d->obs_entries.items[i]);
      hash_put(d->obs_map, e->region->obs_blocks.items[e->obs_idx].block, e);
   }
}

core_region_t *svcore_find_region_by_root(tree_t block)
{
   if (current_design == NULL || block == NULL)
      return NULL;
   svcore_ensure_active_maps(current_design);
   return hash_get(current_design->root_map, block);
}

core_region_t *svcore_find_region_by_shell(tree_t block)
{
   if (current_design == NULL || block == NULL)
      return NULL;
   svcore_ensure_active_maps(current_design);
   return hash_get(current_design->shell_map, block);
}

core_region_t *svcore_find_region_member(tree_t block)
{
   if (current_design == NULL || block == NULL)
      return NULL;
   core_region_t *r = svcore_find_region_by_root(block);
   if (r != NULL)
      return r;
   r = svcore_find_region_by_shell(block);
   if (r != NULL)
      return r;
   for (unsigned i = 0; i < current_design->regions.count; i++) {
      core_region_t *cand = current_design->regions.items[i];
      if (!svcore_region_is_active(cand))
         continue;
      for (unsigned j = 0; j < cand->blocks.count; j++)
         if (cand->blocks.items[j] == block)
            return cand;
   }
   return NULL;
}

void svcore_note_region_root(tree_t block)
{
   if (block == NULL)
      return;
   if (reheated_region_roots == NULL)
      reheated_region_roots = hset_new(64);
   hset_insert(reheated_region_roots, block);
}

void svcore_note_cutout_shell(tree_t block)
{
   if (block == NULL)
      return;
   if (reheated_cutout_shells == NULL)
      reheated_cutout_shells = hset_new(64);
   hset_insert(reheated_cutout_shells, block);
}

bool svcore_is_region_root(tree_t block)
{
   if (svcore_find_region_by_root(block) != NULL)
      return true;
   return reheated_region_roots != NULL && block != NULL
      && hset_contains(reheated_region_roots, block);
}

bool svcore_region_has_cutouts(tree_t block)
{
   core_region_t *r = svcore_find_region_by_root(block);
   return r != NULL && (r->cutouts.count > 0 || r->cutout_shells.count > 0);
}

bool svcore_is_cutout_shell(tree_t block)
{
   if (block == NULL)
      return false;
   if (current_design != NULL) {
      svcore_ensure_active_maps(current_design);
      if (hash_get(current_design->shell_map, block) != NULL)
         return true;
   }
   return reheated_cutout_shells != NULL
      && hset_contains(reheated_cutout_shells, block);
}

bool svcore_is_cutout_root(tree_t block)
{
   if (current_design == NULL || block == NULL)
      return false;
   svcore_ensure_active_maps(current_design);
   return hash_get(current_design->cutout_map, block) != NULL;
}

const core_cutout_t *svcore_find_cutout(tree_t block, ident_t *root_name_out)
{
   if (current_design == NULL || block == NULL)
      return NULL;
   svcore_ensure_active_maps(current_design);
   core_cutout_entry_t *e = hash_get(current_design->cutout_map, block);
   if (e == NULL)
      return NULL;
   if (root_name_out != NULL)
      *root_name_out = e->region->root_name;
   return &(e->region->cutouts.items[e->cutout_idx]);
}

core_region_t *svcore_find_cutout_region(tree_t block)
{
   if (current_design == NULL || block == NULL)
      return NULL;
   svcore_ensure_active_maps(current_design);
   core_cutout_entry_t *e = hash_get(current_design->cutout_map, block);
   return e != NULL ? e->region : NULL;
}

const core_obs_block_t *svcore_find_obs_block(tree_t block,
                                              core_region_t **reg_out)
{
   if (current_design == NULL || block == NULL)
      return NULL;
   svcore_ensure_active_maps(current_design);
   core_obs_entry_t *e = hash_get(current_design->obs_map, block);
   if (e == NULL)
      return NULL;
   if (reg_out != NULL)
      *reg_out = e->region;
   return &(e->region->obs_blocks.items[e->obs_idx]);
}

static unsigned core_auto_env_u(const char *name, unsigned def)
{
   const char *env = getenv(name);
   if (env != NULL && *env != '\0') {
      char *end = NULL;
      unsigned long v = strtoul(env, &end, 10);
      if (end != env && *end == '\0')
         return (unsigned)v;
   }
   return def;
}

static bool core_auto_pre_opt_ok(const core_region_t *r, const char **why)
{
   if (r->opaques.count > 0) {
      *why = "opaque operations";
      return false;
   }

   const unsigned min_ffs = core_auto_env_u("NVC_SV_CORE_AUTO_MIN_FFS", 32);
   const unsigned max_mat_pct =
      core_auto_env_u("NVC_SV_CORE_AUTO_MAX_MAT_PCT", 50);
   const unsigned max_io_per_ff =
      core_auto_env_u("NVC_SV_CORE_AUTO_MAX_IO_PER_FF", 8);
   const unsigned max_cut_pct =
      core_auto_env_u("NVC_SV_CORE_AUTO_MAX_CUT_PCT", 50);

   const uint64_t seq = (uint64_t)r->ffs.count + (uint64_t)r->latches.count
      + (uint64_t)r->svas.count;
   if (seq < min_ffs) {
      *why = "below min sequential state";
      return false;
   }
   if (!access_has_wave_specs() && r->nets.count > 0
       && (uint64_t)r->n_materialised * 100u
          > (uint64_t)max_mat_pct * r->nets.count) {
      *why = "high external materialisation";
      return false;
   }
   if ((uint64_t)r->inputs.count + r->outputs.count
       > (uint64_t)max_io_per_ff * seq) {
      *why = "high boundary I/O per FF";
      return false;
   }
   if ((uint64_t)r->cutouts.count * 100u > (uint64_t)max_cut_pct * seq) {
      *why = "high cutout density";
      return false;
   }
   return true;
}

static bool core_auto_post_opt_ok(const core_region_t *r, const char **why)
{
   const unsigned min_verts =
      core_auto_env_u("NVC_SV_CORE_AUTO_MIN_VERTS", 200);
   if (r->opt.post_verts < min_verts) {
      *why = "below min post-opt vertices";
      return false;
   }
   return true;
}

void svcore_prepare_design(tree_t top, mir_context_t *mc, cover_data_t *cover,
                           bool precompile)
{
   if (!svcore_is_enabled(cover)) {
      if (current_design != NULL && current_design->top == top)
         svcore_reset();
      return;
   }
   if (current_design != NULL && current_design->top == top)
      return;

   core_design_t *cd = svcore_build_regions(top);
   if (cd != NULL) {
      svcore_opt_design(cd);

      if (opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_AUTO) {
         const bool dump = opt_get_int(OPT_ELAB_STATS)
            || opt_get_int(OPT_RT_STATS) || opt_get_int(OPT_VERBOSE)
            || (getenv("NVC_SV_CORE_DUMP") != NULL
                && atoi(getenv("NVC_SV_CORE_DUMP")) > 0);
         unsigned kept = 0;
         for (unsigned i = 0; i < cd->regions.count; i++) {
            core_region_t *r = cd->regions.items[i];
            const char *why = NULL;
            if ((r->flags & CORE_REG_VHDL) == 0 && !core_auto_post_opt_ok(r, &why)) {
               if (dump)
                  printf("SVCORE-AUTO: reject %s (%s: post_verts=%u)\n",
                         istr(r->root_name), why, r->opt.post_verts);
               core_region_free(r);
            }
            else {
               r->id = (int32_t)kept;
               cd->regions.items[kept++] = r;
            }
         }
         cd->regions.count = kept;
         if (kept == 0) {
            svcore_reset();
            return;
         }
      }

      svcore_schedule_design(cd);
      svcore_emit_design(cd, mc);
      for (unsigned i = 0; i < cd->regions.count; i++) {
         core_region_t *r = cd->regions.items[i];
         if ((r->flags & CORE_REG_VHDL) != 0 && !(r->flags & CORE_REG_SV_ROOT)
             && svcore_region_is_active(r))
            vhdl_core_emit_reg_helper(r, mc);
      }
      if (precompile) {
         if (opt_get_int(OPT_UNIT_TEST))
            svcore_precompile_design(cd, mc);
         else
            svcore_queue_precompile_design(cd);
      }
      // Keep schedule arenas alive under unit_test for test_svcore
      if (!opt_get_int(OPT_UNIT_TEST))
         svcore_release_sched(cd);
   }
}

static bool core_dump_enabled(void)
{
   const char *env = getenv("NVC_SV_CORE_DUMP");
   return env != NULL && *env != '\0' && atoi(env) > 0;
}

static unsigned core_max_unroll(void)
{
   const char *env = getenv("NVC_SV_CORE_MAX_UNROLL");
   if (env != NULL && *env != '\0') {
      int v = atoi(env);
      if (v > 0)
         return (unsigned)v;
   }
   return CORE_DEFAULT_MAX_UNROLL;
}

static bool core_block_excluded(const char *norm_path)
{
   const char *env = getenv("NVC_SV_CORE_EXCLUDE");
   if (env == NULL || *env == '\0')
      return false;

   char *copy LOCAL = xstrdup(env);
   for (char *p = copy; *p != '\0'; ) {
      char *comma = strchr(p, ',');
      if (comma != NULL)
         *comma = '\0';
      if (*p != '\0' && access_glob_match(p, norm_path))
         return true;
      p = comma != NULL ? comma + 1 : p + strlen(p);
   }
   return false;
}

////////////////////////////////////////////////////////////////////////////////
// AST Helpers

static vlog_node_t block_body(tree_t b)
{
   if (tree_decls(b) == 0)
      return NULL;

   tree_t hier = tree_decl(b, 0);
   if (tree_kind(hier) != T_HIER || tree_subkind(hier) != T_VERILOG)
      return NULL;

   return tree_vlog(tree_ref(hier));
}

static ident_t block_hier_name(tree_t b)
{
   if (tree_decls(b) > 0 && tree_kind(tree_decl(b, 0)) == T_HIER)
      return tree_ident(tree_decl(b, 0));
   return tree_ident(b);
}

static vlog_node_t unwrap_typedef(vlog_node_t t)
{
   while (t != NULL) {
      if (vlog_kind(t) == V_TYPE_DECL)
         t = vlog_type(t);
      else if (vlog_kind(t) == V_DATA_TYPE && vlog_ranges(t) == 0
               && vlog_has_type(t)
               && (vlog_subkind(t) == DT_IMPLICIT
                   || vlog_subkind(t) == DT_LOGIC
                   || vlog_subkind(t) == DT_BIT))
         t = vlog_type(t);
      else
         break;
   }
   return t;
}

static bool decl_is_user_nettype(vlog_node_t d)
{
   if (d == NULL)
      return false;
   if (vlog_kind(d) == V_VAR_DECL
       && (vlog_flags(d) & (VLOG_F_USERNET | VLOG_F_STRUCT_NET)))
      return true;
   if (vlog_has_type(d)) {
      vlog_node_t t = vlog_type(d);
      if (vlog_kind(t) == V_TYPE_DECL && (vlog_flags(t) & VLOG_F_NETTYPE))
         return true;
   }
   if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      return decl_is_user_nettype(vlog_ref(d));
   return false;
}

static void advance_packed_dim(vlog_node_t *cur_type, unsigned *packed_dim)
{
   (*packed_dim)++;
   while (*cur_type != NULL && vlog_kind(*cur_type) == V_DATA_TYPE
          && *packed_dim >= vlog_ranges(*cur_type)
          && vlog_has_type(*cur_type)) {
      *cur_type = unwrap_typedef(vlog_type(*cur_type));
      *packed_dim = 0;
   }
}

static bool type_is_supported_packed(vlog_node_t t)
{
   t = unwrap_typedef(t);
   if (t == NULL)
      return false;

   switch (vlog_kind(t)) {
   case V_DATA_TYPE:
      for (unsigned i = 0; i < vlog_ranges(t); i++) {
         if (vlog_subkind(vlog_range(t, i)) != V_DIM_PACKED)
            return false;
      }
      if (vlog_has_type(t)) {
         const data_type_t sk = vlog_subkind(t);
         if (sk != DT_IMPLICIT && sk != DT_LOGIC && sk != DT_BIT)
            return false;
         return type_is_supported_packed(vlog_type(t));
      }
      switch (vlog_subkind(t)) {
      case DT_IMPLICIT:
      case DT_LOGIC:
      case DT_INTEGER:
      case DT_BYTE:
      case DT_SHORTINT:
      case DT_INT:
      case DT_LONGINT:
      case DT_TIME:
      case DT_BIT:
         return true;
      default:
         return false;
      }
   case V_ENUM_DECL:
      return true;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return !!(vlog_flags(t) & VLOG_F_PACKED);
   default:
      return false;
   }
}

static bool decl_type_info(vlog_node_t d, uint32_t *width_out,
                           bool *signed_out, bool *two_state_out,
                           bool *is_mem_out, uint32_t *mem_depth_out,
                           int64_t *mem_lo_out, bool *mem_up_out)
{
   if (!vlog_has_type(d) || vlog_sparse_is(d))
      return false;

   vlog_node_t dt = unwrap_typedef(vlog_type(d));
   if (!type_is_supported_packed(dt))
      return false;

   const unsigned nunpacked = vlog_ranges(d);
   if (nunpacked > 1)
      return false;

   uint32_t elem_w = vlog_size(dt);
   if (elem_w == 0)
      elem_w = 1;

   if (nunpacked == 1) {
      vlog_node_t r = vlog_range(d, 0);
      if (vlog_subkind(r) != V_DIM_UNPACKED)
         return false;
      int64_t l = 0, rr = 0;
      if (!vlog_bounds(r, &l, &rr))
         return false;
      const uint64_t depth = (uint64_t)(l <= rr ? (rr - l + 1) : (l - rr + 1));
      if (depth == 0 || depth > (UINT32_C(1) << 28)
          || depth > (uint64_t)INT32_MAX / elem_w)
         return false;
      *is_mem_out = true;
      *mem_depth_out = (uint32_t)depth;
      *mem_lo_out = MIN(l, rr);
      *mem_up_out = (l <= rr);
   }
   else {
      *is_mem_out = false;
      *mem_depth_out = 0;
      *mem_lo_out = 0;
      *mem_up_out = true;
   }

   *width_out = elem_w;
   *signed_out = vlog_is_signed(d);
   *two_state_out = vlog_is_two_state(dt)
      || (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS);
   return true;
}

static vlog_node_t canonical_decl(vlog_node_t d)
{
   if (d != NULL && vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      return vlog_ref(d);
   return d;
}

////////////////////////////////////////////////////////////////////////////////
// Phase 1 & 2: Tree Index, V_HIER_REF Scan, Eligibility & Region Selection

typedef struct {
   uint64_t          lo;
   uint64_t          hi;
   void             *driver_bn;   // Block instance (distinguishes gen-shared)
   void             *driver_id;   // Statement / decl / child-port pointer
} drv_range_t;

typedef struct {
   A(drv_range_t) ranges;
} drv_list_t;

typedef struct _blk_node blk_node_t;
typedef A(vlog_node_t) vlog_node_list_t;

typedef struct {
   blk_node_t *owner;
   vlog_node_t decl;
} obs_ref_t;

typedef struct {
   vlog_node_t      stmt;          // V_ALWAYS assertion proc
   vlog_node_t      assert_stmt;   // V_ASSERT / V_ASSUME / V_COVER
   vlog_node_t      clk_ev;        // V_EVENT (posedge/negedge)
   vlog_node_t      disable_expr;  // Stripped of trailing || $disableN, or NULL
   vlog_node_t      tick_decl;     // $tickN decl or NULL
   vlog_node_t      dis_flag_decl; // $disableN decl or NULL
   vlog_node_list_t leaves;        // Leaf exprs in vlog_sva_tree order
   bool             has_disable;
   bool             is_cover;
   bool             is_assume;
   bool             has_pass;
} blk_fused_sva_t;

struct _blk_node {
   tree_t            block;
   vlog_node_t       body;
   struct _blk_node *parent;
   A(struct _blk_node *) children;
   ident_t           hier_name;
   char             *norm_path;
   bool              is_gen;
   bool              eligible;
   bool              subtree_eligible;
   bool              has_seq;
   bool              subtree_has_seq;
   bool              must_be_root;
   bool              is_vhdl_fused;
   bool              has_fused_vhdl;
   const char       *disq_reason;
   uint32_t          proc_assign_count;
   uint32_t          total_proc_assigns;
   hset_t           *decl_set;       // Decls owned by this block
   hash_t           *const_cache;    // Genvar / runtime-param / localparam int64
   hash_t           *drv_map;        // decl -> drv_list_t *
   hset_t           *dyn_wr_mems;    // 1D unpacked vars written with dynamic index
   hset_t           *mat_decls;      // Hierarchically read from outside region
   hset_t           *nd_decls;       // Those of mat_decls read by more than a dump
   hset_t           *wr_decls;       // Writable cut-point decls (force/uvm_hdl/access/VHDL)
   hset_t           *cut_assign_decls; // Decls driven solely by ejected delayed/cut-point stmts
   hset_t           *ext_wr_decls;   // Hierarchically written from outside
   hset_t           *forced_decls;   // Local decls targeted by force/release
   hset_t           *inout_passthru_ports; // Ports of bn aliased to cut-out inout children
   A(vlog_node_t)    obs_stmts;      // Coexisting read-only observer & cut-point processes
   hset_t           *obs_stmt_set;   // Fast membership set for obs_stmts
   A(blk_fused_sva_t) fused_svas;    // SVA assertions absorbed into svcore
   hset_t           *fused_sva_set;  // Fast membership set for fused SVA stmts
   A(vlog_node_t)    obs_sva_decls;  // Synthetic SVA / PCA helper vars in bn->body
   A(obs_ref_t)      obs_refs;       // Module nets/vars read by obs_stmts
   A(obs_ref_t)      obs_wr_refs;    // Module nets/vars written by cut-point stmts
   A(vlog_node_t)    obs_funcs;      // Pure local V_FUNC_DECLs called by obs_stmts
   hash_t           *sva_sampled_map; // $sampled.X decl -> src decl (for fused SVAs)
   int32_t           region_id;      // -1 if not in any region
};

typedef A(blk_node_t *) blk_list_t;

typedef struct {
   blk_node_t *src_bn;
   blk_node_t *target_bn;
   vlog_node_t target_decl;
   bool        is_write;
} href_rec_t;

typedef struct {
   tree_t           top;
   A(blk_node_t *)  all_blocks;
   A(blk_node_t *)  roots;
   hash_t          *block_map;     // tree_t -> blk_node_t *
   shash_t         *path_map;      // norm_path -> blk_node_t *
   A(href_rec_t)    hrefs;
   A(obs_ref_t)     ext_rd_refs;
   A(obs_ref_t)     dump_refs;     // Read only by a waveform dump
   A(drv_list_t *)  drv_pool;
   A(int64_t *)     const_pool;
   unsigned         n_vlog_blocks;
   bool             has_uvm_hdl;
   bool             allow_fused_vlog_root;
} build_index_t;

static build_index_t *g_top_idx = NULL;

// A materialised net which something other than a waveform dump reads
static void mat_decl_not_dump_only(blk_node_t *bn, vlog_node_t d)
{
   if (bn->nd_decls == NULL)
      bn->nd_decls = hset_new(8);
   hset_insert(bn->nd_decls, d);
}

static void blk_disqualify(blk_node_t *bn, const char *reason)
{
   if (bn->eligible) {
      bn->eligible = false;
      bn->disq_reason = reason;
   }
}

static bool blk_is_descendant(const blk_node_t *anc, const blk_node_t *desc)
{
   for (const blk_node_t *cur = desc; cur != NULL; cur = cur->parent) {
      if (cur == anc)
         return true;
   }
   return false;
}

static void blk_init_consts(build_index_t *idx, blk_node_t *bn)
{
   if (bn->body == NULL || vlog_kind(bn->body) != V_INST_BODY)
      return;

   const vlog_flags_t flags = vlog_flags(bn->body);
   const unsigned ndecls = vlog_decls(bn->body);

   if ((flags & VLOG_F_GEN_SHARED) && tree_genmaps(bn->block) == 1
       && ndecls > 0) {
      vlog_node_t gv = vlog_decl(bn->body, ndecls - 1);
      if (vlog_kind(gv) == V_GENVAR_DECL) {
         if (bn->const_cache == NULL)
            bn->const_cache = hash_new(8);
         int64_t *val = xmalloc(sizeof(int64_t));
         *val = tree_ival(tree_value(tree_genmap(bn->block, 0)));
         APUSH(idx->const_pool, val);
         hash_put(bn->const_cache, gv, val);
      }
   }
   else if ((flags & VLOG_F_PARAM_SHARED) && tree_genmaps(bn->block) >= 2) {
      unsigned gp = 0;
      const unsigned nmaps = tree_genmaps(bn->block);
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t p = vlog_decl(bn->body, i);
         if (vlog_kind(p) != V_LOCALPARAM
             || !(vlog_flags(p) & VLOG_F_RUNTIME_PARAM))
            continue;
         if (gp + 1 >= nmaps)
            break;
         jit_scalar_t a = {
            .integer = tree_ival(tree_value(tree_genmap(bn->block, gp)))
         };
         jit_scalar_t b = {
            .integer = tree_ival(tree_value(tree_genmap(bn->block, gp + 1)))
         };
         gp += 2;
         number_t num = number_from_jit(vlog_width(p), vlog_is_signed(p), a, b);
         if (number_is_defined(num)) {
            if (bn->const_cache == NULL)
               bn->const_cache = hash_new(8);
            int64_t *val = xmalloc(sizeof(int64_t));
            *val = number_integer(num);
            APUSH(idx->const_pool, val);
            hash_put(bn->const_cache, p, val);
         }
      }
   }
}

static int core_query_dims(vlog_node_t v, vlog_node_t *dims, int max_dims,
                           int *unpacked_out)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_MEMBER_REF:
   case V_HIER_REF:
      {
         vlog_node_t decl = NULL;
         if (vlog_kind(v) == V_MEMBER_REF)
            decl = vlog_member_decl(v);
         else if (vlog_has_ref(v))
            decl = canonical_decl(vlog_ref(v));
         if (decl == NULL)
            return -1;

         switch (vlog_kind(decl)) {
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
         case V_LOCAL_DECL:
         case V_TF_PORT_DECL:
         case V_PARAM_DECL:
         case V_LOCALPARAM:
         case V_TYPE_DECL:
            break;
         default:
            return -1;
         }

         int n = 0;
         int nunp = 0;
         if (vlog_kind(decl) != V_TYPE_DECL) {
            const int nr = vlog_ranges(decl);
            for (int i = 0; i < nr && n < max_dims; i++) {
               vlog_node_t r = vlog_range(decl, i);
               dims[n++] = r;
               if (vlog_kind(r) == V_DIMENSION
                   && vlog_subkind(r) == V_DIM_UNPACKED)
                  nunp++;
            }
         }

         if (vlog_sparse_is(decl))
            return -1;

         vlog_node_t t = vlog_has_type(decl) ? unwrap_typedef(vlog_type(decl)) : NULL;
         if (t != NULL && vlog_kind(t) == V_DATA_TYPE
             && (vlog_subkind(t) == DT_QUEUE || vlog_subkind(t) == DT_DYNARRAY
                 || vlog_subkind(t) == DT_ASSOC))
            return -1;
         if (t != NULL && vlog_kind(t) == V_ENUM_DECL && vlog_has_type(t))
            t = unwrap_typedef(vlog_type(t));
         while (t != NULL && vlog_kind(t) == V_DATA_TYPE) {
            const int nr = vlog_ranges(t);
            for (int i = 0; i < nr && n < max_dims; i++)
               dims[n++] = vlog_range(t, i);
            t = vlog_has_type(t) ? unwrap_typedef(vlog_type(t)) : NULL;
         }
         if (unpacked_out != NULL)
            *unpacked_out = nunp;
         return n;
      }
   case V_BIT_SELECT:
      {
         vlog_node_t tmp[16];
         int tmp_unp = 0;
         const int n = core_query_dims(vlog_value(v), tmp, 16, &tmp_unp);
         const int skip = vlog_params(v);
         if (n < 0 || skip > n)
            return -1;
         for (int i = skip; i < n && (i - skip) < max_dims; i++)
            dims[i - skip] = tmp[i];
         if (unpacked_out != NULL)
            *unpacked_out = (tmp_unp > skip) ? (tmp_unp - skip) : 0;
         return n - skip;
      }
   case V_PART_SELECT:
      if (vlog_subkind(v) == V_RANGE_CONST) {
         vlog_node_t tmp[16];
         int tmp_unp = 0;
         const int n = core_query_dims(vlog_value(v), tmp, 16, &tmp_unp);
         if (n <= 0)
            return -1;
         dims[0] = v;
         for (int i = 1; i < n && i < max_dims; i++)
            dims[i] = tmp[i];
         if (unpacked_out != NULL)
            *unpacked_out = tmp_unp;
         return n;
      }
      return -1;
   default:
      return -1;
   }
}

static bool blk_eval_const_int(blk_node_t *bn, vlog_node_t expr, int64_t *out);

static bool eval_const_array_query(blk_node_t *bn, vlog_node_t expr,
                                   int64_t *out)
{
   if (expr == NULL || vlog_kind(expr) != V_SYS_FCALL
       || vlog_subkind(expr) != V_SYSTF_NONE)
      return false;

   const unsigned np = vlog_params(expr);
   if (np < 1 || np > 2)
      return false;

   ident_t id = vlog_ident(expr);
   const bool is_dims = (id == ident_new("$dimensions"));
   const bool is_unp  = (id == ident_new("$unpacked_dimensions"));
   const bool is_left = (id == ident_new("$left"));
   const bool is_right = (id == ident_new("$right"));
   const bool is_low  = (id == ident_new("$low"));
   const bool is_high = (id == ident_new("$high"));
   const bool is_inc  = (id == ident_new("$increment"));
   const bool is_size = (id == ident_new("$size"));
   if (!is_dims && !is_unp && !is_left && !is_right && !is_low
       && !is_high && !is_inc && !is_size)
      return false;

   vlog_node_t dims[16];
   int nunp = 0;
   const int n = core_query_dims(vlog_param(expr, 0), dims, 16, &nunp);
   if (n < 0)
      return false;

   if (is_dims) {
      if (np != 1) return false;
      *out = n;
      return true;
   }
   if (is_unp) {
      if (np != 1) return false;
      *out = nunp;
      return true;
   }

   int64_t which = 1;
   if (np == 2 && !blk_eval_const_int(bn, vlog_param(expr, 1), &which))
      return false;
   if (which < 1 || which > n)
      return false;

   vlog_node_t d = dims[which - 1];
   if (d == NULL)
      return false;

   int64_t left = 0, right = 0;
   if (vlog_kind(d) == V_PART_SELECT) {
      if (!blk_eval_const_int(bn, vlog_left(d), &left)
          || !blk_eval_const_int(bn, vlog_right(d), &right))
         return false;
   }
   else if (!vlog_bounds(d, &left, &right))
      return false;

   if (is_left)       *out = left;
   else if (is_right) *out = right;
   else if (is_low)   *out = MIN(left, right);
   else if (is_high)  *out = MAX(left, right);
   else if (is_inc)   *out = (left < right) ? -1 : 1;
   else               *out = llabs(left - right) + 1;
   return true;
}

static bool blk_eval_const_int(blk_node_t *bn, vlog_node_t expr, int64_t *out)
{
   if (expr == NULL)
      return false;

   switch (vlog_kind(expr)) {
   case V_NUMBER:
      {
         number_t n = vlog_number(expr);
         if (!number_is_defined(n) || number_width(n) > 64)
            return false;
         *out = number_integer(n);
         return true;
      }
   case V_REF:
      if (!vlog_has_ref(expr))
         return false;
      {
         vlog_node_t d = vlog_ref(expr);
         // Walk up lexical gen scopes for genvars / runtime params
         for (blk_node_t *cur = bn; cur != NULL; cur = cur->parent) {
            if (cur->const_cache != NULL) {
               int64_t *p = hash_get(cur->const_cache, d);
               if (p != NULL) {
                  *out = *p;
                  return true;
               }
            }
            if (!cur->is_gen)
               break;
         }
         switch (vlog_kind(d)) {
         case V_LOCALPARAM:
         case V_PARAM_DECL:
         case V_ENUM_NAME:
            if (vlog_has_value(d))
               return blk_eval_const_int(bn, vlog_value(d), out);
            return false;
         default:
            return false;
         }
      }
   case V_UNARY:
      {
         int64_t v;
         if (!blk_eval_const_int(bn, vlog_value(expr), &v))
            return false;
         switch (vlog_subkind(expr)) {
         case V_UNARY_IDENTITY: *out = v; return true;
         case V_UNARY_NEG:      *out = -v; return true;
         case V_UNARY_BITNEG:   *out = ~v; return true;
         case V_UNARY_NOT:      *out = !v; return true;
         default: return false;
         }
      }
   case V_BINARY:
      {
         int64_t l, r;
         if (!blk_eval_const_int(bn, vlog_left(expr), &l)
             || !blk_eval_const_int(bn, vlog_right(expr), &r))
            return false;
         switch (vlog_subkind(expr)) {
         case V_BINARY_PLUS:     *out = l + r; return true;
         case V_BINARY_MINUS:    *out = l - r; return true;
         case V_BINARY_TIMES:    *out = l * r; return true;
         case V_BINARY_DIVIDE:   if (r == 0) return false; *out = l / r; return true;
         case V_BINARY_MOD:      if (r == 0) return false; *out = l % r; return true;
         case V_BINARY_EXP:
            if (r < 0) {
               if (l == 0) return false;
               if (l == 1) { *out = 1; return true; }
               if (l == -1) { *out = (r & 1) ? -1 : 1; return true; }
               *out = 0;
               return true;
            }
            if (r == 0) { *out = 1; return true; }
            if (l == 0) { *out = 0; return true; }
            if (l == 1) { *out = 1; return true; }
            if (l == -1) { *out = (r & 1) ? -1 : 1; return true; }
            if (r > 62) return false;
            {
               int64_t acc = 1, base = l;
               uint64_t e = (uint64_t)r;
               while (e > 0) {
                  if (e & 1) {
                     if (__builtin_mul_overflow(acc, base, &acc))
                        return false;
                  }
                  e >>= 1;
                  if (e > 0) {
                     if (__builtin_mul_overflow(base, base, &base))
                        return false;
                  }
               }
               *out = acc;
               return true;
            }
         case V_BINARY_AND:      *out = l & r; return true;
         case V_BINARY_OR:       *out = l | r; return true;
         case V_BINARY_XOR:      *out = l ^ r; return true;
         case V_BINARY_SHIFT_LL:
         case V_BINARY_SHIFT_LA: *out = (r >= 0 && r < 64) ? (int64_t)((uint64_t)l << r) : 0; return true;
         case V_BINARY_SHIFT_RL: *out = (r >= 0 && r < 64) ? (int64_t)((uint64_t)l >> r) : 0; return true;
         case V_BINARY_SHIFT_RA: *out = (r >= 0 && r < 64) ? (l >> r) : (l < 0 ? -1 : 0); return true;
         case V_BINARY_LOG_EQ:
         case V_BINARY_CASE_EQ:  *out = (l == r); return true;
         case V_BINARY_LOG_NEQ:
         case V_BINARY_CASE_NEQ: *out = (l != r); return true;
         case V_BINARY_LT:       *out = (l < r); return true;
         case V_BINARY_LEQ:      *out = (l <= r); return true;
         case V_BINARY_GT:       *out = (l > r); return true;
         case V_BINARY_GEQ:      *out = (l >= r); return true;
         case V_BINARY_LOG_AND:  *out = (l && r); return true;
         case V_BINARY_LOG_OR:   *out = (l || r); return true;
         default: return false;
         }
      }
   case V_COND_EXPR:
      {
         int64_t c;
         if (!blk_eval_const_int(bn, vlog_value(expr), &c))
            return false;
         return blk_eval_const_int(bn, c ? vlog_left(expr) : vlog_right(expr),
                                   out);
      }
   case V_SYS_FCALL:
      if (vlog_subkind(expr) == V_SYSTF_CLOG2 && vlog_params(expr) == 1) {
         int64_t v;
         if (!blk_eval_const_int(bn, vlog_param(expr, 0), &v) || v <= 0)
            return false;
         uint64_t u = (uint64_t)(v - 1);
         int64_t r = 0;
         while (u > 0) { r++; u >>= 1; }
         *out = r;
         return true;
      }
      if ((vlog_subkind(expr) == V_SYSTF_SIGNED
           || vlog_subkind(expr) == V_SYSTF_UNSIGNED)
          && vlog_params(expr) == 1)
         return blk_eval_const_int(bn, vlog_param(expr, 0), out);
      if (eval_const_array_query(bn, expr, out))
         return true;
      return vlog_get_const(expr, out);
   default:
      return vlog_get_const(expr, out);
   }
}

static blk_node_t *index_build_walk(build_index_t *idx, tree_t b,
                                    blk_node_t *parent)
{
   blk_node_t *bn = xcalloc(sizeof(blk_node_t));
   bn->block = b;
   bn->body = block_body(b);
   bn->parent = parent;
   bn->hier_name = block_hier_name(b);
   bn->is_gen = bn->body != NULL && (vlog_flags(bn->body) & VLOG_F_GEN_BODY);
   bn->eligible = true;
   bn->region_id = -1;

   LOCAL_TEXT_BUF tb = tb_new();
   access_normalise(istr(bn->hier_name), tb);
   bn->norm_path = tb_claim(tb);

   APUSH(idx->all_blocks, bn);
   hash_put(idx->block_map, b, bn);
   if (bn->norm_path[0] != '\0')
      shash_put(idx->path_map, bn->norm_path, bn);

   if (bn->body != NULL && vlog_kind(bn->body) == V_INST_BODY) {
      idx->n_vlog_blocks++;
      const unsigned ndecls = vlog_decls(bn->body);
      if (ndecls > 0) {
         bn->decl_set = hset_new(MAX(16u, ndecls * 2));
         for (unsigned i = 0; i < ndecls; i++)
            hset_insert(bn->decl_set, vlog_decl(bn->body, i));
      }
      blk_init_consts(idx, bn);
   }

   const unsigned nstmts = tree_stmts(b);
   for (unsigned i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK) {
         blk_node_t *child = index_build_walk(idx, s, bn);
         APUSH(bn->children, child);
      }
   }

   return bn;
}

static blk_node_t *blk_find_decl_owner(blk_node_t *bn, vlog_node_t d)
{
   for (blk_node_t *cur = bn; cur != NULL; cur = cur->parent) {
      if (cur->decl_set != NULL && hset_contains(cur->decl_set, d))
         return cur;
      if (!cur->is_gen)
         break;
   }
   return NULL;
}

static bool mod_ref_path(blk_node_t *src_bn, vlog_node_t mr, text_buf_t *tb)
{
   if (vlog_kind(mr) != V_MOD_REF)
      return false;
   if (vlog_has_value(mr) && !mod_ref_path(src_bn, vlog_value(mr), tb))
      return false;

   if (tb_len(tb) > 0)
      tb_append(tb, '.');
   access_normalise(istr(vlog_ident(mr)), tb);

   const unsigned nparams = vlog_params(mr);
   for (unsigned i = 0; i < nparams; i++) {
      int64_t iv;
      if (src_bn == NULL
          ? !vlog_get_const(vlog_param(mr, i), &iv)
          : !blk_eval_const_int(src_bn, vlog_param(mr, i), &iv))
         return false;
      tb_printf(tb, "[%"PRIi64"]", iv);
   }
   return true;
}

static blk_node_t *resolve_hier_target(build_index_t *idx, blk_node_t *src_bn,
                                       vlog_node_t href)
{
   if (!vlog_has_value(href))
      return NULL;

   LOCAL_TEXT_BUF tb = tb_new();
   if (!mod_ref_path(src_bn, vlog_value(href), tb) || tb_len(tb) == 0)
      return NULL;

   const char *path = tb_get(tb);

   // 0. Strip leading "$root." if present
   if (strncmp(path, "$root.", 6) == 0) {
      blk_node_t *found = shash_get(idx->path_map, path + 6);
      if (found != NULL)
         return found;
   }

   // 1. Exact absolute path from top
   blk_node_t *found = shash_get(idx->path_map, path);
   if (found != NULL)
      return found;

   // 2. Relative path from src_bn or an ancestor scope (instance or upward
   //    module-definition name, IEEE 1800 23.8)
   vlog_node_t root_mr = vlog_value(href);
   while (vlog_has_value(root_mr))
      root_mr = vlog_value(root_mr);
   ident_t root_name = vlog_kind(root_mr) == V_MOD_REF
      ? vlog_mod_ref_name(root_mr) : NULL;
   const char *dot = strchr(path, '.');

   for (blk_node_t *anc = src_bn; anc != NULL; anc = anc->parent) {
      LOCAL_TEXT_BUF full = tb_new();
      tb_printf(full, "%s.%s", anc->norm_path, path);
      found = shash_get(idx->path_map, tb_get(full));
      if (found != NULL)
         return found;

      if (root_name != NULL && anc->block != NULL
          && vlog_block_is_named(anc->block, root_name)) {
         if (dot == NULL)
            return anc;
         LOCAL_TEXT_BUF up = tb_new();
         tb_printf(up, "%s.%s", anc->norm_path, dot + 1);
         found = shash_get(idx->path_map, tb_get(up));
         if (found != NULL)
            return found;
      }
   }

   // 3. Suffix match (fallback)
   const size_t slen = strlen(path);
   for (unsigned i = 0; i < idx->all_blocks.count; i++) {
      blk_node_t *cand = idx->all_blocks.items[i];
      const size_t clen = strlen(cand->norm_path);
      if (clen > slen && cand->norm_path[clen - slen - 1] == '.'
          && strcmp(cand->norm_path + clen - slen, path) == 0)
         return cand;
   }
   return NULL;
}

static vlog_node_t find_target_decl(blk_node_t *target_bn, vlog_node_t href)
{
   if (target_bn != NULL && target_bn->body != NULL && vlog_has_ident(href)) {
      ident_t id = vlog_ident(href);
      const unsigned ndecls = vlog_decls(target_bn->body);
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(target_bn->body, i);
         if (vlog_has_ident(d) && vlog_ident(d) == id)
            return canonical_decl(d);
      }
   }
   return vlog_has_ref(href) ? canonical_decl(vlog_ref(href)) : NULL;
}

static bool blk_add_wr_decl(blk_node_t *bn, vlog_node_t d)
{
   if (bn == NULL || d == NULL)
      return false;
   d = canonical_decl(d);
   if (d == NULL)
      return false;
   const vlog_kind_t dk = vlog_kind(d);
   if (dk != V_NET_DECL && dk != V_VAR_DECL)
      return false;
   if (decl_is_user_nettype(d))
      return false;
   uint32_t w = 1, md = 0;
   int64_t mlo = 0;
   bool sg = false, ts = false, im = false, mu = true;
   if (!decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu) || im)
      return false;
   if (bn->wr_decls == NULL)
      bn->wr_decls = hset_new(8);
   hset_insert(bn->wr_decls, d);
   return true;
}

static void record_href(build_index_t *idx, blk_node_t *src_bn,
                        vlog_node_t href, bool is_write)
{
   blk_node_t *target_bn = resolve_hier_target(idx, src_bn, href);
   vlog_node_t decl = find_target_decl(target_bn, href);
   const bool is_subr = decl != NULL
      && (vlog_kind(decl) == V_FUNC_DECL || vlog_kind(decl) == V_TASK_DECL);

   href_rec_t rec = {
      .src_bn      = src_bn,
      .target_bn   = target_bn,
      .target_decl = decl,
      .is_write    = is_write || is_subr,
   };
   APUSH(idx->hrefs, rec);

   if (is_write || is_subr) {
      if (target_bn != NULL) {
         if (is_write && !is_subr) {
            if (target_bn->ext_wr_decls == NULL)
               target_bn->ext_wr_decls = hset_new(8);
            if (decl != NULL)
               hset_insert(target_bn->ext_wr_decls, decl);
            if (!blk_add_wr_decl(target_bn, decl))
               blk_disqualify(target_bn, "external hier write");
         }
         else {
            blk_disqualify(target_bn, is_subr ? "external hier call"
                                              : "external hier write");
         }
      }
      if (src_bn != NULL)
         blk_disqualify(src_bn, is_subr ? "hier call" : "hier write");
   }
   else if (src_bn != NULL
            && (target_bn == NULL || !blk_is_descendant(src_bn, target_bn))) {
      bool ok_ext_rd = false;
      if (target_bn != NULL && decl != NULL
          && (vlog_kind(decl) == V_NET_DECL || vlog_kind(decl) == V_VAR_DECL)
          && !(vlog_kind(decl) == V_VAR_DECL
               && (vlog_flags(decl) & (VLOG_F_USERNET | VLOG_F_STRUCT_NET)))) {
         uint32_t w = 1, md = 0;
         int64_t mlo = 0;
         bool sg = false, ts = false, im = false, mu = true;
         if (decl_type_info(decl, &w, &sg, &ts, &im, &md, &mlo, &mu) && !im)
            ok_ext_rd = true;
      }
      if (!ok_ext_rd)
         blk_disqualify(src_bn, "external hier ref");
   }
}

static bool is_uvm_hdl_dpi(vlog_node_t subr)
{
   if (subr == NULL)
      return false;
   if (vlog_kind(subr) != V_FUNC_DECL && vlog_kind(subr) != V_TASK_DECL)
      return false;
   if (!(vlog_flags(subr) & VLOG_F_DPI))
      return false;
   const char *cname = istr(vlog_has_ident3(subr) ? vlog_ident3(subr)
                            : vlog_ident(subr));
   return strncmp(cname, "uvm_hdl_", 8) == 0;
}

static void record_forced_target(blk_node_t *bn, vlog_node_t expr)
{
   if (expr == NULL)
      return;
   switch (vlog_kind(expr)) {
   case V_REF:
      if (vlog_has_ref(expr)) {
         vlog_node_t d = canonical_decl(vlog_ref(expr));
         blk_node_t *owner = blk_find_decl_owner(bn, d);
         if (owner != NULL) {
            if (owner->forced_decls == NULL)
               owner->forced_decls = hset_new(8);
            hset_insert(owner->forced_decls, d);
         }
      }
      return;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      record_forced_target(bn, vlog_value(expr));
      return;
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(expr); i++)
         record_forced_target(bn, vlog_param(expr, i));
      return;
   default:
      return;
   }
}

static bool expr_touches_forced(blk_node_t *bn, vlog_node_t expr)
{
   if (expr == NULL)
      return false;
   switch (vlog_kind(expr)) {
   case V_REF:
      if (vlog_has_ref(expr)) {
         vlog_node_t d = canonical_decl(vlog_ref(expr));
         blk_node_t *owner = blk_find_decl_owner(bn, d);
         return owner != NULL && owner->forced_decls != NULL
            && hset_contains(owner->forced_decls, d);
      }
      return false;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return expr_touches_forced(bn, vlog_value(expr));
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(expr); i++) {
         if (expr_touches_forced(bn, vlog_param(expr, i)))
            return true;
      }
      return false;
   default:
      return false;
   }
}

static void propagate_forced_ports(blk_node_t *bn)
{
   for (unsigned ci = 0; ci < bn->children.count; ci++) {
      blk_node_t *ch = bn->children.items[ci];
      if (!ch->is_gen) {
         const unsigned bdecls = tree_decls(ch->block);
         for (unsigned j = 0; j < bdecls; j++) {
            tree_t td = tree_decl(ch->block, j);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_value(pm)
                || !vlog_has_ref(pm))
               continue;
            if (expr_touches_forced(bn, vlog_value(pm))) {
               vlog_node_t formal = vlog_ref(pm);
               vlog_node_t fd = canonical_decl(formal);
               if (vlog_kind(formal) == V_PORT_DECL) {
                  const v_port_kind_t pk = vlog_subkind(formal);
                  if (pk == V_PORT_INPUT)
                     continue;
                  if (pk == V_PORT_OUTPUT && fd != NULL
                      && vlog_kind(fd) == V_VAR_DECL)
                     continue;
                  if (pk == V_PORT_OUTPUT && fd != NULL
                      && vlog_kind(fd) == V_NET_DECL) {
                     if (ch->forced_decls == NULL)
                        ch->forced_decls = hset_new(8);
                     hset_insert(ch->forced_decls, fd);
                     if (!blk_add_wr_decl(ch, fd))
                        blk_disqualify(ch, "forced port net");
                     continue;
                  }
               }
               blk_disqualify(ch, "forced port net");
               if (fd != NULL) {
                  if (ch->forced_decls == NULL)
                     ch->forced_decls = hset_new(8);
                  hset_insert(ch->forced_decls, fd);
               }
            }
         }
      }
      propagate_forced_ports(ch);
   }
}

static bool blk_is_vhdl_component_wrapper(const blk_node_t *bn)
{
   if (bn == NULL || bn->block == NULL || tree_decls(bn->block) == 0)
      return false;
   tree_t h = tree_decl(bn->block, 0);
   if (tree_kind(h) != T_HIER)
      return false;
   return tree_subkind(h) == T_COMPONENT
      || find_vhdl_shim_entity(bn->block) != NULL;
}

static ident_t strip_vhdl_ext_ident(ident_t id)
{
   const char *s = istr(id);
   const size_t len = ident_len(id);
   if (len > 2 && s[0] == '\\' && s[len - 1] == '\\') {
      LOCAL_TEXT_BUF tb = tb_new();
      for (size_t k = 1; k + 1 < len; k++) {
         tb_append(tb, s[k]);
         if (s[k] == '\\' && k + 2 < len && s[k + 1] == '\\')
            k++;
      }
      return ident_new(tb_get(tb));
   }
   return id;
}

static blk_node_t *find_child_block_ci(blk_node_t *bn, ident_t name)
{
   ident_t stripped = strip_vhdl_ext_ident(name);
   for (unsigned i = 0; i < bn->children.count; i++) {
      blk_node_t *ch = bn->children.items[i];
      if (ident_casecmp(tree_ident(ch->block), name)
          || (stripped != name && ident_casecmp(tree_ident(ch->block), stripped)))
         return ch;
   }
   return NULL;
}

static vlog_node_t find_vlog_decl_ci(vlog_node_t body, ident_t name)
{
   if (body == NULL || vlog_kind(body) != V_INST_BODY)
      return NULL;
   ident_t stripped = strip_vhdl_ext_ident(name);
   const unsigned ndecls = vlog_decls(body);
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_has_ident(d)
          && (ident_casecmp(vlog_ident(d), name)
              || (stripped != name && ident_casecmp(vlog_ident(d), stripped))))
         return canonical_decl(d);
   }
   return NULL;
}

static void mark_vhdl_ename_target(build_index_t *idx, blk_node_t *bn,
                                   tree_t ename, bool is_write)
{
   if (ename == NULL || tree_kind(ename) != T_EXTERNAL_NAME)
      return;
   if (tree_class(ename) != C_SIGNAL)
      return;

   const int nparts = tree_parts(ename);
   if (nparts < 2)
      return;

   blk_node_t *cur = NULL;
   int start = 0;
   tree_t p0 = tree_part(ename, 0);
   switch (tree_subkind(p0)) {
   case PE_ABSOLUTE:
      {
         tree_t p1 = tree_part(ename, 1);
         if (tree_subkind(p1) != PE_SIMPLE)
            return;
         ident_t rname = tree_ident(p1);
         for (unsigned i = 0; i < idx->roots.count; i++) {
            if (ident_casecmp(tree_ident(idx->roots.items[i]->block), rname)) {
               cur = idx->roots.items[i];
               break;
            }
         }
         start = 2;
      }
      break;
   case PE_RELATIVE:
      cur = bn;
      start = 1;
      break;
   default:
      return;
   }

   for (int i = start; i < nparts - 1 && cur != NULL; i++) {
      while (cur != NULL && blk_is_vhdl_component_wrapper(cur)
             && cur->children.count > 0)
         cur = cur->children.items[0];
      if (cur == NULL)
         break;

      tree_t pe = tree_part(ename, i);
      switch (tree_subkind(pe)) {
      case PE_CARET:
         do {
            cur = cur->parent;
         } while (cur != NULL && blk_is_vhdl_component_wrapper(cur));
         break;
      case PE_SIMPLE:
         cur = find_child_block_ci(cur, tree_ident(pe));
         break;
      case PE_GENERATE:
         {
            int64_t gidx = 0;
            if (tree_has_value(pe) && folded_int(tree_value(pe), &gidx)) {
               ident_t g1 = ident_sprintf("%s(%"PRIi64")",
                                          istr(tree_ident(pe)), gidx);
               ident_t g2 = ident_sprintf("%s[%"PRIi64"]",
                                          istr(tree_ident(pe)), gidx);
               blk_node_t *next = find_child_block_ci(cur, g1);
               if (next == NULL)
                  next = find_child_block_ci(cur, g2);
               cur = next;
            }
            else {
               // Dynamic generate index: conservatively match all matching children
               const char *prefix = istr(tree_ident(pe));
               const size_t plen = strlen(prefix);
               ident_t obj_name = tree_ident(tree_part(ename, nparts - 1));
               for (unsigned ci = 0; ci < cur->children.count; ci++) {
                  blk_node_t *ch = cur->children.items[ci];
                  const char *cname = istr(tree_ident(ch->block));
                  if (strncasecmp(cname, prefix, plen) == 0
                      && (cname[plen] == '(' || cname[plen] == '[')) {
                     vlog_node_t d = find_vlog_decl_ci(ch->body, obj_name);
                     if (d != NULL) {
                        if (is_write) {
                           if (!blk_add_wr_decl(ch, d))
                              blk_disqualify(ch, "vhdl external write");
                        }
                        else {
                           obs_ref_t ref = { .owner = ch, .decl = d };
                           APUSH(idx->ext_rd_refs, ref);
                        }
                     }
                  }
               }
               return;
            }
         }
         break;
      default:
         return;
      }
   }

   while (cur != NULL && blk_is_vhdl_component_wrapper(cur)
          && cur->children.count > 0)
      cur = cur->children.items[0];

   if (cur == NULL || cur->body == NULL)
      return;

   tree_t last = tree_part(ename, nparts - 1);
   if (tree_subkind(last) != PE_SIMPLE)
      return;
   vlog_node_t d = find_vlog_decl_ci(cur->body, tree_ident(last));
   if (d == NULL)
      return;

   if (is_write) {
      if (!blk_add_wr_decl(cur, d))
         blk_disqualify(cur, "vhdl external write");
   }
   else {
      obs_ref_t ref = { .owner = cur, .decl = d };
      APUSH(idx->ext_rd_refs, ref);
   }
}

static tree_t unwrap_vhdl_ename_target(tree_t t)
{
   for (int depth = 0; t != NULL && depth < 16; depth++) {
      switch (tree_kind(t)) {
      case T_EXTERNAL_NAME:
         return t;
      case T_ARRAY_REF:
      case T_ARRAY_SLICE:
      case T_RECORD_REF:
      case T_ALL:
         t = tree_value(t);
         break;
      case T_REF:
         if (tree_has_ref(t) && tree_kind(tree_ref(t)) == T_ALIAS)
            t = tree_value(tree_ref(t));
         else
            return NULL;
         break;
      default:
         return NULL;
      }
   }
   return NULL;
}

typedef struct {
   build_index_t *idx;
   blk_node_t    *bn;
} vhdl_ename_ctx_t;

static void vhdl_ename_visit_cb(tree_t t, void *context)
{
   vhdl_ename_ctx_t *vc = context;
   switch (tree_kind(t)) {
   case T_FORCE:
   case T_RELEASE:
   case T_SIGNAL_ASSIGN:
      {
         tree_t en = unwrap_vhdl_ename_target(tree_target(t));
         if (en != NULL)
            mark_vhdl_ename_target(vc->idx, vc->bn, en, true);
      }
      break;
   case T_PARAM:
      {
         tree_t en = unwrap_vhdl_ename_target(tree_value(t));
         if (en != NULL)
            mark_vhdl_ename_target(vc->idx, vc->bn, en, true);
      }
      break;
   case T_EXTERNAL_NAME:
      mark_vhdl_ename_target(vc->idx, vc->bn, t, false);
      break;
   default:
      break;
   }
}

static void scan_vhdl_enames(build_index_t *idx)
{
   for (unsigned i = 0; i < idx->all_blocks.count; i++) {
      blk_node_t *bn = idx->all_blocks.items[i];
      if (bn->body != NULL)
         continue;   // Verilog block
      vhdl_ename_ctx_t vc = { .idx = idx, .bn = bn };
      const unsigned ndecls = tree_decls(bn->block);
      for (unsigned d = 0; d < ndecls; d++)
         tree_visit(tree_decl(bn->block, d), vhdl_ename_visit_cb, &vc);
      const unsigned nstmts = tree_stmts(bn->block);
      for (unsigned s = 0; s < nstmts; s++) {
         tree_t st = tree_stmt(bn->block, s);
         if (tree_kind(st) != T_BLOCK)
            tree_visit(st, vhdl_ename_visit_cb, &vc);
      }
   }
}

static bool is_synth_sva_decl(vlog_node_t d);
static bool is_pca_decl(vlog_node_t d);

static void scan_plan_observability(build_index_t *idx, bool include_wave)
{
   svsim_plan_t *plan = svsim_plan_current();
   bool owned = false;
   if (plan == NULL) {
      plan = svsim_plan_build(idx->top);
      owned = true;
   }

   const bool rt_hdl_read = (idx->has_uvm_hdl || svsim_plan_has_uvm_hdl(plan))
      && !access_is_explicit();

   for (unsigned i = 0; i < idx->all_blocks.count; i++) {
      blk_node_t *bn = idx->all_blocks.items[i];
      if (bn->body == NULL || vlog_kind(bn->body) != V_INST_BODY)
         continue;
      const unsigned ndecls = vlog_decls(bn->body);
      for (unsigned j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(bn->body, j);
         const vlog_kind_t dk = vlog_kind(d);
         if (dk != V_NET_DECL && dk != V_VAR_DECL)
            continue;
         if (is_synth_sva_decl(d) || is_pca_decl(d))
            continue;
         const access_level_t lvl =
            svsim_plan_ext_level(plan, bn->block, d, include_wave);
         if (lvl == ACCESS_RW) {
            if (!blk_add_wr_decl(bn, d))
               blk_disqualify(bn, "writable memory");
         }
         else if (lvl == ACCESS_READ || rt_hdl_read) {
            obs_ref_t ref = { .owner = bn, .decl = d };
            if (include_wave && !rt_hdl_read
                && svsim_plan_ext_level(plan, bn->block, d, false)
                == ACCESS_NONE)
               APUSH(idx->dump_refs, ref);   // Only the dump reads it
            else
               APUSH(idx->ext_rd_refs, ref);
         }
      }
   }

   if (owned)
      svsim_plan_free(plan);
}

static void scan_hrefs_node(build_index_t *idx, blk_node_t *bn,
                            vlog_node_t v, bool lhs_write)
{
   if (v == NULL)
      return;

   const vlog_kind_t k = vlog_kind(v);
   switch (k) {
   case V_INST_LIST:
   case V_GEN_BLOCK:
   case V_IF_GENERATE:
   case V_FOR_GENERATE:
   case V_DEFPARAM:
      return;

   case V_HIER_REF:
      record_href(idx, bn, v, lhs_write);
      return;

   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
   case V_ASSIGN:
      scan_hrefs_node(idx, bn, vlog_target(v), true);
      scan_hrefs_node(idx, bn, vlog_value(v), false);
      return;

   case V_FORCE:
   case V_RELEASE:
      if (vlog_has_target(v)) {
         record_forced_target(bn, vlog_target(v));
         scan_hrefs_node(idx, bn, vlog_target(v), true);
      }
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      return;

   case V_DEASSIGN:
      if (vlog_has_target(v))
         scan_hrefs_node(idx, bn, vlog_target(v), true);
      return;

   case V_PREFIX:
   case V_POSTFIX:
      scan_hrefs_node(idx, bn, vlog_target(v), true);
      return;

   case V_BIT_SELECT:
      scan_hrefs_node(idx, bn, vlog_value(v), lhs_write);
      for (unsigned i = 0; i < vlog_params(v); i++)
         scan_hrefs_node(idx, bn, vlog_param(v, i), false);
      return;

   case V_PART_SELECT:
      scan_hrefs_node(idx, bn, vlog_value(v), lhs_write);
      scan_hrefs_node(idx, bn, vlog_left(v), false);
      scan_hrefs_node(idx, bn, vlog_right(v), false);
      return;

   case V_CONCAT:
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      for (unsigned i = 0; i < vlog_params(v); i++)
         scan_hrefs_node(idx, bn, vlog_param(v, i), lhs_write);
      return;

   case V_SYS_TCALL:
      {
         const char *name = istr(vlog_ident(v));
         const bool is_readmem = (strcmp(name, "$readmemh") == 0
                                  || strcmp(name, "$readmemb") == 0);
         const bool is_deposit = (strcmp(name, "$deposit") == 0);
         for (unsigned i = 0; i < vlog_params(v); i++) {
            const bool arg_wr = (is_readmem && i == 1) || (is_deposit && i == 0);
            scan_hrefs_node(idx, bn, vlog_param(v, i), arg_wr);
         }
      }
      return;

   case V_IF:
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         if (vlog_has_value(c))
            scan_hrefs_node(idx, bn, vlog_value(c), false);
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            scan_hrefs_node(idx, bn, vlog_stmt(c, j), false);
      }
      return;

   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            scan_hrefs_node(idx, bn, vlog_stmt(c, j), false);
      }
      return;

   case V_CASE:
      scan_hrefs_node(idx, bn, vlog_value(v), false);
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         vlog_node_t item = vlog_stmt(v, i);
         for (unsigned j = 0; j < vlog_params(item); j++)
            scan_hrefs_node(idx, bn, vlog_param(item, j), false);
         for (unsigned j = 0; j < vlog_stmts(item); j++)
            scan_hrefs_node(idx, bn, vlog_stmt(item, j), false);
      }
      return;

   case V_FOR_LOOP:
      if (vlog_has_left(v))
         scan_hrefs_node(idx, bn, vlog_left(v), false);
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      if (vlog_has_right(v))
         scan_hrefs_node(idx, bn, vlog_right(v), false);
      for (unsigned i = 0; i < vlog_stmts(v); i++)
         scan_hrefs_node(idx, bn, vlog_stmt(v, i), false);
      return;

   case V_FOR_INIT:
   case V_FOR_STEP:
   case V_SEQ_BLOCK:
   case V_ALWAYS:
   case V_INITIAL:
   case V_FINAL:
   case V_FOREVER:
   case V_FORK:
      for (unsigned i = 0; i < vlog_stmts(v); i++)
         scan_hrefs_node(idx, bn, vlog_stmt(v, i), false);
      return;

   case V_TIMING:
   case V_REPEAT:
   case V_WHILE:
   case V_DO_WHILE:
   case V_WAIT:
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      for (unsigned i = 0; i < vlog_stmts(v); i++)
         scan_hrefs_node(idx, bn, vlog_stmt(v, i), false);
      return;

   case V_METHOD_CALL:
      if (vlog_has_ref(v) && is_uvm_hdl_dpi(vlog_ref(v)))
         idx->has_uvm_hdl = true;
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      for (unsigned i = 0; i < vlog_params(v); i++)
         scan_hrefs_node(idx, bn, vlog_param(v, i), false);
      return;

   case V_USER_FCALL:
   case V_USER_TCALL:
      if (vlog_has_ref(v) && is_uvm_hdl_dpi(vlog_ref(v)))
         idx->has_uvm_hdl = true;
      for (unsigned i = 0; i < vlog_params(v); i++)
         scan_hrefs_node(idx, bn, vlog_param(v, i), false);
      return;

   case V_EVENT_CONTROL:
   case V_SYS_FCALL:
   case V_PATTERN_EXPR:
      for (unsigned i = 0; i < vlog_params(v); i++)
         scan_hrefs_node(idx, bn, vlog_param(v, i), false);
      return;

   case V_PATTERN_ITEM:
      if (vlog_has_right(v))
         scan_hrefs_node(idx, bn, vlog_right(v), false);
      return;

   case V_BINARY:
      scan_hrefs_node(idx, bn, vlog_left(v), false);
      scan_hrefs_node(idx, bn, vlog_right(v), false);
      return;

   case V_UNARY:
   case V_EVENT:
   case V_CAST:
   case V_MEMBER_REF:
   case V_RETURN:
   case V_VOID_CALL:
      if (vlog_has_value(v))
         scan_hrefs_node(idx, bn, vlog_value(v), false);
      return;

   case V_COND_EXPR:
      scan_hrefs_node(idx, bn, vlog_value(v), false);
      scan_hrefs_node(idx, bn, vlog_left(v), false);
      scan_hrefs_node(idx, bn, vlog_right(v), false);
      return;

   case V_GATE_INST:
      if (vlog_has_target(v))
         scan_hrefs_node(idx, bn, vlog_target(v), true);
      for (unsigned i = 0; i < vlog_params(v); i++)
         scan_hrefs_node(idx, bn, vlog_param(v, i), false);
      return;

   default:
      return;
   }
}

static void scan_class_hrefs(build_index_t *idx, blk_node_t *bn,
                             vlog_node_t class)
{
   // A class declared in a module, such as a covergroup, can read a
   // hierarchical name in its methods and property initialisers

   const unsigned ndecls = vlog_decls(class);
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(class, i);
      switch (vlog_kind(d)) {
      case V_VAR_DECL:
         if (vlog_has_value(d))
            scan_hrefs_node(idx, bn, vlog_value(d), false);
         break;
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CONSTRUCTOR:
         for (unsigned k = 0; k < vlog_stmts(d); k++)
            scan_hrefs_node(idx, bn, vlog_stmt(d, k), false);
         break;
      case V_CLASS_DECL:
         scan_class_hrefs(idx, bn, d);
         break;
      default:
         break;
      }
   }
}

static void scan_all_hrefs(build_index_t *idx)
{
   for (unsigned i = 0; i < idx->all_blocks.count; i++) {
      blk_node_t *bn = idx->all_blocks.items[i];
      if (bn->body == NULL || vlog_kind(bn->body) != V_INST_BODY)
         continue;

      const unsigned ndecls = vlog_decls(bn->body);
      for (unsigned j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(bn->body, j);
         if ((vlog_kind(d) == V_NET_DECL || vlog_kind(d) == V_VAR_DECL)
             && vlog_has_value(d))
            scan_hrefs_node(idx, bn, vlog_value(d), false);
         else if (vlog_kind(d) == V_FUNC_DECL || vlog_kind(d) == V_TASK_DECL) {
            if (is_uvm_hdl_dpi(d))
               idx->has_uvm_hdl = true;
            for (unsigned k = 0; k < vlog_stmts(d); k++)
               scan_hrefs_node(idx, bn, vlog_stmt(d, k), false);
         }
         else if (vlog_kind(d) == V_CLASS_DECL)
            scan_class_hrefs(idx, bn, d);
      }

      const unsigned nstmts = vlog_stmts(bn->body);
      for (unsigned j = 0; j < nstmts; j++)
         scan_hrefs_node(idx, bn, vlog_stmt(bn->body, j), false);

      // Also scan V_PORT_MAPs on bn->block (evaluated in bn->parent)
      if (bn->parent != NULL) {
         const unsigned bdecls = tree_decls(bn->block);
         for (unsigned j = 0; j < bdecls; j++) {
            tree_t td = tree_decl(bn->block, j);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) == V_PORT_MAP && vlog_has_value(pm)
                && vlog_has_ref(pm)) {
               const bool is_out = (vlog_subkind(vlog_ref(pm)) != V_PORT_INPUT);
               scan_hrefs_node(idx, bn->parent, vlog_value(pm), is_out);
            }
         }
      }
   }
   // Also scan compilation-unit namespaces ($unit) attached to T_ELAB
   const int top_decls = tree_decls(idx->top);
   for (int i = 0; i < top_decls; i++) {
      tree_t td = tree_decl(idx->top, i);
      if (tree_kind(td) != T_VERILOG)
         continue;
      vlog_node_t ns = tree_vlog(td);
      if (vlog_kind(ns) != V_NAMESPACE)
         continue;
      const unsigned ndecls = vlog_decls(ns);
      for (unsigned j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(ns, j);
         if (vlog_kind(d) == V_VAR_DECL && vlog_has_value(d))
            scan_hrefs_node(idx, NULL, vlog_value(d), false);
         else if (vlog_kind(d) == V_FUNC_DECL || vlog_kind(d) == V_TASK_DECL) {
            if (is_uvm_hdl_dpi(d))
               idx->has_uvm_hdl = true;
            for (unsigned k = 0; k < vlog_stmts(d); k++)
               scan_hrefs_node(idx, NULL, vlog_stmt(d, k), false);
         }
         else if (vlog_kind(d) == V_CLASS_DECL)
            scan_class_hrefs(idx, NULL, d);
      }
   }
}

// Compute LSB-first static bit range [lo, hi] for a target expression during
// eligibility multi-driver checking.  Returns false if not a local net/var.
static bool target_static_range(blk_node_t *bn, vlog_node_t expr,
                                blk_node_t **owner_out, vlog_node_t *decl_out,
                                int64_t *elem_pos_out,
                                uint64_t *lo_out, uint64_t *hi_out,
                                bool mark_dyn_mem, bool *exact_out)
{
   vlog_node_t steps[16];
   int nsteps = 0;
   vlog_node_t cur = expr;
   while (cur != NULL && vlog_kind(cur) != V_REF) {
      const vlog_kind_t k = vlog_kind(cur);
      if (k != V_BIT_SELECT && k != V_PART_SELECT && k != V_MEMBER_REF)
         return false;
      if (nsteps >= 16)
         return false;
      steps[nsteps++] = cur;
      cur = vlog_value(cur);
   }
   if (cur == NULL || vlog_kind(cur) != V_REF || !vlog_has_ref(cur))
      return false;

   vlog_node_t d = canonical_decl(vlog_ref(cur));
   if (d == NULL || (vlog_kind(d) != V_NET_DECL && vlog_kind(d) != V_VAR_DECL))
      return false;

   blk_node_t *owner = blk_find_decl_owner(bn, d);
   if (owner == NULL)
      return false;

   uint32_t w = 0, mem_depth = 0;
   int64_t mem_lo = 0;
   bool is_signed = false, is_2s = false, is_mem = false, mem_up = true;
   if (!decl_type_info(d, &w, &is_signed, &is_2s, &is_mem, &mem_depth,
                       &mem_lo, &mem_up))
      return false;

   *owner_out = owner;
   *decl_out = d;

   int si = nsteps - 1;
   int64_t elem_pos = -1;
   unsigned bit_step_p_start = 0;

   if (is_mem) {
      if (si >= 0 && vlog_kind(steps[si]) == V_BIT_SELECT
          && vlog_params(steps[si]) >= 1) {
         int64_t iv;
         if (blk_eval_const_int(bn, vlog_param(steps[si], 0), &iv)) {
            const int64_t ep = iv - mem_lo;
            if (ep >= 0 && (uint64_t)ep < mem_depth) {
               elem_pos = ep;
               if (vlog_params(steps[si]) == 1)
                  si--;
               else
                  bit_step_p_start = 1;
            }
         }
      }
      if (elem_pos < 0) {
         if (mark_dyn_mem) {
            if (owner->dyn_wr_mems == NULL)
               owner->dyn_wr_mems = hset_new(8);
            hset_insert(owner->dyn_wr_mems, d);
         }
         if (elem_pos_out != NULL)
            *elem_pos_out = -2;
         if (exact_out != NULL)
            *exact_out = false;
         *lo_out = 0;
         *hi_out = (uint64_t)mem_depth * MAX(w, 1u) - 1;
         return true;
      }
   }

   if (elem_pos_out != NULL)
      *elem_pos_out = elem_pos;

   uint32_t bit_lo = 0;
   uint32_t bit_w = w;
   vlog_node_t cur_type = unwrap_typedef(vlog_type(d));
   unsigned packed_dim = 0;
   bool exact = true;

   for (; si >= 0 && exact; si--) {
      vlog_node_t step = steps[si];
      cur_type = unwrap_typedef(cur_type);
      if (cur_type == NULL) {
         exact = false;
         break;
      }

      const vlog_kind_t sk = vlog_kind(step);
      if (sk == V_MEMBER_REF) {
         if ((vlog_kind(cur_type) != V_STRUCT_DECL
              && vlog_kind(cur_type) != V_UNION_DECL)
             || !(vlog_flags(cur_type) & VLOG_F_PACKED)) {
            exact = false;
            break;
         }
         vlog_node_t mdecl = vlog_has_ref(step) ? vlog_ref(step) : NULL;
         if (mdecl == NULL && vlog_has_ident(step)) {
            ident_t mid = vlog_ident(step);
            for (unsigned k = 0; k < vlog_decls(cur_type); k++) {
               if (vlog_ident(vlog_decl(cur_type, k)) == mid) {
                  mdecl = vlog_decl(cur_type, k);
                  break;
               }
            }
         }
         if (mdecl == NULL || !vlog_has_type(mdecl)) {
            exact = false;
            break;
         }
         const uint32_t moff_msb = vlog_kind(cur_type) == V_UNION_DECL
            ? 0 : vlog_packed_offset(cur_type, mdecl);
         const uint32_t mw = vlog_size(vlog_type(mdecl));
         if (mw == 0 || moff_msb + mw > bit_w) {
            exact = false;
            break;
         }
         bit_lo += (bit_w - (moff_msb + mw));
         bit_w = mw;
         cur_type = vlog_type(mdecl);
         packed_dim = 0;
      }
      else if (sk == V_BIT_SELECT) {
         const unsigned p0 = bit_step_p_start;
         bit_step_p_start = 0;
         for (unsigned p = p0; p < vlog_params(step) && exact; p++) {
            int64_t iv;
            if (!blk_eval_const_int(bn, vlog_param(step, p), &iv)) {
               exact = false;
               break;
            }
            int64_t dl = (int64_t)bit_w - 1, dr = 0;
            uint32_t dsz = bit_w;
            if (vlog_kind(cur_type) == V_DATA_TYPE
                && packed_dim < vlog_ranges(cur_type)) {
               vlog_node_t r = vlog_range(cur_type, packed_dim);
               dsz = vlog_size(r);
               if (dsz == 0 || !vlog_bounds(r, &dl, &dr)) {
                  exact = false;
                  break;
               }
               advance_packed_dim(&cur_type, &packed_dim);
            }
            else if (packed_dim == 0 && bit_w > 0) {
               advance_packed_dim(&cur_type, &packed_dim);
            }
            else {
               exact = false;
               break;
            }
            const int64_t pos_lsb = (dl >= dr) ? (iv - dr) : (dr - iv);
            if (pos_lsb < 0 || (uint64_t)pos_lsb >= dsz || bit_w < dsz) {
               exact = false;
               break;
            }
            const uint32_t ew = bit_w / dsz;
            bit_lo += (uint32_t)pos_lsb * ew;
            bit_w = ew;
         }
      }
      else if (sk == V_PART_SELECT) {
         int64_t dl = (int64_t)bit_w - 1, dr = 0;
         uint32_t dsz = bit_w;
         if (vlog_kind(cur_type) == V_DATA_TYPE
             && packed_dim < vlog_ranges(cur_type)) {
            vlog_node_t r = vlog_range(cur_type, packed_dim);
            dsz = vlog_size(r);
            if (dsz == 0 || !vlog_bounds(r, &dl, &dr)) {
               exact = false;
               break;
            }
         }
         else if (!(packed_dim == 0 && bit_w > 0)) {
            exact = false;
            break;
         }

         int64_t sl = 0, sr = 0;
         const unsigned rk = vlog_subkind(step);
         if (rk == V_RANGE_CONST) {
            if (!blk_eval_const_int(bn, vlog_left(step), &sl)
                || !blk_eval_const_int(bn, vlog_right(step), &sr)) {
               exact = false;
               break;
            }
         }
         else if (rk == V_RANGE_POS || rk == V_RANGE_NEG) {
            int64_t base, sw;
            if (!blk_eval_const_int(bn, vlog_left(step), &base)
                || !blk_eval_const_int(bn, vlog_right(step), &sw) || sw <= 0) {
               exact = false;
               break;
            }
            if (rk == V_RANGE_POS) {
               sl = (dl >= dr) ? (base + sw - 1) : base;
               sr = (dl >= dr) ? base : (base + sw - 1);
            }
            else {
               sl = (dl >= dr) ? base : (base - sw + 1);
               sr = (dl >= dr) ? (base - sw + 1) : base;
            }
         }
         else {
            exact = false;
            break;
         }

         const int64_t p0 = (dl >= dr) ? (sl - dr) : (dr - sl);
         const int64_t p1 = (dl >= dr) ? (sr - dr) : (dr - sr);
         const int64_t plo = MIN(p0, p1), phi = MAX(p0, p1);
         if (plo < 0 || (uint64_t)phi >= dsz || bit_w < dsz) {
            exact = false;
            break;
         }
         const uint32_t ew = bit_w / dsz;
         bit_lo += (uint32_t)plo * ew;
         bit_w = (uint32_t)(phi - plo + 1) * ew;
         packed_dim++;
      }
   }

   if (exact_out != NULL)
      *exact_out = exact && bit_w > 0;
   const uint64_t elem_base = (elem_pos >= 0) ? ((uint64_t)elem_pos * w) : 0;
   if (exact && bit_w > 0) {
      *lo_out = elem_base + bit_lo;
      *hi_out = elem_base + bit_lo + bit_w - 1;
   }
   else {
      *lo_out = elem_base;
      *hi_out = elem_base + (w > 0 ? w - 1 : 0);
   }
   return true;
}

static void record_driver(build_index_t *idx, blk_node_t *owner,
                          vlog_node_t decl, uint64_t lo, uint64_t hi,
                          blk_node_t *driver_bn, void *driver_id)
{
   if (owner->drv_map == NULL)
      owner->drv_map = hash_new(32);

   drv_list_t *dl = hash_get(owner->drv_map, decl);
   if (dl == NULL) {
      dl = xcalloc(sizeof(drv_list_t));
      APUSH(idx->drv_pool, dl);
      hash_put(owner->drv_map, decl, dl);
   }

   for (unsigned i = 0; i < dl->ranges.count; i++) {
      const drv_range_t *r = &(dl->ranges.items[i]);
      if (r->driver_bn == driver_bn && r->driver_id == driver_id) {
         if (r->lo == lo && r->hi == hi)
            return;
         continue;
      }
      if (lo <= r->hi && r->lo <= hi) {
         blk_disqualify(owner, "multi-driver net");
         break;
      }
   }

   drv_range_t nr = {
      .lo = lo, .hi = hi, .driver_bn = driver_bn, .driver_id = driver_id
   };
   APUSH(dl->ranges, nr);
}

static void record_lhs_drivers(build_index_t *idx, blk_node_t *bn,
                               vlog_node_t lhs, void *driver_id,
                               hset_t *locals)
{
   if (lhs == NULL)
      return;
   if (vlog_kind(lhs) == V_CONCAT) {
      for (unsigned i = 0; i < vlog_params(lhs); i++)
         record_lhs_drivers(idx, bn, vlog_param(lhs, i), driver_id, locals);
      return;
   }

   blk_node_t *owner = NULL;
   vlog_node_t decl = NULL;
   uint64_t lo = 0, hi = 0;
   if (target_static_range(bn, lhs, &owner, &decl, NULL, &lo, &hi, true, NULL)) {
      if (locals != NULL && hset_contains(locals, decl))
         return;
      record_driver(idx, owner, decl, lo, hi, bn, driver_id);
   }
}

static bool is_scope_init_initial(vlog_node_t s, ident_t *pkg_name_out)
{
   if (vlog_kind(s) != V_INITIAL || vlog_stmts(s) != 1)
      return false;
   vlog_node_t call = vlog_stmt(s, 0);
   if (vlog_kind(call) != V_SYS_TCALL)
      return false;
   const char *name = istr(vlog_ident(call));
   if (strncmp(name, "$__init:", 8) != 0)
      return false;
   if (pkg_name_out != NULL)
      *pkg_name_out = ident_new(name + 8);
   return true;
}

// Check whether a V_INITIAL statement is purely constant initialisation that
// lower_initial_stmt can fold into net->init_v.
static bool initial_is_pure_const(blk_node_t *bn, vlog_node_t s, hset_t *locals)
{
   if (s == NULL)
      return true;

   switch (vlog_kind(s)) {
   case V_EMPTY:
      return true;
   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_decls(s); i++) {
         vlog_node_t d = vlog_decl(s, i);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
            hset_insert(locals, d);
            int64_t tmp;
            if (vlog_has_value(d)
                && vlog_kind(vlog_value(d)) != V_NUMBER
                && !blk_eval_const_int(bn, vlog_value(d), &tmp))
               return false;
         }
      }
      for (unsigned i = 0; i < vlog_stmts(s); i++) {
         if (!initial_is_pure_const(bn, vlog_stmt(s, i), locals))
            return false;
      }
      return true;
   case V_BASSIGN:
   case V_NBASSIGN:
      {
         if (vlog_has_delay(s))
            return false;
         vlog_node_t rhs = vlog_value(s);
         int64_t tmp;
         if (vlog_kind(rhs) != V_NUMBER && !blk_eval_const_int(bn, rhs, &tmp))
            return false;
         vlog_node_t tgt = vlog_target(s);
         vlog_node_t base = tgt;
         while (base != NULL
                && (vlog_kind(base) == V_BIT_SELECT
                    || vlog_kind(base) == V_PART_SELECT
                    || vlog_kind(base) == V_MEMBER_REF))
            base = vlog_value(base);
         if (base != NULL && vlog_kind(base) == V_REF && vlog_has_ref(base)
             && locals != NULL && hset_contains(locals, vlog_ref(base)))
            return true;

         blk_node_t *owner = NULL;
         vlog_node_t decl = NULL;
         int64_t elem_pos = -1;
         uint64_t lo = 0, hi = 0;
         bool exact = false;
         if (!target_static_range(bn, tgt, &owner, &decl, &elem_pos,
                                  &lo, &hi, false, &exact))
            return false;
         if (!exact || owner != bn || elem_pos == -2
             || vlog_kind(decl) != V_VAR_DECL)
            return false;
         return true;
      }
   default:
      return false;
   }
}

static bool is_synth_sva_decl(vlog_node_t d)
{
   if (d == NULL || vlog_kind(d) != V_VAR_DECL || !vlog_has_ident(d))
      return false;
   const char *s = istr(vlog_ident(d));
   if (s[0] != '$')
      return false;
   if (strncmp(s, "$sampled.", 9) == 0)
      return true;
   if (strncmp(s, "$smp", 4) == 0 && s[4] >= '0' && s[4] <= '9')
      return true;
   const char *p = NULL;
   if (strncmp(s, "$tick", 5) == 0)
      p = s + 5;
   else if (strncmp(s, "$disable", 8) == 0)
      p = s + 8;
   if (p != NULL && *p >= '0' && *p <= '9') {
      while (*p >= '0' && *p <= '9')
         p++;
      return *p == '\0';
   }
   return false;
}

static bool is_pca_decl(vlog_node_t d)
{
   if (d == NULL || vlog_kind(d) != V_VAR_DECL || !vlog_has_ident(d))
      return false;
   const char *s = istr(vlog_ident(d));
   if (strncmp(s, "$pca", 4) != 0 || s[4] < '0' || s[4] > '9')
      return false;
   for (const char *p = s + 4; *p != '\0'; p++) {
      if (*p < '0' || *p > '9')
         return false;
   }
   return true;
}

static bool cutpoint_decl_supported(vlog_node_t d)
{
   if (d == NULL)
      return false;
   const vlog_kind_t dk = vlog_kind(d);
   if (dk != V_NET_DECL && dk != V_VAR_DECL)
      return false;
   if (decl_is_user_nettype(d))
      return false;
   uint32_t w = 1, md = 0;
   int64_t mlo = 0;
   bool sg = false, ts = false, im = false, mu = true;
   return decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu) && !im;
}

static bool is_synth_sva_proc(vlog_node_t s)
{
   if (s == NULL || vlog_kind(s) != V_ALWAYS || !vlog_has_ident(s))
      return false;
   const char *p = istr(vlog_ident(s));
   if (p[0] != '$')
      return false;
   return strncmp(p, "$postponed_a", 12) == 0
      || strncmp(p, "$tick_sync", 10) == 0
      || strncmp(p, "$disable_watch", 14) == 0
      || (strncmp(p, "$smp", 4) == 0 && p[4] >= '0' && p[4] <= '9');
}

static bool is_readonly_observer_systask(ident_t id)
{
   static const char *const allowed[] = {
      "$display", "$displayb", "$displayo", "$displayh",
      "$write", "$writeb", "$writeo", "$writeh",
      "$strobe", "$strobeb", "$strobeo", "$strobeh",
      "$monitor", "$monitorb", "$monitoro", "$monitorh",
      "$monitoron", "$monitoroff",
      "$info", "$warning", "$error", "$fatal",
      "$finish", "$stop",
      "$fdisplay", "$fwrite", "$fstrobe", "$fmonitor",
      "$printtimescale", "$timeformat",
      "$asserton", "$assertoff", "$assertkill",
      "$assertpasson", "$assertpassoff",
      "$assertfailon", "$assertfailoff",
      "$assertnonvacuouson", "$assertvacuousoff",
   };
   const char *name = istr(id);
   for (unsigned i = 0; i < ARRAY_LEN(allowed); i++) {
      if (strcmp(name, allowed[i]) == 0)
         return true;
   }
   return false;
}

static bool is_readonly_observer_sysfunc(ident_t id)
{
   static const char *const forbidden[] = {
      "$value$plusargs", "$fscanf", "$sscanf", "$fgets", "$fread",
      "$fopen", "$fgetc", "$ungetc", "$ferror", "$ftell", "$fseek",
      "$rewind", "$feof", "$cast", "$random", "$urandom", "$urandom_range",
   };
   const char *name = istr(id);
   if (strncmp(name, "$dist_", 6) == 0)
      return false;
   for (unsigned i = 0; i < ARRAY_LEN(forbidden); i++) {
      if (strcmp(name, forbidden[i]) == 0)
         return false;
   }
   return true;
}

static bool is_readonly_observer_pkg_call(const blk_node_t *bn, vlog_node_t subr)
{
   if (subr == NULL)
      return false;
   if (vlog_kind(subr) != V_FUNC_DECL && vlog_kind(subr) != V_TASK_DECL)
      return false;
   if (bn->decl_set != NULL && hset_contains(bn->decl_set, subr))
      return false;
   if (!vlog_has_ident(subr))
      return false;
   const char *name = istr(vlog_ident(subr));
   return strcmp(name, "uvm_report_error") == 0
      || strcmp(name, "uvm_report_warning") == 0
      || strcmp(name, "uvm_report_info") == 0
      || strcmp(name, "uvm_report_fatal") == 0
      || strcmp(name, "uvm_report") == 0;
}

typedef struct {
   build_index_t  *idx;
   blk_node_t     *bn;
   hset_t         *locals;
   hset_t         *seen_funcs;
   A(obs_ref_t)    refs;
   A(obs_ref_t)    wr_refs;
   A(obs_ref_t)    cut_assign_refs;
   A(vlog_node_t)  funcs;
   bool            in_func;
   bool            allow_delay;
   bool            allow_cutpoint;
   bool            allow_cut_assign_lhs;
   bool            saw_cutpoint;
   bool            ok;
} obs_check_ctx_t;

static bool obs_owner_in_same_module(const blk_node_t *bn,
                                     const blk_node_t *owner)
{
   for (const blk_node_t *cur = bn; cur != NULL; cur = cur->parent) {
      if (cur == owner)
         return true;
      if (!cur->is_gen)
         break;
   }
   return false;
}

static void obs_add_ref(obs_check_ctx_t *oc, blk_node_t *owner,
                        vlog_node_t decl)
{
   for (unsigned i = 0; i < oc->refs.count; i++) {
      if (oc->refs.items[i].owner == owner && oc->refs.items[i].decl == decl)
         return;
   }
   obs_ref_t r = { .owner = owner, .decl = decl };
   APUSH(oc->refs, r);
}

static void obs_add_wr_ref(obs_check_ctx_t *oc, blk_node_t *owner,
                           vlog_node_t decl, bool is_cut_assign)
{
   bool dup = false;
   for (unsigned i = 0; i < oc->wr_refs.count; i++) {
      if (oc->wr_refs.items[i].owner == owner
          && oc->wr_refs.items[i].decl == decl) {
         dup = true;
         break;
      }
   }
   if (!dup) {
      obs_ref_t r = { .owner = owner, .decl = decl };
      APUSH(oc->wr_refs, r);
   }
   if (is_cut_assign) {
      for (unsigned i = 0; i < oc->cut_assign_refs.count; i++) {
         if (oc->cut_assign_refs.items[i].owner == owner
             && oc->cut_assign_refs.items[i].decl == decl)
            return;
      }
      obs_ref_t r = { .owner = owner, .decl = decl };
      APUSH(oc->cut_assign_refs, r);
   }
}

static bool obs_check_node(obs_check_ctx_t *oc, vlog_node_t v, bool is_lhs)
{
   if (v == NULL || !oc->ok)
      return oc->ok;

   const vlog_kind_t k = vlog_kind(v);
   if (is_lhs) {
      switch (k) {
      case V_REF:
         if (!vlog_has_ref(v)) {
            oc->ok = false;
            return false;
         }
         {
            vlog_node_t d = canonical_decl(vlog_ref(v));
            if (hset_contains(oc->locals, d)
                || (vlog_kind(d) == V_VAR_DECL
                    && (vlog_flags(d) & VLOG_F_SVA_LOCAL)))
               return true;
            if (!oc->in_func
                && (is_synth_sva_decl(d)
                    || (oc->allow_cutpoint && is_pca_decl(d)))) {
               blk_node_t *owner = blk_find_decl_owner(oc->bn, d);
               if (owner != NULL && obs_owner_in_same_module(oc->bn, owner)) {
                  if (is_pca_decl(d))
                     oc->saw_cutpoint = true;
                  return true;
               }
            }
            if (!oc->in_func && oc->allow_cut_assign_lhs
                && cutpoint_decl_supported(d)
                && !(vlog_kind(d) == V_VAR_DECL && vlog_has_value(d))) {
               blk_node_t *owner = blk_find_decl_owner(oc->bn, d);
               if (owner != NULL && owner == oc->bn) {
                  obs_add_wr_ref(oc, owner, d, true);
                  obs_add_ref(oc, owner, d);
                  return true;
               }
            }
            oc->ok = false;
            return false;
         }
      case V_BIT_SELECT:
         if (!obs_check_node(oc, vlog_value(v), true))
            return false;
         for (unsigned i = 0; i < vlog_params(v); i++) {
            if (!obs_check_node(oc, vlog_param(v, i), false))
               return false;
         }
         return true;
      case V_PART_SELECT:
         return obs_check_node(oc, vlog_value(v), true)
            && obs_check_node(oc, vlog_left(v), false)
            && obs_check_node(oc, vlog_right(v), false);
      case V_MEMBER_REF:
         return vlog_has_value(v) && obs_check_node(oc, vlog_value(v), true);
      case V_CONCAT:
         for (unsigned i = 0; i < vlog_params(v); i++) {
            if (!obs_check_node(oc, vlog_param(v, i), true))
               return false;
         }
         return true;
      default:
         oc->ok = false;
         return false;
      }
   }

   switch (k) {
   case V_EMPTY:
   case V_NUMBER:
   case V_STRING:
   case V_REAL:
   case V_NULL:
   case V_DOLLAR:
   case V_TYPE_DECL:
   case V_ATTR_INST:
   case V_LOOP_JUMP:
      return true;

   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t raw = vlog_ref(v);
         vlog_node_t d = canonical_decl(raw);
         if (hset_contains(oc->locals, d) || hset_contains(oc->locals, raw)
             || (vlog_kind(d) == V_VAR_DECL
                 && (vlog_flags(d) & VLOG_F_SVA_LOCAL)))
            return true;
         const vlog_kind_t dk = vlog_kind(d);
         if (dk == V_NET_DECL || dk == V_VAR_DECL) {
            if (is_synth_sva_decl(d)
                || (oc->allow_cutpoint && is_pca_decl(d))) {
               blk_node_t *owner = blk_find_decl_owner(oc->bn, d);
               if (owner != NULL && obs_owner_in_same_module(oc->bn, owner)) {
                  if (is_pca_decl(d))
                     oc->saw_cutpoint = true;
                  return true;
               }
               oc->ok = false;
               return false;
            }
            blk_node_t *owner = blk_find_decl_owner(oc->bn, d);
            if (owner != NULL) {
               if (oc->in_func) {
                  // Local function touching module signal cannot be deferred
                  // cleanly across shared bodies
                  oc->ok = false;
                  return false;
               }
               obs_add_ref(oc, owner, d);
            }
         }
      }
      return true;

   case V_HIER_REF:
      if (oc->in_func) {
         oc->ok = false;
         return false;
      }
      {
         blk_node_t *target_bn = resolve_hier_target(oc->idx, oc->bn, v);
         vlog_node_t decl = find_target_decl(target_bn, v);
         if (target_bn != NULL && decl != NULL
             && (vlog_kind(decl) == V_NET_DECL || vlog_kind(decl) == V_VAR_DECL))
            obs_add_ref(oc, target_bn, decl);
      }
      return true;

   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_decls(v); i++) {
         vlog_node_t ld = vlog_decl(v, i);
         if (vlog_kind(ld) == V_VAR_DECL || vlog_kind(ld) == V_LOCAL_DECL) {
            hset_insert(oc->locals, ld);
            if (vlog_has_value(ld) && !obs_check_node(oc, vlog_value(ld), false))
               return false;
         }
      }
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         if (!obs_check_node(oc, vlog_stmt(v, i), false))
            return false;
      }
      return true;

   case V_IF:
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         if (vlog_has_value(c) && !obs_check_node(oc, vlog_value(c), false))
            return false;
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            if (!obs_check_node(oc, vlog_stmt(c, j), false))
               return false;
         }
      }
      return true;

   case V_CASE:
      if (!obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         vlog_node_t item = vlog_stmt(v, i);
         for (unsigned j = 0; j < vlog_params(item); j++) {
            if (!obs_check_node(oc, vlog_param(item, j), false))
               return false;
         }
         for (unsigned j = 0; j < vlog_stmts(item); j++) {
            if (!obs_check_node(oc, vlog_stmt(item, j), false))
               return false;
         }
      }
      return true;

   case V_FOR_LOOP:
      if (vlog_has_left(v)) {
         vlog_node_t fi = vlog_left(v);
         for (unsigned i = 0; i < vlog_decls(fi); i++) {
            vlog_node_t ld = vlog_decl(fi, i);
            hset_insert(oc->locals, ld);
            if (vlog_has_value(ld) && !obs_check_node(oc, vlog_value(ld), false))
               return false;
         }
         for (unsigned i = 0; i < vlog_stmts(fi); i++) {
            if (!obs_check_node(oc, vlog_stmt(fi, i), false))
               return false;
         }
      }
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      if (vlog_has_right(v)) {
         vlog_node_t fs = vlog_right(v);
         for (unsigned i = 0; i < vlog_stmts(fs); i++) {
            if (!obs_check_node(oc, vlog_stmt(fs, i), false))
               return false;
         }
      }
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         if (!obs_check_node(oc, vlog_stmt(v, i), false))
            return false;
      }
      return true;

   case V_REPEAT:
   case V_WHILE:
   case V_DO_WHILE:
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         if (!obs_check_node(oc, vlog_stmt(v, i), false))
            return false;
      }
      return true;

   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
      if (k != V_OP_ASSIGN && vlog_has_delay(v)) {
         if (!oc->allow_cutpoint || !oc->allow_delay) {
            oc->ok = false;
            return false;
         }
         oc->saw_cutpoint = true;
         if (!obs_check_node(oc, vlog_delay(v), false))
            return false;
      }
      return obs_check_node(oc, vlog_target(v), true)
         && obs_check_node(oc, vlog_value(v), false);

   case V_FORCE:
   case V_RELEASE:
      if (!oc->allow_cutpoint || oc->in_func || !vlog_has_target(v)) {
         oc->ok = false;
         return false;
      }
      {
         vlog_node_t tgt = vlog_target(v);
         if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt)) {
            oc->ok = false;
            return false;
         }
         vlog_node_t d = canonical_decl(vlog_ref(tgt));
         blk_node_t *owner = blk_find_decl_owner(oc->bn, d);
         if (owner == NULL || !obs_owner_in_same_module(oc->bn, owner)
             || !cutpoint_decl_supported(d)) {
            oc->ok = false;
            return false;
         }
         obs_add_wr_ref(oc, owner, d, false);
         obs_add_ref(oc, owner, d);
         oc->saw_cutpoint = true;
      }
      if (k == V_FORCE && vlog_has_value(v)
          && !obs_check_node(oc, vlog_value(v), false))
         return false;
      return true;

   case V_PREFIX:
   case V_POSTFIX:
      return obs_check_node(oc, vlog_target(v), true);

   case V_RETURN:
      return !vlog_has_value(v) || obs_check_node(oc, vlog_value(v), false);

   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         if (vlog_has_value(c) && !obs_check_node(oc, vlog_value(c), false))
            return false;
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            if (!obs_check_node(oc, vlog_stmt(c, j), false))
               return false;
         }
      }
      return true;

   case V_PROP_SPEC:
      if (vlog_has_target(v) && !obs_check_node(oc, vlog_target(v), false))
         return false;
      if (vlog_has_left(v) && !obs_check_node(oc, vlog_left(v), false))
         return false;
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      return true;

   case V_SVA_OP:
      if (vlog_has_left(v) && !obs_check_node(oc, vlog_left(v), false))
         return false;
      if (vlog_has_right(v) && !obs_check_node(oc, vlog_right(v), false))
         return false;
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_EVENT_CONTROL:
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_EVENT:
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      if (vlog_has_left(v) && !obs_check_node(oc, vlog_left(v), false))
         return false;
      return true;

   case V_DELAY_CONTROL:
      if (!oc->allow_delay) {
         oc->ok = false;
         return false;
      }
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_TIMING:
      if (!oc->allow_delay || vlog_kind(vlog_value(v)) != V_DELAY_CONTROL) {
         oc->ok = false;
         return false;
      }
      if (!obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         if (!obs_check_node(oc, vlog_stmt(v, i), false))
            return false;
      }
      return true;

   case V_VOID_CALL:
      return vlog_has_value(v) && obs_check_node(oc, vlog_value(v), false);

   case V_USER_TCALL:
      if (!vlog_has_ref(v) || !is_readonly_observer_pkg_call(oc->bn, vlog_ref(v))) {
         oc->ok = false;
         return false;
      }
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_SYS_TCALL:
      if (!is_readonly_observer_systask(vlog_ident(v))) {
         oc->ok = false;
         return false;
      }
      if (oc->allow_delay) {
         const char *sn = istr(vlog_ident(v));
         if (strcmp(sn, "$finish") == 0 || strcmp(sn, "$stop") == 0) {
            oc->ok = false;
            return false;
         }
      }
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_SYS_FCALL:
      if (!is_readonly_observer_sysfunc(vlog_ident(v))) {
         oc->ok = false;
         return false;
      }
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_USER_FCALL:
      if (!vlog_has_ref(v)) {
         oc->ok = false;
         return false;
      }
      {
         vlog_node_t f = vlog_ref(v);
         if (is_readonly_observer_pkg_call(oc->bn, f)) {
            for (unsigned i = 0; i < vlog_params(v); i++) {
               if (!obs_check_node(oc, vlog_param(v, i), false))
                  return false;
            }
            return true;
         }
         if (vlog_kind(f) != V_FUNC_DECL || (vlog_flags(f) & VLOG_F_DPI)) {
            oc->ok = false;
            return false;
         }
         for (unsigned i = 0; i < vlog_params(v); i++) {
            if (!obs_check_node(oc, vlog_param(v, i), false))
               return false;
         }
         if (!hset_contains(oc->seen_funcs, f)) {
            hset_insert(oc->seen_funcs, f);
            const bool is_local = (blk_find_decl_owner(oc->bn, f) != NULL);
            const bool saved_in_func = oc->in_func;
            oc->in_func = true;
            hset_insert(oc->locals, f);
            for (unsigned i = 0; i < vlog_ports(f); i++) {
               vlog_node_t p = vlog_port(f, i);
               hset_insert(oc->locals, p);
               if (vlog_has_ref(p))
                  hset_insert(oc->locals, vlog_ref(p));
            }
            for (unsigned i = 0; i < vlog_decls(f); i++) {
               vlog_node_t ld = vlog_decl(f, i);
               hset_insert(oc->locals, ld);
               if ((vlog_kind(ld) == V_VAR_DECL || vlog_kind(ld) == V_LOCAL_DECL)
                   && vlog_has_value(ld)
                   && !obs_check_node(oc, vlog_value(ld), false)) {
                  oc->in_func = saved_in_func;
                  return false;
               }
            }
            for (unsigned i = 0; i < vlog_stmts(f); i++) {
               if (!obs_check_node(oc, vlog_stmt(f, i), false)) {
                  oc->in_func = saved_in_func;
                  return false;
               }
            }
            oc->in_func = saved_in_func;
            if (is_local)
               APUSH(oc->funcs, f);
         }
      }
      return true;

   case V_BINARY:
      return obs_check_node(oc, vlog_left(v), false)
         && obs_check_node(oc, vlog_right(v), false);

   case V_UNARY:
   case V_CAST:
   case V_MEMBER_REF:
      return !vlog_has_value(v) || obs_check_node(oc, vlog_value(v), false);

   case V_COND_EXPR:
      return obs_check_node(oc, vlog_value(v), false)
         && obs_check_node(oc, vlog_left(v), false)
         && obs_check_node(oc, vlog_right(v), false);

   case V_BIT_SELECT:
      if (!obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_PART_SELECT:
      return obs_check_node(oc, vlog_value(v), false)
         && obs_check_node(oc, vlog_left(v), false)
         && obs_check_node(oc, vlog_right(v), false);

   case V_CONCAT:
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_PATTERN_EXPR:
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_PATTERN_ITEM:
      return !vlog_has_right(v) || obs_check_node(oc, vlog_right(v), false);

   case V_INSIDE:
      if (vlog_has_value(v) && !obs_check_node(oc, vlog_value(v), false))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!obs_check_node(oc, vlog_param(v, i), false))
            return false;
      }
      return true;

   case V_INSIDE_RANGE:
      return (!vlog_has_left(v) || obs_check_node(oc, vlog_left(v), false))
         && (!vlog_has_right(v) || obs_check_node(oc, vlog_right(v), false));

   default:
      oc->ok = false;
      return false;
   }
}

static bool stmt_is_coexisting_observer(build_index_t *idx, blk_node_t *bn,
                                        vlog_node_t s)
{
   const vlog_kind_t sk = vlog_kind(s);
   obs_check_ctx_t oc = {
      .idx         = idx,
      .bn          = bn,
      .locals      = hset_new(16),
      .seen_funcs  = hset_new(8),
      .refs        = AINIT,
      .funcs       = AINIT,
      .allow_delay = (sk == V_INITIAL && bn->parent != NULL),
      .ok          = true,
   };
   if (sk == V_ALWAYS) {
      const unsigned nst = vlog_stmts(s);
      if (nst == 1 && vlog_kind(vlog_stmt(s, 0)) == V_TIMING) {
         vlog_node_t t = vlog_stmt(s, 0);
         if (!vlog_has_value(t) || vlog_kind(vlog_value(t)) != V_EVENT_CONTROL)
            oc.ok = false;
         else {
            obs_check_node(&oc, vlog_value(t), false);
            for (unsigned i = 0; i < vlog_stmts(t) && oc.ok; i++)
               obs_check_node(&oc, vlog_stmt(t, i), false);
         }
      }
      else if (vlog_subkind(s) == V_ALWAYS_COMB
               || vlog_subkind(s) == V_ALWAYS_LATCH) {
         for (unsigned i = 0; i < nst && oc.ok; i++)
            obs_check_node(&oc, vlog_stmt(s, i), false);
      }
      else if ((vlog_subkind(s) == V_ALWAYS_COMB_DONE
                || vlog_subkind(s) == V_ALWAYS_LATCH_DONE)
               && nst == 1 && vlog_kind(vlog_stmt(s, 0)) == V_SEQ_BLOCK) {
         vlog_node_t sb = vlog_stmt(s, 0);
         for (unsigned i = 0; i < vlog_decls(sb) && oc.ok; i++) {
            vlog_node_t ld = vlog_decl(sb, i);
            if (vlog_kind(ld) == V_VAR_DECL || vlog_kind(ld) == V_LOCAL_DECL) {
               hset_insert(oc.locals, ld);
               if (vlog_has_value(ld))
                  obs_check_node(&oc, vlog_value(ld), false);
            }
         }
         const unsigned sbn = vlog_stmts(sb);
         for (unsigned i = 0; i < sbn && oc.ok; i++) {
            vlog_node_t st = vlog_stmt(sb, i);
            if (i + 1 == sbn && vlog_kind(st) == V_TIMING
                && vlog_stmts(st) == 0 && vlog_has_value(st)
                && vlog_kind(vlog_value(st)) == V_EVENT_CONTROL)
               obs_check_node(&oc, vlog_value(st), false);
            else
               obs_check_node(&oc, st, false);
         }
      }
      else
         oc.ok = false;
   }
   else if (sk == V_INITIAL || sk == V_FINAL) {
      for (unsigned i = 0; i < vlog_stmts(s) && oc.ok; i++)
         obs_check_node(&oc, vlog_stmt(s, i), false);
   }
   else
      oc.ok = false;

   const bool ok = oc.ok;
   if (ok) {
      for (unsigned i = 0; i < oc.refs.count; i++)
         APUSH(bn->obs_refs, oc.refs.items[i]);
      for (unsigned i = 0; i < oc.funcs.count; i++) {
         bool dup = false;
         for (unsigned j = 0; j < bn->obs_funcs.count; j++) {
            if (bn->obs_funcs.items[j] == oc.funcs.items[i]) {
               dup = true;
               break;
            }
         }
         if (!dup)
            APUSH(bn->obs_funcs, oc.funcs.items[i]);
      }
      APUSH(bn->obs_stmts, s);
      if (bn->obs_stmt_set == NULL)
         bn->obs_stmt_set = hset_new(8);
      hset_insert(bn->obs_stmt_set, s);
   }

   ACLEAR(oc.refs);
   ACLEAR(oc.wr_refs);
   ACLEAR(oc.cut_assign_refs);
   ACLEAR(oc.funcs);
   hset_free(oc.locals);
   hset_free(oc.seen_funcs);
   return ok;
}

static bool stmt_is_cutpoint(build_index_t *idx, blk_node_t *bn, vlog_node_t s)
{
   const vlog_kind_t sk = vlog_kind(s);
   obs_check_ctx_t oc = {
      .idx                  = idx,
      .bn                   = bn,
      .locals               = hset_new(16),
      .seen_funcs           = hset_new(8),
      .refs                 = AINIT,
      .wr_refs              = AINIT,
      .cut_assign_refs      = AINIT,
      .funcs                = AINIT,
      .allow_delay          = true,
      .allow_cutpoint       = true,
      .allow_cut_assign_lhs = false,
      .saw_cutpoint         = false,
      .ok                   = true,
   };

   if (sk == V_ASSIGN) {
      if (!vlog_has_delay(s) || !vlog_has_target(s) || !vlog_has_value(s)) {
         oc.ok = false;
      }
      else {
         vlog_node_t tgt = vlog_target(s);
         if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt)) {
            oc.ok = false;
         }
         else {
            vlog_node_t d = canonical_decl(vlog_ref(tgt));
            blk_node_t *owner = blk_find_decl_owner(bn, d);
            if (owner == NULL || owner != bn || !cutpoint_decl_supported(d)
                || (vlog_kind(d) == V_VAR_DECL && vlog_has_value(d))) {
               oc.ok = false;
            }
            else {
               obs_add_wr_ref(&oc, owner, d, true);
               obs_add_ref(&oc, owner, d);
               oc.saw_cutpoint = true;
               if (vlog_has_delay(s))
                  obs_check_node(&oc, vlog_delay(s), false);
               obs_check_node(&oc, vlog_value(s), false);
            }
         }
      }
   }
   else if (sk == V_ALWAYS) {
      const unsigned nst = vlog_stmts(s);
      vlog_node_t top = nst > 0 ? vlog_stmt(s, 0) : NULL;
      vlog_node_t timing = top;
      if (nst == 1 && top != NULL && vlog_kind(top) == V_SEQ_BLOCK
          && vlog_stmts(top) > 0) {
         for (unsigned i = 0; i < vlog_decls(top) && oc.ok; i++) {
            vlog_node_t ld = vlog_decl(top, i);
            if (vlog_kind(ld) == V_VAR_DECL || vlog_kind(ld) == V_LOCAL_DECL) {
               hset_insert(oc.locals, ld);
               if (vlog_has_value(ld))
                  obs_check_node(&oc, vlog_value(ld), false);
            }
         }
         timing = vlog_stmt(top, 0);
      }
      if (nst == 1 && timing != NULL && vlog_kind(timing) == V_TIMING) {
         if (!vlog_has_value(timing))
            oc.ok = false;
         else {
            const vlog_kind_t ck = vlog_kind(vlog_value(timing));
            if (ck == V_DELAY_CONTROL) {
               oc.saw_cutpoint = true;
               oc.allow_cut_assign_lhs = true;
               obs_check_node(&oc, vlog_value(timing), false);
            }
            else if (ck == V_EVENT_CONTROL) {
               obs_check_node(&oc, vlog_value(timing), false);
               // If the body contains any intra-assignment delay, allow
               // module-var LHS targets (disjointness verified below).
               for (unsigned i = 0; i < vlog_stmts(timing) && oc.ok; i++)
                  obs_check_node(&oc, vlog_stmt(timing, i), false);
               if (!oc.ok) {
                  // Retry allowing cut-assign LHS only if a delay appears
                  oc.ok = true;
                  oc.saw_cutpoint = false;
                  oc.allow_cut_assign_lhs = true;
                  oc.refs.count = 0;
                  oc.wr_refs.count = 0;
                  oc.cut_assign_refs.count = 0;
                  oc.funcs.count = 0;
                  obs_check_node(&oc, vlog_value(timing), false);
                  for (unsigned i = 0; i < vlog_stmts(timing) && oc.ok; i++)
                     obs_check_node(&oc, vlog_stmt(timing, i), false);
                  if (oc.cut_assign_refs.count > 0 && !oc.saw_cutpoint)
                     oc.ok = false;
               }
               goto finish_always_timing;
            }
            else
               oc.ok = false;
            for (unsigned i = 0; i < vlog_stmts(timing) && oc.ok; i++)
               obs_check_node(&oc, vlog_stmt(timing, i), false);
         }
finish_always_timing:;
      }
      else if (vlog_subkind(s) == V_ALWAYS_COMB
               || vlog_subkind(s) == V_ALWAYS_LATCH) {
         for (unsigned i = 0; i < nst && oc.ok; i++)
            obs_check_node(&oc, vlog_stmt(s, i), false);
      }
      else if ((vlog_subkind(s) == V_ALWAYS_COMB_DONE
                || vlog_subkind(s) == V_ALWAYS_LATCH_DONE)
               && nst == 1 && top != NULL && vlog_kind(top) == V_SEQ_BLOCK) {
         for (unsigned i = 0; i < vlog_decls(top) && oc.ok; i++) {
            vlog_node_t ld = vlog_decl(top, i);
            if (vlog_kind(ld) == V_VAR_DECL || vlog_kind(ld) == V_LOCAL_DECL) {
               hset_insert(oc.locals, ld);
               if (vlog_has_value(ld))
                  obs_check_node(&oc, vlog_value(ld), false);
            }
         }
         const unsigned sbn = vlog_stmts(top);
         for (unsigned i = 0; i < sbn && oc.ok; i++) {
            vlog_node_t st = vlog_stmt(top, i);
            if (i + 1 == sbn && vlog_kind(st) == V_TIMING
                && vlog_stmts(st) == 0 && vlog_has_value(st)
                && vlog_kind(vlog_value(st)) == V_EVENT_CONTROL)
               obs_check_node(&oc, vlog_value(st), false);
            else
               obs_check_node(&oc, st, false);
         }
      }
      else
         oc.ok = false;
   }
   else if (sk == V_INITIAL && bn->parent != NULL) {
      for (unsigned i = 0; i < vlog_stmts(s) && oc.ok; i++)
         obs_check_node(&oc, vlog_stmt(s, i), false);
   }
   else
      oc.ok = false;

   const bool ok = oc.ok && oc.saw_cutpoint;
   if (ok) {
      for (unsigned i = 0; i < oc.refs.count; i++)
         APUSH(bn->obs_refs, oc.refs.items[i]);
      for (unsigned i = 0; i < oc.wr_refs.count; i++)
         APUSH(bn->obs_wr_refs, oc.wr_refs.items[i]);
      for (unsigned i = 0; i < oc.cut_assign_refs.count; i++) {
         const obs_ref_t wr = oc.cut_assign_refs.items[i];
         if (wr.owner->cut_assign_decls == NULL)
            wr.owner->cut_assign_decls = hset_new(8);
         hset_insert(wr.owner->cut_assign_decls, wr.decl);
      }
      for (unsigned i = 0; i < oc.funcs.count; i++) {
         bool dup = false;
         for (unsigned j = 0; j < bn->obs_funcs.count; j++) {
            if (bn->obs_funcs.items[j] == oc.funcs.items[i]) {
               dup = true;
               break;
            }
         }
         if (!dup)
            APUSH(bn->obs_funcs, oc.funcs.items[i]);
      }
      APUSH(bn->obs_stmts, s);
      if (bn->obs_stmt_set == NULL)
         bn->obs_stmt_set = hset_new(8);
      hset_insert(bn->obs_stmt_set, s);
   }

   ACLEAR(oc.refs);
   ACLEAR(oc.wr_refs);
   ACLEAR(oc.cut_assign_refs);
   ACLEAR(oc.funcs);
   hset_free(oc.locals);
   hset_free(oc.seen_funcs);
   return ok;
}

static const char *check_rtl_stmt(build_index_t *idx, blk_node_t *bn,
                                  vlog_node_t s, void *proc_id,
                                  hset_t *locals, bool in_func);

static const char *check_rtl_expr(build_index_t *idx, blk_node_t *bn,
                                  vlog_node_t e, hset_t *locals)
{
   if (e == NULL)
      return NULL;

   const vlog_kind_t k = vlog_kind(e);
   switch (k) {
   case V_NUMBER:
   case V_STRING:
   case V_EMPTY:
      return NULL;

   case V_REF:
      if (vlog_has_ref(e)) {
         vlog_node_t d = vlog_ref(e);
         if (is_synth_sva_decl(canonical_decl(d)))
            return "sva helper ref";
         if (is_pca_decl(canonical_decl(d)))
            return "pca helper ref";
         if (vlog_kind(d) == V_PARAM_DECL || vlog_kind(d) == V_LOCALPARAM) {
            if (vlog_ranges(d) > 0)
               return "unpacked param";
            if (vlog_has_type(d) && !type_is_supported_packed(vlog_type(d)))
               return "unpacked param";
         }
      }
      return NULL;

   case V_HIER_REF:
      return NULL;   // Already validated in scan_all_hrefs

   case V_REAL:
   case V_NULL:
   case V_CLASS_NEW:
   case V_DYNAMIC_NEW:
   case V_METHOD_CALL:
   case V_STD_RANDOMIZE:
   case V_THIS:
   case V_DOLLAR:
      return "non-rtl expr";

   case V_UNARY:
   case V_CAST:
   case V_MEMBER_REF:
      return vlog_has_value(e) ? check_rtl_expr(idx, bn, vlog_value(e), locals)
                               : NULL;

   case V_BINARY:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_left(e), locals);
         if (r != NULL)
            return r;
         return check_rtl_expr(idx, bn, vlog_right(e), locals);
      }

   case V_COND_EXPR:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_value(e), locals);
         if (r == NULL)
            r = check_rtl_expr(idx, bn, vlog_left(e), locals);
         if (r == NULL)
            r = check_rtl_expr(idx, bn, vlog_right(e), locals);
         return r;
      }

   case V_BIT_SELECT:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_value(e), locals);
         for (unsigned i = 0; i < vlog_params(e) && r == NULL; i++)
            r = check_rtl_expr(idx, bn, vlog_param(e, i), locals);
         return r;
      }

   case V_PART_SELECT:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_value(e), locals);
         if (r == NULL)
            r = check_rtl_expr(idx, bn, vlog_left(e), locals);
         if (r == NULL)
            r = check_rtl_expr(idx, bn, vlog_right(e), locals);
         return r;
      }

   case V_CONCAT:
      {
         const char *r = vlog_has_value(e)
            ? check_rtl_expr(idx, bn, vlog_value(e), locals) : NULL;
         for (unsigned i = 0; i < vlog_params(e) && r == NULL; i++)
            r = check_rtl_expr(idx, bn, vlog_param(e, i), locals);
         return r;
      }

   case V_INSIDE:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_value(e), locals);
         for (unsigned i = 0; i < vlog_params(e) && r == NULL; i++) {
            vlog_node_t p = vlog_param(e, i);
            if (vlog_kind(p) == V_INSIDE_RANGE) {
               r = check_rtl_expr(idx, bn, vlog_left(p), locals);
               if (r == NULL)
                  r = check_rtl_expr(idx, bn, vlog_right(p), locals);
            }
            else
               r = check_rtl_expr(idx, bn, p, locals);
         }
         return r;
      }

   case V_SYS_FCALL:
      switch (vlog_subkind(e)) {
      case V_SYSTF_SIGNED:
      case V_SYSTF_UNSIGNED:
      case V_SYSTF_CLOG2:
      case V_SYSTF_BITS:
         for (unsigned i = 0; i < vlog_params(e); i++) {
            const char *r = check_rtl_expr(idx, bn, vlog_param(e, i), locals);
            if (r != NULL)
               return r;
         }
         return NULL;
      default:
         {
            int64_t dummy = 0;
            if (eval_const_array_query(bn, e, &dummy))
               return NULL;
         }
         return "sys fcall";
      }

   case V_USER_FCALL:
      if (!vlog_has_ref(e) || vlog_kind(vlog_ref(e)) != V_FUNC_DECL)
         return "unsupported fcall";
      {
         vlog_node_t fn = vlog_ref(e);
         if (vlog_has_type(fn) && !type_is_supported_packed(vlog_type(fn)))
            return "unsupported fcall return";
         for (unsigned i = 0; i < vlog_ports(fn); i++) {
            vlog_node_t fp = vlog_port(fn, i);
            if (vlog_ranges(fp) > 0)
               return "unpacked fcall port";
            if (vlog_has_type(fp) && !type_is_supported_packed(vlog_type(fp)))
               return "unsupported fcall port";
         }
         for (unsigned i = 0; i < vlog_decls(fn); i++) {
            vlog_node_t fd = vlog_decl(fn, i);
            if (vlog_kind(fd) == V_VAR_DECL || vlog_kind(fd) == V_LOCAL_DECL) {
               if (vlog_ranges(fd) > 0)
                  return "unpacked fcall local";
               if (vlog_has_type(fd) && !type_is_supported_packed(vlog_type(fd)))
                  return "unsupported fcall local";
            }
         }
      }
      for (unsigned i = 0; i < vlog_params(e); i++) {
         const char *r = check_rtl_expr(idx, bn, vlog_param(e, i), locals);
         if (r != NULL)
            return r;
      }
      return NULL;

   case V_PREFIX:
   case V_POSTFIX:
      return check_rtl_expr(idx, bn, vlog_target(e), locals);

   case V_PATTERN_EXPR:
      {
         if (!vlog_has_type(e))
            return "assign pattern";
         vlog_node_t pt = unwrap_typedef(vlog_type(e));
         if (!type_is_supported_packed(pt))
            return "assign pattern";
         if (vlog_kind(pt) == V_UNION_DECL && (vlog_flags(pt) & VLOG_F_TAGGED))
            return "assign pattern";
         if (vlog_kind(pt) == V_DATA_TYPE && vlog_ranges(pt) == 0)
            return "assign pattern";
         for (unsigned i = 0; i < vlog_params(e); i++) {
            vlog_node_t item = vlog_param(e, i);
            if (vlog_kind(item) != V_PATTERN_ITEM)
               return "assign pattern";
            if (vlog_subkind(item) == 2) {
               int64_t reps = 0;
               if (!vlog_has_left(item) || !vlog_has_right(item)
                   || !blk_eval_const_int(bn, vlog_left(item), &reps)
                   || reps < 0 || reps > 4096)
                  return "assign pattern";
               vlog_node_t list = vlog_right(item);
               for (unsigned k = 0; k < vlog_params(list); k++) {
                  vlog_node_t sub = vlog_param(list, k);
                  if (vlog_kind(sub) != V_PATTERN_ITEM || !vlog_has_right(sub))
                     return "assign pattern";
                  const char *r = check_rtl_expr(idx, bn, vlog_right(sub),
                                                 locals);
                  if (r != NULL)
                     return r;
               }
            }
            else {
               if (!vlog_has_right(item))
                  return "assign pattern";
               if (vlog_has_left(item) && vlog_kind(pt) == V_DATA_TYPE) {
                  int64_t ki = 0;
                  if (!blk_eval_const_int(bn, vlog_left(item), &ki))
                     return "assign pattern";
               }
               const char *r = check_rtl_expr(idx, bn, vlog_right(item), locals);
               if (r != NULL)
                  return r;
            }
         }
         return NULL;
      }

   default:
      return NULL;
   }
}

static const char *check_rtl_stmt(build_index_t *idx, blk_node_t *bn,
                                  vlog_node_t s, void *proc_id,
                                  hset_t *locals, bool in_func)
{
   if (s == NULL)
      return NULL;

   const vlog_kind_t k = vlog_kind(s);
   switch (k) {
   case V_EMPTY:
      return NULL;

   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_decls(s); i++) {
         vlog_node_t d = vlog_decl(s, i);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
            hset_insert(locals, d);
            if (vlog_has_value(d)) {
               const char *r = check_rtl_expr(idx, bn, vlog_value(d), locals);
               if (r != NULL)
                  return r;
            }
         }
      }
      for (unsigned i = 0; i < vlog_stmts(s); i++) {
         const char *r = check_rtl_stmt(idx, bn, vlog_stmt(s, i), proc_id,
                                        locals, in_func);
         if (r != NULL)
            return r;
      }
      return NULL;

   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
      {
         if (k != V_OP_ASSIGN && vlog_has_delay(s))
            return "intra-assign delay";
         const char *r = check_rtl_expr(idx, bn, vlog_value(s), locals);
         if (r != NULL)
            return r;
         r = check_rtl_expr(idx, bn, vlog_target(s), locals);
         if (r != NULL)
            return r;
         if (!in_func)
            record_lhs_drivers(idx, bn, vlog_target(s), proc_id, locals);
         return NULL;
      }

   case V_PREFIX:
   case V_POSTFIX:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_target(s), locals);
         if (r != NULL)
            return r;
         if (!in_func)
            record_lhs_drivers(idx, bn, vlog_target(s), proc_id, locals);
         return NULL;
      }

   case V_IF:
      for (unsigned i = 0; i < vlog_conds(s); i++) {
         vlog_node_t c = vlog_cond(s, i);
         if (vlog_has_value(c)) {
            const char *r = check_rtl_expr(idx, bn, vlog_value(c), locals);
            if (r != NULL)
               return r;
         }
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            const char *r = check_rtl_stmt(idx, bn, vlog_stmt(c, j), proc_id,
                                           locals, in_func);
            if (r != NULL)
               return r;
         }
      }
      return NULL;

   case V_CASE:
      {
         const char *r = check_rtl_expr(idx, bn, vlog_value(s), locals);
         if (r != NULL)
            return r;
         for (unsigned i = 0; i < vlog_stmts(s); i++) {
            vlog_node_t item = vlog_stmt(s, i);
            for (unsigned j = 0; j < vlog_params(item); j++) {
               r = check_rtl_expr(idx, bn, vlog_param(item, j), locals);
               if (r != NULL)
                  return r;
            }
            for (unsigned j = 0; j < vlog_stmts(item); j++) {
               r = check_rtl_stmt(idx, bn, vlog_stmt(item, j), proc_id,
                                  locals, in_func);
               if (r != NULL)
                  return r;
            }
         }
         return NULL;
      }

   case V_FOR_LOOP:
      if (vlog_has_left(s)) {
         vlog_node_t init = vlog_left(s);
         for (unsigned i = 0; i < vlog_decls(init); i++)
            hset_insert(locals, vlog_decl(init, i));
         for (unsigned i = 0; i < vlog_stmts(init); i++) {
            vlog_node_t ist = vlog_stmt(init, i);
            // Module-level scratch loop variable (e.g. `integer i; for (i=0;...)`)
            if (vlog_kind(ist) == V_BASSIGN && vlog_kind(vlog_target(ist)) == V_REF
                && vlog_has_ref(vlog_target(ist))) {
               vlog_node_t ld = vlog_ref(vlog_target(ist));
               if (vlog_kind(ld) == V_VAR_DECL && vlog_ranges(ld) == 0)
                  hset_insert(locals, ld);
            }
            const char *r = check_rtl_stmt(idx, bn, ist, proc_id,
                                           locals, in_func);
            if (r != NULL)
               return r;
         }
      }
      if (vlog_has_value(s)) {
         const char *r = check_rtl_expr(idx, bn, vlog_value(s), locals);
         if (r != NULL)
            return r;
      }
      if (vlog_has_right(s)) {
         vlog_node_t step = vlog_right(s);
         for (unsigned i = 0; i < vlog_stmts(step); i++) {
            const char *r = check_rtl_stmt(idx, bn, vlog_stmt(step, i), proc_id,
                                           locals, in_func);
            if (r != NULL)
               return r;
         }
      }
      for (unsigned i = 0; i < vlog_stmts(s); i++) {
         const char *r = check_rtl_stmt(idx, bn, vlog_stmt(s, i), proc_id,
                                        locals, in_func);
         if (r != NULL)
            return r;
      }
      return NULL;

   case V_REPEAT:
      if (vlog_has_value(s)) {
         const char *r = check_rtl_expr(idx, bn, vlog_value(s), locals);
         if (r != NULL)
            return r;
      }
      for (unsigned i = 0; i < vlog_stmts(s); i++) {
         const char *r = check_rtl_stmt(idx, bn, vlog_stmt(s, i), proc_id,
                                        locals, in_func);
         if (r != NULL)
            return r;
      }
      return NULL;

   case V_RETURN:
      return vlog_has_value(s) ? check_rtl_expr(idx, bn, vlog_value(s), locals)
                               : NULL;

   case V_DELAY_CONTROL:
   case V_TIMING:
      return "delay/timing inside always";
   case V_SYS_TCALL:
      return "system task";
   case V_USER_TCALL:
   case V_VOID_CALL:
      return "task call";
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
   case V_EXPECT:
      return "assertion/cover";
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
      return "force/release";
   case V_WAIT:
   case V_FOREVER:
   case V_WHILE:
   case V_DO_WHILE:
   case V_FORK:
   case V_EVENT_TRIGGER:
   case V_DISABLE:
      return "non-rtl control stmt";
   default:
      return "unsupported stmt";
   }
}

static const char *check_always_stmt(build_index_t *idx, blk_node_t *bn,
                                     vlog_node_t s)
{
   const vlog_always_kind_t ak = vlog_subkind(s);
   hset_t *locals = hset_new(16);
   const char *err = NULL;

   if (ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE
       || ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE) {
      if (vlog_stmts(s) == 0) {
         hset_free(locals);
         return NULL;
      }
      vlog_node_t top = vlog_stmt(s, 0);
      if (vlog_kind(top) == V_SEQ_BLOCK) {
         for (unsigned i = 0; i < vlog_decls(top); i++)
            hset_insert(locals, vlog_decl(top, i));
         const unsigned ns = vlog_stmts(top);
         for (unsigned i = 0; i < ns && err == NULL; i++) {
            vlog_node_t st = vlog_stmt(top, i);
            if (i == ns - 1 && vlog_kind(st) == V_TIMING && vlog_stmts(st) == 0)
               break;
            err = check_rtl_stmt(idx, bn, st, s, locals, false);
         }
      }
      else {
         for (unsigned i = 0; i < vlog_stmts(s) && err == NULL; i++)
            err = check_rtl_stmt(idx, bn, vlog_stmt(s, i), s, locals, false);
      }
      hset_free(locals);
      if (err == NULL
          && (ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE))
         bn->has_seq = true;
      return err;
   }

   if (vlog_stmts(s) == 0) {
      hset_free(locals);
      return "empty always";
   }

   vlog_node_t top = vlog_stmt(s, 0);
   vlog_node_t timing = top;
   vlog_node_t blk = NULL;
   if (vlog_stmts(s) == 1 && vlog_kind(top) == V_SEQ_BLOCK
       && vlog_stmts(top) > 0) {
      blk = top;
      for (unsigned i = 0; i < vlog_decls(blk); i++)
         hset_insert(locals, vlog_decl(blk, i));
      timing = vlog_stmt(blk, 0);
   }

   if (vlog_kind(timing) != V_TIMING) {
      hset_free(locals);
      return "always without timing";
   }

   vlog_node_t ctrl = vlog_value(timing);
   if (vlog_kind(ctrl) == V_DELAY_CONTROL) {
      hset_free(locals);
      return "always delay";
   }
   if (vlog_kind(ctrl) != V_EVENT_CONTROL) {
      hset_free(locals);
      return "non-event timing";
   }

   const unsigned np = vlog_params(ctrl);
   if (np == 0) {
      hset_free(locals);
      return "empty sensitivity";
   }

   bool all_level = true, all_edge = true;
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t ev = vlog_param(ctrl, i);
      if (vlog_kind(ev) != V_EVENT || vlog_has_left(ev)) {
         all_level = all_edge = false;
         break;
      }
      const v_event_kind_t ek = vlog_subkind(ev);
      if (ek != V_EVENT_LEVEL)
         all_level = false;
      if (ek != V_EVENT_POSEDGE && ek != V_EVENT_NEGEDGE)
         all_edge = false;
   }

   if (!all_level && (!all_edge || np > 2)) {
      hset_free(locals);
      return "non-rtl sensitivity";
   }

   for (unsigned i = 0; i < vlog_stmts(timing) && err == NULL; i++)
      err = check_rtl_stmt(idx, bn, vlog_stmt(timing, i), s, locals, false);
   if (blk != NULL) {
      for (unsigned i = 1; i < vlog_stmts(blk) && err == NULL; i++)
         err = check_rtl_stmt(idx, bn, vlog_stmt(blk, i), s, locals, false);
   }

   hset_free(locals);
   if (err == NULL && all_edge)
      bn->has_seq = true;
   return err;
}

static bool is_implicit_net_pull_gate(vlog_node_t s)
{
   if (vlog_kind(s) != V_GATE_INST || vlog_has_delay(s) || !vlog_has_target(s))
      return false;
   const vlog_gate_kind_t gk = vlog_subkind(s);
   if (gk != V_GATE_PULLDOWN && gk != V_GATE_PULLUP)
      return false;
   if (vlog_params(s) != 1 || vlog_kind(vlog_param(s, 0)) != V_STRENGTH)
      return false;
   vlog_node_t tgt = vlog_target(s);
   if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
      return false;
   vlog_node_t d = canonical_decl(vlog_ref(tgt));
   if (d == NULL || vlog_kind(d) != V_NET_DECL)
      return false;
   const vlog_net_kind_t nk = vlog_subkind(d);
   return (gk == V_GATE_PULLDOWN && (nk == V_NET_TRI0 || nk == V_NET_SUPPLY0))
      || (gk == V_GATE_PULLUP && (nk == V_NET_TRI1 || nk == V_NET_SUPPLY1));
}

// The template of an array of gate instances (IEEE 1800-2017 28.3.5) is
// not a driver: vlog_trans added one gate per element beside it
static bool is_gate_array_template(vlog_node_t s)
{
   return vlog_kind(s) == V_GATE_INST && vlog_gate_dimension(s) != NULL;
}

static bool gate_inst_supported(vlog_node_t s)
{
   if (vlog_has_delay(s) || !vlog_has_target(s))
      return false;

   unsigned ninputs = 0;
   for (unsigned i = 0; i < vlog_params(s); i++) {
      vlog_node_t p = vlog_param(s, i);
      if (vlog_kind(p) == V_STRENGTH) {
         if (vlog_subkind(p) != ST_STRONG)
            return false;
         continue;
      }
      if (vlog_kind(p) == V_DIMENSION)
         return false;
      ninputs++;
   }

   switch (vlog_subkind(s)) {
   case V_GATE_AND:
   case V_GATE_NAND:
   case V_GATE_OR:
   case V_GATE_NOR:
   case V_GATE_XOR:
   case V_GATE_XNOR:
      return ninputs >= 1;
   case V_GATE_NOT:
   case V_GATE_BUF:
      return ninputs == 1;
   default:
      return false;
   }
}

// A combinational primitive table (IEEE 1800-2017 29.3) becomes a chain of
// first-match selects over the inputs, exactly the value that
// vlog_udp_svsim_value computes: the first entry whose columns match the
// inputs with case equality gives the output, x when none does.

// A specify block is no part of the simulation when nothing in it can act:
// elaboration sets the VLOG_F_PATH_ and SDF flags (checked by the caller)
// for the module paths with a delay or an annotation, and drops the timing
// checks with a zero limit that no SDF file raises, --no-specify and
// --no-timing-checks (see vlog_trans_instance_body)
static bool specify_is_inert(const blk_node_t *bn, vlog_node_t spec)
{
   if (opt_get_int(OPT_NO_SPECIFY) || opt_get_int(OPT_NO_TIMING_CHECKS))
      return true;

   if (vlog_flags(bn->body) & VLOG_F_SDF_TCHECK)
      return false;

   const unsigned n = vlog_stmts(spec);
   for (unsigned i = 0; i < n; i++) {
      vlog_node_t st = vlog_stmt(spec, i);
      if (vlog_kind(st) == V_TCHECK && !vlog_tcheck_inert(st))
         return false;
   }

   return true;
}

static const char *check_udp_table(const blk_node_t *bn, vlog_node_t table)
{
   vlog_node_t body = bn->body;
   if (vlog_subkind(table) == V_UDP_SEQ) {
      // The tables svsim runs natively: no delay, a constant initial value,
      // at most one edge column per row
      if (vlog_stmts(body) != 1 || !vlog_udp_svsim_ok(body))
         return "sequential udp";
      return NULL;
   }
   if (vlog_subkind(table) != V_UDP_COMB)
      return "udp kind";

   if (vlog_stmts(body) != 1)
      return "udp body";
   if (vlog_stmts(table) > 0)
      return "udp delay";

   const int nports = vlog_ports(body);
   if (nports < 2)
      return "udp ports";

   for (int i = 0; i < nports; i++) {
      vlog_node_t pd = vlog_ref(vlog_port(body, i));
      if (vlog_kind(pd) != V_PORT_DECL
          || vlog_subkind(pd) != (i == 0 ? V_PORT_OUTPUT : V_PORT_INPUT))
         return "udp port kind";
   }

   const int nentries = vlog_params(table);
   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      if (vlog_kind(entry) != V_UDP_ENTRY || vlog_params(entry) != nports)
         return "udp entry";
      for (int j = 0; j < nports; j++) {
         vlog_node_t sym = vlog_param(entry, j);
         if (vlog_kind(sym) != V_UDP_LEVEL)
            return "udp edge";
         switch (vlog_ival(sym)) {
         case '0': case '1': case 'x': case 'X':
            break;
         case '?': case 'b': case 'B':
            if (j == nports - 1)
               return "udp output symbol";
            break;
         default:
            return "udp symbol";
         }
      }
   }

   return NULL;
}

static vlog_node_t find_block_port_for_decl(const blk_node_t *bn,
                                            vlog_node_t decl)
{
   if (bn == NULL || bn->body == NULL || vlog_kind(bn->body) != V_INST_BODY
       || decl == NULL)
      return NULL;
   const unsigned ndecls = vlog_decls(bn->body);
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(bn->body, i);
      if (vlog_kind(d) != V_PORT_DECL)
         continue;
      if (d == decl || canonical_decl(d) == decl)
         return d;
   }
   return NULL;
}

static bool lhs_refs_decl(vlog_node_t lhs, vlog_node_t decl)
{
   if (lhs == NULL || decl == NULL)
      return false;

   switch (vlog_kind(lhs)) {
   case V_REF:
      return vlog_has_ref(lhs) && canonical_decl(vlog_ref(lhs)) == decl;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return lhs_refs_decl(vlog_value(lhs), decl);
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         if (lhs_refs_decl(vlog_param(lhs, i), decl))
            return true;
      }
      return false;
   default:
      return false;
   }
}

static bool blk_input_port_driven(const blk_node_t *bn, vlog_node_t decl,
                                  int depth)
{
   if (bn == NULL || decl == NULL || bn->body == NULL
       || vlog_kind(bn->body) != V_INST_BODY)
      return false;
   if (depth >= 16)
      return true;

   const unsigned nstmts = vlog_stmts(bn->body);
   for (unsigned i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(bn->body, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
         if (lhs_refs_decl(vlog_target(s), decl))
            return true;
         break;
      case V_GATE_INST:
         if (vlog_has_target(s) && lhs_refs_decl(vlog_target(s), decl))
            return true;
         if (vlog_params(s) > 0) {
            switch (vlog_subkind(s)) {
            case V_GATE_ALIAS:
            case V_GATE_TRAN:
            case V_GATE_TRANIF0:
            case V_GATE_TRANIF1:
            case V_GATE_RTRAN:
            case V_GATE_RTRANIF0:
            case V_GATE_RTRANIF1:
               if (lhs_refs_decl(vlog_param(s, 0), decl))
                  return true;
               break;
            default:
               break;
            }
         }
         break;
      default:
         break;
      }
   }

   for (unsigned ci = 0; ci < bn->children.count; ci++) {
      const blk_node_t *ch = bn->children.items[ci];
      if (ch->is_gen) {
         if (blk_input_port_driven(ch, decl, depth + 1))
            return true;
         continue;
      }
      const unsigned bdecls = tree_decls(ch->block);
      for (unsigned j = 0; j < bdecls; j++) {
         tree_t td = tree_decl(ch->block, j);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
             || !vlog_has_value(pm))
            continue;
         if (!lhs_refs_decl(vlog_value(pm), decl))
            continue;
         vlog_node_t formal = vlog_ref(pm);
         if (vlog_subkind(formal) != V_PORT_INPUT
             || blk_input_port_driven(ch, canonical_decl(formal), depth + 1))
            return true;
      }
   }

   return false;
}

static int g_fuse_depth = 0;

static void tag_sv_nets(core_region_t *r, unsigned from_idx)
{
   for (unsigned i = from_idx; i < r->nets.count; i++)
      r->nets.items[i].flags |= CORE_NET_SV_SIG;
}

static void svcore_invalidate_active_maps(core_design_t *d)
{
   if (d == NULL)
      return;
   if (d->root_map != NULL)   { hash_free(d->root_map);   d->root_map = NULL; }
   if (d->shell_map != NULL)  { hash_free(d->shell_map);  d->shell_map = NULL; }
   if (d->cutout_map != NULL) { hash_free(d->cutout_map); d->cutout_map = NULL; }
   if (d->obs_map != NULL)    { hash_free(d->obs_map);    d->obs_map = NULL; }
   ACLEAR(d->cutout_entries);
   ACLEAR(d->obs_entries);
}

void svcore_remove_absorbed_regions(core_design_t *d, hset_t *absorbed_blocks)
{
   if (d == NULL || absorbed_blocks == NULL)
      return;
   unsigned dst = 0;
   bool removed = false;
   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      if (r != NULL && r->root_block != NULL
          && ((r->flags & CORE_REG_SV_ROOT) != 0
              || !(r->flags & CORE_REG_VHDL))
          && hset_contains(absorbed_blocks, r->root_block)) {
         core_region_free(r);
         removed = true;
         continue;
      }
      if (r != NULL)
         r->id = (int32_t)dst;
      d->regions.items[dst++] = r;
   }
   d->regions.count = dst;
   if (removed)
      svcore_invalidate_active_maps(d);
}

bool svcore_region_has_sv_root(const core_region_t *r)
{
   return r != NULL && (r->flags & CORE_REG_SV_ROOT) != 0;
}

bool svcore_body_in_mixed_fused(vlog_node_t body)
{
   if (body == NULL || current_design == NULL)
      return false;
   for (unsigned i = 0; i < current_design->regions.count; i++) {
      const core_region_t *r = current_design->regions.items[i];
      if (!svcore_region_is_active(r)
          || !(r->flags & CORE_REG_MIXED_FUSED))
         continue;
      for (unsigned j = 0; j < r->blocks.count; j++) {
         tree_t blk = r->blocks.items[j];
         if (blk != NULL && block_body(blk) == body)
            return true;
      }
   }
   return false;
}

static bool sv_decl_in_block_body(tree_t blk, vlog_node_t bd)
{
   if (blk == NULL || bd == NULL)
      return false;
   vlog_node_t body = block_body(blk);
   if (body == NULL || vlog_kind(body) != V_INST_BODY)
      return false;
   const unsigned ndecls = vlog_decls(body);
   for (unsigned i = 0; i < ndecls; i++)
      if (vlog_decl(body, i) == bd)
         return true;
   return false;
}

static void svcore_append_sv_state_binds(core_region_t *r,
                                         unsigned prev_ffs,
                                         unsigned prev_mems,
                                         unsigned prev_latches)
{
   if (r->latches.count > prev_latches)
      r->vhdl_fusion_unpromotable = true;

   hset_t *seen_ff_nids = hset_new(MAX(16u, (r->ffs.count - prev_ffs) * 2u));
   hset_t *seen_mem_idxs = hset_new(MAX(8u, (r->memories.count - prev_mems) * 2u));
   for (unsigned i = 0; i < r->vhdl_state_binds.count; i++) {
      const core_vhdl_state_bind_t *esb = &(r->vhdl_state_binds.items[i]);
      if (!(esb->flags & CORE_VS_SV_LOGIC))
         continue;
      if (esb->kind == CORE_VHDL_STATE_FF && esb->net_id >= 0)
         hset_insert(seen_ff_nids, (void *)(intptr_t)(core_net_find(r, esb->net_id) + 1));
      else if (esb->kind == CORE_VHDL_STATE_MEM && esb->mem_idx >= 0)
         hset_insert(seen_mem_idxs, (void *)(intptr_t)(esb->mem_idx + 1));
   }

   for (unsigned i = prev_ffs; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      const int32_t cnid = core_net_find(r, ff->net_id);
      const core_net_t *net = &(r->nets.items[cnid]);
      if (!(net->flags & CORE_NET_SV_SIG))
         continue;
      if (hset_contains(seen_ff_nids, (void *)(intptr_t)(cnid + 1)))
         continue;
      hset_insert(seen_ff_nids, (void *)(intptr_t)(cnid + 1));

      vlog_node_t bd = net->decl;
      if (bd != NULL && vlog_kind(bd) == V_PORT_DECL && vlog_has_ref(bd))
         bd = vlog_ref(bd);
      if (bd == NULL || net->block == NULL
          || (net->flags & CORE_NET_DIRECT_SLICE)
          || (vlog_kind(bd) != V_VAR_DECL && vlog_kind(bd) != V_NET_DECL)
          || vlog_is_fixed_unpacked(bd)
          || !sv_decl_in_block_body(net->block, bd)) {
         r->vhdl_fusion_unpromotable = true;
         continue;
      }

      core_vhdl_state_bind_t sb = {
         .kind       = CORE_VHDL_STATE_FF,
         .vlog_decl  = bd,
         .vlog_block = net->block,
         .width      = net->width,
         .nwords     = core_nwords(net->width),
         .flags      = CORE_VS_SV_LOGIC
                       | (net->is_two_state ? CORE_VS_TWO_STATE : 0),
         .net_id     = cnid,
         .mem_idx    = -1,
      };
      APUSH(r->vhdl_state_binds, sb);
   }
   hset_free(seen_ff_nids);

   for (unsigned mi = prev_mems; mi < r->memories.count; mi++) {
      const int32_t cnid = core_net_find(r, r->memories.items[mi]);
      const core_net_t *net = &(r->nets.items[cnid]);
      if (!(net->flags & CORE_NET_SV_SIG))
         continue;
      if (hset_contains(seen_mem_idxs, (void *)(intptr_t)(mi + 1)))
         continue;
      hset_insert(seen_mem_idxs, (void *)(intptr_t)(mi + 1));
      vlog_node_t bd = net->decl;
      if (bd != NULL && vlog_kind(bd) == V_PORT_DECL && vlog_has_ref(bd))
         bd = vlog_ref(bd);
      if (bd == NULL || net->block == NULL
          || net->width == 0 || net->mem_depth == 0
          || (vlog_kind(bd) != V_VAR_DECL && vlog_kind(bd) != V_NET_DECL)
          || !sv_decl_in_block_body(net->block, bd)) {
         r->vhdl_fusion_unpromotable = true;
         continue;
      }
      core_vhdl_state_bind_t sb = {
         .kind        = CORE_VHDL_STATE_MEM,
         .vlog_decl   = bd,
         .vlog_block  = net->block,
         .width       = net->width,
         .nwords      = core_nwords(net->width),
         .flags       = CORE_VS_MEM | CORE_VS_SV_LOGIC
                        | (net->is_two_state ? CORE_VS_TWO_STATE : 0)
                        | (!net->mem_up ? CORE_VS_MEM_DOWN : 0),
         .net_id      = -1,
         .mem_idx     = (int32_t)mi,
         .elem_stride = net->width,
         .depth       = net->mem_depth,
      };
      APUSH(r->vhdl_state_binds, sb);
   }
   hset_free(seen_mem_idxs);
}

static bool vhdl_shim_can_fuse(build_index_t *idx, blk_node_t *bn,
                               blk_node_t *ch)
{
   if (g_fuse_depth >= 16)
      return false;
   if (ch == NULL || ch->is_gen || ch->body == NULL
       || vlog_kind(ch->body) != V_INST_BODY)
      return false;
   tree_t b_vhdl = find_vhdl_shim_entity(ch->block);
   if (b_vhdl == NULL || !vhdl_core_is_enabled(NULL))
      return false;
   if (core_block_excluded(ch->norm_path))
      return false;

   const vlog_flags_t cflags = vlog_flags(ch->body);
   if (cflags & (VLOG_F_INTERFACE | VLOG_F_PATH_COMB | VLOG_F_PATH_ALL
                 | VLOG_F_SDF_PATH | VLOG_F_SDF_TCHECK))
      return false;

   const unsigned n_shim_ports = (unsigned)tree_ports(ch->block);
   if (n_shim_ports != (unsigned)vlog_ports(ch->body))
      return false;

   const unsigned bdecls = tree_decls(ch->block);
   for (unsigned j = 0; j < bdecls; j++) {
      tree_t td = tree_decl(ch->block, j);
      if (tree_kind(td) != T_VERILOG)
         continue;
      vlog_node_t pm = tree_vlog(td);
      if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm))
         continue;
      vlog_node_t formal = vlog_ref(pm);
      if (vlog_kind(formal) != V_PORT_DECL || vlog_ranges(formal) > 0
          || (vlog_has_ref(formal)
              && (vlog_ranges(vlog_ref(formal)) > 0
                  || (vlog_kind(vlog_ref(formal)) == V_VAR_DECL
                      && (vlog_flags(vlog_ref(formal))
                          & (VLOG_F_USERNET | VLOG_F_STRUCT_NET))))))
         return false;

      const unsigned pk = vlog_subkind(formal);
      if (pk != V_PORT_INPUT && pk != V_PORT_OUTPUT)
         return false;

      uint32_t fw = 1, fmd = 0;
      int64_t fmlo = 0;
      bool fsg = false, fts = false, fim = false, fmu = true;
      if (!decl_type_info(formal, &fw, &fsg, &fts, &fim, &fmd, &fmlo, &fmu)
          || fim)
         return false;

      if (!vlog_has_value(pm))
         continue;
      vlog_node_t actual = vlog_value(pm);
      if (pk == V_PORT_INPUT && blk_input_port_driven(ch, canonical_decl(formal), 0))
         return false;
      if (check_rtl_expr(idx, bn, actual, NULL) != NULL)
         return false;
   }

   g_fuse_depth++;
   const bool ok = vhdl_core_can_fuse_into_sv(b_vhdl);
   g_fuse_depth--;
   return ok;
}

static bool child_can_cutout(build_index_t *idx, blk_node_t *bn,
                             blk_node_t *ch, bool *uses_inout_out)
{
   if (uses_inout_out != NULL)
      *uses_inout_out = false;
   if (ch == NULL || ch->is_gen || ch->body == NULL
       || vlog_kind(ch->body) != V_INST_BODY)
      return false;

   const bool is_vhdl_shim = (find_vhdl_shim_entity(ch->block) != NULL);
   if (tree_ports(ch->block) > 0 && !is_vhdl_shim)
      return false;

   const vlog_flags_t cflags = vlog_flags(ch->body);
   if (cflags & (VLOG_F_INTERFACE | VLOG_F_PATH_COMB | VLOG_F_PATH_ALL
                 | VLOG_F_SDF_PATH | VLOG_F_SDF_TCHECK))
      return false;

   const unsigned bdecls = tree_decls(ch->block);
   for (unsigned j = 0; j < bdecls; j++) {
      tree_t td = tree_decl(ch->block, j);
      if (tree_kind(td) != T_VERILOG)
         continue;
      vlog_node_t pm = tree_vlog(td);
      if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm))
         continue;
      vlog_node_t formal = vlog_ref(pm);
      if (vlog_kind(formal) != V_PORT_DECL || vlog_ranges(formal) > 0
          || (vlog_has_ref(formal)
              && (vlog_ranges(vlog_ref(formal)) > 0
                  || (vlog_kind(vlog_ref(formal)) == V_VAR_DECL
                      && (vlog_flags(vlog_ref(formal))
                          & (VLOG_F_USERNET | VLOG_F_STRUCT_NET))))))
         return false;

      uint32_t fw = 1, fmd = 0;
      int64_t fmlo = 0;
      bool fsg = false, fts = false, fim = false, fmu = true;
      if (!decl_type_info(formal, &fw, &fsg, &fts, &fim, &fmd, &fmlo, &fmu)
          || fim)
         return false;

      if (!vlog_has_value(pm))
         continue;
      vlog_node_t actual = vlog_value(pm);
      const unsigned pk = vlog_subkind(formal);
      if (pk == V_PORT_INPUT) {
         if (blk_input_port_driven(ch, canonical_decl(formal), 0))
            return false;
         if (check_rtl_expr(idx, bn, actual, NULL) != NULL)
            return false;
      }
      else if (pk == V_PORT_OUTPUT) {
         if (check_rtl_expr(idx, bn, actual, NULL) != NULL)
            return false;
      }
      else if (pk == V_PORT_INOUT) {
         if (is_vhdl_shim)
            return false;
         blk_node_t *owner = NULL;
         vlog_node_t decl = NULL;
         uint64_t lo64 = 0, hi64 = 0;
         bool exact = false;
         if (!target_static_range(bn, actual, &owner, &decl, NULL,
                                  &lo64, &hi64, false, &exact)
             || !exact || owner != bn)
            return false;
         vlog_node_t rp = find_block_port_for_decl(bn, decl);
         if (rp == NULL
             || (vlog_subkind(rp) != V_PORT_INPUT
                 && vlog_subkind(rp) != V_PORT_OUTPUT))
            return false;
         if (hi64 - lo64 + 1 != fw)
            return false;
         if (uses_inout_out != NULL)
            *uses_inout_out = true;
      }
      else
         return false;
   }
   return true;
}

static void record_udp_driver(build_index_t *idx, blk_node_t *bn,
                              vlog_node_t table)
{
   vlog_node_t d = canonical_decl(vlog_ref(vlog_port(bn->body, 0)));
   if (vlog_kind(d) == V_NET_DECL || vlog_kind(d) == V_VAR_DECL)
      record_driver(idx, bn, d, 0, 0, bn, table);
}

static void check_block_local_eligibility(build_index_t *idx, blk_node_t *bn)
{
   if (!bn->eligible)
      return;

   if (bn->body == NULL) {
      blk_disqualify(bn, "non-verilog block");
      return;
   }
   if (vlog_kind(bn->body) != V_INST_BODY) {
      blk_disqualify(bn, "primitive/udp");
      return;
   }
   if (find_vhdl_shim_entity(bn->block) != NULL) {
      blk_disqualify(bn, "mixed vhdl shim");
      return;
   }
   if (bn->parent != NULL && bn->parent->body == NULL
       && tree_ports(bn->block) > 0) {
      const unsigned np = vlog_ports(bn->body);
      for (unsigned i = 0; i < np; i++) {
         vlog_node_t pref = vlog_port(bn->body, i);
         vlog_node_t pd = vlog_kind(pref) == V_REF ? vlog_ref(pref) : pref;
         if (vlog_kind(pd) != V_PORT_DECL) {
            blk_disqualify(bn, "mixed vhdl shim");
            return;
         }
         const unsigned pk = vlog_subkind(pd);
         if (pk != V_PORT_INPUT && pk != V_PORT_OUTPUT) {
            blk_disqualify(bn, "mixed vhdl shim");
            return;
         }
         uint32_t pw = 1, pmd = 0;
         int64_t pmlo = 0;
         bool psg = false, pts = false, pim = false, pmu = true;
         if (!decl_type_info(pd, &pw, &psg, &pts, &pim, &pmd, &pmlo, &pmu)
             || pim) {
            blk_disqualify(bn, "mixed vhdl shim");
            return;
         }
      }
      bn->must_be_root = !idx->allow_fused_vlog_root;
   }
   else if (tree_ports(bn->block) > 0
            && !(idx->allow_fused_vlog_root && bn->parent == NULL)) {
      blk_disqualify(bn, "mixed vhdl shim");
      return;
   }
   else if (bn->parent != NULL && bn->parent->body == NULL
            && !idx->allow_fused_vlog_root) {
      blk_disqualify(bn, "mixed vhdl shim");
      return;
   }
   if (core_block_excluded(bn->norm_path)) {
      blk_disqualify(bn, "excluded");
      return;
   }

   const vlog_flags_t bflags = vlog_flags(bn->body);
   if (bflags & VLOG_F_INTERFACE) {
      blk_disqualify(bn, "interface");
      return;
   }
   if (bflags & VLOG_F_BLACKBOX) {
      blk_disqualify(bn, "blackbox");
      return;
   }
   if (bflags & VLOG_F_CHECKER) {
      blk_disqualify(bn, "checker");
      return;
   }
   if (bflags & (VLOG_F_PATH_COMB | VLOG_F_PATH_ALL
                 | VLOG_F_SDF_PATH | VLOG_F_SDF_TCHECK)) {
      blk_disqualify(bn, "specify/sdf");
      return;
   }

   // Check declarations
   const unsigned ndecls = vlog_decls(bn->body);
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(bn->body, i);
      switch (vlog_kind(d)) {
      case V_PORT_DECL:
         if (vlog_subkind(d) == V_PORT_INOUT || vlog_subkind(d) == V_PORT_REF) {
            blk_disqualify(bn, "inout/ref port");
            return;
         }
         if (decl_is_user_nettype(d)) {
            blk_disqualify(bn, "user/struct net");
            return;
         }
         if (vlog_ranges(d) > 0
             || (vlog_has_ref(d) && vlog_ranges(vlog_ref(d)) > 0)) {
            blk_disqualify(bn, "unpacked port");
            return;
         }
         break;

      case V_NET_DECL:
         {
            if (decl_is_user_nettype(d)) {
               blk_disqualify(bn, "user/struct net");
               return;
            }
            const vlog_net_kind_t nk = vlog_subkind(d);
            if (nk != V_NET_NONE && nk != V_NET_WIRE && nk != V_NET_UWIRE
                && nk != V_NET_SUPPLY0 && nk != V_NET_SUPPLY1
                && nk != V_NET_TRI0 && nk != V_NET_TRI1) {
               blk_disqualify(bn, "tri/resolved net");
               return;
            }
            if (vlog_has_delay(d)) {
               blk_disqualify(bn, "net delay");
               return;
            }
            uint32_t w, md;
            int64_t mlo;
            bool sg, ts, im, mu;
            if (!decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu)
                || (im && md > 512)) {
               blk_disqualify(bn, "unsupported net type");
               return;
            }
            if (vlog_has_value(d)) {
               if (im) {
                  blk_disqualify(bn, "unpacked net init");
                  return;
               }
               const char *err = check_rtl_expr(idx, bn, vlog_value(d), NULL);
               if (err != NULL) {
                  blk_disqualify(bn, err);
                  return;
               }
               record_driver(idx, bn, d, 0, w > 0 ? w - 1 : 0, bn, d);
               bn->proc_assign_count++;
            }
            else if (nk == V_NET_SUPPLY0 || nk == V_NET_SUPPLY1) {
               record_driver(idx, bn, d, 0, w > 0 ? w - 1 : 0, bn, d);
            }
         }
         break;

      case V_VAR_DECL:
         if (is_synth_sva_decl(d) || is_pca_decl(d)) {
            if (vlog_has_value(d)) {
               obs_check_ctx_t oc = {
                  .idx        = idx,
                  .bn         = bn,
                  .locals     = hset_new(8),
                  .seen_funcs = hset_new(4),
                  .refs       = AINIT,
                  .wr_refs    = AINIT,
                  .cut_assign_refs = AINIT,
                  .funcs      = AINIT,
                  .ok         = true,
               };
               obs_check_node(&oc, vlog_value(d), false);
               const bool ok = oc.ok;
               if (ok) {
                  for (unsigned k = 0; k < oc.refs.count; k++)
                     APUSH(bn->obs_refs, oc.refs.items[k]);
               }
               ACLEAR(oc.refs);
               ACLEAR(oc.wr_refs);
               ACLEAR(oc.cut_assign_refs);
               ACLEAR(oc.funcs);
               hset_free(oc.locals);
               hset_free(oc.seen_funcs);
               if (!ok) {
                  blk_disqualify(bn, "unsupported sva var init");
                  return;
               }
            }
            APUSH(bn->obs_sva_decls, d);
            break;
         }
         {
            if (decl_is_user_nettype(d)) {
               blk_disqualify(bn, "user/struct net");
               return;
            }
            uint32_t w, md;
            int64_t mlo;
            bool sg, ts, im, mu;
            if (!decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu)) {
               blk_disqualify(bn, "unsupported var type");
               return;
            }
            if (vlog_has_value(d)) {
               vlog_node_t iv = vlog_value(d);
               int64_t tmp;
               if (vlog_kind(iv) != V_NUMBER
                   && !blk_eval_const_int(bn, iv, &tmp)) {
                  blk_disqualify(bn, "non-const var init");
                  return;
               }
            }
         }
         break;

      case V_LOCALPARAM:
      case V_PARAM_DECL:
      case V_GENVAR_DECL:
      case V_TYPE_DECL:
      case V_ENUM_DECL:
      case V_FUNC_DECL:
      case V_IMPORT_DECL:
      case V_SPECPARAM:
      case V_ATTR_INST:
      case V_SVA_DECL:
         break;

      case V_CLASS_DECL:
      case V_DPI_EXPORT:
      case V_IFACE_PORT:
      case V_MODPORT:
         blk_disqualify(bn, "non-rtl decl");
         return;

      case V_TASK_DECL:
         // Unused tasks in RTL packages/headers don't hurt unless called
         break;

      default:
         blk_disqualify(bn, "unsupported decl");
         return;
      }
   }

   // Record output port connections of child instances as drivers in bn
   for (unsigned ci = 0; ci < bn->children.count; ci++) {
      blk_node_t *ch = bn->children.items[ci];
      if (ch->is_gen)
         continue;
      const unsigned bdecls = tree_decls(ch->block);
      for (unsigned j = 0; j < bdecls; j++) {
         tree_t td = tree_decl(ch->block, j);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
             || !vlog_has_value(pm))
            continue;
         vlog_node_t formal = vlog_ref(pm);
         const char *err = check_rtl_expr(idx, bn, vlog_value(pm), NULL);
         if (err != NULL) {
            blk_disqualify(bn, err);
            return;
         }
         if (vlog_subkind(formal) == V_PORT_OUTPUT)
            record_lhs_drivers(idx, bn, vlog_value(pm), pm, NULL);
         else if (vlog_subkind(formal) == V_PORT_INOUT) {
            blk_node_t *owner = NULL;
            vlog_node_t decl = NULL;
            uint64_t lo64 = 0, hi64 = 0;
            bool exact = false;
            vlog_node_t rp = NULL;
            if (target_static_range(bn, vlog_value(pm), &owner, &decl, NULL,
                                    &lo64, &hi64, false, &exact)
                && exact && owner == bn)
               rp = find_block_port_for_decl(bn, decl);
            if (rp != NULL
                && (vlog_subkind(rp) == V_PORT_INPUT
                    || vlog_subkind(rp) == V_PORT_OUTPUT)) {
               if (bn->inout_passthru_ports == NULL)
                  bn->inout_passthru_ports = hset_new(8);
               hset_insert(bn->inout_passthru_ports, rp);
               bn->must_be_root = true;
            }
            else {
               blk_disqualify(bn, "inout/ref port map");
               return;
            }
         }
         else if (vlog_subkind(formal) != V_PORT_INPUT) {
            blk_disqualify(bn, "inout/ref port map");
            return;
         }
      }
   }

   // Check statements
   const unsigned nstmts = vlog_stmts(bn->body);
   for (unsigned i = 0; i < nstmts && bn->eligible; i++) {
      vlog_node_t s = vlog_stmt(bn->body, i);
      switch (vlog_kind(s)) {
      case V_INST_LIST:
      case V_GEN_BLOCK:
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_DEFPARAM:
      case V_EMPTY:
      case V_ATTR_INST:
         break;

      case V_ASSIGN:
         {
            if (vlog_has_delay(s)) {
               if (!stmt_is_cutpoint(idx, bn, s)) {
                  blk_disqualify(bn, "assign delay");
                  return;
               }
               break;
            }
            for (unsigned i = 0; i < vlog_params(s); i++) {
               vlog_node_t p = vlog_param(s, i);
               if (vlog_kind(p) == V_STRENGTH && vlog_subkind(p) != ST_STRONG) {
                  blk_disqualify(bn, "assign strength");
                  return;
               }
            }
            const char *err = check_rtl_expr(idx, bn, vlog_value(s), NULL);
            if (err == NULL)
               err = check_rtl_expr(idx, bn, vlog_target(s), NULL);
            if (err != NULL) {
               blk_disqualify(bn, err);
               return;
            }
            record_lhs_drivers(idx, bn, vlog_target(s), s, NULL);
            bn->proc_assign_count++;
         }
         break;

      case V_GATE_INST:
         if (is_implicit_net_pull_gate(s) || is_gate_array_template(s))
            break;
         if (!gate_inst_supported(s)) {
            blk_disqualify(bn, "unsupported gate");
            return;
         }
         record_lhs_drivers(idx, bn, vlog_target(s), s, NULL);
         bn->proc_assign_count++;
         break;

      case V_ALWAYS:
         if (is_synth_sva_proc(s)) {
            if (!stmt_is_coexisting_observer(idx, bn, s)) {
               blk_disqualify(bn, "sva helper");
               return;
            }
            break;
         }
         {
            const char *err = check_always_stmt(idx, bn, s);
            if (err != NULL) {
               if (stmt_is_coexisting_observer(idx, bn, s)
                   || stmt_is_cutpoint(idx, bn, s))
                  break;
               blk_disqualify(bn, err);
               return;
            }
            bn->proc_assign_count++;
         }
         break;

      case V_INITIAL:
         if (is_scope_init_initial(s, NULL))
            break;
         {
            hset_t *locals = hset_new(8);
            bool ok = true;
            for (unsigned j = 0; j < vlog_stmts(s) && ok; j++)
               ok = initial_is_pure_const(bn, vlog_stmt(s, j), locals);
            hset_free(locals);
            if (!ok) {
               if (stmt_is_coexisting_observer(idx, bn, s)
                   || stmt_is_cutpoint(idx, bn, s))
                  break;
               blk_disqualify(bn, "initial block");
               return;
            }
         }
         break;

      case V_FINAL:
         if (stmt_is_coexisting_observer(idx, bn, s))
            break;
         blk_disqualify(bn, "final block");
         return;
      case V_SPECIFY:
         if (!specify_is_inert(bn, s)) {
            blk_disqualify(bn, "specify/tcheck");
            return;
         }
         break;
      case V_TCHECK:
      case V_PATH:
         blk_disqualify(bn, "specify/tcheck");
         return;
      case V_UDP_TABLE:
         {
            const char *err = check_udp_table(bn, s);
            if (err != NULL) {
               blk_disqualify(bn, err);
               return;
            }
            record_udp_driver(idx, bn, s);
            if (vlog_subkind(s) == V_UDP_SEQ)
               bn->has_seq = true;
            bn->proc_assign_count++;
         }
         break;
      case V_ASSERT:
      case V_ASSUME:
      case V_COVER:
      case V_EXPECT:
         blk_disqualify(bn, "assertion/cover");
         return;
      default:
         blk_disqualify(bn, "unsupported top stmt");
         return;
      }
   }

   // An input port driven inside the block needs net resolution with its
   // external driver
   if (bn->eligible && (bn->drv_map != NULL || bn->cut_assign_decls != NULL)) {
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(bn->body, i);
         if (vlog_kind(d) != V_PORT_DECL || vlog_subkind(d) != V_PORT_INPUT)
            continue;
         vlog_node_t cd = canonical_decl(d);
         if ((bn->drv_map != NULL && hash_get(bn->drv_map, cd) != NULL)
             || (bn->cut_assign_decls != NULL
                 && hset_contains(bn->cut_assign_decls, cd))) {
            blk_disqualify(bn, "driven input port");
            return;
         }
      }
   }

   // Verify cut-point continuous/delayed-assign targets have no core drivers
   if (bn->eligible && bn->cut_assign_decls != NULL && bn->drv_map != NULL) {
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t d = canonical_decl(vlog_decl(bn->body, i));
         if (d == NULL || !hset_contains(bn->cut_assign_decls, d))
            continue;
         drv_list_t *dl = hash_get(bn->drv_map, d);
         if (dl == NULL)
            continue;
         for (unsigned k = 0; k < dl->ranges.count; k++) {
            void *did = dl->ranges.items[k].driver_id;
            if (bn->obs_stmt_set == NULL
                || !hset_contains(bn->obs_stmt_set, did)) {
               blk_disqualify(bn, "cut point multi-driver");
               return;
            }
         }
      }
   }
}

static void compute_subtree_eligibility(build_index_t *idx, blk_node_t *bn)
{
   // If bn has any V_PORT_OUTPUT aliased directly to an inout cut-out child,
   // verify bn has no other drivers on that port (no multi-driver contention).
   if (bn->eligible && bn->inout_passthru_ports != NULL && bn->body != NULL
       && vlog_kind(bn->body) == V_INST_BODY) {
      const unsigned ndecls = vlog_decls(bn->body);
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(bn->body, i);
         if (vlog_kind(d) == V_PORT_DECL && vlog_subkind(d) == V_PORT_OUTPUT
             && hset_contains(bn->inout_passthru_ports, d)) {
            if (bn->drv_map != NULL
                && hash_get(bn->drv_map, canonical_decl(d)) != NULL) {
               blk_disqualify(bn, "inout/ref port map");
               break;
            }
         }
      }
   }

   bool sub_ok = bn->eligible;
   bool sub_seq = bn->has_seq;
   uint32_t total = bn->proc_assign_count;

   for (unsigned i = 0; i < bn->children.count; i++) {
      blk_node_t *ch = bn->children.items[i];
      compute_subtree_eligibility(idx, ch);
      if (ch->subtree_eligible && !ch->must_be_root) {
         total += ch->total_proc_assigns;
         sub_seq |= ch->subtree_has_seq;
         bn->has_fused_vhdl |= ch->has_fused_vhdl;
      }
      else if (bn->eligible && !ch->subtree_eligible) {
         if (vhdl_shim_can_fuse(idx, bn, ch)) {
            ch->is_vhdl_fused = true;
            bn->has_fused_vhdl = true;
            sub_seq = true;
         }
         else {
            bool uses_inout = false;
            if (child_can_cutout(idx, bn, ch, &uses_inout)) {
               if (uses_inout)
                  bn->must_be_root = true;
            }
            else {
               sub_ok = false;
               if (bn->disq_reason == NULL)
                  bn->disq_reason = ch->disq_reason ?: "child disqualified";
            }
         }
      }
      else {
         sub_ok = false;
         if (bn->disq_reason == NULL)
            bn->disq_reason = ch->disq_reason ?: "child disqualified";
      }
   }

   bn->subtree_eligible = sub_ok;
   bn->subtree_has_seq = sub_ok && sub_seq;
   bn->total_proc_assigns = total;
}

static void select_regions_walk(blk_node_t *bn, blk_list_t *region_roots);

static void mark_region_blocks(blk_node_t *bn, int32_t region_id,
                               blk_list_t *region_roots)
{
   bn->region_id = region_id;
   for (unsigned i = 0; i < bn->children.count; i++) {
      blk_node_t *ch = bn->children.items[i];
      if (ch->subtree_eligible && !ch->must_be_root)
         mark_region_blocks(ch, region_id, region_roots);
      else if (ch->is_vhdl_fused) {
         // Absorbed into parent region by vhdl_core_flatten_into_region;
         // do not emit separate regions for descendants inside this shim.
         continue;
      }
      else {
         // Cut-out child: stays outside this region; eligible grandchildren
         // inside the cut-out can still be considered for their own regions.
         for (unsigned j = 0; j < ch->children.count; j++)
            select_regions_walk(ch->children.items[j], region_roots);
      }
   }
}

static bool lhs_overlaps_other_driver(blk_node_t *bn, vlog_node_t lhs,
                                      void *driver_id)
{
   if (lhs == NULL)
      return false;
   if (vlog_kind(lhs) == V_CONCAT) {
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         if (lhs_overlaps_other_driver(bn, vlog_param(lhs, i), driver_id))
            return true;
      }
      return false;
   }

   blk_node_t *owner = NULL;
   vlog_node_t decl = NULL;
   uint64_t lo = 0, hi = 0;
   if (!target_static_range(bn, lhs, &owner, &decl, NULL, &lo, &hi, false, NULL))
      return false;
   if (owner->drv_map == NULL)
      return false;
   drv_list_t *dl = hash_get(owner->drv_map, decl);
   if (dl == NULL)
      return false;
   for (unsigned i = 0; i < dl->ranges.count; i++) {
      const drv_range_t *r = &(dl->ranges.items[i]);
      if (r->driver_id != driver_id && lo <= r->hi && r->lo <= hi)
         return true;
   }
   return false;
}

static void record_parent_boundary_drivers(build_index_t *idx, blk_node_t *p)
{
   if (p->body == NULL || vlog_kind(p->body) != V_INST_BODY)
      return;

   const unsigned ndecls = vlog_decls(p->body);
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(p->body, i);
      if (vlog_kind(d) == V_NET_DECL && vlog_has_value(d)) {
         uint32_t w = 1, md = 0;
         int64_t mlo = 0;
         bool sg = false, ts = false, im = false, mu = true;
         if (decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu) && !im)
            record_driver(idx, p, d, 0, w > 0 ? w - 1 : 0, p, d);
      }
   }

   const unsigned nstmts = vlog_stmts(p->body);
   for (unsigned i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(p->body, i);
      switch (vlog_kind(s)) {
      case V_ASSIGN:
      case V_GATE_INST:
         if (is_implicit_net_pull_gate(s) || is_gate_array_template(s))
            break;
         if (vlog_has_target(s))
            record_lhs_drivers(idx, p, vlog_target(s), s, NULL);
         break;
      default:
         break;
      }
   }

   for (unsigned ci = 0; ci < p->children.count; ci++) {
      blk_node_t *ch = p->children.items[ci];
      if (ch->is_gen)
         continue;
      const unsigned bdecls = tree_decls(ch->block);
      for (unsigned j = 0; j < bdecls; j++) {
         tree_t td = tree_decl(ch->block, j);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
             || !vlog_has_value(pm))
            continue;
         if (vlog_subkind(vlog_ref(pm)) != V_PORT_INPUT)
            record_lhs_drivers(idx, p, vlog_value(pm), pm, NULL);
      }
   }
}

static void check_boundary_output_drivers(build_index_t *idx, blk_node_t *p)
{
   if (p->subtree_eligible) {
      for (unsigned ci = 0; ci < p->children.count; ci++) {
         blk_node_t *ch = p->children.items[ci];
         if (!ch->subtree_eligible)
            check_boundary_output_drivers(idx, ch);
      }
      return;
   }

   bool has_elig_child = false;
   for (unsigned ci = 0; ci < p->children.count; ci++) {
      if (p->children.items[ci]->subtree_eligible
          && !p->children.items[ci]->is_gen) {
         has_elig_child = true;
         break;
      }
   }

   if (has_elig_child) {
      record_parent_boundary_drivers(idx, p);
      for (unsigned ci = 0; ci < p->children.count; ci++) {
         blk_node_t *ch = p->children.items[ci];
         if (!ch->subtree_eligible || ch->is_gen)
            continue;
         const unsigned bdecls = tree_decls(ch->block);
         for (unsigned j = 0; j < bdecls; j++) {
            tree_t td = tree_decl(ch->block, j);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
                || !vlog_has_value(pm))
               continue;
            if (vlog_subkind(vlog_ref(pm)) != V_PORT_INPUT) {
               vlog_node_t fd = canonical_decl(vlog_ref(pm));
               const bool has_drv = (ch->drv_map != NULL
                                     && hash_get(ch->drv_map, fd) != NULL)
                  || (ch->cut_assign_decls != NULL
                      && hset_contains(ch->cut_assign_decls, fd));
               if (has_drv && lhs_overlaps_other_driver(p, vlog_value(pm), pm)) {
                  blk_disqualify(ch, "multi-driver boundary output");
                  ch->subtree_eligible = false;
                  break;
               }
            }
         }
      }
   }

   for (unsigned ci = 0; ci < p->children.count; ci++)
      check_boundary_output_drivers(idx, p->children.items[ci]);
}

static void select_regions_walk(blk_node_t *bn, blk_list_t *region_roots)
{
   if (bn->subtree_eligible && !bn->is_gen) {
      if (bn->total_proc_assigns > 0 || bn->has_fused_vhdl) {
         const int32_t rid = (int32_t)region_roots->count;
         APUSH(*region_roots, bn);
         mark_region_blocks(bn, rid, region_roots);
      }
      return;
   }

   for (unsigned i = 0; i < bn->children.count; i++)
      select_regions_walk(bn->children.items[i], region_roots);
}

////////////////////////////////////////////////////////////////////////////////
// Phase 3: Flattening into Word-Level 4-State DFG

typedef struct {
   uint32_t width;
   bool     is_signed;
   uint32_t nwords;
   uint64_t a_inline;
   uint64_t b_inline;
   uint64_t *a_wide;
   uint64_t *b_wide;
} const_val_t;

typedef struct {
   int32_t  base_net_id;
   uint32_t depth;
   int64_t  lo;
   bool     up;
   uint32_t width;
   bool     is_signed;
   vlog_node_t decl;
} unpacked_arr_t;

typedef struct _blk_env {
   blk_node_t      *bn;
   struct _blk_env *parent;
   hash_t          *net_map;      // vlog_node_t -> (intptr_t)(net_id + 1)
   hash_t          *unpacked_map; // vlog_node_t -> unpacked_arr_t *
   hash_t          *const_map;    // vlog_node_t -> const_val_t *
   bool             has_mem;      // Block (or lexical ancestor) declares a memory
} blk_env_t;

typedef struct {
   blk_env_t  *parent_env;
   blk_env_t  *child_env;
   vlog_node_t formal;
   vlog_node_t actual;
} port_assign_t;

#define CORE_MAX_PULSE_PREVS 8

typedef struct {
   int32_t target_id;   // >= 0: canonical net_id; < 0: local -(idx+1)
   int32_t val_v;
   int32_t def_v;       // 1-bit vertex: condition under which target was written
   int32_t pulse_v;     // 1-bit vertex: earlier NBA differed from cur net value (-1 = none)
   int32_t pulse_prevs[CORE_MAX_PULSE_PREVS]; // Earlier NBA values for slice-exact glitch
   uint8_t n_pulse_prevs;
   bool    pulse_prev_ovf;
   bool    written;
   bool    wrote_nba;
} ssa_bind_t;

typedef struct {
   int32_t  net_id;
   uint32_t bit_lo;
   uint32_t bit_width;
} comb_sens_slice_t;

typedef struct {
   int32_t     net_id;
   int32_t     pulse_v;
   int32_t     pulse_prevs[CORE_MAX_PULSE_PREVS];
   uint8_t     n_pulse_prevs;
   bool        pulse_prev_ovf;
   int32_t     clk_net;
   uint32_t    clk_bit;
   core_edge_t clk_edge;
   int32_t     rst_net;
   int32_t     rst_cond_v;
   int32_t     ff_nid;      // Lazily created 1-bit sticky pulse FF (-1 until needed)
} multi_nba_pulse_t;

typedef struct {
   int32_t  mem_id;
   int32_t  en_v;       // 1-bit path condition (-1 = always)
   int32_t  addr_v;
   int32_t  data_v;
   uint32_t bit_lo;
   uint32_t bit_width;
} ssa_memwr_t;

typedef struct {
   uint8_t kind;        // core_viol_kind_t
   bool    is_case;
   int32_t cond_v;      // 1-bit 2s vertex (already gated by path_cond_v)
   int32_t sel_v;       // Case selector vertex for comb change detection (-1 if none)
} ssa_viol_t;

typedef struct {
   vlog_node_t decl;
   uint32_t    width;
   bool        is_signed;
   bool        is_two_state;
} local_var_t;

typedef A(ssa_bind_t) ssa_bind_list_t;

typedef struct {
   ssa_bind_list_t binds;
   ssa_bind_list_t nba_binds;   // Used in sequential always blocks
   A(ssa_memwr_t)  memwrs;
   A(ssa_viol_t)   viols;
   bool            is_seq;
   bool            track_path_cond;
   bool            returned;
   int32_t         path_cond_v; // Current path condition (-1 = CONST_1)
} ssa_state_t;

typedef struct {
   int32_t     net_id;
   vlog_node_t stmt;
   tree_t      block;
} explicit_sens_uncov_t;

typedef struct {
   build_index_t   *idx;
   core_region_t   *r;
   hash_t          *bn_to_env;      // blk_node_t * -> blk_env_t *
   A(blk_env_t *)     envs;
   A(const_val_t *)   const_vals;
   A(unpacked_arr_t *) unpacked_arrs;
   A(port_assign_t)   port_assigns;

   // Hash-consing maps for pure DAG sharing
   ihash_t         *const1_map;     // hash -> vert_id + 1 (verified on hit)
   ihash_t         *extract_map;    // hash(src, lo, w) -> vert_id + 1
   ihash_t         *unary_map;      // hash(op, src, w, sg) -> vert_id + 1
   int32_t          v_const0_1;     // Cached 1'b0
   int32_t          v_const1_1;     // Cached 1'b1

   // Local variables table during procedural lowering
   A(local_var_t)   locals;
   hash_t          *local_map;      // vlog_node_t -> (intptr_t)(local_idx + 1)
   vlog_node_t      active_funcs[CORE_MAX_FUNC_DEPTH];
   unsigned         func_depth;
   int32_t          cur_func_ret_id;
   unsigned         max_unroll;

   // Temporary binding for async reset evaluation
   int32_t          override_net_id;
   uint32_t         override_bit;
   int32_t          override_val_v; // -1 if inactive

   // Tracking explicit RHS reads before write in combinational always blocks
   bool                     in_comb_always;
   A(int32_t)               comb_rbw_nets;
   A(comb_sens_slice_t)     comb_sens_slices;
   A(explicit_sens_uncov_t) explicit_sens_uncov;

   // Multi-NBA pulse expressions (materialized only if feeding an always-@*)
   A(multi_nba_pulse_t) multi_nba_pulses;

   // Preserve X/Z bits in literals for ===, !==, ==?, !=?, and case patterns
   bool             preserve_xz;

   // Active context while lowering fused SVA leaves / disable iff
   bool             in_sva_leaf;
   uint32_t         sva_cur_idx;
   hash_t          *sva_sampled_to_src;

   // Mixed VHDL<->SV single-region fusion state
   bool             is_fused_sv_child;
   hset_t          *absorbed_blocks;
} flat_ctx_t;

// Vertex constructors

static int32_t alloc_vert(flat_ctx_t *fc, core_op_t op, uint32_t width,
                          bool is_signed, bool is_two_state)
{
   core_region_t *r = fc->r;
   const int32_t id = (int32_t)r->verts.count;
   core_vert_t v = {
      .id           = id,
      .op           = op,
      .width        = width > 0 ? width : 1,
      .is_signed    = is_signed ? 1 : 0,
      .is_two_state = is_two_state ? 1 : 0,
      .a            = -1,
      .b            = -1,
      .c            = -1,
      .aux_id       = -1,
   };
   switch (op) {
   case CORE_OP_NOT:
   case CORE_OP_LNOT:
   case CORE_OP_AND:
   case CORE_OP_OR:
   case CORE_OP_XOR:
   case CORE_OP_XNOR:
   case CORE_OP_RED_AND:
   case CORE_OP_RED_OR:
   case CORE_OP_RED_XOR:
   case CORE_OP_RED_NAND:
   case CORE_OP_RED_NOR:
   case CORE_OP_RED_XNOR:
      v.flags |= CORE_VERT_SV_4S;
      break;
   default:
      break;
   }
   APUSH(r->verts, v);

   switch (op) {
   case CORE_OP_CONST:  r->n_const_verts++; break;
   case CORE_OP_NET_RD: r->n_net_rd_verts++; break;
   case CORE_OP_MEM_RD: r->n_mem_rd_verts++; break;
   case CORE_OP_FF:
   case CORE_OP_LATCH:
   case CORE_OP_MEM_WR:
   case CORE_OP_OPAQUE:
      break;
   default:
      r->n_expr_verts++;
      break;
   }
   return id;
}

static uint64_t hash_const1(uint32_t w, uint64_t a, uint64_t b, bool sg)
{
   uint64_t h = ((uint64_t)w << 1) | (sg ? 1 : 0);
   h ^= a * UINT64_C(0x9e3779b97f4a7c15);
   h ^= (b + UINT64_C(0x517cc1b727220a95)) * UINT64_C(0xbf58476d1ce4e5b9);
   h ^= h >> 30;
   return h ? h : 1;
}

static int32_t emit_const_u64(flat_ctx_t *fc, uint32_t width, uint64_t a,
                              uint64_t b, bool is_signed)
{
   if (width == 0)
      width = 1;
   const uint32_t nw = core_nwords(width);
   if (nw == 1) {
      const uint64_t m = width_mask64(width);
      a &= m;
      b &= m;
      const uint64_t h = hash_const1(width, a, b, is_signed);
      void *hit = ihash_get(fc->const1_map, h);
      if (hit != NULL) {
         const int32_t vid = (int32_t)((intptr_t)hit - 1);
         const core_vert_t *cv = &(fc->r->verts.items[vid]);
         if (cv->width == width && cv->is_signed == (is_signed ? 1 : 0)
             && fc->r->const_a.items[cv->const_off] == a
             && fc->r->const_b.items[cv->const_off] == b)
            return vid;
      }

      const int32_t id = alloc_vert(fc, CORE_OP_CONST, width, is_signed, b == 0);
      core_vert_t *v = &(fc->r->verts.items[id]);
      v->const_off = fc->r->const_a.count;
      v->const_nwords = 1;
      APUSH(fc->r->const_a, a);
      APUSH(fc->r->const_b, b);
      ihash_put(fc->const1_map, h, (void *)(intptr_t)(id + 1));
      return id;
   }

   const int32_t id = alloc_vert(fc, CORE_OP_CONST, width, is_signed, b == 0);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->const_off = fc->r->const_a.count;
   v->const_nwords = nw;
   APUSH(fc->r->const_a, a);
   APUSH(fc->r->const_b, b);
   for (uint32_t i = 1; i < nw; i++) {
      APUSH(fc->r->const_a, 0);
      APUSH(fc->r->const_b, 0);
   }
   return id;
}

static int32_t emit_const_words(flat_ctx_t *fc, uint32_t width,
                                const uint64_t *a, const uint64_t *b,
                                bool is_signed)
{
   if (width == 0)
      width = 1;
   const uint32_t nw = core_nwords(width);
   if (nw == 1)
      return emit_const_u64(fc, width, a[0], b[0], is_signed);

   bool two_s = true;
   const uint32_t top_bits = width & 63u;
   const uint64_t top_mask = top_bits == 0 ? UINT64_MAX : width_mask64(top_bits);
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t bw = (i == nw - 1) ? (b[i] & top_mask) : b[i];
      if (bw != 0)
         two_s = false;
   }

   const int32_t id = alloc_vert(fc, CORE_OP_CONST, width, is_signed, two_s);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->const_off = fc->r->const_a.count;
   v->const_nwords = nw;
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t m = (i == nw - 1) ? top_mask : UINT64_MAX;
      APUSH(fc->r->const_a, a[i] & m);
      APUSH(fc->r->const_b, b[i] & m);
   }
   return id;
}

static int32_t emit_const_fill(flat_ctx_t *fc, uint32_t width,
                               uint64_t a_fill, uint64_t b_fill)
{
   if (width == 0)
      width = 1;
   const uint32_t nw = core_nwords(width);
   if (nw == 1)
      return emit_const_u64(fc, width, a_fill, b_fill, false);

   const int32_t id = alloc_vert(fc, CORE_OP_CONST, width, false, b_fill == 0);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->const_off = fc->r->const_a.count;
   v->const_nwords = nw;
   const uint32_t top_bits = width & 63u;
   const uint64_t top_mask = top_bits == 0 ? UINT64_MAX : width_mask64(top_bits);
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t m = (i == nw - 1) ? top_mask : UINT64_MAX;
      APUSH(fc->r->const_a, a_fill & m);
      APUSH(fc->r->const_b, b_fill & m);
   }
   return id;
}

static int32_t emit_const_number(flat_ctx_t *fc, number_t n)
{
   const uint32_t w = number_width(n);
   const bool sg = number_signed(n);
   const bool coerce_2s = fc->r->two_state_mode && !fc->preserve_xz;
   const uint32_t nw = core_nwords(w);
   if (nw == 1) {
      uint64_t a = 0, b = 0;
      number_word(n, 0, &a, &b);
      if (coerce_2s) {
         a &= ~b;
         b = 0;
      }
      return emit_const_u64(fc, w, a, b, sg);
   }

   uint64_t *aw = xmalloc_array(nw, sizeof(uint64_t));
   uint64_t *bw = xmalloc_array(nw, sizeof(uint64_t));
   for (uint32_t i = 0; i < nw; i++) {
      number_word(n, i, &aw[i], &bw[i]);
      if (coerce_2s) {
         aw[i] &= ~bw[i];
         bw[i] = 0;
      }
   }
   const int32_t id = emit_const_words(fc, w, aw, bw, sg);
   free(aw);
   free(bw);
   return id;
}

static bool vert_is_const1(const flat_ctx_t *fc, int32_t vid,
                           uint64_t *a_out, uint64_t *b_out)
{
   if (vid < 0)
      return false;
   const core_vert_t *v = &(fc->r->verts.items[vid]);
   if (v->op != CORE_OP_CONST || v->const_nwords != 1)
      return false;
   if (a_out != NULL)
      *a_out = fc->r->const_a.items[v->const_off];
   if (b_out != NULL)
      *b_out = fc->r->const_b.items[v->const_off];
   return true;
}

static bool vert_const_truth(const flat_ctx_t *fc, int32_t vid, bool *truth_out)
{
   if (vid < 0)
      return false;
   const core_vert_t *v = &(fc->r->verts.items[vid]);
   if (v->op != CORE_OP_CONST)
      return false;
   // Exact IEEE 1800 if/condition truth: (a & ~b) != 0
   bool any_one = false;
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      const uint64_t a = fc->r->const_a.items[v->const_off + i];
      const uint64_t b = fc->r->const_b.items[v->const_off + i];
      if ((a & ~b) != 0) {
         any_one = true;
         break;
      }
   }
   *truth_out = any_one;
   return true;
}

static bool vert_const_is_defined(const flat_ctx_t *fc, int32_t vid)
{
   const core_vert_t *v = &(fc->r->verts.items[vid]);
   if (v->op != CORE_OP_CONST)
      return false;
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (fc->r->const_b.items[v->const_off + i] != 0)
         return false;
   }
   return true;
}

static int32_t emit_opaque(flat_ctx_t *fc, uint32_t width, const char *reason,
                           vlog_node_t node, tree_t block)
{
   const int32_t id = alloc_vert(fc, CORE_OP_OPAQUE, width > 0 ? width : 1,
                                 false, false);
   const int32_t aux = (int32_t)fc->r->opaques.count;
   core_opaque_t opq = {
      .vert_id = id,
      .reason  = reason,
      .node    = node,
      .block   = block,
   };
   APUSH(fc->r->opaques, opq);
   fc->r->verts.items[id].aux_id = aux;
   return id;
}

static int32_t emit_net_rd(flat_ctx_t *fc, int32_t net_id)
{
   net_id = core_net_find(fc->r, net_id);
   core_net_t *net = &(fc->r->nets.items[net_id]);

   if (fc->override_net_id == net_id && fc->override_val_v >= 0) {
      if (net->width == 1 && fc->override_bit == 0)
         return fc->override_val_v;
      // Multi-bit net with single-bit async reset override
      int32_t base = net->rd_vert;
      if (base < 0) {
         base = alloc_vert(fc, CORE_OP_NET_RD, net->width, net->is_signed,
                           net->is_two_state);
         fc->r->verts.items[base].a = net_id;
         fc->r->nets.items[net_id].rd_vert = base;
      }
      const int32_t pid = alloc_vert(fc, CORE_OP_PART_INSERT, net->width,
                                     net->is_signed, false);
      core_vert_t *pv = &(fc->r->verts.items[pid]);
      pv->a = base;
      pv->b = fc->override_val_v;
      pv->bit_lo = fc->override_bit;
      pv->ins_width = 1;
      return pid;
   }

   if (net->rd_vert >= 0)
      return net->rd_vert;

   const int32_t id = alloc_vert(fc, CORE_OP_NET_RD, net->width, net->is_signed,
                                 net->is_two_state);
   fc->r->verts.items[id].a = net_id;
   fc->r->nets.items[net_id].rd_vert = id;
   return id;
}

static void record_comb_rbw(flat_ctx_t *fc, int32_t target_id,
                            uint32_t lo, uint32_t width);

static int32_t emit_mem_rd(flat_ctx_t *fc, int32_t mem_id, int32_t addr_v)
{
   const core_net_t *mem = &(fc->r->nets.items[mem_id]);
   if (fc->in_comb_always)
      record_comb_rbw(fc, mem_id, 0, mem->width);
   const int32_t id = alloc_vert(fc, CORE_OP_MEM_RD, mem->width, mem->is_signed,
                                 mem->is_two_state);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->a = mem_id;
   v->b = addr_v;
   return id;
}

static int32_t emit_resize(flat_ctx_t *fc, int32_t src_v, uint32_t target_w,
                           bool is_signed)
{
   if (target_w == 0)
      target_w = 1;
   const core_vert_t *sv = &(fc->r->verts.items[src_v]);
   const uint32_t sw = sv->width;
   if (sw == target_w)
      return src_v;

   if (sv->op == CORE_OP_CONST) {
      const uint32_t snw = sv->const_nwords;
      const uint32_t tnw = core_nwords(target_w);
      uint64_t *aw = xcalloc_array(tnw, sizeof(uint64_t));
      uint64_t *bw = xcalloc_array(tnw, sizeof(uint64_t));
      const uint32_t copy_nw = MIN(snw, tnw);
      for (uint32_t i = 0; i < copy_nw; i++) {
         aw[i] = fc->r->const_a.items[sv->const_off + i];
         bw[i] = fc->r->const_b.items[sv->const_off + i];
      }
      if (target_w > sw) {
         // Sign extension or 4-state MSB X/Z extension if signed
         const uint32_t msb_w = (sw - 1) / 64u;
         const uint32_t msb_b = (sw - 1) & 63u;
         const bool sign_a = (fc->r->const_a.items[sv->const_off + msb_w] >> msb_b) & 1;
         const bool sign_b = (fc->r->const_b.items[sv->const_off + msb_w] >> msb_b) & 1;
         if (is_signed && (sign_a || sign_b)) {
            const uint64_t fa = sign_a ? UINT64_MAX : 0;
            const uint64_t fb = sign_b ? UINT64_MAX : 0;
            const uint32_t rem = sw & 63u;
            if (rem != 0) {
               const uint64_t hi_mask = ~width_mask64(rem);
               aw[msb_w] |= fa & hi_mask;
               bw[msb_w] |= fb & hi_mask;
            }
            for (uint32_t i = msb_w + 1; i < tnw; i++) {
               aw[i] = fa;
               bw[i] = fb;
            }
         }
      }
      const int32_t id = emit_const_words(fc, target_w, aw, bw, is_signed);
      free(aw);
      free(bw);
      return id;
   }

   const core_op_t op = (is_signed && target_w > sw) ? CORE_OP_SEXT : CORE_OP_ZEXT;
   uint64_t h = ((uint64_t)op << 48) ^ ((uint64_t)(uint32_t)src_v * UINT64_C(0x9e3779b97f4a7c15))
      ^ ((uint64_t)target_w * UINT64_C(0x517cc1b727220a95)) ^ (is_signed ? 1u : 0u);
   if (h == 0) h = 1;
   void *hit = ihash_get(fc->unary_map, h);
   if (hit != NULL) {
      const int32_t vid = (int32_t)((intptr_t)hit - 1);
      const core_vert_t *cv = &(fc->r->verts.items[vid]);
      if (cv->op == op && cv->a == src_v && cv->width == target_w
          && cv->is_signed == (is_signed ? 1 : 0))
         return vid;
   }
   const int32_t id = alloc_vert(fc, op, target_w, is_signed, sv->is_two_state);
   fc->r->verts.items[id].a = src_v;
   ihash_put(fc->unary_map, h, (void *)(intptr_t)(id + 1));
   return id;
}

static int32_t emit_extract(flat_ctx_t *fc, int32_t src_v, uint32_t lo,
                            uint32_t width)
{
   if (width == 0)
      width = 1;
   const core_vert_t *sv = &(fc->r->verts.items[src_v]);
   if (lo == 0 && width == sv->width)
      return src_v;

   if (sv->op == CORE_OP_CONST) {
      const uint32_t tnw = core_nwords(width);
      uint64_t *aw = xcalloc_array(tnw, sizeof(uint64_t));
      uint64_t *bw = xcalloc_array(tnw, sizeof(uint64_t));
      for (uint32_t bit = 0; bit < width; bit++) {
         const uint32_t sb = lo + bit;
         uint64_t ba = 0, bb = 1;   // Out-of-range bit is X (a=1, b=1)
         if (sb < sv->width) {
            const uint32_t swi = sb / 64u;
            const uint32_t sbi = sb & 63u;
            ba = (fc->r->const_a.items[sv->const_off + swi] >> sbi) & 1;
            bb = (fc->r->const_b.items[sv->const_off + swi] >> sbi) & 1;
         }
         else {
            ba = 1;
            bb = 1;
         }
         aw[bit / 64u] |= ba << (bit & 63u);
         bw[bit / 64u] |= bb << (bit & 63u);
      }
      const int32_t id = emit_const_words(fc, width, aw, bw, false);
      free(aw);
      free(bw);
      return id;
   }

   uint64_t h = ((uint64_t)(uint32_t)src_v * UINT64_C(0x9e3779b97f4a7c15))
      ^ ((uint64_t)lo * UINT64_C(0x517cc1b727220a95))
      ^ ((uint64_t)width * UINT64_C(0xbf58476d1ce4e5b9));
   if (h == 0) h = 1;
   void *hit = ihash_get(fc->extract_map, h);
   if (hit != NULL) {
      const int32_t vid = (int32_t)((intptr_t)hit - 1);
      const core_vert_t *cv = &(fc->r->verts.items[vid]);
      if (cv->op == CORE_OP_EXTRACT && cv->a == src_v
          && cv->bit_lo == lo && cv->width == width)
         return vid;
   }

   const int32_t id = alloc_vert(fc, CORE_OP_EXTRACT, width, false,
                                 sv->is_two_state && lo + width <= sv->width);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->a = src_v;
   v->bit_lo = lo;
   ihash_put(fc->extract_map, h, (void *)(intptr_t)(id + 1));
   return id;
}

static int32_t emit_oob_fill(flat_ctx_t *fc, uint32_t width, bool oob_zero)
{
   const uint64_t f = oob_zero ? 0u : UINT64_MAX;
   return emit_const_fill(fc, width, f, f);
}

static int32_t emit_extract_oob(flat_ctx_t *fc, int32_t src_v, int64_t lo,
                                uint32_t width, bool oob_zero)
{
   const uint32_t sw = fc->r->verts.items[src_v].width;
   if (lo >= (int64_t)sw || lo + (int64_t)width <= 0)
      return emit_oob_fill(fc, width, oob_zero);

   if (lo >= 0) {
      if ((uint64_t)lo + width <= sw)
         return emit_extract(fc, src_v, (uint32_t)lo, width);
      const uint32_t valid_w = sw - (uint32_t)lo;
      const int32_t lo_part = emit_extract(fc, src_v, (uint32_t)lo, valid_w);
      const int32_t hi_pad = emit_oob_fill(fc, width - valid_w, oob_zero);
      const bool two_s = fc->r->verts.items[lo_part].is_two_state
         && fc->r->verts.items[hi_pad].is_two_state;
      const int32_t cid = alloc_vert(fc, CORE_OP_CONCAT, width, false, two_s);
      core_vert_t *cv = &(fc->r->verts.items[cid]);
      cv->arg_off = fc->r->arg_pool.count;
      cv->nargs = 2;
      APUSH(fc->r->arg_pool, hi_pad);
      APUSH(fc->r->arg_pool, lo_part);
      return cid;
   }

   const uint32_t lo_pad_w = (uint32_t)(-lo);
   const uint32_t rem_w = width - lo_pad_w;
   const int32_t hi_part = emit_extract_oob(fc, src_v, 0, rem_w, oob_zero);
   const int32_t lo_pad = emit_oob_fill(fc, lo_pad_w, oob_zero);
   const bool two_s = fc->r->verts.items[hi_part].is_two_state
      && fc->r->verts.items[lo_pad].is_two_state;
   const int32_t cid = alloc_vert(fc, CORE_OP_CONCAT, width, false, two_s);
   core_vert_t *cv = &(fc->r->verts.items[cid]);
   cv->arg_off = fc->r->arg_pool.count;
   cv->nargs = 2;
   APUSH(fc->r->arg_pool, hi_part);
   APUSH(fc->r->arg_pool, lo_pad);
   return cid;
}

static int32_t emit_part_insert(flat_ctx_t *fc, int32_t base_v, uint32_t lo,
                                uint32_t ins_w, int32_t val_v)
{
   const uint32_t bw = fc->r->verts.items[base_v].width;
   val_v = emit_resize(fc, val_v, ins_w, false);

   if (lo == 0 && ins_w == bw)
      return val_v;

   const core_vert_t *bv = &(fc->r->verts.items[base_v]);
   const core_vert_t *vv = &(fc->r->verts.items[val_v]);
   const int32_t id = alloc_vert(fc, CORE_OP_PART_INSERT, bw, bv->is_signed,
                                 bv->is_two_state && vv->is_two_state);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->a = base_v;
   v->b = val_v;
   v->bit_lo = lo;
   v->ins_width = ins_w;
   return id;
}

static int32_t emit_dyn_insert(flat_ctx_t *fc, int32_t base_v, int32_t idx_v,
                               uint32_t ins_w, int32_t val_v)
{
   const uint32_t bw = fc->r->verts.items[base_v].width;
   val_v = emit_resize(fc, val_v, ins_w, false);

   const bool bsg = fc->r->verts.items[base_v].is_signed;
   const int32_t id = alloc_vert(fc, CORE_OP_DYN_INSERT, bw, bsg, false);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->arg_off = fc->r->arg_pool.count;
   v->nargs = 3;
   v->ins_width = ins_w;
   APUSH(fc->r->arg_pool, base_v);
   APUSH(fc->r->arg_pool, idx_v);
   APUSH(fc->r->arg_pool, val_v);
   return id;
}

static int32_t emit_unary(flat_ctx_t *fc, core_op_t op, int32_t a_v,
                          uint32_t width, bool is_signed)
{
   const core_vert_t *av = &(fc->r->verts.items[a_v]);
   uint64_t ca, cb;
   if (vert_is_const1(fc, a_v, &ca, &cb) && width <= 64) {
      const uint64_t m = width_mask64(av->width);
      switch (op) {
      case CORE_OP_NOT:
         // ~0 = 1, ~1 = 0, ~x = x, ~z = x -> a' = ~a | b, b' = b
         return emit_const_u64(fc, width, (~ca | cb) & m, cb & m, is_signed);
      case CORE_OP_LNOT:
         if ((ca & ~cb) != 0)
            return fc->v_const0_1;
         if (cb == 0)
            return fc->v_const1_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_NEG:
         if (cb != 0)
            return emit_const_u64(fc, width, m, m, is_signed);
         return emit_const_u64(fc, width, (0 - ca) & m, 0, is_signed);
      case CORE_OP_RED_AND:
         if ((~ca & ~cb & m) != 0)
            return fc->v_const0_1;
         if (cb == 0)
            return fc->v_const1_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_RED_OR:
         if ((ca & ~cb & m) != 0)
            return fc->v_const1_1;
         if (cb == 0)
            return fc->v_const0_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_RED_XOR:
         if (cb != 0)
            return emit_const_u64(fc, 1, 1, 1, false);
         return (__builtin_parityll(ca & m)) ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_RED_NAND:
         if ((~ca & ~cb & m) != 0)
            return fc->v_const1_1;
         if (cb == 0)
            return fc->v_const0_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_RED_NOR:
         if ((ca & ~cb & m) != 0)
            return fc->v_const0_1;
         if (cb == 0)
            return fc->v_const1_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_RED_XNOR:
         if (cb != 0)
            return emit_const_u64(fc, 1, 1, 1, false);
         return (__builtin_parityll(ca & m)) ? fc->v_const0_1 : fc->v_const1_1;
      default:
         break;
      }
   }

   uint64_t h = ((uint64_t)op << 48) ^ ((uint64_t)(uint32_t)a_v * UINT64_C(0x9e3779b97f4a7c15))
      ^ ((uint64_t)width * UINT64_C(0x517cc1b727220a95)) ^ (is_signed ? 1u : 0u);
   if (h == 0) h = 1;
   void *hit = ihash_get(fc->unary_map, h);
   if (hit != NULL) {
      const int32_t vid = (int32_t)((intptr_t)hit - 1);
      const core_vert_t *cv = &(fc->r->verts.items[vid]);
      if (cv->op == op && cv->a == a_v && cv->width == width
          && cv->is_signed == (is_signed ? 1 : 0))
         return vid;
   }

   const int32_t id = alloc_vert(fc, op, width, is_signed, av->is_two_state);
   fc->r->verts.items[id].a = a_v;
   ihash_put(fc->unary_map, h, (void *)(intptr_t)(id + 1));
   return id;
}

static int32_t emit_coerce_2s(flat_ctx_t *fc, int32_t a_v)
{
   if (a_v < 0)
      return a_v;
   const core_vert_t *av = &(fc->r->verts.items[a_v]);
   if (av->is_two_state || av->op == CORE_OP_COERCE_2S)
      return a_v;

   const uint32_t width = av->width;
   const bool is_signed = av->is_signed != 0;
   if (av->op == CORE_OP_CONST) {
      const uint32_t nw = av->const_nwords;
      if (nw == 1) {
         const uint64_t ca = fc->r->const_a.items[av->const_off];
         const uint64_t cb = fc->r->const_b.items[av->const_off];
         return emit_const_u64(fc, width, ca & ~cb, 0, is_signed);
      }
      uint64_t *oa = xmalloc_array(nw, sizeof(uint64_t));
      uint64_t *ob = xcalloc_array(nw, sizeof(uint64_t));
      for (uint32_t i = 0; i < nw; i++)
         oa[i] = fc->r->const_a.items[av->const_off + i]
            & ~fc->r->const_b.items[av->const_off + i];
      const int32_t cid = emit_const_words(fc, width, oa, ob, is_signed);
      free(oa);
      free(ob);
      return cid;
   }

   const int32_t id = emit_unary(fc, CORE_OP_COERCE_2S, a_v, width, is_signed);
   fc->r->verts.items[id].is_two_state = 1;
   fc->r->verts.items[id].flags |= CORE_VERT_NO_Z;
   return id;
}

static int64_t sext64(uint64_t v, uint32_t w)
{
   if (w == 0 || w >= 64)
      return (int64_t)v;
   const uint64_t sign = UINT64_C(1) << (w - 1);
   return (int64_t)((v ^ sign) - sign);
}

static int32_t emit_binary(flat_ctx_t *fc, core_op_t op, int32_t a_v,
                           int32_t b_v, uint32_t width, bool is_signed)
{
   // Constant short-circuits for logical AND / OR (critical for async reset pruning)
   if (op == CORE_OP_LAND || op == CORE_OP_LOR) {
      uint64_t a0, b0, a1, b1;
      const bool c0 = vert_is_const1(fc, a_v, &a0, &b0);
      const bool c1 = vert_is_const1(fc, b_v, &a1, &b1);
      if (op == CORE_OP_LAND) {
         if (c0 && b0 == 0 && a0 == 0) return fc->v_const0_1;
         if (c1 && b1 == 0 && a1 == 0) return fc->v_const0_1;
         if (c0 && (a0 & ~b0) != 0 && fc->r->verts.items[b_v].width == 1
             && fc->r->verts.items[b_v].is_two_state)
            return b_v;
         if (c1 && (a1 & ~b1) != 0 && fc->r->verts.items[a_v].width == 1
             && fc->r->verts.items[a_v].is_two_state)
            return a_v;
      }
      else {
         if (c0 && (a0 & ~b0) != 0) return fc->v_const1_1;
         if (c1 && (a1 & ~b1) != 0) return fc->v_const1_1;
         if (c0 && b0 == 0 && a0 == 0 && fc->r->verts.items[b_v].width == 1
             && fc->r->verts.items[b_v].is_two_state)
            return b_v;
         if (c1 && b1 == 0 && a1 == 0 && fc->r->verts.items[a_v].width == 1
             && fc->r->verts.items[a_v].is_two_state)
            return a_v;
      }
   }

   uint64_t aa, ab, ba, bb;
   if (vert_is_const1(fc, a_v, &aa, &ab)
       && vert_is_const1(fc, b_v, &ba, &bb) && width <= 64) {
      const uint32_t aw = fc->r->verts.items[a_v].width;
      const uint64_t m = width_mask64(width);
      const bool both_def = (ab == 0 && bb == 0);
      switch (op) {
      case CORE_OP_AND:
         {
            // 4-state bitwise AND: 0 dominates
            const uint64_t def0 = (~aa & ~ab) | (~ba & ~bb);
            const uint64_t def1 = (aa & ~ab) & (ba & ~bb);
            const uint64_t rb = (~def0 & ~def1) & m;
            const uint64_t ra = (def1 | rb) & m;
            return emit_const_u64(fc, width, ra, rb, is_signed);
         }
      case CORE_OP_OR:
         {
            const uint64_t def1 = (aa & ~ab) | (ba & ~bb);
            const uint64_t def0 = (~aa & ~ab) & (~ba & ~bb);
            const uint64_t rb = (~def0 & ~def1) & m;
            const uint64_t ra = (def1 | rb) & m;
            return emit_const_u64(fc, width, ra, rb, is_signed);
         }
      case CORE_OP_XOR:
         {
            const uint64_t rb = (ab | bb) & m;
            const uint64_t ra = ((aa ^ ba) | rb) & m;
            return emit_const_u64(fc, width, ra, rb, is_signed);
         }
      case CORE_OP_XNOR:
         {
            const uint64_t rb = (ab | bb) & m;
            const uint64_t ra = (~(aa ^ ba) | rb) & m;
            return emit_const_u64(fc, width, ra, rb, is_signed);
         }
      case CORE_OP_ADD:
         return both_def ? emit_const_u64(fc, width, (aa + ba) & m, 0, is_signed)
                         : emit_const_u64(fc, width, m, m, is_signed);
      case CORE_OP_SUB:
         return both_def ? emit_const_u64(fc, width, (aa - ba) & m, 0, is_signed)
                         : emit_const_u64(fc, width, m, m, is_signed);
      case CORE_OP_MUL:
         return both_def ? emit_const_u64(fc, width, (aa * ba) & m, 0, is_signed)
                         : emit_const_u64(fc, width, m, m, is_signed);
      case CORE_OP_DIV:
         if (!both_def || ba == 0) {
            const uint64_t f = fc->r->two_state_mode ? 0u : m;
            return emit_const_u64(fc, width, f, f, is_signed);
         }
         if (is_signed) {
            const int64_t sa = sext64(aa, aw), sb = sext64(ba, aw);
            if (sb == 0 || (sa == INT64_MIN && sb == -1)) {
               const uint64_t f = fc->r->two_state_mode ? 0u : m;
               return emit_const_u64(fc, width, f, f, is_signed);
            }
            return emit_const_u64(fc, width, (uint64_t)(sa / sb) & m, 0, true);
         }
         return emit_const_u64(fc, width, (aa / ba) & m, 0, false);
      case CORE_OP_MOD:
         if (!both_def || ba == 0) {
            const uint64_t f = fc->r->two_state_mode ? 0u : m;
            return emit_const_u64(fc, width, f, f, is_signed);
         }
         if (is_signed) {
            const int64_t sa = sext64(aa, aw), sb = sext64(ba, aw);
            if (sb == 0 || (sa == INT64_MIN && sb == -1)) {
               const uint64_t f = fc->r->two_state_mode ? 0u : m;
               return emit_const_u64(fc, width, f, f, is_signed);
            }
            return emit_const_u64(fc, width, (uint64_t)(sa % sb) & m, 0, true);
         }
         return emit_const_u64(fc, width, (aa % ba) & m, 0, false);
      case CORE_OP_SHL:
         if (bb != 0)
            return emit_const_u64(fc, width, m, m, is_signed);
         if (ba >= 64)
            return emit_const_u64(fc, width, 0, 0, is_signed);
         return emit_const_u64(fc, width, (aa << ba) & m, (ab << ba) & m, is_signed);
      case CORE_OP_SHR:
         if (bb != 0)
            return emit_const_u64(fc, width, m, m, is_signed);
         if (ba >= 64)
            return emit_const_u64(fc, width, 0, 0, is_signed);
         return emit_const_u64(fc, width, (aa >> ba) & m, (ab >> ba) & m, is_signed);
      case CORE_OP_ASHR:
         if (bb != 0)
            return emit_const_u64(fc, width, m, m, is_signed);
         if (ab == 0) {
            const int64_t sa = sext64(aa, aw);
            const uint64_t sh = ba >= 63 ? 63 : ba;
            return emit_const_u64(fc, width, (uint64_t)(sa >> sh) & m, 0, is_signed);
         }
         break;
      case CORE_OP_EQ:
         if (((aa ^ ba) & ~(ab | bb)) != 0)
            return fc->v_const0_1;
         if (both_def)
            return fc->v_const1_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_NEQ:
         if (((aa ^ ba) & ~(ab | bb)) != 0)
            return fc->v_const1_1;
         if (both_def)
            return fc->v_const0_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_CEQ:
         return (aa == ba && ab == bb) ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_CNEQ:
         return (aa != ba || ab != bb) ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_LT:
         if (!both_def) return emit_const_u64(fc, 1, 1, 1, false);
         return (is_signed ? (sext64(aa, aw) < sext64(ba, aw)) : (aa < ba))
            ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_LE:
         if (!both_def) return emit_const_u64(fc, 1, 1, 1, false);
         return (is_signed ? (sext64(aa, aw) <= sext64(ba, aw)) : (aa <= ba))
            ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_GT:
         if (!both_def) return emit_const_u64(fc, 1, 1, 1, false);
         return (is_signed ? (sext64(aa, aw) > sext64(ba, aw)) : (aa > ba))
            ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_GE:
         if (!both_def) return emit_const_u64(fc, 1, 1, 1, false);
         return (is_signed ? (sext64(aa, aw) >= sext64(ba, aw)) : (aa >= ba))
            ? fc->v_const1_1 : fc->v_const0_1;
      case CORE_OP_LAND:
         if ((aa & ~ab) != 0 && (ba & ~bb) != 0) return fc->v_const1_1;
         if ((ab == 0 && aa == 0) || (bb == 0 && ba == 0)) return fc->v_const0_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      case CORE_OP_LOR:
         if ((aa & ~ab) != 0 || (ba & ~bb) != 0) return fc->v_const1_1;
         if (ab == 0 && aa == 0 && bb == 0 && ba == 0) return fc->v_const0_1;
         return emit_const_u64(fc, 1, 1, 1, false);
      default:
         break;
      }
   }

   const core_vert_t *av = &(fc->r->verts.items[a_v]);
   const core_vert_t *bv = &(fc->r->verts.items[b_v]);
   const bool two_s = av->is_two_state && bv->is_two_state
      && op != CORE_OP_DIV && op != CORE_OP_MOD;
   const int32_t id = alloc_vert(fc, op, width, is_signed, two_s);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->a = a_v;
   v->b = b_v;
   return id;
}

static int32_t emit_mux_if(flat_ctx_t *fc, int32_t cond_v,
                           int32_t then_v, int32_t else_v)
{
   if (then_v == else_v && (fc->r->verts.items[then_v].is_two_state
                            || fc->r->verts.items[cond_v].is_two_state))
      return then_v;

   bool truth = false;
   if (vert_const_truth(fc, cond_v, &truth))
      return truth ? then_v : else_v;

   const uint32_t w = fc->r->verts.items[then_v].width;
   const bool tsg = fc->r->verts.items[then_v].is_signed;
   if (fc->r->verts.items[else_v].width != w)
      else_v = emit_resize(fc, else_v, w, tsg);

   // MUX_IF(cond, 1'b1, 1'b0) for a 1-bit two-state cond is cond itself
   if (then_v == fc->v_const1_1 && else_v == fc->v_const0_1
       && fc->r->verts.items[cond_v].width == 1
       && fc->r->verts.items[cond_v].is_two_state)
      return cond_v;

   const bool two_s = fc->r->verts.items[then_v].is_two_state
      && fc->r->verts.items[else_v].is_two_state;
   const int32_t id = alloc_vert(fc, CORE_OP_MUX_IF, w, tsg, two_s);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->a = cond_v;
   v->b = then_v;
   v->c = else_v;
   return id;
}

static int32_t emit_ternary(flat_ctx_t *fc, int32_t cond_v,
                            int32_t then_v, int32_t else_v,
                            uint32_t width, bool is_signed)
{
   then_v = emit_resize(fc, then_v, width, is_signed);
   else_v = emit_resize(fc, else_v, width, is_signed);

   if (then_v == else_v && (fc->r->verts.items[then_v].is_two_state
                            || fc->r->verts.items[cond_v].is_two_state))
      return then_v;

   if (vert_const_is_defined(fc, cond_v)) {
      bool truth = false;
      if (vert_const_truth(fc, cond_v, &truth))
         return truth ? then_v : else_v;
   }

   const bool two_s = fc->r->verts.items[cond_v].is_two_state
      && fc->r->verts.items[then_v].is_two_state
      && fc->r->verts.items[else_v].is_two_state;
   const int32_t id = alloc_vert(fc, CORE_OP_TERNARY, width, is_signed, two_s);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->a = cond_v;
   v->b = then_v;
   v->c = else_v;
   return id;
}

static int32_t emit_case_match(flat_ctx_t *fc, int32_t sel_v, int32_t pat_v,
                               vlog_case_kind_t ckind)
{
   // Constant folding for 1-word exact matches
   uint64_t sa, sb, pa, pb;
   if (ckind == V_CASE_NORMAL
       && vert_is_const1(fc, sel_v, &sa, &sb)
       && vert_is_const1(fc, pat_v, &pa, &pb))
      return (sa == pa && sb == pb) ? fc->v_const1_1 : fc->v_const0_1;

   // CASE_MATCH always returns 1-bit 2-state 0 or 1
   const int32_t id = alloc_vert(fc, CORE_OP_CASE_MATCH, 1, false, true);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->subkind = (uint8_t)ckind;
   v->a = sel_v;
   v->b = pat_v;
   return id;
}

static int32_t emit_concat(flat_ctx_t *fc, const int32_t *args, unsigned nargs)
{
   if (nargs == 0)
      return fc->v_const0_1;
   if (nargs == 1)
      return args[0];

   uint32_t total_w = 0;
   bool all_const = true;
   bool all_2s = true;
   for (unsigned i = 0; i < nargs; i++) {
      const core_vert_t *av = &(fc->r->verts.items[args[i]]);
      total_w += av->width;
      if (av->op != CORE_OP_CONST)
         all_const = false;
      if (!av->is_two_state)
         all_2s = false;
   }

   if (all_const && total_w > 0 && total_w <= 1024) {
      const uint32_t nw = core_nwords(total_w);
      uint64_t *aw = xcalloc_array(nw, sizeof(uint64_t));
      uint64_t *bw = xcalloc_array(nw, sizeof(uint64_t));
      uint32_t bit_pos = 0;
      for (int i = (int)nargs - 1; i >= 0; i--) {
         const core_vert_t *av = &(fc->r->verts.items[args[i]]);
         for (uint32_t b = 0; b < av->width; b++) {
            const uint64_t ba = (fc->r->const_a.items[av->const_off + b / 64u]
                                 >> (b & 63u)) & 1;
            const uint64_t bb = (fc->r->const_b.items[av->const_off + b / 64u]
                                 >> (b & 63u)) & 1;
            aw[bit_pos / 64u] |= ba << (bit_pos & 63u);
            bw[bit_pos / 64u] |= bb << (bit_pos & 63u);
            bit_pos++;
         }
      }
      const int32_t cid = emit_const_words(fc, total_w, aw, bw, false);
      free(aw);
      free(bw);
      return cid;
   }

   const int32_t id = alloc_vert(fc, CORE_OP_CONCAT, total_w, false, all_2s);
   core_vert_t *v = &(fc->r->verts.items[id]);
   v->arg_off = fc->r->arg_pool.count;
   v->nargs = nargs;
   for (unsigned i = 0; i < nargs; i++)
      APUSH(fc->r->arg_pool, args[i]);
   return id;
}

////////////////////////////////////////////////////////////////////////////////
// Environment Lookup & SSA State

static int32_t env_lookup_net(blk_env_t *env, vlog_node_t decl)
{
   for (blk_env_t *cur = env; cur != NULL; cur = cur->parent) {
      if (cur->net_map != NULL) {
         void *p = hash_get(cur->net_map, decl);
         if (p != NULL)
            return (int32_t)((intptr_t)p - 1);
      }
      if (!cur->bn->is_gen)
         break;
   }
   return -1;
}

static unpacked_arr_t *env_lookup_unpacked(blk_env_t *env, vlog_node_t decl)
{
   for (blk_env_t *cur = env; cur != NULL; cur = cur->parent) {
      if (cur->unpacked_map != NULL) {
         unpacked_arr_t *ua = hash_get(cur->unpacked_map, decl);
         if (ua != NULL)
            return ua;
      }
      if (!cur->bn->is_gen)
         break;
   }
   return NULL;
}

static const_val_t *env_lookup_const(blk_env_t *env, vlog_node_t decl)
{
   for (blk_env_t *cur = env; cur != NULL; cur = cur->parent) {
      if (cur->const_map != NULL) {
         const_val_t *cv = hash_get(cur->const_map, decl);
         if (cv != NULL)
            return cv;
      }
      if (!cur->bn->is_gen)
         break;
   }
   return NULL;
}

static int32_t lookup_local_id(flat_ctx_t *fc, vlog_node_t decl)
{
   if (fc->local_map == NULL)
      return 0;
   void *p = hash_get(fc->local_map, decl);
   if (p == NULL)
      return 0;
   return -((int32_t)(intptr_t)p);
}

static int32_t add_local_var(flat_ctx_t *fc, vlog_node_t decl, uint32_t width,
                             bool is_signed, bool is_two_state)
{
   const int32_t existing = lookup_local_id(fc, decl);
   if (existing < 0)
      return existing;

   const int32_t idx = (int32_t)fc->locals.count;
   local_var_t lv = {
      .decl         = decl,
      .width        = width > 0 ? width : 1,
      .is_signed    = is_signed,
      .is_two_state = is_two_state || fc->r->two_state_mode,
   };
   APUSH(fc->locals, lv);
   if (fc->local_map == NULL)
      fc->local_map = hash_new(16);
   hash_put(fc->local_map, decl, (void *)(intptr_t)(idx + 1));
   return -(idx + 1);
}

static ssa_bind_t *ssa_find_bind(ssa_bind_list_t *list, int32_t target_id)
{
   for (unsigned i = 0; i < list->count; i++) {
      if (list->items[i].target_id == target_id)
         return &(list->items[i]);
   }
   return NULL;
}

static uint32_t target_width(const flat_ctx_t *fc, int32_t target_id)
{
   if (target_id >= 0)
      return fc->r->nets.items[target_id].width;
   return fc->locals.items[-target_id - 1].width;
}

static bool target_signed(const flat_ctx_t *fc, int32_t target_id)
{
   if (target_id >= 0)
      return fc->r->nets.items[target_id].is_signed;
   return fc->locals.items[-target_id - 1].is_signed;
}

static int32_t ssa_read(flat_ctx_t *fc, ssa_state_t *ssa, int32_t target_id)
{
   if (ssa != NULL) {
      ssa_bind_t *b = ssa_find_bind(&ssa->binds, target_id);
      if (b != NULL)
         return b->val_v;
   }
   if (target_id >= 0)
      return emit_net_rd(fc, target_id);
   const local_var_t *lv = &(fc->locals.items[-target_id - 1]);
   return lv->is_two_state ? emit_const_fill(fc, lv->width, 0, 0)
                           : emit_const_fill(fc, lv->width, UINT64_MAX, UINT64_MAX);
}

static void record_comb_rbw(flat_ctx_t *fc, int32_t target_id,
                            uint32_t lo, uint32_t width)
{
   bool dup = false;
   for (unsigned i = 0; i < fc->comb_rbw_nets.count; i++) {
      if (fc->comb_rbw_nets.items[i] == target_id) { dup = true; break; }
   }
   if (!dup)
      APUSH(fc->comb_rbw_nets, target_id);

   for (unsigned i = 0; i < fc->comb_sens_slices.count; i++) {
      const comb_sens_slice_t *s = &(fc->comb_sens_slices.items[i]);
      if (s->net_id == target_id && s->bit_lo == lo && s->bit_width == width)
         return;
   }
   comb_sens_slice_t sl = {
      .net_id    = target_id,
      .bit_lo    = lo,
      .bit_width = width,
   };
   APUSH(fc->comb_sens_slices, sl);
}

static int32_t ssa_read_expr(flat_ctx_t *fc, ssa_state_t *ssa, int32_t target_id)
{
   if (fc->in_comb_always && target_id >= 0
       && (ssa == NULL || ssa_find_bind(&ssa->binds, target_id) == NULL)) {
      record_comb_rbw(fc, target_id, 0, fc->r->nets.items[target_id].width);
   }
   return ssa_read(fc, ssa, target_id);
}

static int32_t ssa_read_nba_base(flat_ctx_t *fc, ssa_state_t *ssa,
                                 int32_t target_id)
{
   if (ssa != NULL && ssa->is_seq) {
      ssa_bind_t *b = ssa_find_bind(&ssa->nba_binds, target_id);
      if (b != NULL)
         return b->val_v;
   }
   return ssa_read(fc, ssa, target_id);
}

static void ssa_write(flat_ctx_t *fc, ssa_state_t *ssa, int32_t target_id,
                      int32_t val_v, bool is_nba)
{
   const uint32_t tw = target_width(fc, target_id);
   const bool vsg = fc->r->verts.items[val_v].is_signed != 0;
   val_v = emit_resize(fc, val_v, tw, vsg);
   const bool t2s = (target_id < 0)
      ? fc->locals.items[-target_id - 1].is_two_state
      : fc->r->nets.items[target_id].is_two_state;
   if (t2s)
      val_v = emit_coerce_2s(fc, val_v);

   ssa_bind_list_t *list = (ssa->is_seq && is_nba && target_id >= 0)
      ? &ssa->nba_binds : &ssa->binds;

   ssa_bind_t *b = ssa_find_bind(list, target_id);
   if (b != NULL) {
      if (ssa->is_seq && is_nba && target_id >= 0 && b->written) {
         const int32_t cur_v = emit_net_rd(fc, target_id);
         const int32_t diff_v = emit_binary(fc, CORE_OP_CNEQ, b->val_v, cur_v,
                                            1, false);
         b->pulse_v = (b->pulse_v >= 0)
            ? emit_binary(fc, CORE_OP_OR, b->pulse_v, diff_v, 1, false)
            : diff_v;
         if (!b->pulse_prev_ovf) {
            if (b->n_pulse_prevs < CORE_MAX_PULSE_PREVS)
               b->pulse_prevs[b->n_pulse_prevs++] = b->val_v;
            else
               b->pulse_prev_ovf = true;
         }
      }
      b->val_v = val_v;
      b->def_v = fc->v_const1_1;
      b->written = true;
      if (is_nba)
         b->wrote_nba = true;
      return;
   }

   ssa_bind_t nb = {
      .target_id      = target_id,
      .val_v          = val_v,
      .def_v          = fc->v_const1_1,
      .pulse_v        = -1,
      .n_pulse_prevs  = 0,
      .pulse_prev_ovf = false,
      .written        = true,
      .wrote_nba      = is_nba,
   };
   APUSH(*list, nb);
}

static ssa_state_t ssa_fork(const ssa_state_t *src, int32_t branch_cond_v)
{
   ssa_state_t dst = {
      .is_seq          = src->is_seq,
      .track_path_cond = src->track_path_cond,
      .returned        = src->returned,
      .path_cond_v     = branch_cond_v,
   };
   if (src->binds.count > 0) {
      ARESERVE(dst.binds, src->binds.count);
      memcpy(dst.binds.items, src->binds.items,
             src->binds.count * sizeof(ssa_bind_t));
      dst.binds.count = src->binds.count;
   }
   if (src->nba_binds.count > 0) {
      ARESERVE(dst.nba_binds, src->nba_binds.count);
      memcpy(dst.nba_binds.items, src->nba_binds.items,
             src->nba_binds.count * sizeof(ssa_bind_t));
      dst.nba_binds.count = src->nba_binds.count;
   }
   return dst;
}

static void ssa_free(ssa_state_t *s)
{
   ACLEAR(s->binds);
   ACLEAR(s->nba_binds);
   ACLEAR(s->memwrs);
   ACLEAR(s->viols);
}

static void ssa_merge_bind_list(flat_ctx_t *fc, int32_t cond_v,
                                ssa_bind_list_t *dst,
                                const ssa_bind_list_t *tlist,
                                const ssa_bind_list_t *elist,
                                bool is_nba_list)
{
   // Collect all target_ids written in either branch
   A(int32_t) targets = AINIT;
   for (unsigned i = 0; i < tlist->count; i++) {
      if (tlist->items[i].written)
         APUSH(targets, tlist->items[i].target_id);
   }
   for (unsigned i = 0; i < elist->count; i++) {
      if (!elist->items[i].written)
         continue;
      const int32_t tid = elist->items[i].target_id;
      bool dup = false;
      for (unsigned j = 0; j < targets.count; j++) {
         if (targets.items[j] == tid) { dup = true; break; }
      }
      if (!dup)
         APUSH(targets, tid);
   }

   for (unsigned i = 0; i < targets.count; i++) {
      const int32_t tid = targets.items[i];
      const ssa_bind_t *tb = NULL, *eb = NULL;
      for (unsigned j = 0; j < tlist->count; j++) {
         if (tlist->items[j].target_id == tid) { tb = &tlist->items[j]; break; }
      }
      for (unsigned j = 0; j < elist->count; j++) {
         if (elist->items[j].target_id == tid) { eb = &elist->items[j]; break; }
      }

      int32_t base_v = -1;
      if (tb == NULL || eb == NULL) {
         if (tid >= 0)
            base_v = emit_net_rd(fc, tid);
         else {
            const local_var_t *lv = &(fc->locals.items[-tid - 1]);
            base_v = lv->is_two_state
               ? emit_const_fill(fc, lv->width, 0, 0)
               : emit_const_fill(fc, lv->width, UINT64_MAX, UINT64_MAX);
         }
      }

      const int32_t tval = tb != NULL ? tb->val_v : base_v;
      const int32_t eval = eb != NULL ? eb->val_v : base_v;
      const int32_t tdef = tb != NULL ? tb->def_v : fc->v_const0_1;
      const int32_t edef = eb != NULL ? eb->def_v : fc->v_const0_1;

      const int32_t mval = emit_mux_if(fc, cond_v, tval, eval);
      const int32_t mdef = is_nba_list ? fc->v_const1_1
                                       : emit_mux_if(fc, cond_v, tdef, edef);
      int32_t mpulse = -1;
      int32_t mprevs[CORE_MAX_PULSE_PREVS];
      uint8_t mnprev = 0;
      bool movf = false;
      if (is_nba_list
          && ((tb != NULL && tb->pulse_v >= 0)
              || (eb != NULL && eb->pulse_v >= 0))) {
         const int32_t tp = (tb != NULL && tb->pulse_v >= 0)
            ? tb->pulse_v : fc->v_const0_1;
         const int32_t ep = (eb != NULL && eb->pulse_v >= 0)
            ? eb->pulse_v : fc->v_const0_1;
         mpulse = emit_mux_if(fc, cond_v, tp, ep);
         movf = (tb != NULL && tb->pulse_prev_ovf)
            || (eb != NULL && eb->pulse_prev_ovf);
         if (!movf) {
            const uint8_t nt = tb != NULL ? tb->n_pulse_prevs : 0;
            const uint8_t ne = eb != NULL ? eb->n_pulse_prevs : 0;
            mnprev = MAX(nt, ne);
            const int32_t cur_v = (tid >= 0) ? emit_net_rd(fc, tid) : base_v;
            for (uint8_t k = 0; k < mnprev; k++) {
               const int32_t tv = (k < nt) ? tb->pulse_prevs[k] : cur_v;
               const int32_t ev = (k < ne) ? eb->pulse_prevs[k] : cur_v;
               mprevs[k] = (tv == ev) ? tv : emit_mux_if(fc, cond_v, tv, ev);
            }
         }
      }

      ssa_bind_t *db = ssa_find_bind(dst, tid);
      if (db != NULL) {
         db->val_v = mval;
         db->def_v = mdef;
         db->pulse_v = mpulse;
         db->n_pulse_prevs = mnprev;
         db->pulse_prev_ovf = movf;
         if (mnprev > 0)
            memcpy(db->pulse_prevs, mprevs, mnprev * sizeof(int32_t));
         db->written = true;
      }
      else {
         ssa_bind_t nb = {
            .target_id      = tid,
            .val_v          = mval,
            .def_v          = mdef,
            .pulse_v        = mpulse,
            .n_pulse_prevs  = mnprev,
            .pulse_prev_ovf = movf,
            .written        = true,
         };
         if (mnprev > 0)
            memcpy(nb.pulse_prevs, mprevs, mnprev * sizeof(int32_t));
         APUSH(*dst, nb);
      }
   }

   ACLEAR(targets);
}

////////////////////////////////////////////////////////////////////////////////
// Width / Signedness & Expression Lowering

static inline vlog_node_t sva_resolve_decl(const flat_ctx_t *fc, vlog_node_t d)
{
   if (unlikely(fc->sva_sampled_to_src != NULL && d != NULL)) {
      vlog_node_t src = hash_get(fc->sva_sampled_to_src, canonical_decl(d));
      if (src != NULL)
         return src;
   }
   return d;
}

typedef enum {
   CORE_SVA_SF_NONE = 0,
   CORE_SVA_SF_SAMPLED,
   CORE_SVA_SF_PAST,
   CORE_SVA_SF_ROSE,
   CORE_SVA_SF_FELL,
   CORE_SVA_SF_STABLE,
   CORE_SVA_SF_CHANGED,
} core_sva_sf_t;

static core_sva_sf_t core_sva_sf_kind(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SYS_FCALL)
      return CORE_SVA_SF_NONE;
   const char *nm = istr(vlog_ident(v));
   if (strcmp(nm, "$sampled") == 0)  return CORE_SVA_SF_SAMPLED;
   if (strcmp(nm, "$past") == 0)     return CORE_SVA_SF_PAST;
   if (strcmp(nm, "$rose") == 0)     return CORE_SVA_SF_ROSE;
   if (strcmp(nm, "$fell") == 0)     return CORE_SVA_SF_FELL;
   if (strcmp(nm, "$stable") == 0)   return CORE_SVA_SF_STABLE;
   if (strcmp(nm, "$changed") == 0)  return CORE_SVA_SF_CHANGED;
   return CORE_SVA_SF_NONE;
}

static vlog_node_t core_sva_past_param(vlog_node_t v, int nth)
{
   if (nth >= (int)vlog_params(v))
      return NULL;
   vlog_node_t p = vlog_param(v, nth);
   if (vlog_kind(p) == V_EMPTY || vlog_kind(p) == V_EVENT_CONTROL)
      return NULL;
   return p;
}

static void expr_self_type(flat_ctx_t *fc, blk_env_t *env, vlog_node_t e,
                           uint32_t *w_out, bool *sg_out);
static int32_t lower_expr(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                          vlog_node_t e, uint32_t ctx_w, bool ctx_signed);

static int32_t lower_rhs_expr(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                              vlog_node_t rhs, uint32_t lhs_w)
{
   uint32_t rw = 0;
   bool rsg = false;
   expr_self_type(fc, env, rhs, &rw, &rsg);
   return lower_expr(fc, env, ssa, rhs, MAX(lhs_w, rw), rsg);
}
static void lower_stmt(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                       vlog_node_t s);

static vlog_node_t lookup_struct_member(vlog_node_t st, vlog_node_t mref)
{
   if (st == NULL)
      return NULL;
   if (vlog_has_ident(mref)) {
      ident_t mid = vlog_ident(mref);
      for (unsigned i = 0; i < vlog_decls(st); i++) {
         vlog_node_t d = vlog_decl(st, i);
         if (vlog_has_ident(d) && vlog_ident(d) == mid)
            return d;
      }
   }
   return vlog_has_ref(mref) ? vlog_ref(mref) : NULL;
}

static vlog_node_t safe_expr_type(vlog_node_t v)
{
   if (v == NULL)
      return NULL;
   switch (vlog_kind(v)) {
   case V_REF:
   case V_HIER_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = canonical_decl(vlog_ref(v));
         if (d != NULL && vlog_kind_has_type(vlog_kind(d)) && vlog_has_type(d))
            return vlog_type(d);
      }
      return NULL;
   case V_BIT_SELECT:
      {
         vlog_node_t st = vlog_select_type(v);
         if (st != NULL)
            return st;
         // Handle nested packed V_BIT_SELECT chains (e.g. struct_t [1:0][3:0] a[i][j])
         unsigned total_p = 0;
         vlog_node_t base = v;
         while (base != NULL && vlog_kind(base) == V_BIT_SELECT) {
            total_p += vlog_params(base);
            base = vlog_value(base);
         }
         if (base != NULL && vlog_kind(base) == V_REF && vlog_has_ref(base)) {
            vlog_node_t d = canonical_decl(vlog_ref(base));
            if (d != NULL) {
               switch (vlog_kind(d)) {
               case V_VAR_DECL:
               case V_LOCAL_DECL:
               case V_NET_DECL:
               case V_PORT_DECL:
               case V_TF_PORT_DECL:
               case V_PARAM_DECL:
               case V_LOCALPARAM:
                  {
                     const unsigned nunp = vlog_ranges(d);
                     if (total_p >= nunp)
                        total_p -= nunp;
                     else
                        return NULL;
                  }
                  break;
               default:
                  break;
               }
            }
         }
         vlog_node_t cur_t = unwrap_typedef(safe_expr_type(base));
         unsigned pdim = 0;
         for (unsigned i = 0; i < total_p && cur_t != NULL; i++) {
            if (vlog_kind(cur_t) == V_DATA_TYPE && pdim < vlog_ranges(cur_t))
               advance_packed_dim(&cur_t, &pdim);
            else
               return NULL;
         }
         return (pdim == 0) ? cur_t : NULL;
      }
   case V_PART_SELECT:
      return NULL;
   case V_MEMBER_REF:
      {
         vlog_node_t st = safe_expr_type(vlog_value(v));
         if (st != NULL) {
            st = unwrap_typedef(st);
            if (vlog_kind(st) == V_STRUCT_DECL || vlog_kind(st) == V_UNION_DECL) {
               vlog_node_t md = lookup_struct_member(st, v);
               if (md != NULL && vlog_kind_has_type(vlog_kind(md)) && vlog_has_type(md))
                  return vlog_type(md);
            }
         }
         return NULL;
      }
   case V_PATTERN_EXPR:
      return vlog_has_type(v) ? vlog_type(v) : NULL;
   default:
      return NULL;
   }
}

static void expr_self_type(flat_ctx_t *fc, blk_env_t *env, vlog_node_t e,
                           uint32_t *w_out, bool *sg_out)
{
   if (e == NULL) {
      *w_out = 1;
      *sg_out = false;
      return;
   }

   switch (vlog_kind(e)) {
   case V_NUMBER:
      {
         number_t n = vlog_number(e);
         *w_out = number_width(n);
         *sg_out = number_signed(n);
      }
      return;

   case V_STRING:
      *w_out = MAX(1u, number_width(vlog_number(e)));
      *sg_out = false;
      return;

   case V_REF:
      if (vlog_has_ref(e)) {
         vlog_node_t d = sva_resolve_decl(fc, vlog_ref(e));
         const int32_t lid = lookup_local_id(fc, d);
         if (lid < 0) {
            *w_out = fc->locals.items[-lid - 1].width;
            *sg_out = fc->locals.items[-lid - 1].is_signed;
            return;
         }
         const_val_t *cv = env_lookup_const(env, d);
         if (cv != NULL) {
            *w_out = cv->width;
            *sg_out = cv->is_signed;
            return;
         }
         const int32_t nid = env_lookup_net(env, d);
         if (nid >= 0) {
            const core_net_t *net = &(fc->r->nets.items[core_net_find(fc->r, nid)]);
            *w_out = net->width;
            *sg_out = net->is_signed;
            return;
         }
         if (vlog_kind(d) == V_LOCALPARAM || vlog_kind(d) == V_PARAM_DECL
             || vlog_kind(d) == V_ENUM_NAME) {
            if (vlog_has_type(d) && !is_implicit_data_type(vlog_type(d))) {
               *w_out = MAX(1u, vlog_size(vlog_type(d)));
               *sg_out = vlog_is_signed(d);
               return;
            }
            if (vlog_has_value(d)) {
               expr_self_type(fc, env, vlog_value(d), w_out, sg_out);
               return;
            }
         }
         if (vlog_has_type(d)) {
            *w_out = MAX(1u, vlog_size(vlog_type(d)));
            *sg_out = vlog_is_signed(d);
            return;
         }
      }
      *w_out = 1;
      *sg_out = false;
      return;

   case V_HIER_REF:
      {
         blk_node_t *tbn = resolve_hier_target(fc->idx, env->bn, e);
         vlog_node_t d = find_target_decl(tbn, e);
         if (d != NULL) {
            uint32_t w = 1, md = 0;
            int64_t mlo = 0;
            bool sg = false, ts = false, im = false, mu = true;
            if (decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu) && !im) {
               *w_out = w;
               *sg_out = sg;
               return;
            }
            if (vlog_has_type(d)) {
               *w_out = MAX(1u, vlog_size(vlog_type(d)));
               *sg_out = vlog_is_signed(d);
               return;
            }
         }
         *w_out = 1;
         *sg_out = false;
      }
      return;

   case V_BIT_SELECT:
      {
         vlog_node_t base = vlog_value(e);
         unsigned nparams = vlog_params(e);
         uint32_t bw = 1;
         bool bsg = false;
         bool got_base = false;
         if (vlog_kind(base) == V_REF && vlog_has_ref(base)) {
            unpacked_arr_t *ua = env_lookup_unpacked(env,
                                                     sva_resolve_decl(fc, vlog_ref(base)));
            if (ua != NULL && nparams >= 1) {
               if (nparams == 1) {
                  *w_out = ua->width;
                  *sg_out = ua->is_signed;
                  return;
               }
               bw = ua->width;
               nparams--;
               got_base = true;
            }
            if (!got_base) {
               const int32_t nid = env_lookup_net(env, vlog_ref(base));
               if (nid >= 0) {
                  const core_net_t *net = &(fc->r->nets.items[core_net_find(fc->r, nid)]);
                  if (net->is_mem && nparams >= 1) {
                     if (nparams == 1) {
                        *w_out = net->width;
                        *sg_out = net->is_signed;
                        return;
                     }
                     bw = net->width;
                     nparams--;
                     got_base = true;
                  }
               }
            }
         }
         // Multi-dim packed select or single bit
         if (!got_base)
            expr_self_type(fc, env, base, &bw, &bsg);
         vlog_node_t btype = safe_expr_type(e);
         if (btype != NULL) {
            const uint32_t sz = vlog_size(btype);
            *w_out = sz > 0 ? sz : 1;
            *sg_out = false;
            return;
         }
         // vlog_select_type() returns NULL for multi-dim packed vectors;
         // peel selected packed dimensions from the base type directly.
         vlog_node_t cur_t = safe_expr_type(base);
         unsigned peeled = 0;
         while (peeled < nparams && cur_t != NULL) {
            cur_t = unwrap_typedef(cur_t);
            if (vlog_kind(cur_t) == V_DATA_TYPE && vlog_ranges(cur_t) > 0) {
               const unsigned nr = vlog_ranges(cur_t);
               for (unsigned ri = 0; ri < nr && peeled < nparams; ri++, peeled++) {
                  const uint32_t dsz = vlog_size(vlog_range(cur_t, ri));
                  bw = (dsz > 0 && bw >= dsz) ? (bw / dsz) : 1;
               }
               if (peeled < nparams && vlog_has_type(cur_t))
                  cur_t = vlog_type(cur_t);
               else
                  break;
            }
            else {
               bw = 1;
               break;
            }
         }
         if (peeled < nparams)
            bw = 1;
         *w_out = MAX(1u, bw);
         *sg_out = false;
      }
      return;

   case V_PART_SELECT:
      {
         const unsigned rk = vlog_subkind(e);
         int64_t l = 0, r = 0;
         uint32_t sel_elems = 1;
         if (rk == V_RANGE_CONST) {
            if (blk_eval_const_int(env->bn, vlog_left(e), &l)
                && blk_eval_const_int(env->bn, vlog_right(e), &r))
               sel_elems = (uint32_t)(llabs(l - r) + 1);
         }
         else if (rk == V_RANGE_POS || rk == V_RANGE_NEG) {
            if (blk_eval_const_int(env->bn, vlog_right(e), &r) && r > 0)
               sel_elems = (uint32_t)r;
         }
         // Check if base is multi-dim packed (element width > 1)
         vlog_node_t btype = safe_expr_type(vlog_value(e));
         uint32_t ew = 1;
         if (btype != NULL) {
            btype = unwrap_typedef(btype);
            if (vlog_kind(btype) == V_DATA_TYPE
                && (vlog_ranges(btype) > 1
                    || (vlog_ranges(btype) == 1 && vlog_has_type(btype)))) {
               const uint32_t outer = vlog_size(vlog_range(btype, 0));
               const uint32_t total = vlog_size(btype);
               if (outer > 0 && total >= outer)
                  ew = total / outer;
            }
         }
         *w_out = MAX(1u, sel_elems * ew);
         *sg_out = false;
      }
      return;

   case V_MEMBER_REF:
      {
         vlog_node_t st = safe_expr_type(vlog_value(e));
         if (st != NULL) {
            st = unwrap_typedef(st);
            if (vlog_kind(st) == V_STRUCT_DECL || vlog_kind(st) == V_UNION_DECL) {
               vlog_node_t md = lookup_struct_member(st, e);
               if (md != NULL && vlog_has_type(md)) {
                  *w_out = MAX(1u, vlog_size(vlog_type(md)));
                  *sg_out = vlog_is_signed(md);
                  return;
               }
            }
         }
         *w_out = 1;
         *sg_out = false;
      }
      return;

   case V_CONCAT:
      {
         uint32_t sum = 0;
         for (unsigned i = 0; i < vlog_params(e); i++) {
            uint32_t pw;
            bool psg;
            expr_self_type(fc, env, vlog_param(e, i), &pw, &psg);
            sum += pw;
         }
         int64_t rep = 1;
         if (vlog_has_value(e) && !blk_eval_const_int(env->bn, vlog_value(e), &rep))
            rep = 1;
         *w_out = (rep > 0 && sum > 0) ? (uint32_t)(sum * rep) : 1;
         *sg_out = false;
      }
      return;

   case V_UNARY:
      switch (vlog_subkind(e)) {
      case V_UNARY_NOT:
      case V_UNARY_AND:
      case V_UNARY_OR:
      case V_UNARY_XOR:
      case V_UNARY_NAND:
      case V_UNARY_NOR:
      case V_UNARY_XNOR:
         *w_out = 1;
         *sg_out = false;
         return;
      default:
         expr_self_type(fc, env, vlog_value(e), w_out, sg_out);
         return;
      }

   case V_BINARY:
      switch (vlog_subkind(e)) {
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
      case V_BINARY_WILD_EQ:
      case V_BINARY_WILD_NEQ:
      case V_BINARY_LOG_OR:
      case V_BINARY_LOG_AND:
      case V_BINARY_LT:
      case V_BINARY_LEQ:
      case V_BINARY_GT:
      case V_BINARY_GEQ:
         *w_out = 1;
         *sg_out = false;
         return;
      case V_BINARY_SHIFT_LL:
      case V_BINARY_SHIFT_RL:
      case V_BINARY_SHIFT_LA:
      case V_BINARY_SHIFT_RA:
      case V_BINARY_EXP:
         expr_self_type(fc, env, vlog_left(e), w_out, sg_out);
         return;
      default:
         {
            uint32_t lw, rw;
            bool lsg, rsg;
            expr_self_type(fc, env, vlog_left(e), &lw, &lsg);
            expr_self_type(fc, env, vlog_right(e), &rw, &rsg);
            *w_out = MAX(lw, rw);
            *sg_out = lsg && rsg;
         }
         return;
      }

   case V_COND_EXPR:
      {
         uint32_t lw, rw;
         bool lsg, rsg;
         expr_self_type(fc, env, vlog_left(e), &lw, &lsg);
         expr_self_type(fc, env, vlog_right(e), &rw, &rsg);
         *w_out = MAX(lw, rw);
         *sg_out = lsg && rsg;
      }
      return;

   case V_INSIDE:
      *w_out = 1;
      *sg_out = false;
      return;

   case V_SYS_FCALL:
      switch (vlog_subkind(e)) {
      case V_SYSTF_SIGNED:
         if (vlog_params(e) > 0)
            expr_self_type(fc, env, vlog_param(e, 0), w_out, sg_out);
         else
            *w_out = 1;
         *sg_out = true;
         return;
      case V_SYSTF_UNSIGNED:
         if (vlog_params(e) > 0)
            expr_self_type(fc, env, vlog_param(e, 0), w_out, sg_out);
         else
            *w_out = 1;
         *sg_out = false;
         return;
      case V_SYSTF_CLOG2:
      case V_SYSTF_BITS:
         *w_out = 32;
         *sg_out = true;
         return;
      default:
         if (unlikely(fc->in_sva_leaf)) {
            const core_sva_sf_t sf = core_sva_sf_kind(e);
            if ((sf == CORE_SVA_SF_SAMPLED || sf == CORE_SVA_SF_PAST)
                && vlog_params(e) >= 1) {
               expr_self_type(fc, env, vlog_param(e, 0), w_out, sg_out);
               return;
            }
            if (sf == CORE_SVA_SF_ROSE || sf == CORE_SVA_SF_FELL
                || sf == CORE_SVA_SF_STABLE || sf == CORE_SVA_SF_CHANGED) {
               *w_out = 1;
               *sg_out = false;
               return;
            }
         }
         {
            int64_t qv = 0;
            if (eval_const_array_query(env->bn, e, &qv)) {
               *w_out = 32;
               *sg_out = true;
               return;
            }
         }
         *w_out = 32;
         *sg_out = false;
         return;
      }

   case V_CAST:
      switch (vlog_subkind(e)) {
      case V_CAST_SIGN:
         expr_self_type(fc, env, vlog_value(e), w_out, sg_out);
         *sg_out = !!(vlog_flags(e) & VLOG_F_SIGNED);
         return;
      case V_CAST_WIDTH:
         {
            int64_t cw = 1;
            expr_self_type(fc, env, vlog_value(e), w_out, sg_out);
            if (blk_eval_const_int(env->bn, vlog_left(e), &cw) && cw > 0)
               *w_out = (uint32_t)cw;
         }
         return;
      case V_CAST_TYPE:
      case V_CAST_TYPEREF:
         if (vlog_has_type(e)) {
            *w_out = MAX(1u, vlog_size(vlog_type(e)));
            *sg_out = vlog_is_signed(vlog_type(e));
            return;
         }
         expr_self_type(fc, env, vlog_value(e), w_out, sg_out);
         return;
      default:
         expr_self_type(fc, env, vlog_value(e), w_out, sg_out);
         return;
      }

   case V_USER_FCALL:
      if (vlog_has_ref(e) && vlog_kind(vlog_ref(e)) == V_FUNC_DECL) {
         vlog_node_t fn = vlog_ref(e);
         if (vlog_has_type(fn)) {
            *w_out = MAX(1u, vlog_size(vlog_type(fn)));
            *sg_out = vlog_is_signed(fn);
            return;
         }
      }
      *w_out = 32;
      *sg_out = false;
      return;

   case V_PREFIX:
   case V_POSTFIX:
      expr_self_type(fc, env, vlog_target(e), w_out, sg_out);
      return;

   case V_PATTERN_EXPR:
      if (vlog_has_type(e)) {
         *w_out = MAX(1u, vlog_size(vlog_type(e)));
         *sg_out = vlog_is_signed(vlog_type(e));
      }
      else {
         *w_out = 1;
         *sg_out = false;
      }
      return;

   default:
      *w_out = 1;
      *sg_out = false;
      return;
   }
}

// Compute LSB bit offset (either static signed offset or dynamic signed vertex)
// for a packed select step on a value of `cur_w` bits and type `cur_type`.
static bool compute_packed_index(flat_ctx_t *fc, blk_env_t *env,
                                 ssa_state_t *ssa, vlog_node_t idx_expr,
                                 int64_t dl, int64_t dr, uint32_t dsz,
                                 uint32_t elem_w,
                                 bool *is_static, int64_t *static_off,
                                 int32_t *dyn_off_v)
{
   (void)dsz;
   int64_t iv;
   if (blk_eval_const_int(env->bn, idx_expr, &iv)) {
      const int64_t pos = (dl >= dr) ? (iv - dr) : (dr - iv);
      *is_static = true;
      *static_off = pos * (int64_t)elem_w;
      *dyn_off_v = -1;
      return true;
   }

   // Try lowering idx_expr — might fold to const via SSA loop variable!
   uint32_t iw;
   bool isg;
   expr_self_type(fc, env, idx_expr, &iw, &isg);
   const int32_t iv_v = lower_expr(fc, env, ssa, idx_expr, iw, isg);
   uint64_t ca, cb;
   if (vert_is_const1(fc, iv_v, &ca, &cb) && cb == 0) {
      const int64_t civ = isg ? sext64(ca, iw) : (int64_t)ca;
      const int64_t pos = (dl >= dr) ? (civ - dr) : (dr - civ);
      *is_static = true;
      *static_off = pos * (int64_t)elem_w;
      *dyn_off_v = -1;
      return true;
   }

   // Dynamic signed bit offset: pos = (dl >= dr) ? (idx - dr) : (dr - idx); off = pos * elem_w
   // Widen unsigned indices by 1 bit so the sign bit is always 0 before any subtraction.
   const uint32_t calc_w = isg ? MAX(iw, 32u) : MAX(iw + 1u, 32u);
   int32_t idx32 = emit_resize(fc, iv_v, calc_w, isg);
   int32_t pos_v;
   if (dl >= dr) {
      if (dr == 0)
         pos_v = idx32;
      else
         pos_v = emit_binary(fc, CORE_OP_SUB, idx32,
                             emit_const_u64(fc, calc_w, (uint64_t)dr, 0, true),
                             calc_w, true);
   }
   else {
      pos_v = emit_binary(fc, CORE_OP_SUB,
                          emit_const_u64(fc, calc_w, (uint64_t)dr, 0, true),
                          idx32, calc_w, true);
   }
   if (elem_w > 1)
      pos_v = emit_binary(fc, CORE_OP_MUL, pos_v,
                          emit_const_u64(fc, calc_w, elem_w, 0, true),
                          calc_w, true);
   *is_static = false;
   *static_off = 0;
   *dyn_off_v = pos_v;
   return true;
}

static int32_t lower_select_read(flat_ctx_t *fc, blk_env_t *env,
                                 ssa_state_t *ssa, vlog_node_t e)
{
   vlog_node_t steps[16];
   int nsteps = 0;
   vlog_node_t cur = e;
   while (cur != NULL && (vlog_kind(cur) == V_BIT_SELECT
                          || vlog_kind(cur) == V_PART_SELECT
                          || vlog_kind(cur) == V_MEMBER_REF)) {
      if (nsteps >= 16)
         return emit_opaque(fc, 1, "deep select", e, env->bn->block);
      steps[nsteps++] = cur;
      cur = vlog_value(cur);
   }

   int32_t base_v = -1;
   int32_t sel_net_id = -1;
   uint32_t cur_w = 1;
   vlog_node_t cur_type = NULL;
   int32_t mem_id = -1;
   unpacked_arr_t *ua = NULL;
   unsigned packed_dim = 0;
   bool base_2s = fc->r->two_state_mode;

   // Check if base is a procedural local var, unpacked 1D memory, or module net
   if (cur != NULL && vlog_kind(cur) == V_REF && vlog_has_ref(cur)) {
      vlog_node_t ref_d = sva_resolve_decl(fc, vlog_ref(cur));
      const int32_t lid = lookup_local_id(fc, ref_d);
      if (lid < 0) {
         base_v = ssa_read(fc, ssa, lid);
         cur_w = fc->locals.items[-lid - 1].width;
         base_2s |= fc->locals.items[-lid - 1].is_two_state;
         vlog_node_t ldecl = fc->locals.items[-lid - 1].decl;
         if (vlog_has_type(ldecl))
            cur_type = unwrap_typedef(vlog_type(ldecl));
      }
      else if ((ua = env_lookup_unpacked(env, ref_d)) != NULL) {
         cur_w = ua->width;
         cur_type = unwrap_typedef(vlog_type(ua->decl));
         if (cur_type != NULL)
            base_2s |= vlog_is_two_state(cur_type);
      }
      else {
         const int32_t nid = env_lookup_net(env, ref_d);
         if (nid >= 0) {
            const int32_t c_nid = core_net_find(fc->r, nid);
            const core_net_t *net = &(fc->r->nets.items[c_nid]);
            base_2s |= net->is_two_state;
            if (net->is_mem) {
               mem_id = c_nid;
               cur_w = net->width;
               cur_type = unwrap_typedef(vlog_type(fc->r->nets.items[nid].decl));
            }
            else {
               sel_net_id = c_nid;
               base_v = ssa_read(fc, ssa, c_nid);
               cur_w = net->width;
               cur_type = unwrap_typedef(vlog_type(fc->r->nets.items[nid].decl));
            }
         }
      }
   }

   if (base_v < 0 && mem_id < 0 && ua == NULL) {
      uint32_t bw;
      bool bsg;
      expr_self_type(fc, env, cur, &bw, &bsg);
      base_v = lower_expr(fc, env, ssa, cur, bw, bsg);
      cur_w = fc->r->verts.items[base_v].width;
      cur_type = safe_expr_type(cur);
      if (cur_type != NULL)
         base_2s |= vlog_is_two_state(cur_type);
   }

   for (int si = nsteps - 1; si >= 0; si--) {
      vlog_node_t step = steps[si];
      cur_type = unwrap_typedef(cur_type);
      const vlog_kind_t sk = vlog_kind(step);

      if (sk == V_BIT_SELECT) {
         for (unsigned p = 0; p < vlog_params(step); p++) {
            vlog_node_t idx_e = vlog_param(step, p);
            if (ua != NULL) {
               int64_t iv;
               bool is_st = blk_eval_const_int(env->bn, idx_e, &iv);
               int32_t idx_v = -1;
               uint32_t idx_w = 1;
               bool idx_sg = false;
               if (!is_st) {
                  expr_self_type(fc, env, idx_e, &idx_w, &idx_sg);
                  idx_v = lower_expr(fc, env, ssa, idx_e, idx_w, idx_sg);
                  uint64_t ca, cb;
                  if (vert_is_const1(fc, idx_v, &ca, &cb) && cb == 0) {
                     iv = idx_sg ? sext64(ca, idx_w) : (int64_t)ca;
                     is_st = true;
                  }
               }
               if (is_st) {
                  const int64_t ep = iv - ua->lo;
                  if (ep < 0 || (uint64_t)ep >= ua->depth)
                     base_v = emit_oob_fill(fc, ua->width, base_2s);
                  else
                     base_v = ssa_read_expr(fc, ssa,
                                            core_net_find(fc->r, ua->base_net_id + (int32_t)ep));
               }
               else {
                  // Dynamic read of scalarised unpacked array -> CASE_SEL
                  const uint32_t cw = MAX(idx_w, 64u);
                  const int32_t cidx = emit_resize(fc, idx_v, cw, idx_sg);
                  const int32_t def_x = emit_oob_fill(fc, ua->width, base_2s);
                  A(int32_t) preds = AINIT;
                  A(int32_t) vals = AINIT;
                  ARESERVE(preds, ua->depth);
                  ARESERVE(vals, ua->depth);
                  for (uint32_t k = 0; k < ua->depth; k++) {
                     const int32_t kv = emit_const_u64(fc, cw,
                                                       (uint64_t)(ua->lo + (int64_t)k),
                                                       0, true);
                     APUSH(preds, emit_binary(fc, CORE_OP_EQ, cidx, kv, 1, true));
                     APUSH(vals, ssa_read_expr(fc, ssa,
                                               core_net_find(fc->r, ua->base_net_id + (int32_t)k)));
                  }
                  const int32_t cid = alloc_vert(fc, CORE_OP_CASE_SEL,
                                                 ua->width, ua->is_signed, false);
                  core_vert_t *cv = &(fc->r->verts.items[cid]);
                  cv->arg_off = fc->r->arg_pool.count;
                  cv->nargs = 1 + 2 * ua->depth;
                  APUSH(fc->r->arg_pool, def_x);
                  for (uint32_t k = 0; k < ua->depth; k++) {
                     APUSH(fc->r->arg_pool, preds.items[k]);
                     APUSH(fc->r->arg_pool, vals.items[k]);
                  }
                  ACLEAR(preds);
                  ACLEAR(vals);
                  base_v = cid;
               }
               ua = NULL;
               continue;
            }
            if (mem_id >= 0) {
               const core_net_t *mem = &(fc->r->nets.items[mem_id]);
               uint32_t iw;
               bool isg;
               expr_self_type(fc, env, idx_e, &iw, &isg);
               int32_t addr_v = lower_expr(fc, env, ssa, idx_e, iw, isg);
               if (mem->mem_lo != 0) {
                  const uint32_t aw = MAX(iw, 64u);
                  addr_v = emit_binary(fc, CORE_OP_SUB,
                                       emit_resize(fc, addr_v, aw, isg),
                                       emit_const_u64(fc, aw, (uint64_t)mem->mem_lo, 0, true),
                                       aw, true);
               }
               else if (isg && iw < 64u) {
                  addr_v = emit_resize(fc, addr_v, 64u, true);
               }
               base_v = emit_mem_rd(fc, mem_id, addr_v);
               if (base_2s)
                  fc->r->verts.items[base_v].flags |= CORE_VERT_OOB_ZERO;
               mem_id = -1;
               continue;
            }

            int64_t dl = (int64_t)cur_w - 1, dr = 0;
            uint32_t dsz = cur_w;
            if (cur_type != NULL && vlog_kind(cur_type) == V_DATA_TYPE
                && packed_dim < vlog_ranges(cur_type)) {
               vlog_node_t r = vlog_range(cur_type, packed_dim);
               dsz = vlog_size(r);
               vlog_bounds(r, &dl, &dr);
               advance_packed_dim(&cur_type, &packed_dim);
            }
            else
               advance_packed_dim(&cur_type, &packed_dim);

            const uint32_t ew = (dsz > 0 && cur_w >= dsz) ? (cur_w / dsz) : 1;
            bool is_st = false;
            int64_t st_off = 0;
            int32_t dyn_off = -1;
            compute_packed_index(fc, env, ssa, idx_e, dl, dr, dsz, ew,
                                 &is_st, &st_off, &dyn_off);
            if (is_st) {
               base_v = emit_extract_oob(fc, base_v, st_off, ew, base_2s);
            }
            else {
               const int32_t id = alloc_vert(fc, CORE_OP_DYN_EXTRACT, ew,
                                             false, false);
               fc->r->verts.items[id].a = base_v;
               fc->r->verts.items[id].b = dyn_off;
               if (base_2s)
                  fc->r->verts.items[id].flags |= CORE_VERT_OOB_ZERO;
               base_v = id;
            }
            cur_w = ew;
            if (cur_type != NULL && packed_dim == 0)
               base_2s = fc->r->two_state_mode || vlog_is_two_state(cur_type);
         }
      }
      else if (sk == V_PART_SELECT) {
         if (mem_id >= 0)
            return emit_opaque(fc, 1, "unpacked part select", step, env->bn->block);

         int64_t dl = (int64_t)cur_w - 1, dr = 0;
         uint32_t dsz = cur_w;
         if (cur_type != NULL && vlog_kind(cur_type) == V_DATA_TYPE
             && packed_dim < vlog_ranges(cur_type)) {
            vlog_node_t r = vlog_range(cur_type, packed_dim);
            dsz = vlog_size(r);
            vlog_bounds(r, &dl, &dr);
         }
         const uint32_t ew = (dsz > 0 && cur_w >= dsz) ? (cur_w / dsz) : 1;
         const unsigned rk = vlog_subkind(step);

         if (rk == V_RANGE_CONST) {
            int64_t sl = 0, sr = 0;
            if (!blk_eval_const_int(env->bn, vlog_left(step), &sl)
                || !blk_eval_const_int(env->bn, vlog_right(step), &sr))
               return emit_opaque(fc, 1, "non-const range", step, env->bn->block);
            const int64_t p0 = (dl >= dr) ? (sl - dr) : (dr - sl);
            const int64_t p1 = (dl >= dr) ? (sr - dr) : (dr - sr);
            const int64_t plo = MIN(p0, p1), phi = MAX(p0, p1);
            const uint32_t sw = (uint32_t)(phi - plo + 1) * ew;
            base_v = emit_extract_oob(fc, base_v, plo * (int64_t)ew, sw, base_2s);
            cur_w = sw;
         }
         else if (rk == V_RANGE_POS || rk == V_RANGE_NEG) {
            int64_t sw_elems = 1;
            if (!blk_eval_const_int(env->bn, vlog_right(step), &sw_elems)
                || sw_elems <= 0)
               return emit_opaque(fc, 1, "non-const indexed width", step,
                                  env->bn->block);
            const uint32_t sw = (uint32_t)sw_elems * ew;
            bool is_st = false;
            int64_t st_off = 0;
            int32_t dyn_off = -1;
            compute_packed_index(fc, env, ssa, vlog_left(step), dl, dr, dsz, ew,
                                 &is_st, &st_off, &dyn_off);
            // Adjust for ascending/descending +: / -:
            const bool need_sub = (rk == V_RANGE_NEG && dl >= dr)
               || (rk == V_RANGE_POS && dl < dr);
            if (is_st) {
               const int64_t lo = need_sub
                  ? (st_off - (int64_t)(sw_elems - 1) * ew) : st_off;
               base_v = emit_extract_oob(fc, base_v, lo, sw, base_2s);
            }
            else {
               if (need_sub && sw_elems > 1) {
                  const uint32_t ow = fc->r->verts.items[dyn_off].width;
                  dyn_off = emit_binary(fc, CORE_OP_SUB, dyn_off,
                                        emit_const_u64(fc, ow,
                                                       (uint64_t)(sw_elems - 1) * ew,
                                                       0, true),
                                        ow, true);
               }
               const int32_t id = alloc_vert(fc, CORE_OP_DYN_EXTRACT, sw,
                                             false, false);
               fc->r->verts.items[id].a = base_v;
               fc->r->verts.items[id].b = dyn_off;
               if (base_2s)
                  fc->r->verts.items[id].flags |= CORE_VERT_OOB_ZERO;
               base_v = id;
            }
            cur_w = sw;
         }
         else
            return emit_opaque(fc, 1, "unknown part select", step, env->bn->block);
         packed_dim++;
      }
      else if (sk == V_MEMBER_REF) {
         if (cur_type == NULL || (vlog_kind(cur_type) != V_STRUCT_DECL
                                  && vlog_kind(cur_type) != V_UNION_DECL))
            return emit_opaque(fc, 1, "non-struct member", step, env->bn->block);
         vlog_node_t md = lookup_struct_member(cur_type, step);
         if (md == NULL || !vlog_has_type(md))
            return emit_opaque(fc, 1, "missing struct member", step, env->bn->block);
         const uint32_t mw = MAX(1u, vlog_size(vlog_type(md)));
         const uint32_t moff_msb = vlog_kind(cur_type) == V_UNION_DECL
            ? 0 : vlog_packed_offset(cur_type, md);
         const uint32_t moff_lsb = cur_w >= moff_msb + mw
            ? (cur_w - (moff_msb + mw)) : 0;
         base_v = emit_extract(fc, base_v, moff_lsb, mw);
         cur_w = mw;
         cur_type = vlog_type(md);
         // A two-state member of a four-state packed structure or union
         // reads X and Z bits as zero (IEEE 1800-2017 7.2.1, 7.3.1)
         if (vlog_is_two_state(cur_type))
            base_v = emit_coerce_2s(fc, base_v);
         base_2s = fc->r->two_state_mode || vlog_is_two_state(cur_type);
         packed_dim = 0;
      }
   }

   if (base_v < 0)
      return emit_opaque(fc, cur_w, "incomplete mem select", e, env->bn->block);

   if (sel_net_id >= 0 && fc->in_comb_always
       && (ssa == NULL || ssa_find_bind(&ssa->binds, sel_net_id) == NULL)) {
      const core_net_t *snet = &(fc->r->nets.items[sel_net_id]);
      const core_vert_t *bv = &(fc->r->verts.items[base_v]);
      if (bv->op == CORE_OP_EXTRACT && bv->a >= 0
          && fc->r->verts.items[bv->a].op == CORE_OP_NET_RD
          && fc->r->verts.items[bv->a].a == sel_net_id
          && bv->bit_lo + bv->width <= snet->width) {
         record_comb_rbw(fc, sel_net_id, bv->bit_lo, bv->width);
      }
      else {
         record_comb_rbw(fc, sel_net_id, 0, snet->width);
      }
   }
   return base_v;
}

static int32_t lower_user_fcall(flat_ctx_t *fc, blk_env_t *env,
                                ssa_state_t *ssa, vlog_node_t call)
{
   if (!vlog_has_ref(call) || vlog_kind(vlog_ref(call)) != V_FUNC_DECL)
      return emit_opaque(fc, 32, "unknown fcall", call, env->bn->block);

   vlog_node_t fn = vlog_ref(call);
   if (fc->func_depth >= CORE_MAX_FUNC_DEPTH)
      return emit_opaque(fc, 32, "func depth limit", call, env->bn->block);

   for (unsigned i = 0; i < fc->func_depth; i++) {
      if (fc->active_funcs[i] == fn)
         return emit_opaque(fc, 32, "recursive func", call, env->bn->block);
   }

   // Check ports and return type are pure packed inputs
   if (vlog_has_type(fn) && !type_is_supported_packed(vlog_type(fn)))
      return emit_opaque(fc, 32, "unsupported fcall return", call, env->bn->block);
   const unsigned nports = vlog_ports(fn);
   for (unsigned i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(fn, i);
      if (vlog_kind(p) == V_TF_PORT_DECL && vlog_subkind(p) != V_PORT_INPUT)
         return emit_opaque(fc, 32, "non-input func port", call, env->bn->block);
      if (vlog_ranges(p) > 0
          || (vlog_has_type(p) && !type_is_supported_packed(vlog_type(p))))
         return emit_opaque(fc, 32, "unpacked func port", call, env->bn->block);
   }

   const uint32_t ret_w = vlog_has_type(fn) ? MAX(1u, vlog_size(vlog_type(fn))) : 32;
   const bool ret_sg = vlog_is_signed(fn);
   const bool ret_2s = vlog_has_type(fn) ? vlog_is_two_state(vlog_type(fn)) : false;

   // Evaluate arguments in caller SSA state before switching local scope
   A(int32_t) arg_vals = AINIT;
   const unsigned nargs = vlog_params(call);
   for (unsigned i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(fn, i);
      const uint32_t pw = vlog_has_type(p) ? MAX(1u, vlog_size(vlog_type(p))) : 32;
      const bool psg = vlog_is_signed(p);
      int32_t av;
      if (i < nargs && vlog_kind(vlog_param(call, i)) != V_EMPTY)
         av = lower_expr(fc, env, ssa, vlog_param(call, i), pw, psg);
      else if (vlog_has_value(p))
         av = lower_expr(fc, env, ssa, vlog_value(p), pw, psg);
      else
         av = emit_const_fill(fc, pw, UINT64_MAX, UINT64_MAX);
      av = emit_resize(fc, av, pw, psg);
      APUSH(arg_vals, av);
   }

   // Save caller local map & create fresh local scope for function
   hash_t *saved_local_map = fc->local_map;
   const int32_t saved_ret_id = fc->cur_func_ret_id;
   fc->local_map = hash_new(16);
   fc->active_funcs[fc->func_depth++] = fn;

   ssa_state_t fssa = {
      .is_seq          = false,
      .track_path_cond = (ssa != NULL && ssa->track_path_cond)
                         || vlog_stmt_unique_kind(fn) != 0,
      .path_cond_v     = (ssa != NULL) ? ssa->path_cond_v : -1,
   };

   // Return variable bound to fn itself
   const int32_t ret_lid = add_local_var(fc, fn, ret_w, ret_sg, ret_2s);
   fc->cur_func_ret_id = ret_lid;

   // Bind ports
   for (unsigned i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(fn, i);
      const uint32_t pw = vlog_has_type(p) ? MAX(1u, vlog_size(vlog_type(p))) : 32;
      const bool psg = vlog_is_signed(p);
      const bool p2s = vlog_has_type(p) ? vlog_is_two_state(vlog_type(p)) : false;
      const int32_t plid = add_local_var(fc, p, pw, psg, p2s);
      ssa_write(fc, &fssa, plid, arg_vals.items[i], false);
   }
   ACLEAR(arg_vals);

   // Bind local decls
   for (unsigned i = 0; i < vlog_decls(fn); i++) {
      vlog_node_t d = vlog_decl(fn, i);
      if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
         const uint32_t dw = vlog_has_type(d) ? MAX(1u, vlog_size(vlog_type(d))) : 32;
         const bool dsg = vlog_is_signed(d);
         const bool d2s = vlog_has_type(d) ? vlog_is_two_state(vlog_type(d)) : false;
         const int32_t dlid = add_local_var(fc, d, dw, dsg, d2s);
         if (vlog_has_value(d)) {
            int32_t iv = lower_rhs_expr(fc, env, &fssa, vlog_value(d), dw);
            ssa_write(fc, &fssa, dlid, iv, false);
         }
      }
   }

   for (unsigned i = 0; i < vlog_stmts(fn) && !fssa.returned; i++)
      lower_stmt(fc, env, &fssa, vlog_stmt(fn, i));

   const int32_t res = ssa_read(fc, &fssa, ret_lid);
   if (ssa != NULL) {
      for (unsigned i = 0; i < fssa.viols.count; i++)
         APUSH(ssa->viols, fssa.viols.items[i]);
   }
   ssa_free(&fssa);
   hash_free(fc->local_map);
   fc->local_map = saved_local_map;
   fc->cur_func_ret_id = saved_ret_id;
   fc->func_depth--;
   return emit_resize(fc, res, ret_w, ret_sg);
}

static int32_t lower_packed_default(flat_ctx_t *fc, blk_env_t *env,
                                    ssa_state_t *ssa, vlog_node_t dt,
                                    vlog_node_t def_expr)
{
   dt = unwrap_typedef(dt);
   if (dt == NULL)
      return lower_rhs_expr(fc, env, ssa, def_expr, 1);

   const bool is_2s = fc->r->two_state_mode || vlog_is_two_state(dt);

   if (vlog_kind(dt) == V_STRUCT_DECL) {
      const unsigned ndecls = vlog_decls(dt);
      if (ndecls == 0)
         return fc->v_const0_1;
      int32_t *parts LOCAL = xmalloc_array(ndecls, sizeof(int32_t));
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t f = vlog_decl(dt, i);
         parts[i] = lower_packed_default(fc, env, ssa, vlog_type(f), def_expr);
      }
      int32_t res = emit_concat(fc, parts, ndecls);
      return is_2s ? emit_coerce_2s(fc, res) : res;
   }

   if (vlog_kind(dt) == V_DATA_TYPE && vlog_ranges(dt) > 0) {
      const unsigned nr = vlog_ranges(dt);
      vlog_node_t inner =
         vlog_has_type(dt) ? unwrap_typedef(vlog_type(dt)) : NULL;
      const bool inner_compound = inner != NULL
         && (vlog_kind(inner) == V_STRUCT_DECL
             || (vlog_kind(inner) == V_DATA_TYPE && vlog_ranges(inner) > 0));
      if (nr > 1 || inner_compound) {
         const unsigned outer = inner_compound ? nr : nr - 1;
         uint32_t count = 1;
         for (unsigned i = 0; i < outer; i++)
            count *= MAX(1u, vlog_size(vlog_range(dt, i)));
         const uint32_t total_w = MAX(1u, vlog_size(dt));
         const uint32_t leaf_w = MAX(1u, total_w / count);
         int32_t leaf_v = inner_compound
            ? lower_packed_default(fc, env, ssa, inner, def_expr)
            : emit_resize(fc, lower_rhs_expr(fc, env, ssa, def_expr, leaf_w),
                          leaf_w, false);
         int32_t *parts LOCAL = xmalloc_array(count, sizeof(int32_t));
         for (uint32_t i = 0; i < count; i++)
            parts[i] = leaf_v;
         int32_t res = emit_concat(fc, parts, count);
         return is_2s ? emit_coerce_2s(fc, res) : res;
      }
   }

   const uint32_t w = MAX(1u, vlog_size(dt));
   int32_t v = emit_resize(fc, lower_rhs_expr(fc, env, ssa, def_expr, w),
                           w, false);
   return is_2s ? emit_coerce_2s(fc, v) : v;
}

static int32_t lower_pattern_expr(flat_ctx_t *fc, blk_env_t *env,
                                  ssa_state_t *ssa, vlog_node_t e)
{
   if (!vlog_has_type(e))
      return emit_opaque(fc, 1, "untyped assign pattern", e, env->bn->block);

   vlog_node_t dt = unwrap_typedef(vlog_type(e));
   if (dt == NULL || !type_is_supported_packed(dt))
      return emit_opaque(fc, 1, "unsupported assign pattern type", e,
                         env->bn->block);

   const uint32_t total_w = MAX(1u, vlog_size(dt));
   const bool is_2s = fc->r->two_state_mode || vlog_is_two_state(dt);

   // Expand replication items (subkind == 2)
   A(vlog_node_t) items = AINIT;
   const unsigned np = vlog_params(e);
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t item = vlog_param(e, i);
      if (vlog_subkind(item) == 2) {
         int64_t reps = 0;
         if (!blk_eval_const_int(env->bn, vlog_left(item), &reps) || reps < 0) {
            ACLEAR(items);
            return emit_opaque(fc, total_w, "bad pattern replication", item,
                               env->bn->block);
         }
         vlog_node_t list = vlog_right(item);
         for (int64_t r = 0; r < reps; r++) {
            for (unsigned k = 0; k < vlog_params(list); k++)
               APUSH(items, vlog_param(list, k));
         }
      }
      else
         APUSH(items, item);
   }

   vlog_node_t def_expr = NULL;
   for (unsigned i = 0; i < items.count; i++) {
      vlog_node_t item = items.items[i];
      if (!vlog_has_left(item) && vlog_subkind(item) != 0)
         def_expr = vlog_right(item);
   }

   int32_t res = -1;
   if (vlog_kind(dt) == V_STRUCT_DECL) {
      const unsigned ndecls = vlog_decls(dt);
      int32_t *parts LOCAL = xmalloc_array(MAX(1u, ndecls), sizeof(int32_t));
      for (unsigned f = 0; f < ndecls; f++) {
         vlog_node_t fd = vlog_decl(dt, f);
         vlog_node_t fdt = vlog_type(fd);
         const uint32_t fw = MAX(1u, vlog_size(fdt));
         vlog_node_t matched = NULL;
         for (unsigned i = 0; i < items.count; i++) {
            vlog_node_t item = items.items[i];
            if (!vlog_has_left(item) && vlog_subkind(item) == 0) {
               if (i == f) { matched = vlog_right(item); break; }
            }
            else if (vlog_has_left(item)) {
               vlog_node_t key = vlog_left(item);
               if (vlog_has_ref(key) ? fd == vlog_ref(key)
                   : (vlog_has_ident(key) && vlog_ident(fd) == vlog_ident(key))) {
                  matched = vlog_right(item);
                  break;
               }
            }
         }
         if (matched != NULL) {
            parts[f] = emit_resize(fc, lower_rhs_expr(fc, env, ssa, matched, fw),
                                   fw, false);
            if (vlog_is_two_state(fdt))
               parts[f] = emit_coerce_2s(fc, parts[f]);
         }
         else if (def_expr != NULL)
            parts[f] = lower_packed_default(fc, env, ssa, fdt, def_expr);
         else
            parts[f] = is_2s ? emit_const_fill(fc, fw, 0, 0)
                             : emit_const_fill(fc, fw, UINT64_MAX, UINT64_MAX);
      }
      res = emit_concat(fc, parts, ndecls);
   }
   else if (vlog_kind(dt) == V_UNION_DECL) {
      const unsigned ndecls = vlog_decls(dt);
      res = is_2s ? emit_const_fill(fc, total_w, 0, 0)
                  : emit_const_fill(fc, total_w, UINT64_MAX, UINT64_MAX);
      for (unsigned f = 0; f < ndecls; f++) {
         vlog_node_t fd = vlog_decl(dt, f);
         vlog_node_t fdt = vlog_type(fd);
         const uint32_t fw = MAX(1u, vlog_size(fdt));
         vlog_node_t matched = NULL;
         for (unsigned i = 0; i < items.count; i++) {
            vlog_node_t item = items.items[i];
            if (!vlog_has_left(item) && vlog_subkind(item) == 0) {
               if (i == f) { matched = vlog_right(item); break; }
            }
            else if (vlog_has_left(item)) {
               vlog_node_t key = vlog_left(item);
               if (vlog_has_ref(key) ? fd == vlog_ref(key)
                   : (vlog_has_ident(key) && vlog_ident(fd) == vlog_ident(key))) {
                  matched = vlog_right(item);
                  break;
               }
            }
         }
         if (matched != NULL) {
            int32_t fv = lower_rhs_expr(fc, env, ssa, matched, fw);
            res = emit_part_insert(fc, res, total_w - fw, fw, fv);
            break;
         }
      }
   }
   else if (vlog_kind(dt) == V_DATA_TYPE && vlog_ranges(dt) > 0) {
      vlog_node_t dim = vlog_range(dt, 0);
      int64_t dl = 0, dr = 0;
      const uint32_t nelems = vlog_size(dim);
      if (nelems == 0 || !vlog_bounds(dim, &dl, &dr) || total_w < nelems) {
         ACLEAR(items);
         return emit_opaque(fc, total_w, "bad packed array pattern", e,
                            env->bn->block);
      }
      const uint32_t ew = total_w / nelems;
      const unsigned nr = vlog_ranges(dt);
      vlog_node_t inner =
         vlog_has_type(dt) ? unwrap_typedef(vlog_type(dt)) : NULL;
      const bool inner_compound = inner != NULL
         && (vlog_kind(inner) == V_STRUCT_DECL
             || (vlog_kind(inner) == V_DATA_TYPE && vlog_ranges(inner) > 0));

      unsigned *keys LOCAL = xmalloc_array(MAX(1u, items.count),
                                           sizeof(unsigned));
      for (unsigned j = 0; j < items.count; j++) {
         vlog_node_t item = items.items[j];
         keys[j] = UINT_MAX;
         if (!vlog_has_left(item) && vlog_subkind(item) == 0)
            keys[j] = j;
         else if (vlog_has_left(item)) {
            int64_t iv = 0;
            if (blk_eval_const_int(env->bn, vlog_left(item), &iv)) {
               const int64_t pos = (dl >= dr) ? (dl - iv) : (iv - dl);
               if (pos >= 0 && (uint64_t)pos < nelems)
                  keys[j] = (unsigned)pos;
            }
         }
      }

      int32_t *parts LOCAL = xmalloc_array(nelems, sizeof(int32_t));
      for (uint32_t i = 0; i < nelems; i++) {
         vlog_node_t matched = NULL;
         for (unsigned j = 0; j < items.count; j++) {
            if (keys[j] == i) {
               matched = vlog_right(items.items[j]);
               break;
            }
         }
         if (matched != NULL)
            parts[i] = emit_resize(fc, lower_rhs_expr(fc, env, ssa, matched, ew),
                                   ew, false);
         else if (def_expr != NULL) {
            if (nr > 2 || inner_compound) {
               const unsigned outer = inner_compound ? nr - 1 : nr - 2;
               uint32_t sub = 1;
               for (unsigned k = 1; k <= outer; k++)
                  sub *= MAX(1u, vlog_size(vlog_range(dt, k)));
               const uint32_t sw = MAX(1u, ew / sub);
               int32_t sv = inner_compound
                  ? lower_packed_default(fc, env, ssa, inner, def_expr)
                  : emit_resize(fc, lower_rhs_expr(fc, env, ssa, def_expr, sw),
                                sw, false);
               int32_t *sp LOCAL = xmalloc_array(sub, sizeof(int32_t));
               for (uint32_t k = 0; k < sub; k++)
                  sp[k] = sv;
               parts[i] = emit_concat(fc, sp, sub);
            }
            else
               parts[i] = emit_resize(fc, lower_rhs_expr(fc, env, ssa, def_expr, ew),
                                      ew, false);
         }
         else
            parts[i] = is_2s ? emit_const_fill(fc, ew, 0, 0)
                             : emit_const_fill(fc, ew, UINT64_MAX, UINT64_MAX);
      }
      res = emit_concat(fc, parts, nelems);
   }
   else {
      ACLEAR(items);
      return emit_opaque(fc, total_w, "unsupported assign pattern", e,
                         env->bn->block);
   }

   ACLEAR(items);
   if (is_2s)
      res = emit_coerce_2s(fc, res);
   return res;
}

static int32_t lower_expr(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                          vlog_node_t e, uint32_t ctx_w, bool ctx_signed)
{
   if (e == NULL)
      return emit_const_fill(fc, MAX(1u, ctx_w), 0, 0);

   const vlog_kind_t k = vlog_kind(e);
   switch (k) {
   case V_NUMBER:
      if ((vlog_flags(e) & VLOG_F_FILL) && ctx_w > 0) {
         const vlog_logic_t b = number_bit(vlog_number(e), 0);
         const uint64_t af = (b & 1u) ? UINT64_MAX : 0;
         const uint64_t bf = (b & 2u) ? UINT64_MAX : 0;
         return emit_const_fill(fc, ctx_w, af, bf);
      }
      // Fallthrough
   case V_STRING:
      {
         int32_t v = emit_const_number(fc, vlog_number(e));
         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w,
                            ctx_signed && fc->r->verts.items[v].is_signed);
         return v;
      }

   case V_REF:
      if (!vlog_has_ref(e))
         return emit_opaque(fc, MAX(1u, ctx_w), "unresolved ref", e, env->bn->block);
      {
         vlog_node_t d = sva_resolve_decl(fc, vlog_ref(e));
         int32_t v = -1;
         bool ref_sg = false;
         const int32_t lid = lookup_local_id(fc, d);
         if (lid < 0) {
            v = ssa_read(fc, ssa, lid);
            ref_sg = fc->locals.items[-lid - 1].is_signed;
         }
         else {
            const_val_t *cv = env_lookup_const(env, d);
            if (cv != NULL) {
               ref_sg = cv->is_signed;
               const bool coerce_2s = fc->r->two_state_mode && !fc->preserve_xz;
               if (cv->nwords == 1) {
                  uint64_t ca = cv->a_inline, cb = cv->b_inline;
                  if (coerce_2s) { ca &= ~cb; cb = 0; }
                  v = emit_const_u64(fc, cv->width, ca, cb, cv->is_signed);
               }
               else if (!coerce_2s) {
                  v = emit_const_words(fc, cv->width, cv->a_wide, cv->b_wide,
                                       cv->is_signed);
               }
               else {
                  uint64_t *aw = xmalloc_array(cv->nwords, sizeof(uint64_t));
                  uint64_t *bw = xcalloc_array(cv->nwords, sizeof(uint64_t));
                  for (uint32_t i = 0; i < cv->nwords; i++)
                     aw[i] = cv->a_wide[i] & ~cv->b_wide[i];
                  v = emit_const_words(fc, cv->width, aw, bw, cv->is_signed);
                  free(aw);
                  free(bw);
               }
            }
            else {
               const int32_t nid = env_lookup_net(env, d);
               if (nid >= 0) {
                  const int32_t cnid = core_net_find(fc->r, nid);
                  v = ssa_read_expr(fc, ssa, cnid);
                  ref_sg = fc->r->nets.items[nid].is_signed;
               }
               else if ((vlog_kind(d) == V_LOCALPARAM
                         || vlog_kind(d) == V_PARAM_DECL
                         || vlog_kind(d) == V_ENUM_NAME)
                        && vlog_has_value(d)) {
                  if ((vlog_kind(d) == V_LOCALPARAM
                       || vlog_kind(d) == V_PARAM_DECL)
                      && (vlog_ranges(d) > 0
                          || (vlog_has_type(d)
                              && !type_is_supported_packed(vlog_type(d)))))
                     return emit_opaque(fc, MAX(1u, ctx_w), "unpacked param",
                                        e, env->bn->block);
                  uint32_t pw;
                  bool psg;
                  expr_self_type(fc, env, e, &pw, &psg);
                  v = lower_expr(fc, env, ssa, vlog_value(d), pw, psg);
                  ref_sg = psg;
               }
               else {
                  int64_t iv;
                  if (blk_eval_const_int(env->bn, e, &iv)) {
                     v = emit_const_u64(fc, 32, (uint64_t)iv, 0, true);
                     ref_sg = true;
                  }
                  else
                     return emit_opaque(fc, MAX(1u, ctx_w), "unknown ref", e,
                                        env->bn->block);
               }
            }
         }
         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w, ctx_signed && ref_sg);
         return v;
      }

   case V_HIER_REF:
      {
         blk_node_t *tbn = resolve_hier_target(fc->idx, env->bn, e);
         vlog_node_t tdecl = find_target_decl(tbn, e);
         if (tbn != NULL && tdecl != NULL) {
            blk_env_t *tenv = hash_get(fc->bn_to_env, tbn);
            if (tenv != NULL) {
               const int32_t nid = env_lookup_net(tenv, tdecl);
               if (nid >= 0) {
                  int32_t v = ssa_read_expr(fc, ssa, core_net_find(fc->r, nid));
                  if (ctx_w > 0)
                     v = emit_resize(fc, v, ctx_w,
                                     ctx_signed && fc->r->nets.items[nid].is_signed);
                  return v;
               }
            }
            else if (vlog_kind(tdecl) == V_NET_DECL
                     || vlog_kind(tdecl) == V_VAR_DECL) {
               // External read-only V_HIER_REF (e.g. glbl.GSR): deduplicate
               // per (target_hier, target_decl) into a synthetic region input
               ident_t decl_id = vlog_ident(tdecl);
               int32_t syn_nid = -1;
               for (unsigned i = 0; i < fc->r->ext_inputs.count; i++) {
                  const core_ext_input_t *ei = &(fc->r->ext_inputs.items[i]);
                  if (ei->target_hier == tbn->hier_name
                      && ei->target_decl == decl_id) {
                     syn_nid = fc->r->inputs.items[ei->in_idx];
                     break;
                  }
               }
               if (syn_nid < 0) {
                  uint32_t w = 1, md = 0;
                  int64_t mlo = 0;
                  bool sg = false, ts = false, im = false, mu = true;
                  if (decl_type_info(tdecl, &w, &sg, &ts, &im, &md, &mlo, &mu)
                      && !im) {
                     syn_nid = (int32_t)fc->r->nets.count;
                     core_net_t snet = {
                        .id           = syn_nid,
                        .width        = w,
                        .is_signed    = sg,
                        .is_two_state = ts,
                        .flags        = CORE_NET_INPUT,
                        .block        = tbn->block,
                        .decl         = tdecl,
                        .hier_name    = ident_prefix(tbn->hier_name, decl_id, '.'),
                        .alias_to     = -1,
                        .driver_v     = -1,
                        .init_v       = -1,
                        .rd_vert      = -1,
                     };
                     APUSH(fc->r->nets, snet);
                     const uint32_t in_idx = fc->r->inputs.count;
                     APUSH(fc->r->inputs, syn_nid);
                     APUSH(fc->r->input_ports, NULL);
                     APUSH(fc->r->ext_inputs, ((core_ext_input_t){
                        .in_idx      = in_idx,
                        .target_hier = tbn->hier_name,
                        .target_decl = decl_id,
                     }));
                  }
               }
               if (syn_nid >= 0) {
                  int32_t v = ssa_read_expr(fc, ssa, syn_nid);
                  if (ctx_w > 0)
                     v = emit_resize(fc, v, ctx_w,
                                     ctx_signed && fc->r->verts.items[v].is_signed);
                  return v;
               }
            }
         }
         return emit_opaque(fc, MAX(1u, ctx_w), "hier ref", e, env->bn->block);
      }

   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      {
         uint32_t sw = 0;
         bool ssg = false;
         expr_self_type(fc, env, e, &sw, &ssg);
         int32_t v = lower_select_read(fc, env, ssa, e);
         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w, ctx_signed && ssg);
         return v;
      }

   case V_CONCAT:
      {
         int64_t rep = 1;
         if (vlog_has_value(e)) {
            if (!blk_eval_const_int(env->bn, vlog_value(e), &rep) || rep < 0)
               return emit_opaque(fc, MAX(1u, ctx_w), "non-const replication", e,
                                  env->bn->block);
            if (rep == 0)
               return emit_const_u64(fc, MAX(1u, ctx_w), 0, 0, false);
         }

         const unsigned np = vlog_params(e);
         A(int32_t) elems = AINIT;
         for (unsigned i = 0; i < np; i++) {
            vlog_node_t p = vlog_param(e, i);
            // Skip zero-replication nested concats
            if (vlog_kind(p) == V_CONCAT && vlog_has_value(p)) {
               int64_t inner_rep = 1;
               if (blk_eval_const_int(env->bn, vlog_value(p), &inner_rep)
                   && inner_rep == 0)
                  continue;
            }
            uint32_t pw;
            bool psg;
            expr_self_type(fc, env, p, &pw, &psg);
            int32_t pv = lower_expr(fc, env, ssa, p, pw, psg);
            APUSH(elems, pv);
         }

         int32_t v;
         if (elems.count == 0) {
            v = fc->v_const0_1;
         }
         else if (rep == 1) {
            v = emit_concat(fc, elems.items, elems.count);
         }
         else if (elems.count == 1 && fc->r->verts.items[elems.items[0]].width == 1) {
            // {N{1-bit x}} is exact 4-state SEXT(x, N)!
            v = emit_resize(fc, elems.items[0], (uint32_t)rep, true);
         }
         else {
            const int32_t inner = emit_concat(fc, elems.items, elems.count);
            A(int32_t) rep_args = AINIT;
            ARESERVE(rep_args, (unsigned)rep);
            for (int64_t r = 0; r < rep; r++)
               APUSH(rep_args, inner);
            v = emit_concat(fc, rep_args.items, rep_args.count);
            ACLEAR(rep_args);
         }
         ACLEAR(elems);

         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w, false);
         return v;
      }

   case V_UNARY:
      {
         const vlog_unary_t uop = vlog_subkind(e);
         uint32_t sw;
         bool ssg;
         expr_self_type(fc, env, vlog_value(e), &sw, &ssg);

         switch (uop) {
         case V_UNARY_NOT:
         case V_UNARY_AND:
         case V_UNARY_OR:
         case V_UNARY_XOR:
         case V_UNARY_NAND:
         case V_UNARY_NOR:
         case V_UNARY_XNOR:
            {
               const int32_t av = lower_expr(fc, env, ssa, vlog_value(e), sw, ssg);
               core_op_t op;
               switch (uop) {
               case V_UNARY_NOT:  op = CORE_OP_LNOT; break;
               case V_UNARY_AND:  op = CORE_OP_RED_AND; break;
               case V_UNARY_OR:   op = CORE_OP_RED_OR; break;
               case V_UNARY_XOR:  op = CORE_OP_RED_XOR; break;
               case V_UNARY_NAND: op = CORE_OP_RED_NAND; break;
               case V_UNARY_NOR:  op = CORE_OP_RED_NOR; break;
               default:           op = CORE_OP_RED_XNOR; break;
               }
               int32_t v = emit_unary(fc, op, av, 1, false);
               if (ctx_w > 1)
                  v = emit_resize(fc, v, ctx_w, false);
               return v;
            }
         case V_UNARY_IDENTITY:
            {
               const uint32_t tw = MAX(sw, ctx_w);
               const bool sg = ctx_w > 0 ? ctx_signed : ssg;
               return lower_expr(fc, env, ssa, vlog_value(e), tw, sg);
            }
         case V_UNARY_BITNEG:
         case V_UNARY_NEG:
            {
               const uint32_t tw = MAX(sw, ctx_w);
               const bool sg = ctx_w > 0 ? ctx_signed : ssg;
               const int32_t av = lower_expr(fc, env, ssa, vlog_value(e), tw, sg);
               return emit_unary(fc, uop == V_UNARY_BITNEG ? CORE_OP_NOT
                                                           : CORE_OP_NEG,
                                 av, tw, sg);
            }
         default:
            return emit_opaque(fc, MAX(1u, ctx_w), "unknown unary", e,
                               env->bn->block);
         }
      }

   case V_BINARY:
      {
         const vlog_binary_t bop = vlog_subkind(e);
         uint32_t lw, rw;
         bool lsg, rsg;
         expr_self_type(fc, env, vlog_left(e), &lw, &lsg);
         expr_self_type(fc, env, vlog_right(e), &rw, &rsg);

         // Logical operators: both operands self-determined
         if (bop == V_BINARY_LOG_AND || bop == V_BINARY_LOG_OR) {
            const int32_t lv = lower_expr(fc, env, ssa, vlog_left(e), lw, lsg);
            const int32_t rv = lower_expr(fc, env, ssa, vlog_right(e), rw, rsg);
            int32_t v = emit_binary(fc, bop == V_BINARY_LOG_AND
                                    ? CORE_OP_LAND : CORE_OP_LOR,
                                    lv, rv, 1, false);
            if (ctx_w > 1)
               v = emit_resize(fc, v, ctx_w, false);
            return v;
         }

         // Comparison operators: operands sized to MAX(lw, rw), result 1-bit
         switch (bop) {
         case V_BINARY_LOG_EQ:
         case V_BINARY_LOG_NEQ:
         case V_BINARY_CASE_EQ:
         case V_BINARY_CASE_NEQ:
         case V_BINARY_WILD_EQ:
         case V_BINARY_WILD_NEQ:
         case V_BINARY_LT:
         case V_BINARY_LEQ:
         case V_BINARY_GT:
         case V_BINARY_GEQ:
            {
               const uint32_t cw = MAX(lw, rw);
               const bool csg = lsg && rsg;
               const bool saved_pxz = fc->preserve_xz;
               if (bop == V_BINARY_CASE_EQ || bop == V_BINARY_CASE_NEQ)
                  fc->preserve_xz = true;
               const int32_t lv = lower_expr(fc, env, ssa, vlog_left(e), cw, csg);
               if (bop == V_BINARY_WILD_EQ || bop == V_BINARY_WILD_NEQ)
                  fc->preserve_xz = true;
               const int32_t rv = lower_expr(fc, env, ssa, vlog_right(e), cw, csg);
               fc->preserve_xz = saved_pxz;
               int32_t v;
               if (bop == V_BINARY_WILD_EQ || bop == V_BINARY_WILD_NEQ) {
                  v = emit_case_match(fc, lv, rv, V_CASE_Z);
                  if (bop == V_BINARY_WILD_NEQ)
                     v = emit_unary(fc, CORE_OP_LNOT, v, 1, false);
               }
               else {
                  core_op_t op;
                  switch (bop) {
                  case V_BINARY_LOG_EQ:   op = CORE_OP_EQ; break;
                  case V_BINARY_LOG_NEQ:  op = CORE_OP_NEQ; break;
                  case V_BINARY_CASE_EQ:  op = CORE_OP_CEQ; break;
                  case V_BINARY_CASE_NEQ: op = CORE_OP_CNEQ; break;
                  case V_BINARY_LT:       op = CORE_OP_LT; break;
                  case V_BINARY_LEQ:      op = CORE_OP_LE; break;
                  case V_BINARY_GT:       op = CORE_OP_GT; break;
                  default:                op = CORE_OP_GE; break;
                  }
                  v = emit_binary(fc, op, lv, rv, 1, csg);
               }
               if (ctx_w > 1)
                  v = emit_resize(fc, v, ctx_w, false);
               return v;
            }
         default:
            break;
         }

         // Shifts: left context-determined, right self-determined
         if (bop == V_BINARY_SHIFT_LL || bop == V_BINARY_SHIFT_RL
             || bop == V_BINARY_SHIFT_LA || bop == V_BINARY_SHIFT_RA) {
            const uint32_t tw = MAX(lw, ctx_w);
            const bool sg = ctx_w > 0 ? ctx_signed : lsg;
            const int32_t lv = lower_expr(fc, env, ssa, vlog_left(e), tw, sg);
            const int32_t rv = lower_expr(fc, env, ssa, vlog_right(e), rw, rsg);
            core_op_t op;
            if (bop == V_BINARY_SHIFT_LL || bop == V_BINARY_SHIFT_LA)
               op = CORE_OP_SHL;
            else if (bop == V_BINARY_SHIFT_RA && sg)
               op = CORE_OP_ASHR;
            else
               op = CORE_OP_SHR;
            return emit_binary(fc, op, lv, rv, tw, sg);
         }

         // Power
         if (bop == V_BINARY_EXP) {
            const uint32_t tw = MAX(lw, ctx_w);
            const int32_t lv = lower_expr(fc, env, ssa, vlog_left(e), tw, lsg);
            const int32_t rv = lower_expr(fc, env, ssa, vlog_right(e), rw, rsg);
            uint64_t la, lb, ra, rb;
            if (vert_is_const1(fc, lv, &la, &lb) && lb == 0 && la == 2) {
               const int32_t one = emit_const_u64(fc, tw, 1, 0, false);
               return emit_binary(fc, CORE_OP_SHL, one, rv, tw, false);
            }
            if (vert_is_const1(fc, lv, &la, &lb)
                && vert_is_const1(fc, rv, &ra, &rb)
                && lb == 0 && rb == 0 && tw <= 64) {
               uint64_t res = 1, base = la, exp = ra;
               while (exp > 0) {
                  if (exp & 1) res *= base;
                  base *= base;
                  exp >>= 1;
               }
               return emit_const_u64(fc, tw, res, 0, lsg);
            }
            return emit_opaque(fc, tw, "dynamic exp", e, env->bn->block);
         }

         // Arithmetic & Bitwise: context-determined
         const uint32_t tw = MAX(MAX(lw, rw), ctx_w);
         const bool sg = ctx_w > 0 ? ctx_signed : (lsg && rsg);
         const int32_t lv = lower_expr(fc, env, ssa, vlog_left(e), tw, sg);
         const int32_t rv = lower_expr(fc, env, ssa, vlog_right(e), tw, sg);

         core_op_t op;
         switch (bop) {
         case V_BINARY_AND:    op = CORE_OP_AND; break;
         case V_BINARY_OR:     op = CORE_OP_OR; break;
         case V_BINARY_XOR:    op = CORE_OP_XOR; break;
         case V_BINARY_XNOR:   op = CORE_OP_XNOR; break;
         case V_BINARY_NAND:
            return emit_unary(fc, CORE_OP_NOT,
                              emit_binary(fc, CORE_OP_AND, lv, rv, tw, sg),
                              tw, sg);
         case V_BINARY_NOR:
            return emit_unary(fc, CORE_OP_NOT,
                              emit_binary(fc, CORE_OP_OR, lv, rv, tw, sg),
                              tw, sg);
         case V_BINARY_PLUS:   op = CORE_OP_ADD; break;
         case V_BINARY_MINUS:  op = CORE_OP_SUB; break;
         case V_BINARY_TIMES:  op = CORE_OP_MUL; break;
         case V_BINARY_DIVIDE: op = CORE_OP_DIV; break;
         case V_BINARY_MOD:    op = CORE_OP_MOD; break;
         default:
            return emit_opaque(fc, tw, "unknown binary", e, env->bn->block);
         }
         return emit_binary(fc, op, lv, rv, tw, sg);
      }

   case V_COND_EXPR:
      {
         uint32_t cw, lw, rw;
         bool csg, lsg, rsg;
         expr_self_type(fc, env, vlog_value(e), &cw, &csg);
         expr_self_type(fc, env, vlog_left(e), &lw, &lsg);
         expr_self_type(fc, env, vlog_right(e), &rw, &rsg);
         const uint32_t tw = MAX(MAX(lw, rw), ctx_w);
         const bool sg = ctx_w > 0 ? ctx_signed : (lsg && rsg);

         const int32_t cond_v = lower_expr(fc, env, ssa, vlog_value(e), cw, csg);
         if (vert_const_is_defined(fc, cond_v)) {
            bool truth = false;
            if (vert_const_truth(fc, cond_v, &truth))
               return lower_expr(fc, env, ssa,
                                 truth ? vlog_left(e) : vlog_right(e), tw, sg);
         }
         const int32_t tv = lower_expr(fc, env, ssa, vlog_left(e), tw, sg);
         const int32_t ev = lower_expr(fc, env, ssa, vlog_right(e), tw, sg);
         return emit_ternary(fc, cond_v, tv, ev, tw, sg);
      }

   case V_INSIDE:
      {
         uint32_t sw;
         bool ssg;
         expr_self_type(fc, env, vlog_value(e), &sw, &ssg);
         const int32_t sv = lower_expr(fc, env, ssa, vlog_value(e), sw, ssg);
         int32_t acc = fc->v_const0_1;
         for (unsigned i = 0; i < vlog_params(e); i++) {
            vlog_node_t p = vlog_param(e, i);
            int32_t cmp;
            if (vlog_kind(p) == V_INSIDE_RANGE) {
               uint32_t lw, rw;
               bool lsg, rsg;
               expr_self_type(fc, env, vlog_left(p), &lw, &lsg);
               expr_self_type(fc, env, vlog_right(p), &rw, &rsg);
               const uint32_t cw = MAX(sw, MAX(lw, rw));
               const bool csg = ssg && lsg && rsg;
               const int32_t s_r = emit_resize(fc, sv, cw, csg);
               const int32_t lv = lower_expr(fc, env, ssa, vlog_left(p), cw, csg);
               const int32_t rv = lower_expr(fc, env, ssa, vlog_right(p), cw, csg);
               const int32_t ge = emit_binary(fc, CORE_OP_GE, s_r, lv, 1, csg);
               const int32_t le = emit_binary(fc, CORE_OP_LE, s_r, rv, 1, csg);
               cmp = emit_binary(fc, CORE_OP_LAND, ge, le, 1, false);
            }
            else {
               uint32_t pw;
               bool psg;
               expr_self_type(fc, env, p, &pw, &psg);
               const uint32_t cw = MAX(sw, pw);
               const bool saved_pxz = fc->preserve_xz;
               fc->preserve_xz = true;
               const int32_t pv = lower_expr(fc, env, ssa, p, cw, false);
               fc->preserve_xz = saved_pxz;
               cmp = emit_case_match(fc, emit_resize(fc, sv, cw, false), pv,
                                     V_CASE_Z);
            }
            acc = (i == 0) ? cmp : emit_binary(fc, CORE_OP_LOR, acc, cmp, 1, false);
         }
         if (ctx_w > 1)
            acc = emit_resize(fc, acc, ctx_w, false);
         return acc;
      }

   case V_SYS_FCALL:
      switch (vlog_subkind(e)) {
      case V_SYSTF_SIGNED:
      case V_SYSTF_UNSIGNED:
         if (vlog_params(e) == 1) {
            const bool sg = (vlog_subkind(e) == V_SYSTF_SIGNED);
            uint32_t aw;
            bool asg;
            expr_self_type(fc, env, vlog_param(e, 0), &aw, &asg);
            int32_t v = lower_expr(fc, env, ssa, vlog_param(e, 0), aw, asg);
            if (ctx_w > 0)
               v = emit_resize(fc, v, ctx_w, ctx_signed && sg);
            return v;
         }
         return emit_opaque(fc, MAX(1u, ctx_w), "bad sign systf", e, env->bn->block);
      case V_SYSTF_CLOG2:
         {
            int64_t val = 0;
            if (blk_eval_const_int(env->bn, e, &val))
               return emit_const_u64(fc, ctx_w > 0 ? ctx_w : 32, (uint64_t)val,
                                     0, true);
            return emit_opaque(fc, MAX(1u, ctx_w), "non-const clog2", e,
                               env->bn->block);
         }
      case V_SYSTF_BITS:
         if (vlog_params(e) == 1) {
            uint32_t bw = 1;
            bool bsg = false;
            expr_self_type(fc, env, vlog_param(e, 0), &bw, &bsg);
            return emit_const_u64(fc, ctx_w > 0 ? ctx_w : 32, bw, 0, true);
         }
         return emit_opaque(fc, MAX(1u, ctx_w), "bad $bits", e, env->bn->block);
      default:
         if (unlikely(fc->in_sva_leaf)) {
            const core_sva_sf_t sf = core_sva_sf_kind(e);
            if (sf == CORE_SVA_SF_SAMPLED && vlog_params(e) >= 1) {
               uint32_t aw;
               bool asg;
               expr_self_type(fc, env, vlog_param(e, 0), &aw, &asg);
               int32_t av = lower_expr(fc, env, ssa, vlog_param(e, 0), aw, asg);
               if (ctx_w > 0)
                  av = emit_resize(fc, av, ctx_w, ctx_signed && asg);
               return av;
            }
            if (sf != CORE_SVA_SF_NONE && vlog_params(e) >= 1) {
               vlog_node_t arg_e = vlog_param(e, 0);
               uint32_t aw = 1;
               bool asg = false;
               expr_self_type(fc, env, arg_e, &aw, &asg);
               const int32_t arg_v = lower_expr(fc, env, ssa, arg_e, aw, asg);
               const uint32_t w = fc->r->verts.items[arg_v].width;

               int64_t depth = 1;
               int32_t gate_v = -1;
               if (sf == CORE_SVA_SF_PAST) {
                  vlog_node_t ticks = core_sva_past_param(e, 1);
                  if (ticks != NULL)
                     (void)blk_eval_const_int(env->bn, ticks, &depth);
                  vlog_node_t gate_e = core_sva_past_param(e, 2);
                  if (gate_e != NULL) {
                     uint32_t gw = 1;
                     bool gsg = false;
                     expr_self_type(fc, env, gate_e, &gw, &gsg);
                     int32_t raw_g = lower_expr(fc, env, ssa, gate_e, gw, gsg);
                     int32_t red_g = emit_unary(fc, CORE_OP_RED_OR, raw_g, 1, false);
                     gate_v = emit_binary(fc, CORE_OP_CEQ, red_g, fc->v_const1_1, 1, false);
                  }
               }

               const int32_t out_nid = (int32_t)fc->r->nets.count;
               char hname[48];
               snprintf(hname, sizeof(hname), "$sva_hist_%u_%d",
                        fc->sva_cur_idx, out_nid);
               core_net_t hnet = {
                  .id           = out_nid,
                  .width        = w,
                  .is_signed    = asg,
                  .is_two_state = false,
                  .flags        = CORE_NET_SVA_HIST,
                  .block        = env->bn->block,
                  .hier_name    = ident_prefix(env->bn->hier_name,
                                               ident_new(hname), '.'),
                  .alias_to     = -1,
                  .driver_v     = -1,
                  .init_v       = -1,
                  .rd_vert      = -1,
               };
               APUSH(fc->r->nets, hnet);

               core_sva_hist_t sh = {
                  .sva_idx = fc->sva_cur_idx,
                  .depth   = (uint8_t)depth,
                  .width   = w,
                  .arg_v   = arg_v,
                  .gate_v  = gate_v,
                  .out_nid = out_nid,
               };
               APUSH(fc->r->sva_hists, sh);

               const int32_t out_rd = emit_net_rd(fc, out_nid);
               int32_t res = out_rd;
               if (sf == CORE_SVA_SF_STABLE) {
                  res = emit_binary(fc, CORE_OP_CEQ, arg_v, out_rd, 1, false);
               }
               else if (sf == CORE_SVA_SF_CHANGED) {
                  res = emit_binary(fc, CORE_OP_CNEQ, arg_v, out_rd, 1, false);
               }
               else if (sf == CORE_SVA_SF_ROSE || sf == CORE_SVA_SF_FELL) {
                  const int32_t cur1 = w == 1 ? arg_v : emit_extract(fc, arg_v, 0, 1);
                  const int32_t old1 = w == 1 ? out_rd : emit_extract(fc, out_rd, 0, 1);
                  const int32_t lvl = (sf == CORE_SVA_SF_ROSE)
                     ? fc->v_const1_1 : fc->v_const0_1;
                  const int32_t now_eq = emit_binary(fc, CORE_OP_CEQ, cur1, lvl, 1, false);
                  const int32_t old_ne = emit_binary(fc, CORE_OP_CNEQ, old1, lvl, 1, false);
                  res = emit_binary(fc, CORE_OP_AND, now_eq, old_ne, 1, false);
               }

               if (ctx_w > 0)
                  res = emit_resize(fc, res, ctx_w,
                                    ctx_signed && (sf == CORE_SVA_SF_PAST ? asg : false));
               return res;
            }
         }
         {
            int64_t qv = 0;
            if (eval_const_array_query(env->bn, e, &qv))
               return emit_const_u64(fc, ctx_w > 0 ? ctx_w : 32, (uint64_t)qv,
                                     0, true);
         }
         return emit_opaque(fc, MAX(1u, ctx_w), "sys fcall", e, env->bn->block);
      }

   case V_CAST:
      {
         uint32_t tw;
         bool tsg;
         expr_self_type(fc, env, e, &tw, &tsg);
         uint32_t iw;
         bool isg;
         expr_self_type(fc, env, vlog_value(e), &iw, &isg);
         const uint32_t eval_w = (vlog_subkind(e) == V_CAST_SIGN) ? iw : MAX(iw, tw);
         int32_t v = lower_expr(fc, env, ssa, vlog_value(e), eval_w, isg);
         v = emit_resize(fc, v, tw, isg);
         if ((vlog_subkind(e) == V_CAST_TYPE || vlog_subkind(e) == V_CAST_TYPEREF)
             && vlog_has_type(e) && vlog_is_two_state(vlog_type(e)))
            v = emit_coerce_2s(fc, v);
         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w, ctx_signed && tsg);
         return v;
      }

   case V_USER_FCALL:
      {
         int32_t v = lower_user_fcall(fc, env, ssa, e);
         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w,
                            ctx_signed && fc->r->verts.items[v].is_signed);
         return v;
      }

   case V_PREFIX:
   case V_POSTFIX:
      {
         uint32_t tw;
         bool tsg;
         expr_self_type(fc, env, vlog_target(e), &tw, &tsg);
         const int32_t old_v = lower_expr(fc, env, ssa, vlog_target(e), tw, tsg);
         const int32_t one = emit_const_u64(fc, tw, 1, 0, tsg);
         const int32_t new_v = emit_binary(fc, vlog_subkind(e) == V_INCDEC_PLUS
                                           ? CORE_OP_ADD : CORE_OP_SUB,
                                           old_v, one, tw, tsg);
         if (ssa != NULL && vlog_kind(vlog_target(e)) == V_REF
             && vlog_has_ref(vlog_target(e))) {
            vlog_node_t d = vlog_ref(vlog_target(e));
            int32_t tid = lookup_local_id(fc, d);
            if (tid == 0) {
               tid = env_lookup_net(env, d);
               if (tid >= 0)
                  tid = core_net_find(fc->r, tid);
            }
            if (tid != 0 || env_lookup_net(env, d) >= 0)
               ssa_write(fc, ssa, tid, new_v, false);
         }
         int32_t res = (k == V_PREFIX) ? new_v : old_v;
         if (ctx_w > 0)
            res = emit_resize(fc, res, ctx_w, ctx_signed && tsg);
         return res;
      }

   case V_PATTERN_EXPR:
      {
         int32_t v = lower_pattern_expr(fc, env, ssa, e);
         if (ctx_w > 0)
            v = emit_resize(fc, v, ctx_w,
                            ctx_signed && vlog_has_type(e)
                            && vlog_is_signed(vlog_type(e)));
         return v;
      }

   default:
      return emit_opaque(fc, MAX(1u, ctx_w), "unsupported expr", e,
                         env->bn->block);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Procedural LHS Assignment & Statement Lowering

static void assign_ssa_lhs(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                           vlog_node_t lhs, int32_t rhs_v, bool is_nba)
{
   if (lhs == NULL)
      return;

   if (vlog_kind(lhs) == V_CONCAT) {
      const unsigned np = vlog_params(lhs);
      uint32_t *widths = xmalloc_array(np, sizeof(uint32_t));
      uint32_t total_w = 0;
      for (unsigned i = 0; i < np; i++) {
         bool psg;
         expr_self_type(fc, env, vlog_param(lhs, i), &widths[i], &psg);
         total_w += widths[i];
      }
      rhs_v = emit_resize(fc, rhs_v, total_w,
                          fc->r->verts.items[rhs_v].is_signed != 0);
      uint32_t hi = total_w;
      for (unsigned i = 0; i < np; i++) {
         const uint32_t w = widths[i];
         hi -= w;
         const int32_t slice = emit_extract(fc, rhs_v, hi, w);
         assign_ssa_lhs(fc, env, ssa, vlog_param(lhs, i), slice, is_nba);
      }
      free(widths);
      return;
   }

   // Peel select chain
   vlog_node_t steps[16];
   int nsteps = 0;
   vlog_node_t cur = lhs;
   while (cur != NULL && (vlog_kind(cur) == V_BIT_SELECT
                          || vlog_kind(cur) == V_PART_SELECT
                          || vlog_kind(cur) == V_MEMBER_REF)) {
      if (nsteps >= 16) {
         emit_opaque(fc, 1, "deep lhs select", lhs, env->bn->block);
         return;
      }
      steps[nsteps++] = cur;
      cur = vlog_value(cur);
   }

   if (cur == NULL || vlog_kind(cur) != V_REF || !vlog_has_ref(cur)) {
      emit_opaque(fc, 1, "unsupported lhs", lhs, env->bn->block);
      return;
   }

   vlog_node_t d = vlog_ref(cur);
   int32_t tid = lookup_local_id(fc, d);
   bool is_mem = false;
   vlog_node_t cur_type = NULL;
   uint32_t cur_w = 1;
   int si = nsteps - 1;
   unsigned bit_step_p_start = 0;

   if (tid < 0) {
      const local_var_t *lv = &(fc->locals.items[-tid - 1]);
      cur_w = lv->width;
      if (vlog_has_type(lv->decl))
         cur_type = unwrap_typedef(vlog_type(lv->decl));
   }
   else {
      unpacked_arr_t *ua = env_lookup_unpacked(env, d);
      if (ua != NULL) {
         if (si < 0 || vlog_kind(steps[si]) != V_BIT_SELECT
             || vlog_params(steps[si]) == 0) {
            emit_opaque(fc, 1, "whole-array lhs assign", lhs, env->bn->block);
            return;
         }
         vlog_node_t idx_e = vlog_param(steps[si], 0);
         int64_t iv;
         bool is_st = blk_eval_const_int(env->bn, idx_e, &iv);
         if (!is_st) {
            uint32_t iw;
            bool isg;
            expr_self_type(fc, env, idx_e, &iw, &isg);
            int32_t idx_v = lower_expr(fc, env, ssa, idx_e, iw, isg);
            uint64_t ca, cb;
            if (vert_is_const1(fc, idx_v, &ca, &cb) && cb == 0) {
               iv = isg ? sext64(ca, iw) : (int64_t)ca;
               is_st = true;
            }
         }
         if (!is_st) {
            emit_opaque(fc, ua->width, "dyn write to scalarised arr", lhs,
                        env->bn->block);
            return;
         }
         const int64_t ep = iv - ua->lo;
         if (ep < 0 || (uint64_t)ep >= ua->depth)
            return;
         tid = core_net_find(fc->r, ua->base_net_id + (int32_t)ep);
         cur_w = ua->width;
         cur_type = unwrap_typedef(vlog_type(ua->decl));
         if (vlog_params(steps[si]) == 1)
            si--;
         else
            bit_step_p_start = 1;
      }
      else {
         const int32_t nid = env_lookup_net(env, d);
         if (nid < 0) {
            emit_opaque(fc, 1, "unknown lhs decl", lhs, env->bn->block);
            return;
         }
         tid = core_net_find(fc->r, nid);
         const core_net_t *net = &(fc->r->nets.items[tid]);
         is_mem = net->is_mem;
         cur_w = net->width;
         cur_type = unwrap_typedef(vlog_type(fc->r->nets.items[nid].decl));
      }
   }

   if (si < 0 && !is_mem) {
      ssa_write(fc, ssa, tid, rhs_v, is_nba);
      return;
   }

   // Handle memory element write: mem[addr] <= data (with optional inner slice)
   int32_t mem_addr_v = -1;
   if (is_mem) {
      if (si < 0 || vlog_kind(steps[si]) != V_BIT_SELECT
          || vlog_params(steps[si]) == 0) {
         emit_opaque(fc, 1, "whole-mem assign", lhs, env->bn->block);
         return;
      }
      const core_net_t *mem = &(fc->r->nets.items[tid]);
      vlog_node_t idx_e = vlog_param(steps[si], 0);
      uint32_t iw;
      bool isg;
      expr_self_type(fc, env, idx_e, &iw, &isg);
      mem_addr_v = lower_expr(fc, env, ssa, idx_e, iw, isg);
      if (mem->mem_lo != 0) {
         const uint32_t aw = MAX(iw, 64u);
         mem_addr_v = emit_binary(fc, CORE_OP_SUB,
                                  emit_resize(fc, mem_addr_v, aw, isg),
                                  emit_const_u64(fc, aw, (uint64_t)mem->mem_lo, 0, true),
                                  aw, true);
      }
      else if (isg && iw < 64u) {
         mem_addr_v = emit_resize(fc, mem_addr_v, 64u, true);
      }
      if (vlog_params(steps[si]) == 1)
         si--;
      else {
         emit_opaque(fc, 1, "multi-idx mem lhs", lhs, env->bn->block);
         return;
      }
   }

   // Compute packed bit slice offset/width from remaining steps
   bool is_static = true;
   bool to_2s = false;
   int64_t static_lo = 0;
   int32_t dyn_lo_v = -1;
   uint32_t slice_w = cur_w;
   unsigned packed_dim = 0;

   for (; si >= 0; si--) {
      vlog_node_t step = steps[si];
      cur_type = unwrap_typedef(cur_type);
      const vlog_kind_t sk = vlog_kind(step);

      if (sk == V_BIT_SELECT) {
         const unsigned p0 = bit_step_p_start;
         bit_step_p_start = 0;
         for (unsigned p = p0; p < vlog_params(step); p++) {
            int64_t dl = (int64_t)slice_w - 1, dr = 0;
            uint32_t dsz = slice_w;
            if (cur_type != NULL && vlog_kind(cur_type) == V_DATA_TYPE
                && packed_dim < vlog_ranges(cur_type)) {
               vlog_node_t r = vlog_range(cur_type, packed_dim);
               dsz = vlog_size(r);
               vlog_bounds(r, &dl, &dr);
            }
            advance_packed_dim(&cur_type, &packed_dim);
            const uint32_t ew = (dsz > 0 && slice_w >= dsz) ? (slice_w / dsz) : 1;
            bool step_st = false;
            int64_t step_off = 0;
            int32_t step_dyn = -1;
            compute_packed_index(fc, env, ssa, vlog_param(step, p), dl, dr,
                                 dsz, ew, &step_st, &step_off, &step_dyn);
            if (step_st) {
               if (step_off < 0 || (uint64_t)step_off >= slice_w)
                  return;   // Out-of-range write is a no-op in Verilog
               if (is_static)
                  static_lo += step_off;
               else if (step_off != 0) {
                  const uint32_t dw = fc->r->verts.items[dyn_lo_v].width;
                  dyn_lo_v = emit_binary(fc, CORE_OP_ADD, dyn_lo_v,
                                         emit_const_u64(fc, dw, (uint64_t)step_off, 0, true),
                                         dw, true);
               }
            }
            else {
               if (is_static) {
                  is_static = false;
                  if (static_lo != 0) {
                     const uint32_t dw = fc->r->verts.items[step_dyn].width;
                     dyn_lo_v = emit_binary(fc, CORE_OP_ADD, step_dyn,
                                            emit_const_u64(fc, dw, (uint64_t)static_lo, 0, true),
                                            dw, true);
                  }
                  else
                     dyn_lo_v = step_dyn;
               }
               else {
                  const uint32_t dw = MAX(fc->r->verts.items[dyn_lo_v].width,
                                          fc->r->verts.items[step_dyn].width);
                  dyn_lo_v = emit_binary(fc, CORE_OP_ADD,
                                         emit_resize(fc, dyn_lo_v, dw, true),
                                         emit_resize(fc, step_dyn, dw, true),
                                         dw, true);
               }
            }
            slice_w = ew;
         }
      }
      else if (sk == V_PART_SELECT) {
         int64_t dl = (int64_t)slice_w - 1, dr = 0;
         uint32_t dsz = slice_w;
         if (cur_type != NULL && vlog_kind(cur_type) == V_DATA_TYPE
             && packed_dim < vlog_ranges(cur_type)) {
            vlog_node_t r = vlog_range(cur_type, packed_dim);
            dsz = vlog_size(r);
            vlog_bounds(r, &dl, &dr);
         }
         const uint32_t ew = (dsz > 0 && slice_w >= dsz) ? (slice_w / dsz) : 1;
         const unsigned rk = vlog_subkind(step);

         if (rk == V_RANGE_CONST) {
            int64_t sl = 0, sr = 0;
            if (!blk_eval_const_int(env->bn, vlog_left(step), &sl)
                || !blk_eval_const_int(env->bn, vlog_right(step), &sr)) {
               emit_opaque(fc, 1, "non-const lhs part select", step, env->bn->block);
               return;
            }
            const int64_t p0 = (dl >= dr) ? (sl - dr) : (dr - sl);
            const int64_t p1 = (dl >= dr) ? (sr - dr) : (dr - sr);
            const int64_t plo = MIN(p0, p1), phi = MAX(p0, p1);
            const int64_t off = plo * (int64_t)ew;
            if (is_static)
               static_lo += off;
            else if (off != 0) {
               const uint32_t dw = fc->r->verts.items[dyn_lo_v].width;
               dyn_lo_v = emit_binary(fc, CORE_OP_ADD, dyn_lo_v,
                                      emit_const_u64(fc, dw, (uint64_t)off, 0, true),
                                      dw, true);
            }
            slice_w = (uint32_t)(phi - plo + 1) * ew;
         }
         else if (rk == V_RANGE_POS || rk == V_RANGE_NEG) {
            int64_t sw_elems = 1;
            if (!blk_eval_const_int(env->bn, vlog_right(step), &sw_elems)
                || sw_elems <= 0) {
               emit_opaque(fc, 1, "non-const lhs indexed width", step, env->bn->block);
               return;
            }
            bool step_st = false;
            int64_t step_off = 0;
            int32_t step_dyn = -1;
            compute_packed_index(fc, env, ssa, vlog_left(step), dl, dr, dsz, ew,
                                 &step_st, &step_off, &step_dyn);
            const bool need_sub = (rk == V_RANGE_NEG && dl >= dr)
               || (rk == V_RANGE_POS && dl < dr);
            if (step_st) {
               const int64_t lo = need_sub
                  ? (step_off - (int64_t)(sw_elems - 1) * ew) : step_off;
               if (is_static)
                  static_lo += lo;
               else if (lo != 0) {
                  const uint32_t dw = fc->r->verts.items[dyn_lo_v].width;
                  dyn_lo_v = emit_binary(fc, CORE_OP_ADD, dyn_lo_v,
                                         emit_const_u64(fc, dw, (uint64_t)lo, 0, true),
                                         dw, true);
               }
            }
            else {
               if (need_sub && sw_elems > 1) {
                  const uint32_t ow = fc->r->verts.items[step_dyn].width;
                  step_dyn = emit_binary(fc, CORE_OP_SUB, step_dyn,
                                         emit_const_u64(fc, ow,
                                                        (uint64_t)(sw_elems - 1) * ew,
                                                        0, true),
                                         ow, true);
               }
               if (is_static) {
                  is_static = false;
                  dyn_lo_v = step_dyn;
                  if (static_lo != 0) {
                     const uint32_t dw = fc->r->verts.items[dyn_lo_v].width;
                     dyn_lo_v = emit_binary(fc, CORE_OP_ADD, dyn_lo_v,
                                            emit_const_u64(fc, dw, (uint64_t)static_lo, 0, true),
                                            dw, true);
                  }
               }
               else {
                  const uint32_t dw = MAX(fc->r->verts.items[dyn_lo_v].width,
                                          fc->r->verts.items[step_dyn].width);
                  dyn_lo_v = emit_binary(fc, CORE_OP_ADD,
                                         emit_resize(fc, dyn_lo_v, dw, true),
                                         emit_resize(fc, step_dyn, dw, true),
                                         dw, true);
               }
            }
            slice_w = (uint32_t)sw_elems * ew;
         }
         packed_dim++;
      }
      else if (sk == V_MEMBER_REF) {
         if (cur_type == NULL || (vlog_kind(cur_type) != V_STRUCT_DECL
                                  && vlog_kind(cur_type) != V_UNION_DECL)) {
            emit_opaque(fc, 1, "non-struct lhs member", step, env->bn->block);
            return;
         }
         vlog_node_t md = lookup_struct_member(cur_type, step);
         if (md == NULL || !vlog_has_type(md)) {
            emit_opaque(fc, 1, "missing struct lhs member", step, env->bn->block);
            return;
         }
         const uint32_t mw = MAX(1u, vlog_size(vlog_type(md)));
         const uint32_t moff_msb = vlog_kind(cur_type) == V_UNION_DECL
            ? 0 : vlog_packed_offset(cur_type, md);
         const uint32_t moff_lsb = slice_w >= moff_msb + mw
            ? (slice_w - (moff_msb + mw)) : 0;
         if (is_static)
            static_lo += moff_lsb;
         else if (moff_lsb > 0) {
            const uint32_t dw = fc->r->verts.items[dyn_lo_v].width;
            dyn_lo_v = emit_binary(fc, CORE_OP_ADD, dyn_lo_v,
                                   emit_const_u64(fc, dw, moff_lsb, 0, true),
                                   dw, true);
         }
         slice_w = mw;
         cur_type = vlog_type(md);
         packed_dim = 0;

         // A two-state member of a four-state packed structure or union
         // converts the X and Z bits written to it to zero (IEEE 1800-2017
         // 7.2.1, 7.3.1)
         if (vlog_is_two_state(cur_type))
            to_2s = true;
      }
   }

   if (to_2s)
      rhs_v = emit_coerce_2s(fc, rhs_v);

   if (is_static) {
      if (static_lo >= (int64_t)cur_w || static_lo + (int64_t)slice_w <= 0)
         return;   // Completely out-of-range write is a no-op
      if (static_lo < 0) {
         const uint32_t drop = (uint32_t)(-static_lo);
         rhs_v = emit_resize(fc, rhs_v, slice_w, false);
         rhs_v = emit_extract(fc, rhs_v, drop, slice_w - drop);
         slice_w -= drop;
         static_lo = 0;
      }
      if ((uint64_t)static_lo + slice_w > cur_w) {
         slice_w = cur_w - (uint32_t)static_lo;
      }
   }

   if (is_mem) {
      if (!is_static) {
         emit_opaque(fc, cur_w, "dyn bit slice in mem wr", lhs, env->bn->block);
         return;
      }
      ssa_memwr_t mw = {
         .mem_id    = tid,
         .en_v      = ssa->path_cond_v,
         .addr_v    = mem_addr_v,
         .data_v    = emit_resize(fc, rhs_v, slice_w, false),
         .bit_lo    = (uint32_t)static_lo,
         .bit_width = slice_w,
      };
      APUSH(ssa->memwrs, mw);
      return;
   }

   // Scalar/vector sliced write
   if (is_static && static_lo == 0 && slice_w == cur_w) {
      ssa_write(fc, ssa, tid, rhs_v, is_nba);
      return;
   }

   const int32_t base_v = is_nba ? ssa_read_nba_base(fc, ssa, tid)
                                 : ssa_read(fc, ssa, tid);
   int32_t updated;
   if (is_static)
      updated = emit_part_insert(fc, base_v, (uint32_t)static_lo, slice_w, rhs_v);
   else
      updated = emit_dyn_insert(fc, base_v, dyn_lo_v, slice_w, rhs_v);
   ssa_write(fc, ssa, tid, updated, is_nba);
}

static int32_t and_path_cond(flat_ctx_t *fc, int32_t base_cond, int32_t extra)
{
   if (base_cond < 0)
      return extra;
   if (extra < 0)
      return base_cond;
   return emit_binary(fc, CORE_OP_LAND, base_cond, extra, 1, false);
}

static void record_unique_viol(flat_ctx_t *fc, ssa_state_t *ssa,
                               vlog_flags_t flags, bool is_case,
                               int32_t sel_v,
                               const int32_t *raw_preds, unsigned npreds,
                               bool has_default)
{
   const vlog_flags_t uflags = flags & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY);
   if (uflags == 0)
      return;

   int32_t seen_one = fc->v_const0_1;
   int32_t seen_two = fc->v_const0_1;
   for (unsigned i = 0; i < npreds; i++) {
      // Exact 1-bit 2-state definite-1 boolean (IEEE 1800 §12.4 / §12.5)
      const core_vert_t *pv = &(fc->r->verts.items[raw_preds[i]]);
      int32_t ti = (pv->width == 1 && pv->is_two_state)
         ? raw_preds[i]
         : emit_mux_if(fc, raw_preds[i], fc->v_const1_1, fc->v_const0_1);
      if (i == 0) {
         seen_one = ti;
      }
      else {
         const int32_t both = emit_binary(fc, CORE_OP_AND, seen_one, ti, 1, false);
         seen_two = (i == 1) ? both
            : emit_binary(fc, CORE_OP_OR, seen_two, both, 1, false);
         seen_one = emit_binary(fc, CORE_OP_OR, seen_one, ti, 1, false);
      }
   }

   if ((uflags & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0)) && npreds >= 2) {
      int32_t cond = (ssa->path_cond_v >= 0)
         ? emit_mux_if(fc, ssa->path_cond_v, seen_two, fc->v_const0_1)
         : seen_two;
      ssa_viol_t v = {
         .kind    = (uflags & VLOG_F_UNIQUE0)
            ? CORE_VIOL_UNIQUE0_MULTI : CORE_VIOL_UNIQUE_MULTI,
         .is_case = is_case,
         .cond_v  = cond,
         .sel_v   = sel_v,
      };
      APUSH(ssa->viols, v);
   }

   if ((uflags & (VLOG_F_UNIQUE | VLOG_F_PRIORITY)) && !has_default) {
      int32_t none = (npreds == 0) ? fc->v_const1_1
         : emit_mux_if(fc, seen_one, fc->v_const0_1, fc->v_const1_1);
      int32_t cond = (ssa->path_cond_v >= 0)
         ? emit_mux_if(fc, ssa->path_cond_v, none, fc->v_const0_1)
         : none;
      ssa_viol_t v = {
         .kind    = (uflags & VLOG_F_PRIORITY)
            ? CORE_VIOL_PRIORITY_NONE : CORE_VIOL_UNIQUE_NONE,
         .is_case = is_case,
         .cond_v  = cond,
         .sel_v   = sel_v,
      };
      APUSH(ssa->viols, v);
   }
}

static void lower_if_chain(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                           vlog_node_t if_stmt, unsigned idx)
{
   const unsigned nconds = vlog_conds(if_stmt);
   if (idx >= nconds)
      return;

   if (idx == 0
       && (vlog_flags(if_stmt) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))) {
      A(int32_t) uconds = AINIT;
      for (unsigned i = 0; i < nconds; i++) {
         vlog_node_t ci = vlog_cond(if_stmt, i);
         if (vlog_has_value(ci)) {
            uint32_t uw;
            bool usg;
            expr_self_type(fc, env, vlog_value(ci), &uw, &usg);
            APUSH(uconds, lower_expr(fc, env, ssa, vlog_value(ci), uw, usg));
         }
      }
      record_unique_viol(fc, ssa, vlog_flags(if_stmt), false, -1,
                         uconds.items, uconds.count, uconds.count < nconds);
      ACLEAR(uconds);
   }

   vlog_node_t c = vlog_cond(if_stmt, idx);
   if (!vlog_has_value(c)) {
      // Unconditional else branch
      for (unsigned j = 0; j < vlog_stmts(c); j++)
         lower_stmt(fc, env, ssa, vlog_stmt(c, j));
      return;
   }

   uint32_t cw;
   bool csg;
   expr_self_type(fc, env, vlog_value(c), &cw, &csg);
   const int32_t cond_v = lower_expr(fc, env, ssa, vlog_value(c), cw, csg);

   // Constant-fold condition! (Critical for async reset split & loop ifs)
   bool truth = false;
   if (vert_const_truth(fc, cond_v, &truth)) {
      if (truth) {
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            lower_stmt(fc, env, ssa, vlog_stmt(c, j));
      }
      else {
         lower_if_chain(fc, env, ssa, if_stmt, idx + 1);
      }
      return;
   }

   int32_t then_pc = -1, else_pc = -1;
   if (ssa->track_path_cond) {
      then_pc = and_path_cond(fc, ssa->path_cond_v, cond_v);
      const int32_t not_cond = emit_mux_if(fc, cond_v,
                                           fc->v_const0_1, fc->v_const1_1);
      else_pc = and_path_cond(fc, ssa->path_cond_v, not_cond);
   }

   ssa_state_t t_ssa = ssa_fork(ssa, then_pc);
   for (unsigned j = 0; j < vlog_stmts(c) && !t_ssa.returned; j++)
      lower_stmt(fc, env, &t_ssa, vlog_stmt(c, j));

   ssa_state_t e_ssa = ssa_fork(ssa, else_pc);
   lower_if_chain(fc, env, &e_ssa, if_stmt, idx + 1);

   ssa_merge_bind_list(fc, cond_v, &ssa->binds, &t_ssa.binds, &e_ssa.binds,
                       false);
   if (ssa->is_seq)
      ssa_merge_bind_list(fc, cond_v, &ssa->nba_binds, &t_ssa.nba_binds,
                          &e_ssa.nba_binds, true);

   for (unsigned i = 0; i < t_ssa.memwrs.count; i++)
      APUSH(ssa->memwrs, t_ssa.memwrs.items[i]);
   for (unsigned i = 0; i < e_ssa.memwrs.count; i++)
      APUSH(ssa->memwrs, e_ssa.memwrs.items[i]);
   for (unsigned i = 0; i < t_ssa.viols.count; i++)
      APUSH(ssa->viols, t_ssa.viols.items[i]);
   for (unsigned i = 0; i < e_ssa.viols.count; i++)
      APUSH(ssa->viols, e_ssa.viols.items[i]);

   ssa->returned = t_ssa.returned && e_ssa.returned;
   ssa_free(&t_ssa);
   ssa_free(&e_ssa);
}

static void merge_case_bind_list(flat_ctx_t *fc,
                                 const int32_t *preds, unsigned nitems,
                                 const ssa_state_t *item_states,
                                 const ssa_state_t *def_state,
                                 ssa_bind_list_t *dst, bool is_nba_list)
{
   // Collect union of written targets across all items and default
   A(int32_t) targets = AINIT;
   const ssa_bind_list_t *dlist = is_nba_list ? &def_state->nba_binds
                                              : &def_state->binds;
   for (unsigned j = 0; j < dlist->count; j++) {
      if (dlist->items[j].written)
         APUSH(targets, dlist->items[j].target_id);
   }
   for (unsigned i = 0; i < nitems; i++) {
      const ssa_bind_list_t *ilist = is_nba_list ? &item_states[i].nba_binds
                                                 : &item_states[i].binds;
      for (unsigned j = 0; j < ilist->count; j++) {
         if (!ilist->items[j].written)
            continue;
         const int32_t tid = ilist->items[j].target_id;
         bool dup = false;
         for (unsigned k = 0; k < targets.count; k++) {
            if (targets.items[k] == tid) { dup = true; break; }
         }
         if (!dup)
            APUSH(targets, tid);
      }
   }

   for (unsigned ti = 0; ti < targets.count; ti++) {
      const int32_t tid = targets.items[ti];
      const uint32_t tw = target_width(fc, tid);
      const bool tsg = target_signed(fc, tid);

      int32_t fallback_v;
      if (tid >= 0)
         fallback_v = emit_net_rd(fc, tid);
      else {
         const local_var_t *lv = &(fc->locals.items[-tid - 1]);
         fallback_v = lv->is_two_state
            ? emit_const_fill(fc, lv->width, 0, 0)
            : emit_const_fill(fc, lv->width, UINT64_MAX, UINT64_MAX);
      }

      const ssa_bind_t *db = ssa_find_bind((ssa_bind_list_t *)dlist, tid);
      const int32_t def_val = db != NULL ? db->val_v : fallback_v;
      const int32_t def_def = db != NULL ? db->def_v : fc->v_const0_1;

      // Trim trailing items whose value equals def_val
      int last_val = -1;
      bool all_def_one = (def_def == fc->v_const1_1);
      bool any_nba = (db != NULL && db->wrote_nba);
      for (unsigned i = 0; i < nitems; i++) {
         const ssa_bind_list_t *ilist = is_nba_list ? &item_states[i].nba_binds
                                                    : &item_states[i].binds;
         const ssa_bind_t *ib = ssa_find_bind((ssa_bind_list_t *)ilist, tid);
         const int32_t ival = ib != NULL ? ib->val_v : fallback_v;
         const int32_t idef = ib != NULL ? ib->def_v : fc->v_const0_1;
         if (ival != def_val)
            last_val = (int)i;
         if (idef != fc->v_const1_1)
            all_def_one = false;
         if (ib != NULL && ib->wrote_nba)
            any_nba = true;
      }

      int32_t merged_val;
      if (last_val < 0) {
         merged_val = def_val;
      }
      else if (last_val == 0) {
         const ssa_bind_list_t *ilist = is_nba_list ? &item_states[0].nba_binds
                                                    : &item_states[0].binds;
         const ssa_bind_t *ib = ssa_find_bind((ssa_bind_list_t *)ilist, tid);
         const int32_t ival = ib != NULL ? ib->val_v : fallback_v;
         merged_val = emit_mux_if(fc, preds[0], ival, def_val);
      }
      else {
         const unsigned kept = (unsigned)last_val + 1;
         bool all_2s = fc->r->verts.items[def_val].is_two_state;
         const int32_t cid = alloc_vert(fc, CORE_OP_CASE_SEL, tw, tsg, false);
         core_vert_t *cv = &(fc->r->verts.items[cid]);
         cv->arg_off = fc->r->arg_pool.count;
         cv->nargs = 1 + 2 * kept;
         APUSH(fc->r->arg_pool, def_val);
         for (unsigned i = 0; i < kept; i++) {
            const ssa_bind_list_t *ilist = is_nba_list ? &item_states[i].nba_binds
                                                       : &item_states[i].binds;
            const ssa_bind_t *ib = ssa_find_bind((ssa_bind_list_t *)ilist, tid);
            int32_t ival = ib != NULL ? ib->val_v : fallback_v;
            if (fc->r->verts.items[ival].width != tw)
               ival = emit_resize(fc, ival, tw, tsg);
            if (!fc->r->verts.items[ival].is_two_state)
               all_2s = false;
            APUSH(fc->r->arg_pool, preds[i]);
            APUSH(fc->r->arg_pool, ival);
         }
         fc->r->verts.items[cid].is_two_state = all_2s ? 1 : 0;
         merged_val = cid;
      }

      int32_t merged_def;
      if (is_nba_list || all_def_one) {
         merged_def = fc->v_const1_1;
      }
      else {
         int last_def = -1;
         for (unsigned i = 0; i < nitems; i++) {
            const ssa_bind_list_t *ilist = &item_states[i].binds;
            const ssa_bind_t *ib = ssa_find_bind((ssa_bind_list_t *)ilist, tid);
            const int32_t idef = ib != NULL ? ib->def_v : fc->v_const0_1;
            if (idef != def_def)
               last_def = (int)i;
         }
         if (last_def < 0)
            merged_def = def_def;
         else if (last_def == 0) {
            const ssa_bind_t *ib = ssa_find_bind(
               (ssa_bind_list_t *)&item_states[0].binds, tid);
            merged_def = emit_mux_if(fc, preds[0],
                                     ib != NULL ? ib->def_v : fc->v_const0_1,
                                     def_def);
         }
         else {
            const unsigned kept = (unsigned)last_def + 1;
            const int32_t did = alloc_vert(fc, CORE_OP_CASE_SEL, 1, false, true);
            core_vert_t *dv = &(fc->r->verts.items[did]);
            dv->arg_off = fc->r->arg_pool.count;
            dv->nargs = 1 + 2 * kept;
            APUSH(fc->r->arg_pool, def_def);
            for (unsigned i = 0; i < kept; i++) {
               const ssa_bind_t *ib = ssa_find_bind(
                  (ssa_bind_list_t *)&item_states[i].binds, tid);
               APUSH(fc->r->arg_pool, preds[i]);
               APUSH(fc->r->arg_pool, ib != NULL ? ib->def_v : fc->v_const0_1);
            }
            merged_def = did;
         }
      }

      int32_t merged_pulse = -1;
      int32_t mprevs[CORE_MAX_PULSE_PREVS];
      uint8_t mnprev = 0;
      bool movf = false;
      if (is_nba_list) {
         bool any_pulse = (db != NULL && db->pulse_v >= 0);
         for (unsigned i = 0; i < nitems && !any_pulse; i++) {
            const ssa_bind_t *ib = ssa_find_bind(
               (ssa_bind_list_t *)&item_states[i].nba_binds, tid);
            if (ib != NULL && ib->pulse_v >= 0)
               any_pulse = true;
         }
         if (any_pulse) {
            int32_t cur_p = (db != NULL && db->pulse_v >= 0)
               ? db->pulse_v : fc->v_const0_1;
            for (int i = (int)nitems - 1; i >= 0; i--) {
               const ssa_bind_t *ib = ssa_find_bind(
                  (ssa_bind_list_t *)&item_states[i].nba_binds, tid);
               const int32_t ip = (ib != NULL && ib->pulse_v >= 0)
                  ? ib->pulse_v : fc->v_const0_1;
               if (ip != cur_p)
                  cur_p = emit_mux_if(fc, preds[i], ip, cur_p);
            }
            merged_pulse = cur_p;

            movf = (db != NULL && db->pulse_prev_ovf);
            uint8_t max_np = (db != NULL) ? db->n_pulse_prevs : 0;
            for (unsigned i = 0; i < nitems; i++) {
               const ssa_bind_t *ib = ssa_find_bind(
                  (ssa_bind_list_t *)&item_states[i].nba_binds, tid);
               if (ib != NULL) {
                  if (ib->pulse_prev_ovf) movf = true;
                  if (ib->n_pulse_prevs > max_np) max_np = ib->n_pulse_prevs;
               }
            }
            if (!movf && max_np > 0) {
               mnprev = max_np;
               const int32_t cur_v = (tid >= 0) ? emit_net_rd(fc, tid) : fallback_v;
               for (uint8_t k = 0; k < mnprev; k++) {
                  int32_t pv = (db != NULL && k < db->n_pulse_prevs)
                     ? db->pulse_prevs[k] : cur_v;
                  for (int i = (int)nitems - 1; i >= 0; i--) {
                     const ssa_bind_t *ib = ssa_find_bind(
                        (ssa_bind_list_t *)&item_states[i].nba_binds, tid);
                     const int32_t iv = (ib != NULL && k < ib->n_pulse_prevs)
                        ? ib->pulse_prevs[k] : cur_v;
                     if (iv != pv)
                        pv = emit_mux_if(fc, preds[i], iv, pv);
                  }
                  mprevs[k] = pv;
               }
            }
         }
      }

      ssa_bind_t *b = ssa_find_bind(dst, tid);
      if (b != NULL) {
         b->val_v = merged_val;
         b->def_v = merged_def;
         if (is_nba_list) {
            b->pulse_v = merged_pulse;
            b->n_pulse_prevs = mnprev;
            b->pulse_prev_ovf = movf;
            if (mnprev > 0)
               memcpy(b->pulse_prevs, mprevs, mnprev * sizeof(int32_t));
         }
         b->written = true;
         if (any_nba)
            b->wrote_nba = true;
      }
      else {
         ssa_bind_t nb = {
            .target_id      = tid,
            .val_v          = merged_val,
            .def_v          = merged_def,
            .pulse_v        = merged_pulse,
            .n_pulse_prevs  = mnprev,
            .pulse_prev_ovf = movf,
            .written        = true,
            .wrote_nba      = any_nba,
         };
         if (mnprev > 0)
            memcpy(nb.pulse_prevs, mprevs, mnprev * sizeof(int32_t));
         APUSH(*dst, nb);
      }
   }

   ACLEAR(targets);
}

static void lower_case_stmt(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                            vlog_node_t cs)
{
   const vlog_case_kind_t ckind = vlog_subkind(cs);
   const unsigned nstmts = vlog_stmts(cs);

   // IEEE 1800 §12.5: comparison width is MAX of selector and all case item exprs
   // The selector and every item are evaluated at their own self-determined
   // width and signedness and only then extended to the common width, sign
   // extending only if all of them are signed (the same rule as vlog-lower).
   uint32_t cmp_w = 1;
   bool sel_sg = false;
   expr_self_type(fc, env, vlog_value(cs), &cmp_w, &sel_sg);
   const uint32_t sel_w = cmp_w;
   bool all_sg = sel_sg;
   for (unsigned i = 0; i < nstmts; i++) {
      vlog_node_t item = vlog_stmt(cs, i);
      for (unsigned j = 0; j < vlog_params(item); j++) {
         uint32_t pw;
         bool psg;
         expr_self_type(fc, env, vlog_param(item, j), &pw, &psg);
         if (pw > cmp_w)
            cmp_w = pw;
         if (!psg)
            all_sg = false;
      }
   }

   int32_t sel_v = lower_expr(fc, env, ssa, vlog_value(cs), sel_w, sel_sg);
   if (sel_w < cmp_w)
      sel_v = emit_resize(fc, sel_v, cmp_w, all_sg);

   A(int32_t) preds = AINIT;
   A(ssa_state_t) item_states = AINIT;
   vlog_node_t def_item = NULL;

   // Track running "none of earlier items matched" ONLY if needed for memwrs
   int32_t any_prev = -1;

   for (unsigned i = 0; i < nstmts; i++) {
      vlog_node_t item = vlog_stmt(cs, i);
      const unsigned np = vlog_params(item);
      if (np == 0) {
         def_item = item;
         continue;
      }

      int32_t pred = fc->v_const0_1;
      for (unsigned j = 0; j < np; j++) {
         vlog_node_t pat = vlog_param(item, j);
         int32_t m;
         if (ckind == V_CASE_INSIDE && vlog_kind(pat) == V_INSIDE_RANGE) {
            const int32_t lv = lower_expr(fc, env, ssa, vlog_left(pat), cmp_w, sel_sg);
            const int32_t rv = lower_expr(fc, env, ssa, vlog_right(pat), cmp_w, sel_sg);
            const int32_t ge = emit_binary(fc, CORE_OP_GE, sel_v, lv, 1, sel_sg);
            const int32_t le = emit_binary(fc, CORE_OP_LE, sel_v, rv, 1, sel_sg);
            m = emit_binary(fc, CORE_OP_LAND, ge, le, 1, false);
         }
         else {
            const bool saved_pxz = fc->preserve_xz;
            fc->preserve_xz = true;
            int32_t pv;
            if (vlog_kind(pat) == V_NUMBER)
               pv = lower_expr(fc, env, ssa, pat, cmp_w, all_sg);
            else {
               uint32_t pw = cmp_w;
               bool psg = false;
               expr_self_type(fc, env, pat, &pw, &psg);
               pv = lower_expr(fc, env, ssa, pat, pw, psg);
               if (pw < cmp_w)
                  pv = emit_resize(fc, pv, cmp_w, all_sg);
            }
            fc->preserve_xz = saved_pxz;
            const vlog_case_kind_t mk = (ckind == V_CASE_INSIDE) ? V_CASE_Z : ckind;
            m = emit_case_match(fc, sel_v, pv, mk);
         }
         pred = (j == 0) ? m : emit_binary(fc, CORE_OP_OR, pred, m, 1, false);
      }

      int32_t item_pc = -1;
      if (ssa->track_path_cond) {
         item_pc = and_path_cond(fc, ssa->path_cond_v, pred);
         if (any_prev >= 0) {
            const int32_t not_prev = emit_mux_if(fc, any_prev,
                                                 fc->v_const0_1, fc->v_const1_1);
            item_pc = and_path_cond(fc, item_pc, not_prev);
         }
      }

      ssa_state_t is = ssa_fork(ssa, item_pc);
      for (unsigned j = 0; j < vlog_stmts(item) && !is.returned; j++)
         lower_stmt(fc, env, &is, vlog_stmt(item, j));

      for (unsigned k = 0; k < is.memwrs.count; k++)
         APUSH(ssa->memwrs, is.memwrs.items[k]);
      for (unsigned k = 0; k < is.viols.count; k++)
         APUSH(ssa->viols, is.viols.items[k]);
      if (ssa->track_path_cond) {
         any_prev = (any_prev < 0) ? pred
            : emit_binary(fc, CORE_OP_OR, any_prev, pred, 1, false);
      }

      APUSH(preds, pred);
      APUSH(item_states, is);
   }

   if (vlog_flags(cs) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY)) {
      record_unique_viol(fc, ssa, vlog_flags(cs), true, sel_v,
                         preds.items, preds.count, def_item != NULL);
   }

   int32_t def_pc = ssa->path_cond_v;
   if (def_item != NULL && preds.count > 0) {
      // Only build negated-all-preds if default has memwrs or violations
      ssa_state_t dtmp = ssa_fork(ssa, def_pc);
      for (unsigned j = 0; j < vlog_stmts(def_item) && !dtmp.returned; j++)
         lower_stmt(fc, env, &dtmp, vlog_stmt(def_item, j));
      if (dtmp.memwrs.count > 0 || dtmp.viols.count > 0) {
         int32_t any_m = preds.items[0];
         for (unsigned i = 1; i < preds.count; i++)
            any_m = emit_binary(fc, CORE_OP_OR, any_m, preds.items[i], 1, false);
         const int32_t none_m = emit_mux_if(fc, any_m,
                                            fc->v_const0_1, fc->v_const1_1);
         for (unsigned k = 0; k < dtmp.memwrs.count; k++) {
            dtmp.memwrs.items[k].en_v =
               and_path_cond(fc, dtmp.memwrs.items[k].en_v, none_m);
            APUSH(ssa->memwrs, dtmp.memwrs.items[k]);
         }
         for (unsigned k = 0; k < dtmp.viols.count; k++) {
            dtmp.viols.items[k].cond_v =
               emit_mux_if(fc, none_m, dtmp.viols.items[k].cond_v, fc->v_const0_1);
            APUSH(ssa->viols, dtmp.viols.items[k]);
         }
      }
      merge_case_bind_list(fc, preds.items, preds.count, item_states.items,
                           &dtmp, &ssa->binds, false);
      if (ssa->is_seq)
         merge_case_bind_list(fc, preds.items, preds.count, item_states.items,
                              &dtmp, &ssa->nba_binds, true);
      ssa_free(&dtmp);
   }
   else {
      ssa_state_t def_state = ssa_fork(ssa, def_pc);
      if (def_item != NULL) {
         for (unsigned j = 0; j < vlog_stmts(def_item) && !def_state.returned; j++)
            lower_stmt(fc, env, &def_state, vlog_stmt(def_item, j));
         for (unsigned k = 0; k < def_state.memwrs.count; k++)
            APUSH(ssa->memwrs, def_state.memwrs.items[k]);
         for (unsigned k = 0; k < def_state.viols.count; k++)
            APUSH(ssa->viols, def_state.viols.items[k]);
      }
      merge_case_bind_list(fc, preds.items, preds.count, item_states.items,
                           &def_state, &ssa->binds, false);
      if (ssa->is_seq)
         merge_case_bind_list(fc, preds.items, preds.count, item_states.items,
                              &def_state, &ssa->nba_binds, true);
      ssa_free(&def_state);
   }

   for (unsigned i = 0; i < item_states.count; i++)
      ssa_free(&item_states.items[i]);
   ACLEAR(item_states);
   ACLEAR(preds);
}

static bool is_materialised_static_decl(flat_ctx_t *fc, blk_env_t *env,
                                        vlog_node_t d)
{
   if (fc->func_depth > 0
       || vlog_kind(d) != V_VAR_DECL
       || !(vlog_flags(d) & VLOG_F_SIGNAL_STATIC))
      return false;

   const int32_t raw_nid = env_lookup_net(env, d);
   if (raw_nid >= 0) {
      const int32_t nid = core_net_find(fc->r, raw_nid);
      return (fc->r->nets.items[nid].flags
              & (CORE_NET_MATERIALISED | CORE_NET_WRITABLE)) != 0;
   }

   unpacked_arr_t *ua = env_lookup_unpacked(env, d);
   if (ua != NULL && ua->depth > 0) {
      const int32_t nid = core_net_find(fc->r, ua->base_net_id);
      return (fc->r->nets.items[nid].flags
              & (CORE_NET_MATERIALISED | CORE_NET_WRITABLE)) != 0;
   }

   return false;
}

static void lower_for_loop(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                           vlog_node_t fl)
{
   if (vlog_has_left(fl)) {
      vlog_node_t init = vlog_left(fl);
      for (unsigned i = 0; i < vlog_decls(init); i++) {
         vlog_node_t d = vlog_decl(init, i);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
            if (is_materialised_static_decl(fc, env, d))
               continue;
            const uint32_t dw = vlog_has_type(d) ? MAX(1u, vlog_size(vlog_type(d))) : 32;
            const bool dsg = vlog_is_signed(d);
            const bool d2s = vlog_has_type(d) ? vlog_is_two_state(vlog_type(d)) : false;
            const int32_t lid = add_local_var(fc, d, dw, dsg, d2s);
            if (vlog_has_value(d)) {
               const int32_t iv = lower_rhs_expr(fc, env, ssa, vlog_value(d), dw);
               ssa_write(fc, ssa, lid, iv, false);
            }
         }
      }
      for (unsigned i = 0; i < vlog_stmts(init); i++) {
         vlog_node_t ist = vlog_stmt(init, i);
         if (vlog_kind(ist) == V_BASSIGN && vlog_kind(vlog_target(ist)) == V_REF
             && vlog_has_ref(vlog_target(ist))) {
            vlog_node_t ld = vlog_ref(vlog_target(ist));
            if (vlog_kind(ld) == V_VAR_DECL && vlog_ranges(ld) == 0
                && lookup_local_id(fc, ld) == 0
                && (ssa->is_seq || env_lookup_net(env, ld) < 0)) {
               const uint32_t dw = vlog_has_type(ld)
                  ? MAX(1u, vlog_size(vlog_type(ld))) : 32;
               add_local_var(fc, ld, dw, vlog_is_signed(ld),
                             vlog_has_type(ld) && vlog_is_two_state(vlog_type(ld)));
            }
         }
         lower_stmt(fc, env, ssa, ist);
      }
   }

   const unsigned limit = fc->max_unroll;
   unsigned iter = 0;
   for (; iter < limit; iter++) {
      if (vlog_has_value(fl)) {
         uint32_t cw;
         bool csg;
         expr_self_type(fc, env, vlog_value(fl), &cw, &csg);
         const int32_t cv = lower_expr(fc, env, ssa, vlog_value(fl), cw, csg);
         bool truth = false;
         if (!vert_const_truth(fc, cv, &truth)) {
            emit_opaque(fc, 1, "non-const for cond", fl, env->bn->block);
            return;
         }
         if (!truth)
            return;
      }

      for (unsigned i = 0; i < vlog_stmts(fl) && !ssa->returned; i++)
         lower_stmt(fc, env, ssa, vlog_stmt(fl, i));

      if (ssa->returned)
         return;

      if (vlog_has_right(fl)) {
         vlog_node_t step = vlog_right(fl);
         for (unsigned i = 0; i < vlog_stmts(step); i++)
            lower_stmt(fc, env, ssa, vlog_stmt(step, i));
      }
   }

   emit_opaque(fc, 1, "for loop unroll limit", fl, env->bn->block);
}

static void lower_stmt(flat_ctx_t *fc, blk_env_t *env, ssa_state_t *ssa,
                       vlog_node_t s)
{
   if (s == NULL || ssa->returned)
      return;

   switch (vlog_kind(s)) {
   case V_EMPTY:
      return;

   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_decls(s); i++) {
         vlog_node_t d = vlog_decl(s, i);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
            if (is_materialised_static_decl(fc, env, d))
               continue;
            const uint32_t dw = vlog_has_type(d) ? MAX(1u, vlog_size(vlog_type(d))) : 32;
            const bool dsg = vlog_is_signed(d);
            const bool d2s = vlog_has_type(d) ? vlog_is_two_state(vlog_type(d)) : false;
            const int32_t lid = add_local_var(fc, d, dw, dsg, d2s);
            if (vlog_has_value(d)) {
               const int32_t iv = lower_rhs_expr(fc, env, ssa, vlog_value(d), dw);
               ssa_write(fc, ssa, lid, iv, false);
            }
         }
      }
      for (unsigned i = 0; i < vlog_stmts(s) && !ssa->returned; i++)
         lower_stmt(fc, env, ssa, vlog_stmt(s, i));
      return;

   case V_BASSIGN:
   case V_NBASSIGN:
      {
         const bool is_nba = (vlog_kind(s) == V_NBASSIGN);
         uint32_t lw;
         bool lsg;
         expr_self_type(fc, env, vlog_target(s), &lw, &lsg);
         const int32_t rv = lower_rhs_expr(fc, env, ssa, vlog_value(s), lw);
         assign_ssa_lhs(fc, env, ssa, vlog_target(s), rv, is_nba);
      }
      return;

   case V_OP_ASSIGN:
      {
         uint32_t lw;
         bool lsg;
         expr_self_type(fc, env, vlog_target(s), &lw, &lsg);
         const int32_t cur_v = lower_expr(fc, env, ssa, vlog_target(s), lw, lsg);
         const vlog_assign_t aop = vlog_subkind(s);
         if (aop == V_ASSIGN_EQUALS) {
            const int32_t rv = lower_rhs_expr(fc, env, ssa, vlog_value(s), lw);
            assign_ssa_lhs(fc, env, ssa, vlog_target(s), rv, false);
            return;
         }
         uint32_t rw;
         bool rsg;
         expr_self_type(fc, env, vlog_value(s), &rw, &rsg);
         const bool is_shift = (aop == V_ASSIGN_SHIFT_LL || aop == V_ASSIGN_SHIFT_RL
                                || aop == V_ASSIGN_SHIFT_LA || aop == V_ASSIGN_SHIFT_RA);
         const int32_t rv = lower_expr(fc, env, ssa, vlog_value(s),
                                       is_shift ? rw : lw, is_shift ? false : lsg);
         core_op_t op;
         switch (aop) {
         case V_ASSIGN_PLUS:     op = CORE_OP_ADD; break;
         case V_ASSIGN_MINUS:    op = CORE_OP_SUB; break;
         case V_ASSIGN_TIMES:    op = CORE_OP_MUL; break;
         case V_ASSIGN_DIVIDE:   op = CORE_OP_DIV; break;
         case V_ASSIGN_MOD:      op = CORE_OP_MOD; break;
         case V_ASSIGN_AND:      op = CORE_OP_AND; break;
         case V_ASSIGN_OR:       op = CORE_OP_OR; break;
         case V_ASSIGN_XOR:      op = CORE_OP_XOR; break;
         case V_ASSIGN_SHIFT_LL:
         case V_ASSIGN_SHIFT_LA: op = CORE_OP_SHL; break;
         case V_ASSIGN_SHIFT_RL: op = CORE_OP_SHR; break;
         case V_ASSIGN_SHIFT_RA: op = lsg ? CORE_OP_ASHR : CORE_OP_SHR; break;
         default:
            emit_opaque(fc, lw, "unknown op_assign", s, env->bn->block);
            return;
         }
         const int32_t res = emit_binary(fc, op, cur_v, rv, lw, lsg);
         assign_ssa_lhs(fc, env, ssa, vlog_target(s), res, false);
      }
      return;

   case V_PREFIX:
   case V_POSTFIX:
      (void)lower_expr(fc, env, ssa, s, 0, false);
      return;

   case V_IF:
      lower_if_chain(fc, env, ssa, s, 0);
      return;

   case V_CASE:
      lower_case_stmt(fc, env, ssa, s);
      return;

   case V_FOR_LOOP:
      lower_for_loop(fc, env, ssa, s);
      return;

   case V_REPEAT:
      {
         int64_t cnt = 0;
         if (!blk_eval_const_int(env->bn, vlog_value(s), &cnt) || cnt < 0
             || (uint64_t)cnt > fc->max_unroll) {
            emit_opaque(fc, 1, "non-const repeat", s, env->bn->block);
            return;
         }
         for (int64_t i = 0; i < cnt && !ssa->returned; i++) {
            for (unsigned j = 0; j < vlog_stmts(s) && !ssa->returned; j++)
               lower_stmt(fc, env, ssa, vlog_stmt(s, j));
         }
      }
      return;

   case V_RETURN:
      if (fc->cur_func_ret_id < 0) {
         if (vlog_has_value(s)) {
            const uint32_t rw = target_width(fc, fc->cur_func_ret_id);
            const bool rsg = target_signed(fc, fc->cur_func_ret_id);
            const int32_t rv = lower_expr(fc, env, ssa, vlog_value(s), rw, rsg);
            ssa_write(fc, ssa, fc->cur_func_ret_id, rv, false);
         }
         ssa->returned = true;
      }
      return;

   default:
      emit_opaque(fc, 1, "unsupported stmt", s, env->bn->block);
      return;
   }
}

////////////////////////////////////////////////////////////////////////////////
// Continuous Assigns, Gates, Port Maps, Always (Comb/Latch & Seq)

static void record_cont_assign_lhs(flat_ctx_t *fc, blk_env_t *env,
                                   vlog_node_t lhs, int32_t rhs_v)
{
   if (lhs == NULL)
      return;

   if (vlog_kind(lhs) == V_CONCAT) {
      const unsigned np = vlog_params(lhs);
      uint32_t *widths = xmalloc_array(np, sizeof(uint32_t));
      uint32_t total_w = 0;
      for (unsigned i = 0; i < np; i++) {
         bool psg;
         expr_self_type(fc, env, vlog_param(lhs, i), &widths[i], &psg);
         total_w += widths[i];
      }
      rhs_v = emit_resize(fc, rhs_v, total_w,
                          fc->r->verts.items[rhs_v].is_signed != 0);
      uint32_t hi = total_w;
      for (unsigned i = 0; i < np; i++) {
         const uint32_t w = widths[i];
         hi -= w;
         const int32_t slice = emit_extract(fc, rhs_v, hi, w);
         record_cont_assign_lhs(fc, env, vlog_param(lhs, i), slice);
      }
      free(widths);
      return;
   }

   // Compute target net + static bit range
   blk_node_t *owner = NULL;
   vlog_node_t decl = NULL;
   int64_t elem_pos = -1;
   uint64_t lo64 = 0, hi64 = 0;
   if (!target_static_range(env->bn, lhs, &owner, &decl, &elem_pos,
                            &lo64, &hi64, false, NULL)) {
      emit_opaque(fc, 1, "non-static cont assign lhs", lhs, env->bn->block);
      return;
   }

   blk_env_t *oenv = hash_get(fc->bn_to_env, owner);
   if (oenv == NULL) {
      emit_opaque(fc, 1, "cont assign owner missing", lhs, env->bn->block);
      return;
   }

   int32_t raw_nid = -1;
   uint32_t lo = (uint32_t)lo64, hi = (uint32_t)hi64;
   unpacked_arr_t *ua = env_lookup_unpacked(oenv, decl);
   if (ua != NULL) {
      if (elem_pos < 0 || (uint64_t)elem_pos >= ua->depth) {
         emit_opaque(fc, 1, "unpacked cont assign bad idx", lhs, env->bn->block);
         return;
      }
      raw_nid = ua->base_net_id + (int32_t)elem_pos;
      const uint64_t ebase = (uint64_t)elem_pos * ua->width;
      lo = (uint32_t)(lo64 - ebase);
      hi = (uint32_t)(hi64 - ebase);
   }
   else {
      raw_nid = env_lookup_net(oenv, decl);
   }
   if (raw_nid < 0) {
      emit_opaque(fc, 1, "cont assign net missing", lhs, env->bn->block);
      return;
   }
   const int32_t nid = core_net_find(fc->r, raw_nid);
   core_net_t *net = &(fc->r->nets.items[nid]);
   const uint32_t sw = hi - lo + 1;
   rhs_v = emit_resize(fc, rhs_v, sw, fc->r->verts.items[rhs_v].is_signed != 0);

   if (lo == 0 && sw == net->width) {
      net->driver_v = rhs_v;
      if (fc->r->verts.items[rhs_v].op == CORE_OP_CONST)
         net->flags |= CORE_NET_CONST;
   }
   else {
      core_slice_wr_t swr = { .lo = lo, .width = sw, .val_v = rhs_v };
      APUSH(net->slice_wrs, swr);
   }
}

static void lower_gate_inst(flat_ctx_t *fc, blk_env_t *env, vlog_node_t g)
{
   A(int32_t) in_vs = AINIT;
   for (unsigned i = 0; i < vlog_params(g); i++) {
      vlog_node_t p = vlog_param(g, i);
      if (vlog_kind(p) == V_STRENGTH || vlog_kind(p) == V_DIMENSION)
         continue;
      int32_t pv = lower_expr(fc, env, NULL, p, 1, false);
      APUSH(in_vs, pv);
   }

   if (in_vs.count == 0) {
      ACLEAR(in_vs);
      return;
   }

   int32_t res = in_vs.items[0];
   const vlog_gate_kind_t gk = vlog_subkind(g);
   switch (gk) {
   case V_GATE_BUF:
      // A z input gives x (IEEE 1800-2017 table 28-5): a | a, which the
      // optimiser folds to a when a cannot be z
      res = emit_binary(fc, CORE_OP_OR, res, res, 1, false);
      break;
   case V_GATE_NOT:
      res = emit_unary(fc, CORE_OP_NOT, res, 1, false);
      break;
   case V_GATE_AND:
   case V_GATE_NAND:
      for (unsigned i = 1; i < in_vs.count; i++)
         res = emit_binary(fc, CORE_OP_AND, res, in_vs.items[i], 1, false);
      if (gk == V_GATE_NAND)
         res = emit_unary(fc, CORE_OP_NOT, res, 1, false);
      break;
   case V_GATE_OR:
   case V_GATE_NOR:
      for (unsigned i = 1; i < in_vs.count; i++)
         res = emit_binary(fc, CORE_OP_OR, res, in_vs.items[i], 1, false);
      if (gk == V_GATE_NOR)
         res = emit_unary(fc, CORE_OP_NOT, res, 1, false);
      break;
   case V_GATE_XOR:
   case V_GATE_XNOR:
      for (unsigned i = 1; i < in_vs.count; i++)
         res = emit_binary(fc, CORE_OP_XOR, res, in_vs.items[i], 1, false);
      if (gk == V_GATE_XNOR)
         res = emit_unary(fc, CORE_OP_NOT, res, 1, false);
      break;
   default:
      res = emit_opaque(fc, 1, "unsupported gate", g, env->bn->block);
      break;
   }
   ACLEAR(in_vs);

   record_cont_assign_lhs(fc, env, vlog_target(g), res);
}

static bool event_to_net_bit(flat_ctx_t *fc, blk_env_t *env, vlog_node_t ev,
                             int32_t *net_out, uint32_t *bit_out,
                             core_edge_t *edge_out)
{
   if (vlog_kind(ev) != V_EVENT)
      return false;

   const v_event_kind_t ek = vlog_subkind(ev);
   if (ek == V_EVENT_POSEDGE)
      *edge_out = CORE_EDGE_POS;
   else if (ek == V_EVENT_NEGEDGE)
      *edge_out = CORE_EDGE_NEG;
   else
      return false;

   vlog_node_t val = vlog_value(ev);
   blk_node_t *owner = NULL;
   vlog_node_t decl = NULL;
   int64_t elem_pos = -1;
   uint64_t lo64 = 0, hi64 = 0;
   if (!target_static_range(env->bn, val, &owner, &decl, &elem_pos,
                            &lo64, &hi64, false, NULL))
      return false;

   blk_env_t *oenv = hash_get(fc->bn_to_env, owner);
   if (oenv == NULL)
      return false;
   int32_t raw_nid = -1;
   uint32_t bit_lo = (uint32_t)lo64;
   unpacked_arr_t *ua = env_lookup_unpacked(oenv, decl);
   if (ua != NULL && elem_pos >= 0 && (uint64_t)elem_pos < ua->depth) {
      raw_nid = ua->base_net_id + (int32_t)elem_pos;
      bit_lo = (uint32_t)(lo64 - (uint64_t)elem_pos * ua->width);
   }
   else
      raw_nid = env_lookup_net(oenv, decl);
   if (raw_nid < 0)
      return false;

   *net_out = core_net_find(fc->r, raw_nid);
   *bit_out = bit_lo;
   return true;
}

static bool expr_mentions_net(flat_ctx_t *fc, blk_env_t *env, vlog_node_t e,
                              int32_t target_net)
{
   if (e == NULL)
      return false;

   switch (vlog_kind(e)) {
   case V_REF:
      if (vlog_has_ref(e)) {
         const int32_t nid = env_lookup_net(env, vlog_ref(e));
         if (nid >= 0 && core_net_find(fc->r, nid) == target_net)
            return true;
      }
      return false;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_UNARY:
   case V_CAST:
   case V_MEMBER_REF:
      return vlog_has_value(e)
         && expr_mentions_net(fc, env, vlog_value(e), target_net);
   case V_BINARY:
      return expr_mentions_net(fc, env, vlog_left(e), target_net)
         || expr_mentions_net(fc, env, vlog_right(e), target_net);
   case V_COND_EXPR:
      return expr_mentions_net(fc, env, vlog_value(e), target_net)
         || expr_mentions_net(fc, env, vlog_left(e), target_net)
         || expr_mentions_net(fc, env, vlog_right(e), target_net);
   default:
      return false;
   }
}

static vlog_node_t first_exec_stmt(vlog_node_t s)
{
   while (s != NULL && vlog_kind(s) == V_SEQ_BLOCK && vlog_stmts(s) > 0)
      s = vlog_stmt(s, 0);
   return s;
}

// Compose two disjoint-slice FF next-state expressions targeting the same net:
// replaces only the "retain old net" spine (NET_RD(nid)) of `expr_v` with
// `prev_v`, leaving slice RHS expressions reading pre-clock NET_RD(nid) intact.
static int32_t compose_ff_state(flat_ctx_t *fc, int32_t expr_v,
                                int32_t old_rd_v, int32_t prev_v)
{
   if (expr_v < 0 || old_rd_v < 0 || expr_v == old_rd_v)
      return expr_v == old_rd_v ? prev_v : expr_v;

   const core_vert_t v = fc->r->verts.items[expr_v];
   switch (v.op) {
   case CORE_OP_PART_INSERT:
      {
         const int32_t na = compose_ff_state(fc, v.a, old_rd_v, prev_v);
         if (na == v.a)
            return expr_v;
         return emit_part_insert(fc, na, v.bit_lo, v.ins_width, v.b);
      }
   case CORE_OP_DYN_INSERT:
      {
         const int32_t base = fc->r->arg_pool.items[v.arg_off + 0];
         const int32_t idx  = fc->r->arg_pool.items[v.arg_off + 1];
         const int32_t val  = fc->r->arg_pool.items[v.arg_off + 2];
         const int32_t nb   = compose_ff_state(fc, base, old_rd_v, prev_v);
         if (nb == base)
            return expr_v;
         return emit_dyn_insert(fc, nb, idx, v.ins_width, val);
      }
   case CORE_OP_MUX_IF:
      {
         const int32_t nb = compose_ff_state(fc, v.b, old_rd_v, prev_v);
         const int32_t nc = compose_ff_state(fc, v.c, old_rd_v, prev_v);
         if (nb == v.b && nc == v.c)
            return expr_v;
         return emit_mux_if(fc, v.a, nb, nc);
      }
   case CORE_OP_CASE_SEL:
      {
         const uint32_t nargs = v.nargs;
         if (nargs == 0)
            return expr_v;
         int32_t *nargs_buf LOCAL = xmalloc_array(nargs, sizeof(int32_t));
         bool changed = false;
         for (uint32_t k = 0; k < nargs; k++)
            nargs_buf[k] = fc->r->arg_pool.items[v.arg_off + k];
         const int32_t ndef = compose_ff_state(fc, nargs_buf[0], old_rd_v, prev_v);
         if (ndef != nargs_buf[0]) { nargs_buf[0] = ndef; changed = true; }
         for (uint32_t k = 1; k + 1 < nargs; k += 2) {
            const int32_t nv = compose_ff_state(fc, nargs_buf[k + 1], old_rd_v, prev_v);
            if (nv != nargs_buf[k + 1]) { nargs_buf[k + 1] = nv; changed = true; }
         }
         if (!changed)
            return expr_v;
         const int32_t cid = alloc_vert(fc, CORE_OP_CASE_SEL, v.width,
                                        v.is_signed, v.is_two_state);
         core_vert_t *cv = &(fc->r->verts.items[cid]);
         cv->arg_off = fc->r->arg_pool.count;
         cv->nargs = nargs;
         for (uint32_t k = 0; k < nargs; k++)
            APUSH(fc->r->arg_pool, nargs_buf[k]);
         return cid;
      }
   default:
      return expr_v;
   }
}

static int32_t net_init_const_depth(flat_ctx_t *fc, const core_net_t *net,
                                    bool for_sens, unsigned depth)
{
   if (fc->r->two_state_mode || net->is_two_state)
      return emit_const_fill(fc, net->width, 0, 0);
   if (net->init_v >= 0 && fc->r->verts.items[net->init_v].op == CORE_OP_CONST)
      return net->init_v;
   if (for_sens && depth < 16 && (net->flags & CORE_NET_DIRECT_SLICE)
       && net->driver_v >= 0) {
      const int32_t my_id = net->id;
      const uint32_t my_w = net->width;
      const core_vert_t dv = fc->r->verts.items[net->driver_v];
      int32_t src_nid = -1;
      bool is_ext = false;
      uint32_t lo = 0;
      if (dv.op == CORE_OP_NET_RD && dv.a >= 0)
         src_nid = core_net_find(fc->r, dv.a);
      else if (dv.op == CORE_OP_EXTRACT && dv.a >= 0
               && fc->r->verts.items[dv.a].op == CORE_OP_NET_RD
               && fc->r->verts.items[dv.a].a >= 0) {
         src_nid = core_net_find(fc->r, fc->r->verts.items[dv.a].a);
         is_ext = true;
         lo = dv.bit_lo;
      }
      if (src_nid >= 0 && src_nid != my_id) {
         const int32_t si = net_init_const_depth(
            fc, &(fc->r->nets.items[src_nid]), true, depth + 1);
         return is_ext ? emit_extract(fc, si, lo, my_w) : si;
      }
   }
   if (for_sens && net->decl != NULL && vlog_kind(net->decl) == V_NET_DECL)
      return emit_const_fill(fc, net->width, 0, UINT64_MAX);
   return emit_const_fill(fc, net->width, UINT64_MAX, UINT64_MAX);
}

static int32_t net_init_const(flat_ctx_t *fc, const core_net_t *net,
                              bool for_sens)
{
   return net_init_const_depth(fc, net, for_sens, 0);
}

static bool slice_write_bounds(const core_region_t *r, int32_t rd_v,
                               int32_t v, uint32_t *min_lo, uint32_t *max_hi,
                               bool *have, hset_t *seen)
{
   if (v < 0)
      return false;
   if (v == rd_v)
      return true;
   void *key = (void *)(uintptr_t)(v + 1);
   if (hset_contains(seen, key))
      return true;
   hset_insert(seen, key);

   const core_vert_t *vv = &(r->verts.items[v]);
   if (vv->op == CORE_OP_COERCE_2S)
      return slice_write_bounds(r, rd_v, vv->a, min_lo, max_hi, have, seen);
   if (vv->op == CORE_OP_MUX_IF)
      return slice_write_bounds(r, rd_v, vv->b, min_lo, max_hi, have, seen)
          && slice_write_bounds(r, rd_v, vv->c, min_lo, max_hi, have, seen);
   if (vv->op == CORE_OP_CASE_SEL) {
      if (vv->nargs == 0)
         return false;
      if (!slice_write_bounds(r, rd_v, r->arg_pool.items[vv->arg_off],
                              min_lo, max_hi, have, seen))
         return false;
      for (uint32_t k = 1; k + 1 < vv->nargs; k += 2) {
         if (!slice_write_bounds(r, rd_v,
                                 r->arg_pool.items[vv->arg_off + k + 1],
                                 min_lo, max_hi, have, seen))
            return false;
      }
      return true;
   }
   if (vv->op == CORE_OP_PART_INSERT) {
      const uint32_t lo = vv->bit_lo;
      const uint32_t hi = vv->bit_lo + vv->ins_width;
      if (*have) {
         if (lo < *min_lo) *min_lo = lo;
         if (hi > *max_hi) *max_hi = hi;
      }
      else {
         *min_lo = lo;
         *max_hi = hi;
         *have = true;
      }
      return slice_write_bounds(r, rd_v, vv->a, min_lo, max_hi, have, seen);
   }
   return false;
}

static bool slice_write_covered(const core_region_t *r, int32_t rd_v,
                                int32_t v, uint32_t slo, uint32_t shi,
                                hset_t *cov_full, uint32_t full_lo,
                                uint32_t full_hi, unsigned depth)
{
   if (slo >= shi)
      return true;
   if (v < 0 || v == rd_v || depth > 256)
      return false;

   const bool is_full = (slo == full_lo && shi == full_hi);
   void *key = (void *)(uintptr_t)(v + 1);
   if (is_full && hset_contains(cov_full, key))
      return true;

   const core_vert_t *vv = &(r->verts.items[v]);
   bool ok = false;
   if (vv->op == CORE_OP_COERCE_2S)
      ok = slice_write_covered(r, rd_v, vv->a, slo, shi, cov_full,
                               full_lo, full_hi, depth + 1);
   else if (vv->op == CORE_OP_MUX_IF)
      ok = slice_write_covered(r, rd_v, vv->b, slo, shi, cov_full,
                               full_lo, full_hi, depth + 1)
        && slice_write_covered(r, rd_v, vv->c, slo, shi, cov_full,
                               full_lo, full_hi, depth + 1);
   else if (vv->op == CORE_OP_CASE_SEL) {
      ok = (vv->nargs > 0)
        && slice_write_covered(r, rd_v, r->arg_pool.items[vv->arg_off],
                               slo, shi, cov_full, full_lo, full_hi, depth + 1);
      for (uint32_t k = 1; ok && k + 1 < vv->nargs; k += 2) {
         ok = slice_write_covered(r, rd_v,
                                  r->arg_pool.items[vv->arg_off + k + 1],
                                  slo, shi, cov_full, full_lo, full_hi,
                                  depth + 1);
      }
   }
   else if (vv->op == CORE_OP_PART_INSERT) {
      const uint32_t ilo = vv->bit_lo;
      const uint32_t ihi = vv->bit_lo + vv->ins_width;
      if (ilo <= slo && ihi >= shi)
         ok = true;
      else if (ihi <= slo || ilo >= shi)
         ok = slice_write_covered(r, rd_v, vv->a, slo, shi, cov_full,
                                  full_lo, full_hi, depth + 1);
      else {
         ok = true;
         if (ilo > slo)
            ok = slice_write_covered(r, rd_v, vv->a, slo, ilo, cov_full,
                                     full_lo, full_hi, depth + 1);
         if (ok && ihi < shi)
            ok = slice_write_covered(r, rd_v, vv->a, ihi, shi, cov_full,
                                     full_lo, full_hi, depth + 1);
      }
   }

   if (ok && is_full)
      hset_insert(cov_full, key);
   return ok;
}

static bool check_slice_write_tree(const core_region_t *r, int32_t rd_v,
                                   int32_t v, uint32_t *lo, uint32_t *w,
                                   bool *have)
{
   uint32_t min_lo = 0, max_hi = 0;
   hset_t *seen = hset_new(16);
   bool ok = slice_write_bounds(r, rd_v, v, &min_lo, &max_hi, have, seen);
   hset_free(seen);
   if (!ok || !*have || max_hi <= min_lo)
      return false;

   hset_t *cov = hset_new(16);
   ok = slice_write_covered(r, rd_v, v, min_lo, max_hi, cov, min_lo, max_hi, 0);
   hset_free(cov);
   if (!ok)
      return false;

   *lo = min_lo;
   *w = max_hi - min_lo;
   return true;
}

static int32_t extract_slice_write_tree(flat_ctx_t *fc, int32_t rd_v,
                                        int32_t v, uint32_t lo, uint32_t w,
                                        hash_t *memo)
{
   if (v == rd_v)
      return emit_const_fill(fc, w, 0, 0);

   void *key = (void *)(uintptr_t)(v + 1);
   void *cached = hash_get(memo, key);
   if (cached != NULL)
      return (int32_t)((uintptr_t)cached - 1);

   const core_vert_t vv = fc->r->verts.items[v];
   int32_t res = -1;
   if (vv.op == CORE_OP_COERCE_2S) {
      res = emit_coerce_2s(fc, extract_slice_write_tree(fc, rd_v, vv.a,
                                                        lo, w, memo));
   }
   else if (vv.op == CORE_OP_MUX_IF) {
      const int32_t tv = extract_slice_write_tree(fc, rd_v, vv.b, lo, w, memo);
      const int32_t ev = extract_slice_write_tree(fc, rd_v, vv.c, lo, w, memo);
      res = emit_mux_if(fc, vv.a, tv, ev);
   }
   else if (vv.op == CORE_OP_CASE_SEL) {
      const uint32_t nargs = vv.nargs;
      int32_t *nbuf LOCAL = xmalloc_array(nargs, sizeof(int32_t));
      for (uint32_t k = 0; k < nargs; k++)
         nbuf[k] = fc->r->arg_pool.items[vv.arg_off + k];
      nbuf[0] = extract_slice_write_tree(fc, rd_v, nbuf[0], lo, w, memo);
      for (uint32_t k = 1; k + 1 < nargs; k += 2)
         nbuf[k + 1] = extract_slice_write_tree(fc, rd_v, nbuf[k + 1],
                                                lo, w, memo);
      const int32_t cid = alloc_vert(fc, CORE_OP_CASE_SEL, w, false,
                                     vv.is_two_state);
      core_vert_t *cv = &(fc->r->verts.items[cid]);
      cv->arg_off = fc->r->arg_pool.count;
      cv->nargs = nargs;
      for (uint32_t k = 0; k < nargs; k++)
         APUSH(fc->r->arg_pool, nbuf[k]);
      res = cid;
   }
   else {
      assert(vv.op == CORE_OP_PART_INSERT);
      const uint32_t ilo = vv.bit_lo;
      const uint32_t ihi = vv.bit_lo + vv.ins_width;
      const uint32_t shi = lo + w;
      if (ilo <= lo && ihi >= shi) {
         int32_t rv = emit_resize(fc, vv.b, vv.ins_width, false);
         if (ilo == lo && vv.ins_width == w)
            res = rv;
         else
            res = emit_extract(fc, rv, lo - ilo, w);
      }
      else if (ihi <= lo || ilo >= shi) {
         res = extract_slice_write_tree(fc, rd_v, vv.a, lo, w, memo);
      }
      else {
         const int32_t base_s =
            extract_slice_write_tree(fc, rd_v, vv.a, lo, w, memo);
         const uint32_t clo = MAX(ilo, lo);
         const uint32_t chi = MIN(ihi, shi);
         const uint32_t cw = chi - clo;
         int32_t rv = emit_resize(fc, vv.b, vv.ins_width, false);
         if (clo != ilo || cw != vv.ins_width)
            rv = emit_extract(fc, rv, clo - ilo, cw);
         res = emit_part_insert(fc, base_s, clo - lo, cw, rv);
      }
   }

   hash_put(memo, key, (void *)(uintptr_t)(res + 1));
   return res;
}

static void emit_comb_always_results(flat_ctx_t *fc, blk_env_t *env,
                                     const ssa_state_t *ssa,
                                     bool is_always_star,
                                     const int32_t *sens_nets,
                                     unsigned n_sens)
{
   // Per IEEE 1800, always @* / always @(level) does not execute at time-0
   // reset until at least one sensitivity input changes from its initial value.
   // Model this with a 1-bit 2-state runtime guard (1 = unfired, 0 = fired)
   // polled only while unfired. Steady-state value is 0 (matching zero-init
   // unit-test buffers), adding zero latches, zero CNEQs, and zero steady-state
   // runtime cost.
   const bool astar_guard = is_always_star
      && !(opt_get_int(OPT_TWO_STATE_TIME0)
           && opt_get_int(OPT_TWO_STATE) != TWO_STATE_OFF);
   int32_t unfired_v = fc->v_const0_1;
   if (astar_guard) {
      bool any_pure_comb = false;
      for (unsigned i = 0; i < ssa->binds.count; i++) {
         const ssa_bind_t *b = &(ssa->binds.items[i]);
         if (!b->written || b->target_id < 0)
            continue;
         bool adef = (b->def_v == fc->v_const1_1);
         if (!adef && vert_const_truth(fc, b->def_v, &adef) && adef)
            adef = true;
         if (adef && fc->r->nets.items[b->target_id].driver_v < 0) {
            any_pure_comb = true;
            break;
         }
      }

      if (any_pure_comb || ssa->viols.count > 0) {
         A(int32_t) filt = AINIT;
         // Memory nets stay in the list: a write to the memory fires the
         // block (the runtime watches the memories of an unfired guard)
         for (unsigned i = 0; i < n_sens; i++) {
            const int32_t snid = core_net_find(fc->r, sens_nets[i]);
            bool dup = false;
            for (unsigned j = 0; j < filt.count; j++) {
               if (filt.items[j] == snid) { dup = true; break; }
            }
            if (!dup)
               APUSH(filt, snid);
         }

         if (filt.count == 0) {
            unfired_v = fc->v_const1_1;
         }
         else {
            const int32_t unfired_nid = (int32_t)fc->r->nets.count;
            char sname[32];
            snprintf(sname, sizeof(sname), "$astar_unfired_%d", unfired_nid);
            core_net_t fnet = {
               .id           = unfired_nid,
               .width        = 1,
               .is_signed    = false,
               .is_two_state = true,
               .flags        = CORE_NET_ASTAR_UNFIRED,
               .block        = env->bn->block,
               .hier_name    = ident_prefix(env->bn->hier_name,
                                            ident_new(sname), '.'),
               .alias_to     = -1,
               .driver_v     = -1,
               .init_v       = -1,
               .rd_vert      = -1,
            };
            APUSH(fc->r->nets, fnet);
            core_astar_t as = {
               .unfired_nid = unfired_nid,
               .sens_nets   = AINIT,
            };
            for (unsigned j = 0; j < filt.count; j++)
               APUSH(as.sens_nets, filt.items[j]);
            APUSH(fc->r->astars, as);
            unfired_v = emit_net_rd(fc, unfired_nid);
         }
         ACLEAR(filt);
      }
   }

   for (unsigned i = 0; i < ssa->binds.count; i++) {
      const ssa_bind_t *b = &(ssa->binds.items[i]);
      if (!b->written || b->target_id < 0)
         continue;

      const int32_t nid = b->target_id;
      int32_t val_v = b->val_v;
      fc->r->nets.items[nid].flags |= CORE_NET_PROC_COMB;

      // Check whether unconditionally assigned on all paths (def_v == CONST_1)
      bool always_def = false;
      if (b->def_v == fc->v_const1_1)
         always_def = true;
      else if (vert_const_truth(fc, b->def_v, &always_def) && always_def)
         always_def = true;

      if (always_def) {
         // Pure combinational driver!
         // If this always block exclusively assigns a single static bit-slice
         // [slo +: sw] on top of NET_RD(nid) (through MUX_IF / PART_INSERT),
         // record it in slice_wrs so disjoint-slice always blocks compose
         // cleanly without overwriting each other or creating NET_RD cycles.
         uint32_t slo = 0, sw = 0;
         bool have_slice = false;
         const int32_t rd_v = fc->r->nets.items[nid].rd_vert;
         if (rd_v >= 0
             && check_slice_write_tree(fc->r, rd_v, val_v, &slo, &sw,
                                       &have_slice)
             && have_slice) {
            hash_t *memo = hash_new(16);
            int32_t sv = extract_slice_write_tree(fc, rd_v, val_v, slo, sw,
                                                  memo);
            hash_free(memo);
            if (astar_guard && unfired_v != fc->v_const0_1) {
               const int32_t init_v = net_init_const(
                  fc, &(fc->r->nets.items[nid]), false);
               const int32_t init_s = emit_extract(fc, init_v, slo, sw);
               sv = emit_mux_if(fc, unfired_v, init_s, sv);
            }
            core_slice_wr_t swr = { .lo = slo, .width = sw, .val_v = sv };
            APUSH(fc->r->nets.items[nid].slice_wrs, swr);
         }
         else if (fc->r->nets.items[nid].driver_v < 0) {
            if (astar_guard && unfired_v != fc->v_const0_1) {
               const int32_t init_v = net_init_const(
                  fc, &(fc->r->nets.items[nid]), false);
               val_v = emit_mux_if(fc, unfired_v, init_v, val_v);
            }
            fc->r->nets.items[nid].driver_v = val_v;
            if (fc->r->verts.items[val_v].op == CORE_OP_CONST)
               fc->r->nets.items[nid].flags |= CORE_NET_CONST;
         }
         else {
            // Multiple disjoint-slice always blocks? Handle PART_INSERT merge
            const core_vert_t *vv = &(fc->r->verts.items[val_v]);
            if (vv->op == CORE_OP_PART_INSERT) {
               core_slice_wr_t swr = {
                  .lo = vv->bit_lo, .width = vv->ins_width, .val_v = vv->b
               };
               APUSH(fc->r->nets.items[nid].slice_wrs, swr);
            }
            else {
               fc->r->nets.items[nid].driver_v = val_v;
               if (fc->r->verts.items[val_v].op == CORE_OP_CONST)
                  fc->r->nets.items[nid].flags |= CORE_NET_CONST;
            }
         }
      }
      else {
         // Incomplete assignment -> Latch!
         // Strip top-level self-hold MUX_IF(en, new_d, NET_RD(nid)) if present
         core_net_t *net = &(fc->r->nets.items[nid]);
         int32_t en_v = b->def_v;
         int32_t d_v = val_v;
         const core_vert_t vv = fc->r->verts.items[val_v];
         if (vv.op == CORE_OP_MUX_IF) {
            const int32_t rd_v = net->rd_vert;
            if (rd_v >= 0 && vv.c == rd_v) {
               en_v = vv.a;
               d_v = vv.b;
            }
            else if (rd_v >= 0 && vv.b == rd_v) {
               en_v = emit_mux_if(fc, vv.a, fc->v_const0_1, fc->v_const1_1);
               d_v = vv.c;
            }
         }

         const int32_t lid = alloc_vert(fc, CORE_OP_LATCH, net->width,
                                        net->is_signed, net->is_two_state);
         const int32_t aux = (int32_t)fc->r->latches.count;
         core_latch_t lt = {
            .vert_id = lid,
            .net_id  = nid,
            .en_v    = en_v,
            .d_v     = d_v,
         };
         APUSH(fc->r->latches, lt);
         fc->r->verts.items[lid].aux_id = aux;
         fc->r->verts.items[lid].a = en_v;
         fc->r->verts.items[lid].b = d_v;
         fc->r->nets.items[nid].flags |= CORE_NET_LATCH;
      }
   }

   for (unsigned i = 0; i < ssa->viols.count; i++) {
      const ssa_viol_t *sv = &(ssa->viols.items[i]);
      int32_t cv = sv->cond_v;
      if (unfired_v >= 0)
         cv = emit_mux_if(fc, unfired_v, fc->v_const0_1, cv);
      core_viol_t v = {
         .kind       = sv->kind,
         .is_case    = sv->is_case,
         .is_seq     = false,
         .cond_v     = cv,
         .rst_cond_v = -1,
         .sel_v      = sv->sel_v,
         .clk_net    = -1,
         .rst_net    = -1,
      };
      APUSH(fc->r->viols, v);
   }
}

static bool stmts_have_unique(const vlog_node_list_t *stmts)
{
   for (unsigned i = 0; i < stmts->count; i++) {
      if (vlog_stmt_unique_kind(stmts->items[i]) != 0)
         return true;
   }
   return false;
}

typedef A(comb_sens_slice_t) comb_sens_slice_list_t;

static void add_comb_sens_slice(comb_sens_slice_list_t *list,
                                comb_sens_slice_t sl)
{
   for (unsigned j = 0; j < list->count; j++) {
      const comb_sens_slice_t *o = &(list->items[j]);
      if (o->net_id == sl.net_id && o->bit_lo == sl.bit_lo
          && o->bit_width == sl.bit_width)
         return;
   }
   APUSH(*list, sl);
}

static void lower_always_comb(flat_ctx_t *fc, blk_env_t *env,
                              const vlog_node_list_t *stmts,
                              bool is_always_star, vlog_node_t ctrl,
                              bool force_explicit)
{
   ssa_state_t ssa = {
      .is_seq          = false,
      .track_path_cond = stmts_have_unique(stmts),
      .path_cond_v     = -1,
   };
   fc->in_comb_always = true;
   fc->comb_rbw_nets.count = 0;
   fc->comb_sens_slices.count = 0;
   for (unsigned i = 0; i < stmts->count; i++)
      lower_stmt(fc, env, &ssa, stmts->items[i]);
   fc->in_comb_always = false;

   for (unsigned i = 0; i < ssa.binds.count; i++) {
      const ssa_bind_t *b = &(ssa.binds.items[i]);
      if (!b->written || b->target_id < 0)
         continue;
      for (unsigned k = 0; k < fc->comb_rbw_nets.count; k++) {
         if (fc->comb_rbw_nets.items[k] == b->target_id) {
            emit_opaque(fc, 1, "comb read-before-write",
                        stmts->count > 0 ? stmts->items[0] : NULL,
                        env->bn->block);
            break;
         }
      }
   }

   A(int32_t) sens = AINIT;
   const bool explicit_sens = is_always_star && ctrl != NULL
      && (vlog_params(ctrl) > 0 || force_explicit);
   comb_sens_slice_list_t sens_slices = AINIT;
   if (explicit_sens) {
      const unsigned np = vlog_params(ctrl);
      for (unsigned i = 0; i < np; i++) {
         vlog_node_t ev = vlog_param(ctrl, i);
         if (vlog_kind(ev) == V_EVENT && vlog_has_value(ev)) {
            vlog_node_t orig_v = vlog_value(ev);
            vlog_node_t v = orig_v;
            vlog_node_t steps[16];
            int nsteps = 0;
            bool all_static = true;
            while (vlog_kind(v) == V_BIT_SELECT
                   || vlog_kind(v) == V_PART_SELECT
                   || vlog_kind(v) == V_MEMBER_REF) {
               const vlog_kind_t vk = vlog_kind(v);
               if (vk == V_BIT_SELECT) {
                  int64_t tmp = 0;
                  if (vlog_params(v) != 1
                      || !blk_eval_const_int(env->bn, vlog_param(v, 0), &tmp))
                     all_static = false;
               }
               else if (vk == V_PART_SELECT) {
                  int64_t t1 = 0, t2 = 0;
                  if (!blk_eval_const_int(env->bn, vlog_left(v), &t1)
                      || !blk_eval_const_int(env->bn, vlog_right(v), &t2))
                     all_static = false;
               }
               if (nsteps < 16)
                  steps[nsteps++] = v;
               else
                  all_static = false;
               v = vlog_value(v);
            }
            if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
               unpacked_arr_t *ua = env_lookup_unpacked(env, vlog_ref(v));
               if (ua != NULL) {
                  if (nsteps == 0) {
                     for (uint32_t k = 0; k < ua->depth; k++) {
                        const int32_t c_nid =
                           core_net_find(fc->r, ua->base_net_id + (int32_t)k);
                        add_comb_sens_slice(&sens_slices, (comb_sens_slice_t){
                           .net_id    = c_nid,
                           .bit_lo    = 0,
                           .bit_width = ua->width,
                        });
                     }
                  }
                  else if (vlog_kind(steps[nsteps - 1]) == V_BIT_SELECT
                           && vlog_params(steps[nsteps - 1]) >= 1) {
                     int64_t iv = 0;
                     if (blk_eval_const_int(env->bn,
                                            vlog_param(steps[nsteps - 1], 0),
                                            &iv)) {
                        const int64_t ep = iv - ua->lo;
                        if (ep >= 0 && (uint64_t)ep < ua->depth) {
                           const int32_t c_nid =
                              core_net_find(fc->r,
                                            ua->base_net_id + (int32_t)ep);
                           comb_sens_slice_t sl = {
                              .net_id    = c_nid,
                              .bit_lo    = 0,
                              .bit_width = ua->width,
                           };
                           if ((nsteps > 1
                                || vlog_params(steps[nsteps - 1]) > 1)
                               && all_static) {
                              const int32_t ev_v =
                                 lower_select_read(fc, env, NULL, orig_v);
                              if (ev_v >= 0) {
                                 const core_vert_t *bv =
                                    &(fc->r->verts.items[ev_v]);
                                 if (bv->op == CORE_OP_EXTRACT && bv->a >= 0
                                     && fc->r->verts.items[bv->a].op == CORE_OP_NET_RD
                                     && fc->r->verts.items[bv->a].a == c_nid
                                     && bv->bit_lo + bv->width <= ua->width) {
                                    sl.bit_lo = bv->bit_lo;
                                    sl.bit_width = bv->width;
                                 }
                              }
                           }
                           add_comb_sens_slice(&sens_slices, sl);
                        }
                     }
                  }
                  else if (vlog_kind(steps[nsteps - 1]) == V_PART_SELECT
                           && vlog_subkind(steps[nsteps - 1]) == V_RANGE_CONST) {
                     int64_t sl_v = 0, sr_v = 0;
                     if (blk_eval_const_int(env->bn,
                                            vlog_left(steps[nsteps - 1]),
                                            &sl_v)
                         && blk_eval_const_int(env->bn,
                                               vlog_right(steps[nsteps - 1]),
                                               &sr_v)) {
                        const int64_t ilo = MIN(sl_v, sr_v);
                        const int64_t ihi = MAX(sl_v, sr_v);
                        for (int64_t iv = ilo; iv <= ihi; iv++) {
                           const int64_t ep = iv - ua->lo;
                           if (ep >= 0 && (uint64_t)ep < ua->depth) {
                              const int32_t c_nid =
                                 core_net_find(fc->r,
                                               ua->base_net_id + (int32_t)ep);
                              add_comb_sens_slice(&sens_slices, (comb_sens_slice_t){
                                 .net_id    = c_nid,
                                 .bit_lo    = 0,
                                 .bit_width = ua->width,
                              });
                           }
                        }
                     }
                  }
                  continue;
               }
               const int32_t nid = env_lookup_net(env, vlog_ref(v));
               if (nid >= 0) {
                  const int32_t c_nid = core_net_find(fc->r, nid);
                  const core_net_t *snet = &(fc->r->nets.items[c_nid]);
                  comb_sens_slice_t sl = {
                     .net_id    = c_nid,
                     .bit_lo    = 0,
                     .bit_width = snet->width,
                  };
                  if (orig_v != v && all_static && !snet->is_mem) {
                     const int32_t ev_v = lower_select_read(fc, env, NULL, orig_v);
                     if (ev_v >= 0) {
                        const core_vert_t *bv = &(fc->r->verts.items[ev_v]);
                        if (bv->op == CORE_OP_EXTRACT && bv->a >= 0
                            && fc->r->verts.items[bv->a].op == CORE_OP_NET_RD
                            && fc->r->verts.items[bv->a].a == c_nid
                            && bv->bit_lo + bv->width <= snet->width) {
                           sl.bit_lo = bv->bit_lo;
                           sl.bit_width = bv->width;
                        }
                     }
                  }
                  add_comb_sens_slice(&sens_slices, sl);
               }
            }
         }
      }

      // An explicit always @(sens_list) whose body reads a net/slice outside
      // its sensitivity list is not a pure combinational function (e.g.
      // always @(a[1]) y = a[0]): eject cleanly to islands/svsim.
      for (unsigned k = 0; k < fc->comb_sens_slices.count; k++) {
         const comb_sens_slice_t rsl = fc->comb_sens_slices.items[k];
         const int32_t rnid = core_net_find(fc->r, rsl.net_id);
         bool written = false;
         for (unsigned i = 0; i < ssa.binds.count; i++) {
            if (ssa.binds.items[i].written
                && ssa.binds.items[i].target_id >= 0
                && core_net_find(fc->r, ssa.binds.items[i].target_id) == rnid) {
               written = true;
               break;
            }
         }
         if (written)
            continue;
         uint32_t cur_lo = rsl.bit_lo;
         const uint32_t rsl_hi = rsl.bit_lo + rsl.bit_width;
         bool progress = true;
         while (cur_lo < rsl_hi && progress) {
            progress = false;
            for (unsigned j = 0; j < sens_slices.count; j++) {
               const comb_sens_slice_t *o = &(sens_slices.items[j]);
               if (o->net_id == rnid && o->bit_lo <= cur_lo
                   && o->bit_lo + o->bit_width > cur_lo) {
                  cur_lo = o->bit_lo + o->bit_width;
                  progress = true;
               }
            }
         }
         if (cur_lo < rsl_hi) {
            explicit_sens_uncov_t u = {
               .net_id = rnid,
               .stmt   = stmts->count > 0 ? stmts->items[0] : NULL,
               .block  = env->bn->block,
            };
            APUSH(fc->explicit_sens_uncov, u);
         }
      }
   }
   else if (is_always_star) {
      for (unsigned k = 0; k < fc->comb_sens_slices.count; k++) {
         const comb_sens_slice_t sl = fc->comb_sens_slices.items[k];
         const int32_t snid = sl.net_id;
         bool written = false;
         for (unsigned i = 0; i < ssa.binds.count; i++) {
            if (ssa.binds.items[i].written && ssa.binds.items[i].target_id == snid) {
               written = true;
               break;
            }
         }
         if (!written)
            APUSH(sens_slices, sl);
      }
   }

   for (unsigned k = 0; k < sens_slices.count; k++) {
      const comb_sens_slice_t sl = sens_slices.items[k];
      const int32_t snid = sl.net_id;
      const core_net_t *snet = &(fc->r->nets.items[snid]);
      bool has_full = (sl.bit_lo == 0 && sl.bit_width == snet->width)
         || snet->is_mem
         || (snet->flags & CORE_NET_INPUT) != 0;
      if (!has_full) {
         for (unsigned j = 0; j < sens_slices.count; j++) {
            const comb_sens_slice_t *o = &(sens_slices.items[j]);
            if (o->net_id == snid && o->bit_lo == 0
                && o->bit_width == snet->width) {
               has_full = true;
               break;
            }
         }
      }
      if (has_full) {
         bool dup = false;
         for (unsigned j = 0; j < sens.count; j++) {
            if (sens.items[j] == snid) { dup = true; break; }
         }
         if (!dup)
            APUSH(sens, snid);
      }
      else {
         // Longest static prefix slice (IEEE 1800 §9.2.2.2): monitor only
         // the read slice [bit_lo +: bit_width] so unrelated writes to
         // other bits of the same vector do not falsely trigger at t=0.
         const int32_t sl_nid = (int32_t)fc->r->nets.count;
         char sname[32];
         snprintf(sname, sizeof(sname), "$astar_sl_%d", sl_nid);
         const int32_t base_init = net_init_const(fc, snet, true);
         const int32_t sl_init = emit_extract(fc, base_init, sl.bit_lo,
                                              sl.bit_width);
         const int32_t sl_drv = emit_extract(fc, emit_net_rd(fc, snid),
                                             sl.bit_lo, sl.bit_width);
         const bool sl_2s = fc->r->nets.items[snid].is_two_state;
         core_net_t slnet = {
            .id           = sl_nid,
            .width        = sl.bit_width,
            .is_signed    = false,
            .is_two_state = sl_2s,
            .flags        = CORE_NET_DIRECT_SLICE,
            .block        = env->bn->block,
            .hier_name    = ident_prefix(env->bn->hier_name,
                                         ident_new(sname), '.'),
            .alias_to     = -1,
            .driver_v     = sl_drv,
            .init_v       = sl_init,
            .rd_vert      = -1,
         };
         APUSH(fc->r->nets, slnet);
         APUSH(sens, sl_nid);
      }
   }
   ACLEAR(sens_slices);

   // For combinational always blocks with unique/priority violations, track
   // all implicit read slices (longest static prefix) in viol.sel_v so
   // re-evaluating the block on any read input re-triggers the violation while
   // ignoring unrelated bits (e.g. vlog_island_guard3).
   if (ssa.viols.count > 0 && fc->comb_sens_slices.count > 0) {
      A(int32_t) vparts = AINIT;
      uint32_t tot_w = 0;
      for (unsigned k = 0; k < fc->comb_sens_slices.count; k++) {
         const comb_sens_slice_t rsl = fc->comb_sens_slices.items[k];
         bool written = false;
         for (unsigned i = 0; i < ssa.binds.count; i++) {
            if (ssa.binds.items[i].written
                && ssa.binds.items[i].target_id == rsl.net_id) {
               written = true;
               break;
            }
         }
         if (written)
            continue;
         const core_net_t *rnet = &(fc->r->nets.items[rsl.net_id]);
         if (rnet->is_mem) {
            emit_opaque(fc, 1, "comb viol mem read",
                        stmts->count > 0 ? stmts->items[0] : NULL,
                        env->bn->block);
            break;
         }
         if (tot_w + rsl.bit_width > 512)
            continue;
         int32_t rv = emit_net_rd(fc, rsl.net_id);
         if (rsl.bit_lo != 0 || rsl.bit_width != rnet->width)
            rv = emit_extract(fc, rv, rsl.bit_lo, rsl.bit_width);
         APUSH(vparts, rv);
         tot_w += rsl.bit_width;
      }
      if (vparts.count > 0) {
         const int32_t bsens_v = emit_concat(fc, vparts.items, vparts.count);
         for (unsigned i = 0; i < ssa.viols.count; i++)
            ssa.viols.items[i].sel_v = bsens_v;
      }
      ACLEAR(vparts);
   }

   emit_comb_always_results(fc, env, &ssa, is_always_star,
                            sens.items, sens.count);
   ACLEAR(sens);
   ssa_free(&ssa);
}

static void lower_always_seq(flat_ctx_t *fc, blk_env_t *env,
                             const vlog_node_list_t *stmts,
                             int32_t clk_net, uint32_t clk_bit,
                             core_edge_t clk_edge,
                             int32_t rst_net, uint32_t rst_bit,
                             core_edge_t rst_edge)
{
   bool track_pc = stmts_have_unique(stmts);
   for (blk_env_t *ce = env; ce != NULL && !track_pc; ce = ce->parent) {
      if (ce->has_mem) { track_pc = true; break; }
      if (!ce->bn->is_gen) break;
   }

   ssa_state_t rst_ssa = {
      .is_seq = true, .track_path_cond = track_pc, .path_cond_v = -1
   };
   if (rst_net >= 0) {
      // Evaluate reset branch with rst_net[rst_bit] bound to its active edge level
      fc->override_net_id = rst_net;
      fc->override_bit = rst_bit;
      fc->override_val_v = (rst_edge == CORE_EDGE_NEG)
         ? fc->v_const0_1 : fc->v_const1_1;
      for (unsigned i = 0; i < stmts->count; i++)
         lower_stmt(fc, env, &rst_ssa, stmts->items[i]);
      fc->override_net_id = -1;
      fc->override_val_v = -1;
   }

   // Evaluate clocked branch (with rst_net bound to inactive level if async reset)
   ssa_state_t clk_ssa = {
      .is_seq = true, .track_path_cond = track_pc, .path_cond_v = -1
   };
   if (rst_net >= 0) {
      fc->override_net_id = rst_net;
      fc->override_bit = rst_bit;
      fc->override_val_v = (rst_edge == CORE_EDGE_NEG)
         ? fc->v_const1_1 : fc->v_const0_1;
   }
   for (unsigned i = 0; i < stmts->count; i++)
      lower_stmt(fc, env, &clk_ssa, stmts->items[i]);
   fc->override_net_id = -1;
   fc->override_val_v = -1;

   fc->r->nets.items[clk_net].flags |= CORE_NET_CLOCK;
   int32_t rst_cond_v = -1;
   if (rst_net >= 0) {
      fc->r->nets.items[rst_net].flags |= CORE_NET_ASYNC_RST;
      // Definite-1 iff async reset is currently at its active level (IEEE 1800 §12.4:
      // 0/X/Z for posedge or 1/X/Z for negedge evaluates rst_cond_v to false/X -> else runs)
      int32_t rbv = emit_extract(fc, emit_net_rd(fc, rst_net), rst_bit, 1);
      rst_cond_v = (rst_edge == CORE_EDGE_NEG)
         ? emit_unary(fc, CORE_OP_LNOT, rbv, 1, false) : rbv;
   }

   // Collect all module nets written via NBA (or blocking if no NBA for that net)
   A(int32_t) written_nets = AINIT;
   for (unsigned i = 0; i < clk_ssa.nba_binds.count; i++) {
      const ssa_bind_t *b = &(clk_ssa.nba_binds.items[i]);
      if (b->written && b->target_id >= 0)
         APUSH(written_nets, b->target_id);
   }
   for (unsigned i = 0; i < rst_ssa.nba_binds.count; i++) {
      const ssa_bind_t *b = &(rst_ssa.nba_binds.items[i]);
      if (!b->written || b->target_id < 0)
         continue;
      bool dup = false;
      for (unsigned j = 0; j < written_nets.count; j++) {
         if (written_nets.items[j] == b->target_id) { dup = true; break; }
      }
      if (!dup)
         APUSH(written_nets, b->target_id);
   }
   // Module vars written ONLY by blocking assign (rare, e.g. non-local reg)
   for (unsigned i = 0; i < clk_ssa.binds.count; i++) {
      const ssa_bind_t *b = &(clk_ssa.binds.items[i]);
      if (!b->written || b->target_id < 0)
         continue;
      bool dup = false;
      for (unsigned j = 0; j < written_nets.count; j++) {
         if (written_nets.items[j] == b->target_id) { dup = true; break; }
      }
      if (!dup)
         APUSH(written_nets, b->target_id);
   }
   for (unsigned i = 0; i < rst_ssa.binds.count; i++) {
      const ssa_bind_t *b = &(rst_ssa.binds.items[i]);
      if (!b->written || b->target_id < 0)
         continue;
      bool dup = false;
      for (unsigned j = 0; j < written_nets.count; j++) {
         if (written_nets.items[j] == b->target_id) { dup = true; break; }
      }
      if (!dup)
         APUSH(written_nets, b->target_id);
   }

   for (unsigned i = 0; i < written_nets.count; i++) {
      const int32_t nid = written_nets.items[i];
      core_net_t *net = &(fc->r->nets.items[nid]);

      const ssa_bind_t *cb = ssa_find_bind(&clk_ssa.nba_binds, nid);
      if (cb == NULL)
         cb = ssa_find_bind(&clk_ssa.binds, nid);
      const ssa_bind_t *rb = ssa_find_bind(&rst_ssa.nba_binds, nid);
      if (rb == NULL)
         rb = ssa_find_bind(&rst_ssa.binds, nid);

      int32_t d_v = (cb != NULL) ? cb->val_v : emit_net_rd(fc, nid);
      int32_t en_v = -1;

      // Extract top-level FF clock enable: MUX_IF(en, new_d, NET_RD(nid))
      const core_vert_t dv = fc->r->verts.items[d_v];
      const int32_t rd_v = net->rd_vert;
      if (dv.op == CORE_OP_MUX_IF && rd_v >= 0) {
         if (dv.c == rd_v) {
            en_v = dv.a;
            d_v = dv.b;
         }
         else if (dv.b == rd_v) {
            en_v = emit_mux_if(fc, dv.a, fc->v_const0_1, fc->v_const1_1);
            d_v = dv.c;
         }
      }

      int32_t this_rst_net = -1;
      uint32_t this_rst_bit = 0;
      core_edge_t this_rst_edge = CORE_EDGE_NONE;
      int32_t rst_val_v = -1;
      if (rb != NULL && rb->written) {
         this_rst_net = rst_net;
         this_rst_bit = rst_bit;
         this_rst_edge = rst_edge;
         rst_val_v = rb->val_v;
      }
      else if (rst_net >= 0) {
         // FF written only in the else branch of an async-reset always:
         // hold current value while reset is active on clock edges.
         // Normalize orig_en to 1-bit boolean before MUX_IF so multi-bit
         // conditions (e.g. if (a + b)) are not truncated to bit 0!
         const int32_t orig_en = (en_v >= 0)
            ? emit_mux_if(fc, en_v, fc->v_const1_1, fc->v_const0_1)
            : fc->v_const1_1;
         en_v = emit_mux_if(fc, rst_cond_v, fc->v_const0_1, orig_en);
      }

      const int32_t fid = alloc_vert(fc, CORE_OP_FF, net->width,
                                     net->is_signed, net->is_two_state);
      const int32_t aux = (int32_t)fc->r->ffs.count;
      core_ff_t ff = {
         .vert_id        = fid,
         .net_id         = nid,
         .clk_net        = clk_net,
         .clk_bit        = clk_bit,
         .clk_edge       = clk_edge,
         .rst_net        = this_rst_net,
         .rst_bit        = this_rst_bit,
         .rst_edge       = this_rst_edge,
         .rst_val_v      = rst_val_v,
         .en_v           = en_v,
         .d_v            = d_v,
         .xedge_rst_net  = rst_net,
         .xedge_rst_bit  = rst_bit,
         .xedge_rst_edge = rst_edge,
         .xedge_d_v      = -1,
      };
      APUSH(fc->r->ffs, ff);
      fc->r->verts.items[fid].aux_id = aux;
      fc->r->verts.items[fid].a = d_v;
      fc->r->verts.items[fid].b = en_v;
      fc->r->verts.items[fid].c = rst_val_v;
      fc->r->nets.items[nid].flags |= CORE_NET_FF;
      if (cb != NULL && cb->pulse_v >= 0) {
         multi_nba_pulse_t mp = {
            .net_id         = nid,
            .pulse_v        = cb->pulse_v,
            .n_pulse_prevs  = cb->n_pulse_prevs,
            .pulse_prev_ovf = cb->pulse_prev_ovf,
            .clk_net        = clk_net,
            .clk_bit        = clk_bit,
            .clk_edge       = clk_edge,
            .rst_net        = rst_net,
            .rst_cond_v     = rst_cond_v,
            .ff_nid         = -1,
         };
         if (cb->n_pulse_prevs > 0)
            memcpy(mp.pulse_prevs, cb->pulse_prevs,
                   cb->n_pulse_prevs * sizeof(int32_t));
         APUSH(fc->multi_nba_pulses, mp);
      }
   }

   // Emit clocked-branch memory writes (gated off while async reset is active)
   for (unsigned i = 0; i < clk_ssa.memwrs.count; i++) {
      const ssa_memwr_t *mw = &(clk_ssa.memwrs.items[i]);
      const core_net_t *mem = &(fc->r->nets.items[mw->mem_id]);
      int32_t en_v = mw->en_v;
      if (rst_net >= 0) {
         const int32_t orig_en = (en_v >= 0)
            ? emit_mux_if(fc, en_v, fc->v_const1_1, fc->v_const0_1)
            : fc->v_const1_1;
         en_v = emit_mux_if(fc, rst_cond_v, fc->v_const0_1, orig_en);
      }
      const int32_t wid = alloc_vert(fc, CORE_OP_MEM_WR, mw->bit_width,
                                     mem->is_signed, mem->is_two_state);
      const int32_t aux = (int32_t)fc->r->memwrs.count;
      core_memwr_t rec = {
         .vert_id        = wid,
         .mem_id         = mw->mem_id,
         .clk_net        = clk_net,
         .clk_bit        = clk_bit,
         .clk_edge       = clk_edge,
         .rst_net        = -1,
         .rst_bit        = 0,
         .rst_edge       = CORE_EDGE_NONE,
         .xedge_rst_net  = rst_net,
         .xedge_rst_bit  = rst_bit,
         .xedge_rst_edge = rst_edge,
         .en_v           = en_v,
         .addr_v         = mw->addr_v,
         .data_v         = mw->data_v,
         .bit_lo         = mw->bit_lo,
         .bit_width      = mw->bit_width,
      };
      APUSH(fc->r->memwrs, rec);
      fc->r->verts.items[wid].aux_id = aux;
      fc->r->verts.items[wid].a = mw->addr_v;
      fc->r->verts.items[wid].b = mw->data_v;
      fc->r->verts.items[wid].c = en_v;
   }

   // Emit reset-branch memory writes (active on async-reset edge AND on clock
   // edges while async reset is held active)
   if (rst_net >= 0) {
      for (unsigned i = 0; i < rst_ssa.memwrs.count; i++) {
         const ssa_memwr_t *mw = &(rst_ssa.memwrs.items[i]);
         const core_net_t *mem = &(fc->r->nets.items[mw->mem_id]);
         const int32_t orig_en = (mw->en_v >= 0)
            ? emit_mux_if(fc, mw->en_v, fc->v_const1_1, fc->v_const0_1)
            : fc->v_const1_1;
         const int32_t en_v = emit_mux_if(fc, rst_cond_v, orig_en, fc->v_const0_1);
         const int32_t wid = alloc_vert(fc, CORE_OP_MEM_WR, mw->bit_width,
                                        mem->is_signed, mem->is_two_state);
         const int32_t aux = (int32_t)fc->r->memwrs.count;
         core_memwr_t rec = {
            .vert_id        = wid,
            .mem_id         = mw->mem_id,
            .clk_net        = clk_net,
            .clk_bit        = clk_bit,
            .clk_edge       = clk_edge,
            .rst_net        = rst_net,
            .rst_bit        = rst_bit,
            .rst_edge       = rst_edge,
            .xedge_rst_net  = -1,
            .xedge_rst_bit  = 0,
            .xedge_rst_edge = CORE_EDGE_NONE,
            .en_v           = en_v,
            .addr_v         = mw->addr_v,
            .data_v         = mw->data_v,
            .bit_lo         = mw->bit_lo,
            .bit_width      = mw->bit_width,
         };
         APUSH(fc->r->memwrs, rec);
         fc->r->verts.items[wid].aux_id = aux;
         fc->r->verts.items[wid].a = mw->addr_v;
         fc->r->verts.items[wid].b = mw->data_v;
         fc->r->verts.items[wid].c = en_v;
      }
   }

   // Emit unique/unique0/priority violation checks from clocked & reset branches
   for (unsigned i = 0; i < clk_ssa.viols.count; i++) {
      const ssa_viol_t *sv = &(clk_ssa.viols.items[i]);
      int32_t cv = sv->cond_v;
      if (rst_net >= 0)
         cv = emit_mux_if(fc, rst_cond_v, fc->v_const0_1, cv);
      core_viol_t v = {
         .kind       = sv->kind,
         .is_case    = sv->is_case,
         .is_seq     = true,
         .cond_v     = cv,
         .rst_cond_v = -1,
         .sel_v      = -1,
         .clk_net    = clk_net,
         .clk_bit    = clk_bit,
         .clk_edge   = clk_edge,
         .rst_net    = rst_net,
         .rst_bit    = rst_bit,
         .rst_edge   = rst_edge,
      };
      APUSH(fc->r->viols, v);
   }
   if (rst_net >= 0) {
      for (unsigned i = 0; i < rst_ssa.viols.count; i++) {
         const ssa_viol_t *sv = &(rst_ssa.viols.items[i]);
         const int32_t cv = emit_mux_if(fc, rst_cond_v, sv->cond_v, fc->v_const0_1);
         core_viol_t v = {
            .kind       = sv->kind,
            .is_case    = sv->is_case,
            .is_seq     = true,
            .cond_v     = cv,
            .rst_cond_v = sv->cond_v,
            .sel_v      = -1,
            .clk_net    = clk_net,
            .clk_bit    = clk_bit,
            .clk_edge   = clk_edge,
            .rst_net    = rst_net,
            .rst_bit    = rst_bit,
            .rst_edge   = rst_edge,
         };
         APUSH(fc->r->viols, v);
      }
   }

   ACLEAR(written_nets);
   ssa_free(&rst_ssa);
   ssa_free(&clk_ssa);
}

static void lower_always_stmt(flat_ctx_t *fc, blk_env_t *env, vlog_node_t s)
{
   // Fresh local map per always block
   if (fc->local_map != NULL) {
      hash_free(fc->local_map);
      fc->local_map = NULL;
   }
   ACLEAR(fc->locals);

   const vlog_always_kind_t ak = vlog_subkind(s);
   vlog_node_list_t body_stmts = AINIT;

   if (ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE
       || ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE) {
      vlog_node_t comb_ctrl = NULL;
      if (vlog_stmts(s) > 0) {
         vlog_node_t top = vlog_stmt(s, 0);
         if (vlog_kind(top) == V_SEQ_BLOCK) {
            for (unsigned i = 0; i < vlog_decls(top); i++) {
               vlog_node_t d = vlog_decl(top, i);
               if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
                  if (is_materialised_static_decl(fc, env, d))
                     continue;
                  const uint32_t dw = vlog_has_type(d)
                     ? MAX(1u, vlog_size(vlog_type(d))) : 32;
                  add_local_var(fc, d, dw, vlog_is_signed(d),
                                vlog_has_type(d) && vlog_is_two_state(vlog_type(d)));
               }
            }
            const unsigned ns = vlog_stmts(top);
            for (unsigned i = 0; i < ns; i++) {
               vlog_node_t st = vlog_stmt(top, i);
               if (i == ns - 1 && vlog_kind(st) == V_TIMING && vlog_stmts(st) == 0) {
                  if (vlog_kind(vlog_value(st)) == V_EVENT_CONTROL)
                     comb_ctrl = vlog_value(st);
                  break;
               }
               APUSH(body_stmts, st);
            }
         }
         else {
            for (unsigned i = 0; i < vlog_stmts(s); i++)
               APUSH(body_stmts, vlog_stmt(s, i));
         }
      }
      const bool check_ctrl = comb_ctrl != NULL && env->bn->body != NULL
         && vlog_sv_std(env->bn->body) < SV_STD_23;
      lower_always_comb(fc, env, &body_stmts, check_ctrl,
                        check_ctrl ? comb_ctrl : NULL, check_ctrl);
      ACLEAR(body_stmts);
      return;
   }

   if (vlog_stmts(s) == 0) {
      ACLEAR(body_stmts);
      return;
   }

   vlog_node_t top = vlog_stmt(s, 0);
   vlog_node_t timing = top;
   vlog_node_t blk = NULL;
   if (vlog_stmts(s) == 1 && vlog_kind(top) == V_SEQ_BLOCK
       && vlog_stmts(top) > 0) {
      blk = top;
      for (unsigned i = 0; i < vlog_decls(blk); i++) {
         vlog_node_t d = vlog_decl(blk, i);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL) {
            if (is_materialised_static_decl(fc, env, d))
               continue;
            const uint32_t dw = vlog_has_type(d)
               ? MAX(1u, vlog_size(vlog_type(d))) : 32;
            add_local_var(fc, d, dw, vlog_is_signed(d),
                          vlog_has_type(d) && vlog_is_two_state(vlog_type(d)));
         }
      }
      timing = vlog_stmt(blk, 0);
   }

   if (vlog_kind(timing) != V_TIMING) {
      emit_opaque(fc, 1, "always missing timing", s, env->bn->block);
      ACLEAR(body_stmts);
      return;
   }

   vlog_node_t ctrl = vlog_value(timing);
   if (vlog_kind(ctrl) != V_EVENT_CONTROL) {
      emit_opaque(fc, 1, "always non-event timing", s, env->bn->block);
      ACLEAR(body_stmts);
      return;
   }

   for (unsigned i = 0; i < vlog_stmts(timing); i++)
      APUSH(body_stmts, vlog_stmt(timing, i));
   if (blk != NULL) {
      for (unsigned i = 1; i < vlog_stmts(blk); i++)
         APUSH(body_stmts, vlog_stmt(blk, i));
   }

   const unsigned np = vlog_params(ctrl);
   bool all_level = true;
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t ev = vlog_param(ctrl, i);
      if (vlog_kind(ev) != V_EVENT || vlog_subkind(ev) != V_EVENT_LEVEL) {
         all_level = false;
         break;
      }
   }

   if (all_level) {
      lower_always_comb(fc, env, &body_stmts, true, ctrl, false);
      ACLEAR(body_stmts);
      return;
   }

   // Sequential FF / MEM_WR
   int32_t n0 = -1, n1 = -1;
   uint32_t b0 = 0, b1 = 0;
   core_edge_t e0 = CORE_EDGE_NONE, e1 = CORE_EDGE_NONE;
   if (np == 0 || np > 2
       || !event_to_net_bit(fc, env, vlog_param(ctrl, 0), &n0, &b0, &e0)
       || (np == 2 && !event_to_net_bit(fc, env, vlog_param(ctrl, 1),
                                        &n1, &b1, &e1))) {
      emit_opaque(fc, 1, "unrecognised seq edge", s, env->bn->block);
      ACLEAR(body_stmts);
      return;
   }

   if (np == 1) {
      lower_always_seq(fc, env, &body_stmts, n0, b0, e0, -1, 0, CORE_EDGE_NONE);
   }
   else {
      vlog_node_t first = body_stmts.count > 0
         ? first_exec_stmt(body_stmts.items[0]) : NULL;
      if (first == NULL || vlog_kind(first) != V_IF || vlog_conds(first) == 0
          || !vlog_has_value(vlog_cond(first, 0))) {
         emit_opaque(fc, 1, "two-edge always without if", s, env->bn->block);
         ACLEAR(body_stmts);
         return;
      }
      vlog_node_t cond0 = vlog_value(vlog_cond(first, 0));
      const bool t0 = expr_mentions_net(fc, env, cond0, n0);
      const bool t1 = expr_mentions_net(fc, env, cond0, n1);
      if (t0 == t1) {
         emit_opaque(fc, 1, "ambiguous async reset", s, env->bn->block);
         ACLEAR(body_stmts);
         return;
      }
      if (t1)
         lower_always_seq(fc, env, &body_stmts, n0, b0, e0, n1, b1, e1);
      else
         lower_always_seq(fc, env, &body_stmts, n1, b1, e1, n0, b0, e0);
   }

   ACLEAR(body_stmts);
}

////////////////////////////////////////////////////////////////////////////////
// Region Flattening Driver

static void populate_block_nets(flat_ctx_t *fc, blk_node_t *bn,
                                blk_env_t *parent_env, bool is_root)
{
   blk_env_t *env = xcalloc(sizeof(blk_env_t));
   env->bn = bn;
   env->parent = parent_env;
   APUSH(fc->envs, env);
   hash_put(fc->bn_to_env, bn, env);
   APUSH(fc->r->blocks, bn->block);

   vlog_node_t body = bn->body;
   const unsigned ndecls = vlog_decls(body);
   env->net_map = hash_new(MAX(16u, ndecls * 2));

   // Populate genvar / runtime params into env->const_map
   const vlog_flags_t bflags = vlog_flags(body);
   if ((bflags & VLOG_F_GEN_SHARED) && tree_genmaps(bn->block) == 1
       && ndecls > 0) {
      vlog_node_t gv = vlog_decl(body, ndecls - 1);
      if (vlog_kind(gv) == V_GENVAR_DECL) {
         if (env->const_map == NULL)
            env->const_map = hash_new(8);
         const_val_t *cv = xcalloc(sizeof(const_val_t));
         cv->width = 32;
         cv->is_signed = true;
         cv->nwords = 1;
         cv->a_inline = (uint64_t)(uint32_t)tree_ival(
            tree_value(tree_genmap(bn->block, 0)));
         APUSH(fc->const_vals, cv);
         hash_put(env->const_map, gv, cv);
      }
   }
   else if ((bflags & VLOG_F_PARAM_SHARED) && tree_genmaps(bn->block) >= 2) {
      unsigned gp = 0;
      const unsigned nmaps = tree_genmaps(bn->block);
      for (unsigned i = 0; i < ndecls; i++) {
         vlog_node_t p = vlog_decl(body, i);
         if (vlog_kind(p) != V_LOCALPARAM
             || !(vlog_flags(p) & VLOG_F_RUNTIME_PARAM))
            continue;
         if (gp + 1 >= nmaps)
            break;
         jit_scalar_t a = {
            .integer = tree_ival(tree_value(tree_genmap(bn->block, gp)))
         };
         jit_scalar_t b = {
            .integer = tree_ival(tree_value(tree_genmap(bn->block, gp + 1)))
         };
         gp += 2;
         number_t num = number_from_jit(vlog_width(p), vlog_is_signed(p), a, b);
         const_val_t *cv = xcalloc(sizeof(const_val_t));
         cv->width = number_width(num);
         cv->is_signed = number_signed(num);
         cv->nwords = core_nwords(cv->width);
         if (cv->nwords == 1)
            number_word(num, 0, &cv->a_inline, &cv->b_inline);
         else {
            cv->a_wide = xmalloc_array(cv->nwords, sizeof(uint64_t));
            cv->b_wide = xmalloc_array(cv->nwords, sizeof(uint64_t));
            for (uint32_t w = 0; w < cv->nwords; w++)
               number_word(num, w, &cv->a_wide[w], &cv->b_wide[w]);
         }
         if (env->const_map == NULL)
            env->const_map = hash_new(8);
         APUSH(fc->const_vals, cv);
         hash_put(env->const_map, p, cv);
      }
   }

   const unsigned nets_before_blk = fc->r->nets.count;
   // Pass 1: create nets/memories for V_NET_DECL and V_VAR_DECL
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      const vlog_kind_t dk = vlog_kind(d);
      if (dk != V_NET_DECL && dk != V_VAR_DECL)
         continue;
      if (is_synth_sva_decl(d) || is_pca_decl(d))
         continue;

      uint32_t w = 1, md = 0;
      int64_t mlo = 0;
      bool sg = false, ts = false, im = false, mu = true;
      if (!decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu))
         continue;

      const bool scalarise_unpacked = im && (
         dk == V_NET_DECL
         || (md <= 64 && (bn->dyn_wr_mems == NULL
                          || !hset_contains(bn->dyn_wr_mems, d))));

      if (scalarise_unpacked) {
         const int32_t base_nid = (int32_t)fc->r->nets.count;
         const bool mat = bn->mat_decls != NULL && hset_contains(bn->mat_decls, d);
         for (uint32_t k = 0; k < md; k++) {
            const int32_t nid = (int32_t)fc->r->nets.count;
            core_net_t net = {
               .id           = nid,
               .width        = w,
               .is_signed    = sg,
               .is_two_state = ts,
               .is_mem       = false,
               .block        = bn->block,
               .decl         = d,
               .hier_name    = ident_sprintf("%s.%s[%"PRIi64"]",
                                             istr(bn->hier_name),
                                             istr(vlog_ident(d)),
                                             mlo + (int64_t)k),
               .alias_to     = -1,
               .driver_v     = -1,
               .init_v       = -1,
               .rd_vert      = -1,
            };
            if (mat) {
               net.flags |= CORE_NET_MATERIALISED;
               fc->r->n_materialised++;
            }
            APUSH(fc->r->nets, net);
         }
         if (mat) {
            core_mat_t cm = {
               .raw_nid       = base_nid,
               .nelems        = md,
               .is_mem        = false,
               .is_scalarised = true,
               .block         = bn->block,
               .decl          = d,
            };
            APUSH(fc->r->mat_nets, cm);
         }
         unpacked_arr_t *ua = xcalloc(sizeof(unpacked_arr_t));
         ua->base_net_id = base_nid;
         ua->depth = md;
         ua->lo = mlo;
         ua->up = mu;
         ua->width = w;
         ua->is_signed = sg;
         ua->decl = d;
         APUSH(fc->unpacked_arrs, ua);
         if (env->unpacked_map == NULL)
            env->unpacked_map = hash_new(16);
         hash_put(env->unpacked_map, d, ua);
         continue;
      }

      const int32_t nid = (int32_t)fc->r->nets.count;
      core_net_t net = {
         .id           = nid,
         .width        = w,
         .is_signed    = sg,
         .is_two_state = ts,
         .is_mem       = im,
         .mem_depth    = md,
         .mem_lo       = mlo,
         .mem_up       = mu,
         .block        = bn->block,
         .decl         = d,
         .hier_name    = ident_prefix(bn->hier_name, vlog_ident(d), '.'),
         .alias_to     = -1,
         .driver_v     = -1,
         .init_v       = -1,
         .rd_vert      = -1,
      };
      if (bn->wr_decls != NULL && hset_contains(bn->wr_decls, d))
         net.flags |= CORE_NET_WRITABLE;
      if (bn->mat_decls != NULL && hset_contains(bn->mat_decls, d)) {
         net.flags |= CORE_NET_MATERIALISED;
         fc->r->n_materialised++;
         core_mat_t cm = {
            .raw_nid       = nid,
            .nelems        = im ? md : 1u,
            .is_mem        = im,
            .is_scalarised = false,
            .dump_only     = bn->nd_decls == NULL
                             || !hset_contains(bn->nd_decls, d),
            .block         = bn->block,
            .decl          = d,
         };
         APUSH(fc->r->mat_nets, cm);
      }
      if (dk == V_NET_DECL) {
         if (vlog_subkind(d) == V_NET_SUPPLY0) {
            net.flags |= CORE_NET_CONST;
            net.driver_v = emit_const_fill(fc, w, 0, 0);
         }
         else if (vlog_subkind(d) == V_NET_SUPPLY1) {
            net.flags |= CORE_NET_CONST;
            net.driver_v = emit_const_fill(fc, w, UINT64_MAX, 0);
         }
      }
      APUSH(fc->r->nets, net);
      if (im) {
         APUSH(fc->r->memories, nid);
         env->has_mem = true;
      }
      hash_put(env->net_map, d, (void *)(intptr_t)(nid + 1));
   }

   // Pass 2: map V_PORT_DECL to its backing net (or create one if missing)
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) != V_PORT_DECL)
         continue;

      int32_t nid = -1;
      if (vlog_has_ref(d))
         nid = env_lookup_net(env, vlog_ref(d));
      if (nid < 0) {
         uint32_t w = 1, md = 0;
         int64_t mlo = 0;
         bool sg = false, ts = false, im = false, mu = true;
         decl_type_info(d, &w, &sg, &ts, &im, &md, &mlo, &mu);
         nid = (int32_t)fc->r->nets.count;
         core_net_t net = {
            .id           = nid,
            .width        = w,
            .is_signed    = sg,
            .is_two_state = ts,
            .block        = bn->block,
            .decl         = d,
            .hier_name    = ident_prefix(bn->hier_name, vlog_ident(d), '.'),
            .alias_to     = -1,
            .driver_v     = -1,
            .init_v       = -1,
            .rd_vert      = -1,
         };
         APUSH(fc->r->nets, net);
      }
      hash_put(env->net_map, d, (void *)(intptr_t)(nid + 1));

      if (is_root && !fc->is_fused_sv_child) {
         bool is_ext_port = false;
         const int nports = vlog_ports(body);
         for (int p = 0; p < nports; p++) {
            vlog_node_t pref = vlog_port(body, p);
            if (vlog_kind(pref) == V_REF && vlog_has_ref(pref)
                && vlog_ref(pref) == d) {
               is_ext_port = true;
               break;
            }
         }
         if (is_ext_port) {
            if (vlog_subkind(d) == V_PORT_INPUT) {
               fc->r->nets.items[nid].flags |= CORE_NET_INPUT;
               APUSH(fc->r->inputs, nid);
               APUSH(fc->r->input_ports, d);
            }
            else if (vlog_subkind(d) == V_PORT_OUTPUT
                     && (bn->inout_passthru_ports == NULL
                         || !hset_contains(bn->inout_passthru_ports, d))) {
               fc->r->nets.items[nid].flags |= CORE_NET_OUTPUT;
               APUSH(fc->r->outputs, nid);
               APUSH(fc->r->output_ports, d);
            }
         }
      }
   }

   tag_sv_nets(fc->r, nets_before_blk);

   for (unsigned i = 0; i < bn->children.count; i++) {
      blk_node_t *ch = bn->children.items[i];
      if (ch->region_id == (fc->is_fused_sv_child ? INT32_MAX : fc->r->id))
         populate_block_nets(fc, ch, env, false);
   }
}

// Returns canonical whole-net ID if `expr` refers to the entire net (either
// plain V_REF or full-width V_PART_SELECT like sig[31:0] on a 32-bit net).
static int32_t whole_net_ref(flat_ctx_t *fc, blk_env_t *env, vlog_node_t expr)
{
   if (expr == NULL)
      return -1;

   if (vlog_kind(expr) == V_REF && vlog_has_ref(expr)) {
      const int32_t nid = env_lookup_net(env, vlog_ref(expr));
      return nid >= 0 ? core_net_find(fc->r, nid) : -1;
   }

   if (vlog_kind(expr) == V_PART_SELECT || vlog_kind(expr) == V_BIT_SELECT) {
      blk_node_t *owner = NULL;
      vlog_node_t decl = NULL;
      int64_t elem_pos = -1;
      uint64_t lo64 = 0, hi64 = 0;
      if (target_static_range(env->bn, expr, &owner, &decl, &elem_pos,
                              &lo64, &hi64, false, NULL)) {
         blk_env_t *oenv = hash_get(fc->bn_to_env, owner);
         if (oenv != NULL) {
            unpacked_arr_t *ua = env_lookup_unpacked(oenv, decl);
            if (ua != NULL && elem_pos >= 0 && (uint64_t)elem_pos < ua->depth) {
               const uint64_t ebase = (uint64_t)elem_pos * ua->width;
               if (lo64 == ebase && hi64 + 1 == ebase + ua->width)
                  return core_net_find(fc->r, ua->base_net_id + (int32_t)elem_pos);
            }
            else if (ua == NULL) {
               const int32_t raw_nid = env_lookup_net(oenv, decl);
               if (raw_nid >= 0) {
                  const int32_t nid = core_net_find(fc->r, raw_nid);
                  const core_net_t *net = &(fc->r->nets.items[nid]);
                  if (!net->is_mem && lo64 == 0 && hi64 + 1 == net->width)
                     return nid;
               }
            }
         }
      }
   }

   return -1;
}

static void collapse_port_maps(flat_ctx_t *fc, blk_node_t *bn, bool is_root)
{
   if (!is_root && !bn->is_gen && bn->parent != NULL) {
      blk_env_t *cenv = hash_get(fc->bn_to_env, bn);
      blk_env_t *penv = hash_get(fc->bn_to_env, bn->parent);
      const unsigned bdecls = tree_decls(bn->block);
      for (unsigned i = 0; i < bdecls; i++) {
         tree_t td = tree_decl(bn->block, i);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm))
            continue;

         vlog_node_t formal = vlog_ref(pm);
         vlog_node_t actual = vlog_has_value(pm) ? vlog_value(pm) : NULL;
         if (actual == NULL)
            continue;

         const int32_t raw_cnid = env_lookup_net(cenv, formal);
         if (raw_cnid < 0)
            continue;
         const int32_t cnid = core_net_find(fc->r, raw_cnid);
         const int32_t pnid = whole_net_ref(fc, penv, actual);

         bool collapsed = false;
         if (pnid >= 0 && pnid != cnid) {
            core_net_t *pnet = &(fc->r->nets.items[pnid]);
            core_net_t *cnet = &(fc->r->nets.items[cnid]);
            const bool both_root_io =
               ((pnet->flags & (CORE_NET_INPUT | CORE_NET_OUTPUT)) != 0)
               && ((cnet->flags & (CORE_NET_INPUT | CORE_NET_OUTPUT)) != 0);
            const bool either_tri_pull =
               (pnet->decl != NULL && vlog_kind(pnet->decl) == V_NET_DECL
                && (vlog_subkind(pnet->decl) == V_NET_TRI0
                    || vlog_subkind(pnet->decl) == V_NET_TRI1))
               || (cnet->decl != NULL && vlog_kind(cnet->decl) == V_NET_DECL
                   && (vlog_subkind(cnet->decl) == V_NET_TRI0
                       || vlog_subkind(cnet->decl) == V_NET_TRI1));
            const bool wr_no_collapse =
               (vlog_subkind(formal) == V_PORT_OUTPUT
                && ((pnet->flags | cnet->flags) & CORE_NET_WRITABLE) != 0
                && ((cnet->decl != NULL && vlog_kind(cnet->decl) == V_VAR_DECL)
                    || (bn->cut_assign_decls != NULL
                        && hset_contains(bn->cut_assign_decls,
                                         canonical_decl(formal)))))
               || (vlog_subkind(formal) == V_PORT_INPUT
                   && (cnet->flags & CORE_NET_WRITABLE) != 0
                   && !(pnet->flags & CORE_NET_WRITABLE));
            if (!pnet->is_mem && !cnet->is_mem
                && pnet->width == cnet->width
                && pnet->is_two_state == cnet->is_two_state
                && !both_root_io && !either_tri_pull && !wr_no_collapse) {
               // Always merge child into parent (or root IO stays representative)
               int32_t rep = pnid, sub = cnid;
               if ((cnet->flags & (CORE_NET_INPUT | CORE_NET_OUTPUT)) != 0) {
                  rep = cnid;
                  sub = pnid;
               }
               fc->r->nets.items[sub].alias_to = rep;
               fc->r->nets.items[rep].flags |=
                  (fc->r->nets.items[sub].flags
                   & (CORE_NET_MATERIALISED | CORE_NET_WRITABLE));
               if (fc->r->nets.items[rep].driver_v < 0
                   && fc->r->nets.items[sub].driver_v >= 0)
                  fc->r->nets.items[rep].driver_v = fc->r->nets.items[sub].driver_v;
               fc->r->n_collapsed_nets++;
               collapsed = true;
            }
         }

         if (!collapsed) {
            port_assign_t pa = {
               .parent_env = penv,
               .child_env  = cenv,
               .formal     = formal,
               .actual     = actual,
            };
            APUSH(fc->port_assigns, pa);
         }
      }
   }

   for (unsigned i = 0; i < bn->children.count; i++) {
      blk_node_t *ch = bn->children.items[i];
      if (ch->region_id == (fc->is_fused_sv_child ? INT32_MAX : fc->r->id))
         collapse_port_maps(fc, ch, false);
   }
}

static int32_t emit_const_init_vert(flat_ctx_t *fc, blk_env_t *env,
                                    vlog_node_t rhs, uint32_t target_w)
{
   if (target_w == 0)
      target_w = 1;
   const uint32_t dst_nw = core_nwords(target_w);

   if (vlog_kind(rhs) == V_NUMBER) {
      if (vlog_flags(rhs) & VLOG_F_FILL) {
         const vlog_logic_t b = number_bit(vlog_number(rhs), 0);
         const uint64_t af = (b & 1u) ? UINT64_MAX : 0;
         const uint64_t bf = (b & 2u) ? UINT64_MAX : 0;
         return emit_const_fill(fc, target_w, af, bf);
      }
      const int32_t nv = emit_const_number(fc, vlog_number(rhs));
      const core_vert_t *cv = &(fc->r->verts.items[nv]);
      if (cv->width == target_w)
         return nv;
      uint64_t *a LOCAL = xcalloc_array(dst_nw, sizeof(uint64_t));
      uint64_t *b LOCAL = xcalloc_array(dst_nw, sizeof(uint64_t));
      const uint32_t copy_bits = MIN(cv->width, target_w);
      for (uint32_t i = 0; i < copy_bits; i++) {
         const uint32_t w = i >> 6, bit = i & 63u;
         if ((fc->r->const_a.items[cv->const_off + w] >> bit) & 1u)
            a[w] |= (UINT64_C(1) << bit);
         if ((fc->r->const_b.items[cv->const_off + w] >> bit) & 1u)
            b[w] |= (UINT64_C(1) << bit);
      }
      if (target_w > cv->width && cv->is_signed && cv->width > 0) {
         const uint32_t msb = cv->width - 1;
         const uint64_t sa = (fc->r->const_a.items[cv->const_off + (msb >> 6)]
                              >> (msb & 63u)) & 1u;
         const uint64_t sb = (fc->r->const_b.items[cv->const_off + (msb >> 6)]
                              >> (msb & 63u)) & 1u;
         for (uint32_t i = cv->width; i < target_w; i++) {
            const uint32_t w = i >> 6, bit = i & 63u;
            if (sa) a[w] |= (UINT64_C(1) << bit);
            if (sb) b[w] |= (UINT64_C(1) << bit);
         }
      }
      return emit_const_words(fc, target_w, a, b, false);
   }

   int64_t ival = 0;
   if (blk_eval_const_int(env->bn, rhs, &ival)) {
      if (dst_nw == 1)
         return emit_const_u64(fc, target_w, (uint64_t)ival, 0, false);
      uint32_t rw = 0;
      bool rsg = false;
      expr_self_type(fc, env, rhs, &rw, &rsg);
      uint64_t *a LOCAL = xcalloc_array(dst_nw, sizeof(uint64_t));
      uint64_t *b LOCAL = xcalloc_array(dst_nw, sizeof(uint64_t));
      a[0] = (uint64_t)ival;
      if (rsg && ival < 0) {
         for (uint32_t w = 1; w < dst_nw; w++)
            a[w] = UINT64_MAX;
      }
      return emit_const_words(fc, target_w, a, b, false);
   }

   return -1;
}

static void patch_net_init_const(flat_ctx_t *fc, int32_t nid,
                                 uint32_t slice_lo, uint32_t slice_w,
                                 int32_t rv)
{
   core_net_t *net = &(fc->r->nets.items[nid]);
   if (slice_lo == 0 && slice_w == net->width) {
      net->init_v = rv;
      return;
   }

   const uint32_t nw = core_nwords(net->width);
   uint64_t *a LOCAL = xcalloc_array(nw, sizeof(uint64_t));
   uint64_t *b LOCAL = xcalloc_array(nw, sizeof(uint64_t));

   if (net->init_v >= 0 && fc->r->verts.items[net->init_v].op == CORE_OP_CONST) {
      const core_vert_t *bv = &(fc->r->verts.items[net->init_v]);
      for (uint32_t w = 0; w < nw && w < bv->const_nwords; w++) {
         a[w] = fc->r->const_a.items[bv->const_off + w];
         b[w] = fc->r->const_b.items[bv->const_off + w];
      }
   }
   else if (!net->is_two_state && !fc->r->two_state_mode) {
      for (uint32_t w = 0; w < nw; w++) {
         a[w] = UINT64_MAX;
         b[w] = UINT64_MAX;
      }
   }

   const core_vert_t *src = &(fc->r->verts.items[rv]);
   for (uint32_t i = 0; i < slice_w && slice_lo + i < net->width; i++) {
      const uint32_t sw = i >> 6, sb = i & 63u;
      const uint32_t dw = (slice_lo + i) >> 6, db = (slice_lo + i) & 63u;
      const uint64_t dm = UINT64_C(1) << db;
      const uint64_t sa = (sw < src->const_nwords)
         ? ((fc->r->const_a.items[src->const_off + sw] >> sb) & 1u) : 0u;
      const uint64_t sbv = (sw < src->const_nwords)
         ? ((fc->r->const_b.items[src->const_off + sw] >> sb) & 1u) : 0u;
      if (sa) a[dw] |= dm; else a[dw] &= ~dm;
      if (sbv) b[dw] |= dm; else b[dw] &= ~dm;
   }

   const int32_t nv = emit_const_words(fc, net->width, a, b, net->is_signed);
   fc->r->nets.items[nid].init_v = nv;
}

static void lower_initial_stmt(flat_ctx_t *fc, blk_env_t *env, vlog_node_t s,
                               hset_t *locals)
{
   if (s == NULL)
      return;

   switch (vlog_kind(s)) {
   case V_EMPTY:
      return;
   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_decls(s); i++) {
         vlog_node_t d = vlog_decl(s, i);
         if (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_LOCAL_DECL)
            hset_insert(locals, d);
      }
      for (unsigned i = 0; i < vlog_stmts(s); i++)
         lower_initial_stmt(fc, env, vlog_stmt(s, i), locals);
      return;
   case V_BASSIGN:
   case V_NBASSIGN:
      {
         vlog_node_t tgt = vlog_target(s);
         vlog_node_t base = tgt;
         while (base != NULL
                && (vlog_kind(base) == V_BIT_SELECT
                    || vlog_kind(base) == V_PART_SELECT
                    || vlog_kind(base) == V_MEMBER_REF))
            base = vlog_value(base);
         if (base != NULL && vlog_kind(base) == V_REF && vlog_has_ref(base)
             && locals != NULL && hset_contains(locals, vlog_ref(base)))
            return;

         blk_node_t *owner = NULL;
         vlog_node_t decl = NULL;
         int64_t elem_pos = -1;
         uint64_t lo = 0, hi = 0;
         bool exact = false;
         if (!target_static_range(env->bn, tgt, &owner, &decl, &elem_pos,
                                  &lo, &hi, false, &exact)
             || !exact || owner != env->bn || elem_pos == -2) {
            emit_opaque(fc, 1, "unsupported initial lhs", s, env->bn->block);
            return;
         }

         int32_t raw_nid = -1;
         if (elem_pos >= 0) {
            unpacked_arr_t *ua = env_lookup_unpacked(env, decl);
            if (ua == NULL || (uint64_t)elem_pos >= ua->depth) {
               emit_opaque(fc, 1, "initial on unscalarised memory",
                           s, env->bn->block);
               return;
            }
            raw_nid = ua->base_net_id + (int32_t)elem_pos;
            const uint64_t elem_base = (uint64_t)elem_pos * ua->width;
            lo -= elem_base;
            hi -= elem_base;
         }
         else {
            raw_nid = env_lookup_net(env, decl);
         }
         if (raw_nid < 0) {
            emit_opaque(fc, 1, "unknown initial net", s, env->bn->block);
            return;
         }

         const int32_t nid = core_net_find(fc->r, raw_nid);
         if (fc->r->nets.items[nid].is_mem) {
            emit_opaque(fc, 1, "initial on memory", s, env->bn->block);
            return;
         }

         const uint32_t slice_lo = (uint32_t)lo;
         const uint32_t slice_w  = (uint32_t)(hi - lo + 1);
         const int32_t rv = emit_const_init_vert(fc, env, vlog_value(s), slice_w);
         if (rv < 0) {
            emit_opaque(fc, 1, "non-const initial rhs", s, env->bn->block);
            return;
         }
         patch_net_init_const(fc, nid, slice_lo, slice_w, rv);
      }
      return;
   default:
      emit_opaque(fc, 1, "unsupported initial stmt", s, env->bn->block);
      return;
   }
}

static int32_t udp_level_const(flat_ctx_t *fc, unsigned sym)
{
   switch (sym) {
   case '0': return emit_const_u64(fc, 1, 0, 0, false);
   case '1': return emit_const_u64(fc, 1, 1, 0, false);
   default:  return emit_const_u64(fc, 1, 1, 1, false);   // x
   }
}

static void lower_comb_udp(flat_ctx_t *fc, blk_env_t *env, vlog_node_t body,
                           vlog_node_t table)
{
   const int nins = vlog_ports(body) - 1;
   int32_t *in_v LOCAL = xmalloc_array(nins, sizeof(int32_t));
   for (int j = 0; j < nins; j++) {
      const int32_t raw = env_lookup_net(env, vlog_ref(vlog_port(body, j + 1)));
      if (raw < 0) {
         emit_opaque(fc, 1, "udp input net missing", table, env->bn->block);
         return;
      }
      in_v[j] = emit_net_rd(fc, raw);
   }

   const int32_t out_raw = env_lookup_net(env, vlog_ref(vlog_port(body, 0)));
   if (out_raw < 0) {
      emit_opaque(fc, 1, "udp output net missing", table, env->bn->block);
      return;
   }

   // Conditions in table order up to the first entry with no condition
   const int nentries = vlog_params(table);
   A(int32_t) conds = AINIT;
   A(int32_t) vals = AINIT;
   for (int i = 0; i < nentries; i++) {
      vlog_node_t entry = vlog_param(table, i);
      int32_t cond = -1;
      for (int j = 0; j < nins; j++) {
         const unsigned sym = vlog_ival(vlog_param(entry, j));
         int32_t m;
         if (sym == '?')
            continue;
         else if (sym == 'b' || sym == 'B') {
            const int32_t m0 = emit_case_match(
               fc, in_v[j], udp_level_const(fc, '0'), V_CASE_NORMAL);
            const int32_t m1 = emit_case_match(
               fc, in_v[j], udp_level_const(fc, '1'), V_CASE_NORMAL);
            m = emit_binary(fc, CORE_OP_OR, m0, m1, 1, false);
         }
         else
            m = emit_case_match(fc, in_v[j], udp_level_const(fc, sym),
                                V_CASE_NORMAL);
         cond = cond < 0 ? m : emit_binary(fc, CORE_OP_AND, cond, m, 1, false);
      }
      APUSH(conds, cond);
      APUSH(vals, udp_level_const(fc, vlog_ival(vlog_param(entry, nins))));
      if (cond < 0)
         break;
   }

   int32_t res = udp_level_const(fc, 'x');
   for (unsigned i = conds.count; i-- > 0;) {
      if (conds.items[i] < 0)
         res = vals.items[i];
      else
         res = emit_mux_if(fc, conds.items[i], vals.items[i], res);
   }
   ACLEAR(conds);
   ACLEAR(vals);

   const int32_t nid = core_net_find(fc->r, out_raw);
   fc->r->nets.items[nid].driver_v = res;
   if (fc->r->verts.items[res].op == CORE_OP_CONST)
      fc->r->nets.items[nid].flags |= CORE_NET_CONST;
}

// A sequential primitive (IEEE 1800-2017 29.5, 29.6) is a state machine
// with the semantics of svsim_eval_sequdp: the output q and the previous
// value of every used input are flip-flops of a derived clock that rises
// when an input changes (z is x for the table, so a z to x change is none)
// and, once, at time zero.  At that first run the previous values are the
// current ones (no edge) and only the level rows run, as the time zero pass
// of svsim does.  The next value is the first row that matches (x when none
// does, no change for '-').

static int32_t udp_new_net(flat_ctx_t *fc, blk_node_t *bn, const char *name,
                           uint32_t width, bool two_state, unsigned flags)
{
   const int32_t nid = (int32_t)fc->r->nets.count;
   core_net_t net = {
      .id           = nid,
      .width        = width,
      .is_two_state = two_state,
      .flags        = flags,
      .block        = bn->block,
      .hier_name    = ident_prefix(bn->hier_name, ident_new(name), '.'),
      .alias_to     = -1,
      .driver_v     = -1,
      .init_v       = -1,
      .rd_vert      = -1,
   };
   APUSH(fc->r->nets, net);
   return nid;
}

static int32_t udp_match_set(flat_ctx_t *fc, int32_t v, unsigned allow)
{
   // allow: bit 0 = 0, bit 1 = 1, bit 3 = x; true when v is one of them
   allow &= 0xb;
   if (allow == 0xb)
      return fc->v_const1_1;
   if (allow == 0)
      return fc->v_const0_1;

   int32_t res = -1;
   for (unsigned val = 0; val < 4; val++) {
      if (!(allow & (1u << val)))
         continue;
      const int32_t m = emit_case_match(
         fc, v, udp_level_const(fc, val == 0 ? '0' : val == 1 ? '1' : 'x'),
         V_CASE_NORMAL);
      res = res < 0 ? m : emit_binary(fc, CORE_OP_OR, res, m, 1, false);
   }
   return res;
}

static int32_t udp_and(flat_ctx_t *fc, int32_t a, int32_t b)
{
   return a < 0 ? b : emit_binary(fc, CORE_OP_AND, a, b, 1, false);
}

static void lower_seq_udp(flat_ctx_t *fc, blk_env_t *env, vlog_node_t body,
                          vlog_node_t table)
{
   blk_node_t *bn = env->bn;
   const int nins = vlog_ports(body) - 1;
   const uint32_t used = vlog_udp_svsim_seq_inputs_used(body);

   const int32_t out_raw = env_lookup_net(env, vlog_ref(vlog_port(body, 0)));
   if (out_raw < 0) {
      emit_opaque(fc, 1, "udp output net missing", table, bn->block);
      return;
   }
   const int32_t q_nid = core_net_find(fc->r, out_raw);

   int32_t n_v[SVSIM_SEQUDP_MAX_INPUTS], p_nid[SVSIM_SEQUDP_MAX_INPUTS];
   int32_t p_v[SVSIM_SEQUDP_MAX_INPUTS], de_v[SVSIM_SEQUDP_MAX_INPUTS];
   int32_t pe_v[SVSIM_SEQUDP_MAX_INPUTS];
   for (int j = 0; j < nins; j++) {
      n_v[j] = p_nid[j] = p_v[j] = de_v[j] = pe_v[j] = -1;
      if (!(used & (UINT32_C(1) << j)))
         continue;
      const int32_t raw = env_lookup_net(env, vlog_ref(vlog_port(body, j + 1)));
      if (raw < 0) {
         emit_opaque(fc, 1, "udp input net missing", table, bn->block);
         return;
      }
      // z is x for the table
      n_v[j] = emit_binary(fc, CORE_OP_OR, emit_net_rd(fc, raw),
                           fc->v_const0_1, 1, false);
   }

   const uint32_t nrows = vlog_udp_svsim_seq_encode(body, NULL, NULL, NULL, NULL);
   svsim_seq_row_t *rows LOCAL = xmalloc_array(nrows, sizeof(svsim_seq_row_t));
   bool has_init = false, has_level = false;
   uint8_t init_val = 0;
   vlog_udp_svsim_seq_encode(body, rows, &has_init, &init_val, &has_level);

   // One state word U = {prev inputs, armed, q}, a latch that is always
   // enabled and reads itself: it is a combinational step, so the output
   // changes in the active region as the output of a primitive does
   unsigned nu = 0;
   for (int j = 0; j < nins; j++)
      nu += n_v[j] >= 0;
   const uint32_t uw = 2 + nu;
   const int32_t u_nid = udp_new_net(fc, bn, "$udp_state", uw, false,
                                     CORE_NET_LATCH);
   const int32_t u_rd = emit_net_rd(fc, u_nid);
   const int32_t q_rd = emit_extract(fc, u_rd, 0, 1);
   const int32_t a_v = emit_extract(fc, u_rd, 1, 1);

   int32_t any_diff = -1;
   unsigned k = 0;
   for (int j = 0; j < nins; j++) {
      if (n_v[j] < 0)
         continue;
      p_v[j] = emit_extract(fc, u_rd, 2 + k++, 1);
      const int32_t diff = emit_binary(fc, CORE_OP_CNEQ, n_v[j], p_v[j], 1,
                                       false);
      de_v[j] = emit_binary(fc, CORE_OP_AND, a_v, diff, 1, false);
      pe_v[j] = emit_mux_if(fc, a_v, p_v[j], n_v[j]);
      any_diff = any_diff < 0 ? diff
         : emit_binary(fc, CORE_OP_OR, any_diff, diff, 1, false);
   }
   const int32_t act = emit_binary(
      fc, CORE_OP_OR, emit_unary(fc, CORE_OP_NOT, a_v, 1, false),
      any_diff >= 0 ? any_diff : fc->v_const0_1, 1, false);

   const int32_t q_n = emit_binary(fc, CORE_OP_OR, q_rd, fc->v_const0_1, 1,
                                   false);

   int32_t cond[nrows > 0 ? nrows : 1];
   for (uint32_t i = 0; i < nrows; i++) {
      const svsim_seq_row_t *r = &(rows[i]);
      int32_t c = udp_match_set(fc, q_n, r->q_allow);
      for (int j = 0; j < nins && c != fc->v_const0_1; j++) {
         if (n_v[j] < 0)
            continue;
         const unsigned cur_allow = ~(unsigned)(r->cur_reject >> (4 * j));
         const unsigned prev_allow = ~(unsigned)(r->prev_reject >> (4 * j));
         const int32_t mc = udp_match_set(fc, n_v[j], cur_allow);
         c = mc == fc->v_const1_1 ? c : udp_and(fc, c, mc);
         if ((r->edge_col_mask >> (4 * j)) & 0xf) {
            const int32_t mp = udp_match_set(fc, pe_v[j], prev_allow);
            c = mp == fc->v_const1_1 ? c : udp_and(fc, c, mp);
            c = udp_and(fc, c, de_v[j]);
         }
      }
      cond[i] = c;
   }

   // The armed run with no matching row gives x; the time zero run holds
   int32_t res = emit_mux_if(fc, a_v, udp_level_const(fc, 'x'), q_rd);
   for (uint32_t i = nrows; i-- > 0;) {
      const svsim_seq_row_t *r = &(rows[i]);
      int32_t val;
      switch (r->next_val) {
      case SVSIM_SEQ_VAL_0:    val = udp_level_const(fc, '0'); break;
      case SVSIM_SEQ_VAL_1:    val = udp_level_const(fc, '1'); break;
      case SVSIM_SEQ_VAL_X:    val = udp_level_const(fc, 'x'); break;
      default:                 val = q_rd; break;
      }
      res = emit_mux_if(fc, cond[i], val, res);
   }

   // Without an initial statement the time zero run evaluates the level rows
   if (has_init || !has_level)
      res = emit_mux_if(fc, a_v, res, q_rd);
   // No change of an input, no evaluation
   res = emit_mux_if(fc, act, res, q_rd);

   int32_t parts[SVSIM_SEQUDP_MAX_INPUTS + 2];
   unsigned np = 0;
   for (int j = nins; j-- > 0;)
      if (n_v[j] >= 0)
         parts[np++] = n_v[j];
   parts[np++] = fc->v_const1_1;
   parts[np++] = res;
   const int32_t d_v = emit_concat(fc, parts, np);

   core_net_t *un = &(fc->r->nets.items[u_nid]);
   const int32_t lid = alloc_vert(fc, CORE_OP_LATCH, uw, false, false);
   const int32_t aux = (int32_t)fc->r->latches.count;
   core_latch_t lt = {
      .vert_id = lid,
      .net_id  = u_nid,
      .en_v    = fc->v_const1_1,
      .d_v     = d_v,
   };
   APUSH(fc->r->latches, lt);
   fc->r->verts.items[lid].aux_id = aux;
   fc->r->verts.items[lid].a = fc->v_const1_1;
   fc->r->verts.items[lid].b = d_v;
   un = &(fc->r->nets.items[u_nid]);
   un->flags |= CORE_NET_LATCH;

   // The reg of the primitive starts at its initial value, else at x
   int32_t ip[SVSIM_SEQUDP_MAX_INPUTS + 2];
   unsigned ni = 0;
   for (unsigned m = 0; m < nu; m++)
      ip[ni++] = fc->v_const0_1;
   ip[ni++] = fc->v_const0_1;
   ip[ni++] = udp_level_const(
      fc, has_init ? (init_val == SVSIM_SEQ_VAL_0 ? '0'
                      : init_val == SVSIM_SEQ_VAL_1 ? '1' : 'x') : 'x');
   un->init_v = emit_concat(fc, ip, ni);

   // The output of the primitive is the next value itself: evaluating it
   // again on the updated state gives the same value (no input changed)
   fc->r->nets.items[q_nid].driver_v = res;
}

static void lower_block_body(flat_ctx_t *fc, blk_node_t *bn)
{
   blk_env_t *env = hash_get(fc->bn_to_env, bn);
   vlog_node_t body = bn->body;

   // Inline V_NET_DECL continuous assignments & V_VAR_DECL constant initialisers
   const unsigned ndecls = vlog_decls(body);
   for (unsigned i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) == V_NET_DECL && vlog_has_value(d)) {
         const int32_t raw_nid = env_lookup_net(env, d);
         if (raw_nid < 0)
            continue;
         const int32_t nid = core_net_find(fc->r, raw_nid);
         const core_net_t *net = &(fc->r->nets.items[nid]);
         int32_t rhs_v = lower_rhs_expr(fc, env, NULL, vlog_value(d), net->width);
         rhs_v = emit_resize(fc, rhs_v, net->width,
                             fc->r->verts.items[rhs_v].is_signed != 0);
         fc->r->nets.items[nid].driver_v = rhs_v;
         if (fc->r->verts.items[rhs_v].op == CORE_OP_CONST)
            fc->r->nets.items[nid].flags |= CORE_NET_CONST;
      }
      else if (vlog_kind(d) == V_VAR_DECL && vlog_has_value(d)) {
         if (bn->cut_assign_decls != NULL
             && hset_contains(bn->cut_assign_decls, d))
            continue;
         const int32_t raw_nid = env_lookup_net(env, d);
         if (raw_nid >= 0) {
            const int32_t nid = core_net_find(fc->r, raw_nid);
            const core_net_t *net = &(fc->r->nets.items[nid]);
            int32_t iv = emit_const_init_vert(fc, env, vlog_value(d), net->width);
            if (iv < 0) {
               iv = lower_rhs_expr(fc, env, NULL, vlog_value(d), net->width);
               iv = emit_resize(fc, iv, net->width,
                                fc->r->verts.items[iv].is_signed != 0);
            }
            fc->r->nets.items[nid].init_v = iv;
         }
      }
   }

   // Lower accepted constant V_INITIAL blocks before V_ALWAYS/V_ASSIGN so
   // net_init_const sees their initial values (and overwrites decl init in order)
   const unsigned nstmts = vlog_stmts(body);
   for (unsigned i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (bn->obs_stmt_set != NULL && hset_contains(bn->obs_stmt_set, s))
         continue;
      if (vlog_kind(s) == V_INITIAL) {
         ident_t pkg_name = NULL;
         if (is_scope_init_initial(s, &pkg_name)) {
            bool dup = false;
            for (unsigned k = 0; k < fc->r->init_pkgs.count; k++) {
               if (fc->r->init_pkgs.items[k] == pkg_name) {
                  dup = true;
                  break;
               }
            }
            if (!dup)
               APUSH(fc->r->init_pkgs, pkg_name);
            continue;
         }
         hset_t *locals = hset_new(8);
         for (unsigned j = 0; j < vlog_stmts(s); j++)
            lower_initial_stmt(fc, env, vlog_stmt(s, j), locals);
         hset_free(locals);
      }
   }

   // Statements
   for (unsigned i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (bn->obs_stmt_set != NULL && hset_contains(bn->obs_stmt_set, s))
         continue;
      if (is_synth_sva_proc(s))
         continue;
      switch (vlog_kind(s)) {
      case V_INST_LIST:
      case V_GEN_BLOCK:
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_DEFPARAM:
      case V_EMPTY:
      case V_ATTR_INST:
      case V_INITIAL:
      case V_SPECIFY:    // Inert, see specify_is_inert
         break;

      case V_ASSIGN:
         {
            uint32_t lw;
            bool lsg;
            expr_self_type(fc, env, vlog_target(s), &lw, &lsg);
            const int32_t rv = lower_rhs_expr(fc, env, NULL, vlog_value(s), lw);
            record_cont_assign_lhs(fc, env, vlog_target(s), rv);
         }
         break;

      case V_GATE_INST:
         if (!is_implicit_net_pull_gate(s) && !is_gate_array_template(s))
            lower_gate_inst(fc, env, s);
         break;

      case V_UDP_TABLE:
         if (vlog_subkind(s) == V_UDP_SEQ)
            lower_seq_udp(fc, env, body, s);
         else
            lower_comb_udp(fc, env, body, s);
         break;

      case V_ALWAYS:
         lower_always_stmt(fc, env, s);
         break;

      default:
         emit_opaque(fc, 1, "unsupported top stmt", s, bn->block);
         break;
      }
   }

   for (unsigned i = 0; i < bn->children.count; i++) {
      blk_node_t *ch = bn->children.items[i];
      if (ch->region_id == (fc->is_fused_sv_child ? INT32_MAX : fc->r->id))
         lower_block_body(fc, ch);
   }
}

static int cmp_slice_wr(const void *a, const void *b)
{
   const core_slice_wr_t *sa = a;
   const core_slice_wr_t *sb = b;
   if (sa->lo < sb->lo) return -1;
   if (sa->lo > sb->lo) return 1;
   return 0;
}

static void assemble_slice_drivers(flat_ctx_t *fc)
{
   core_region_t *r = fc->r;
   for (unsigned i = 0; i < r->nets.count; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0 || net->slice_wrs.count == 0
          || !(net->flags & CORE_NET_SV_SIG))
         continue;

      qsort(net->slice_wrs.items, net->slice_wrs.count,
            sizeof(core_slice_wr_t), cmp_slice_wr);

      if (net->driver_v >= 0) {
         // Patch onto existing base driver
         int32_t cur = net->driver_v;
         for (unsigned j = 0; j < net->slice_wrs.count; j++) {
            const core_slice_wr_t *sw = &(net->slice_wrs.items[j]);
            cur = emit_part_insert(fc, cur, sw->lo, sw->width, sw->val_v);
         }
         net->driver_v = cur;
         continue;
      }

      // Build single CONCAT from MSB down to LSB (filling any undriven gaps)
      const bool is_var = (net->decl != NULL
                           && vlog_kind(net->decl) != V_NET_DECL);
      A(int32_t) lsb_to_msb = AINIT;
      uint32_t pos = 0;
      for (unsigned j = 0; j < net->slice_wrs.count; j++) {
         const core_slice_wr_t *sw = &(net->slice_wrs.items[j]);
         if (sw->lo > pos) {
            const uint32_t gap = sw->lo - pos;
            const int32_t z = net->is_two_state
               ? emit_const_fill(fc, gap, 0, 0)
               : emit_const_fill(fc, gap, is_var ? UINT64_MAX : 0, UINT64_MAX);
            APUSH(lsb_to_msb, z);
            pos = sw->lo;
         }
         if (sw->lo == pos) {
            APUSH(lsb_to_msb, sw->val_v);
            pos += sw->width;
         }
         else if (sw->lo + sw->width > pos) {
            const uint32_t skip = pos - sw->lo;
            const uint32_t rem = sw->width - skip;
            APUSH(lsb_to_msb, emit_extract(fc, sw->val_v, skip, rem));
            pos += rem;
         }
      }
      if (pos < net->width) {
         const uint32_t gap = net->width - pos;
         const int32_t z = net->is_two_state
            ? emit_const_fill(fc, gap, 0, 0)
            : emit_const_fill(fc, gap, is_var ? UINT64_MAX : 0, UINT64_MAX);
         APUSH(lsb_to_msb, z);
      }

      // Reverse to MSB-first for CORE_OP_CONCAT
      A(int32_t) msb_to_lsb = AINIT;
      ARESERVE(msb_to_lsb, lsb_to_msb.count);
      for (int j = (int)lsb_to_msb.count - 1; j >= 0; j--)
         APUSH(msb_to_lsb, lsb_to_msb.items[j]);

      net->driver_v = emit_concat(fc, msb_to_lsb.items, msb_to_lsb.count);
      if (fc->r->verts.items[net->driver_v].op == CORE_OP_CONST)
         net->flags |= CORE_NET_CONST;
      ACLEAR(lsb_to_msb);
      ACLEAR(msb_to_lsb);
   }
}

static void resolve_wire_bit(core_region_t *r, int32_t *net_id, uint32_t *bit)
{
   int32_t nid = core_net_find(r, *net_id);
   uint32_t b = *bit;
   for (unsigned depth = 0; depth < 64; depth++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if ((net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH)) != 0
          || net->is_mem || net->driver_v < 0)
         break;
      int32_t dv = net->driver_v;
      bool advanced = false;
      for (unsigned inner = 0; inner < 16 && dv >= 0; inner++) {
         const core_vert_t *v = &(r->verts.items[dv]);
         if (v->op == CORE_OP_NET_RD && v->a >= 0) {
            const int32_t src_nid = core_net_find(r, v->a);
            if (src_nid == nid || b >= r->nets.items[src_nid].width)
               return;
            nid = src_nid;
            advanced = true;
            break;
         }
         else if (v->op == CORE_OP_EXTRACT && v->a >= 0 && b < v->width) {
            b += v->bit_lo;
            dv = v->a;
         }
         else if (v->op == CORE_OP_ZEXT && v->a >= 0
                  && b < r->verts.items[v->a].width) {
            dv = v->a;
         }
         else if (v->op == CORE_OP_CONCAT) {
            uint32_t pos = 0;
            int32_t hit = -1;
            uint32_t hit_b = 0;
            for (int k = (int)v->nargs - 1; k >= 0; k--) {
               const int32_t elem = r->arg_pool.items[v->arg_off + (uint32_t)k];
               const uint32_t ew = r->verts.items[elem].width;
               if (b >= pos && b < pos + ew) {
                  hit = elem;
                  hit_b = b - pos;
                  break;
               }
               pos += ew;
            }
            if (hit < 0)
               break;
            dv = hit;
            b = hit_b;
         }
         else if (v->op == CORE_OP_PART_INSERT) {
            if (b >= v->bit_lo && b < v->bit_lo + v->ins_width && v->b >= 0) {
               b -= v->bit_lo;
               dv = v->b;
            }
            else if (v->a >= 0) {
               dv = v->a;
            }
            else
               break;
         }
         else
            break;
      }
      if (!advanced)
         break;
   }
   *net_id = nid;
   *bit = b;
}

static void merge_duplicate_ffs(flat_ctx_t *fc)
{
   core_region_t *r = fc->r;
   if (r->ffs.count <= 1)
      return;

   int32_t *first_ff = xmalloc_array(r->nets.count, sizeof(int32_t));
   for (unsigned i = 0; i < r->nets.count; i++)
      first_ff[i] = -1;

   unsigned out_n = 0;
   for (unsigned fi = 0; fi < r->ffs.count; fi++) {
      core_ff_t ff = r->ffs.items[fi];
      const int32_t nid = core_net_find(r, ff.net_id);
      if (!(r->nets.items[nid].flags & CORE_NET_SV_SIG)) {
         r->ffs.items[out_n] = ff;
         r->verts.items[ff.vert_id].aux_id = (int32_t)out_n;
         out_n++;
         continue;
      }
      ff.net_id = nid;

      if (first_ff[nid] < 0) {
         first_ff[nid] = (int32_t)out_n;
         r->ffs.items[out_n] = ff;
         r->verts.items[ff.vert_id].aux_id = (int32_t)out_n;
         out_n++;
         continue;
      }

      const int32_t eidx = first_ff[nid];
      core_ff_t *ef = &(r->ffs.items[eidx]);

      int32_t c1 = ef->clk_net, c2 = ff.clk_net;
      uint32_t cb1 = ef->clk_bit, cb2 = ff.clk_bit;
      resolve_wire_bit(r, &c1, &cb1);
      resolve_wire_bit(r, &c2, &cb2);
      const bool same_clk = (c1 == c2 && cb1 == cb2
                             && ef->clk_edge == ff.clk_edge);

      const int32_t er = (ef->xedge_rst_net >= 0) ? ef->xedge_rst_net : ef->rst_net;
      const uint32_t erb = (ef->xedge_rst_net >= 0) ? ef->xedge_rst_bit : ef->rst_bit;
      const core_edge_t ere = (ef->xedge_rst_net >= 0) ? ef->xedge_rst_edge : ef->rst_edge;
      const int32_t fr = (ff.xedge_rst_net >= 0) ? ff.xedge_rst_net : ff.rst_net;
      const uint32_t frb = (ff.xedge_rst_net >= 0) ? ff.xedge_rst_bit : ff.rst_bit;
      const core_edge_t fre = (ff.xedge_rst_net >= 0) ? ff.xedge_rst_edge : ff.rst_edge;

      bool compat_rst = (er < 0 || fr < 0);
      if (!compat_rst) {
         int32_t r1 = er, r2 = fr;
         uint32_t rb1 = erb, rb2 = frb;
         resolve_wire_bit(r, &r1, &rb1);
         resolve_wire_bit(r, &r2, &rb2);
         compat_rst = (r1 == r2 && rb1 == rb2 && ere == fre);
      }

      if (same_clk && compat_rst) {
         const int32_t rd_v = emit_net_rd(fc, nid);
         const bool mixed_rst = ((ef->rst_net >= 0) != (ff.rst_net >= 0))
            || ((ef->xedge_rst_net >= 0) != (ff.xedge_rst_net >= 0))
            || ef->rst_in_d || ff.rst_in_d;

         const int32_t ef_base_d = (ef->en_v >= 0)
            ? emit_mux_if(fc, ef->en_v, ef->d_v, rd_v) : ef->d_v;
         int32_t prev_full_d = ef_base_d;
         if (mixed_rst && ef->rst_net >= 0 && ef->rst_val_v >= 0 && !ef->rst_in_d) {
            int32_t rbv = emit_extract(fc, emit_net_rd(fc, ef->rst_net),
                                       ef->rst_bit, 1);
            int32_t rcond = (ef->rst_edge == CORE_EDGE_NEG)
               ? emit_unary(fc, CORE_OP_LNOT, rbv, 1, false) : rbv;
            prev_full_d = emit_mux_if(fc, rcond, ef->rst_val_v, prev_full_d);
         }

         const int32_t ff_base_d = (ff.en_v >= 0)
            ? emit_mux_if(fc, ff.en_v, ff.d_v, rd_v) : ff.d_v;
         int32_t new_full_d = ff_base_d;
         if (mixed_rst && ff.rst_net >= 0 && ff.rst_val_v >= 0 && !ff.rst_in_d) {
            int32_t rbv = emit_extract(fc, emit_net_rd(fc, ff.rst_net),
                                       ff.rst_bit, 1);
            int32_t rcond = (ff.rst_edge == CORE_EDGE_NEG)
               ? emit_unary(fc, CORE_OP_LNOT, rbv, 1, false) : rbv;
            new_full_d = emit_mux_if(fc, rcond, ff.rst_val_v, new_full_d);
         }

         int32_t merged_xedge_d = -1;
         if (mixed_rst && (er >= 0 || fr >= 0)) {
            const int32_t prev_xd = (ef->xedge_d_v >= 0) ? ef->xedge_d_v
               : ((ef->xedge_rst_net >= 0) ? ef_base_d : rd_v);
            const int32_t new_xd = (ff.xedge_d_v >= 0) ? ff.xedge_d_v
               : ((ff.xedge_rst_net >= 0) ? ff_base_d : rd_v);
            merged_xedge_d = compose_ff_state(fc, new_xd, rd_v, prev_xd);
         }

         int32_t merged_d = compose_ff_state(fc, new_full_d, rd_v, prev_full_d);
         int32_t merged_en = -1;
         const core_vert_t *mdv = &(r->verts.items[merged_d]);
         if (mdv->op == CORE_OP_MUX_IF && mdv->c == rd_v) {
            merged_en = mdv->a;
            merged_d  = mdv->b;
         }
         ef = &(r->ffs.items[eidx]);
         ef->d_v  = merged_d;
         ef->en_v = merged_en;
         if (mixed_rst) {
            ef->rst_in_d = true;
            ef->xedge_d_v = merged_xedge_d;
         }

         if (ff.xedge_rst_net >= 0 && ef->xedge_rst_net < 0) {
            ef->xedge_rst_net  = ff.xedge_rst_net;
            ef->xedge_rst_bit  = ff.xedge_rst_bit;
            ef->xedge_rst_edge = ff.xedge_rst_edge;
         }

         if (ff.rst_net >= 0) {
            if (ef->rst_net < 0) {
               ef->rst_net   = ff.rst_net;
               ef->rst_bit   = ff.rst_bit;
               ef->rst_edge  = ff.rst_edge;
               ef->rst_val_v = ff.rst_val_v;
            }
            else {
               const int32_t mrst = compose_ff_state(fc, ff.rst_val_v, rd_v,
                                                     ef->rst_val_v);
               ef = &(r->ffs.items[eidx]);
               ef->rst_val_v = mrst;
            }
         }
         r->verts.items[ef->vert_id].a = ef->d_v;
         r->verts.items[ef->vert_id].b = ef->en_v;
         r->verts.items[ef->vert_id].c = ef->rst_val_v;
         r->verts.items[ff.vert_id].aux_id = -1;
      }
      else {
         const core_net_t *net = &(r->nets.items[nid]);
         (void)emit_opaque(fc, net->width,
                           "multi-clock/reset FF on same net",
                           net->decl, net->block);
      }
   }

   r->ffs.count = out_n;
   free(first_ff);
}

// Split any net that has BOTH sequential state (FF/latch) AND combinational
// partial-slice drivers (assign / always_comb on disjoint slices) into a
// companion state net for the FF/latch slices plus a pure combinational net
// that overlays the combinational slice writes onto the state net.
static void split_mixed_state_comb_nets(flat_ctx_t *fc)
{
   core_region_t *r = fc->r;
   const unsigned orig_nets = r->nets.count;
   for (unsigned i = 0; i < orig_nets; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0 || net->is_mem || net->slice_wrs.count == 0
          || !(net->flags & CORE_NET_SV_SIG))
         continue;
      const uint32_t state_flags = net->flags & (CORE_NET_FF | CORE_NET_LATCH);
      if (state_flags == 0)
         continue;

      const int32_t snid = (int32_t)r->nets.count;
      core_net_t snet = {
         .id           = snid,
         .width        = net->width,
         .is_signed    = net->is_signed,
         .is_two_state = net->is_two_state,
         .flags        = state_flags | CORE_NET_SV_SIG,
         .block        = net->block,
         .decl         = NULL,
         .hier_name    = ident_sprintf("%s$state", istr(net->hier_name)),
         .alias_to     = -1,
         .driver_v     = -1,
         .init_v       = net->init_v,
         .rd_vert      = -1,
      };
      APUSH(r->nets, snet);
      net = &(r->nets.items[i]);

      net->flags &= ~(CORE_NET_FF | CORE_NET_LATCH | CORE_NET_CONST);
      net->init_v = -1;

      for (unsigned fi = 0; fi < r->ffs.count; fi++) {
         if (core_net_find(r, r->ffs.items[fi].net_id) == (int32_t)i)
            r->ffs.items[fi].net_id = snid;
      }
      for (unsigned li = 0; li < r->latches.count; li++) {
         if (core_net_find(r, r->latches.items[li].net_id) == (int32_t)i)
            r->latches.items[li].net_id = snid;
      }

      int32_t cur = emit_net_rd(fc, snid);
      const unsigned nsw = r->nets.items[i].slice_wrs.count;
      for (unsigned j = 0; j < nsw; j++) {
         const core_slice_wr_t sw = r->nets.items[i].slice_wrs.items[j];
         cur = emit_part_insert(fc, cur, sw.lo, sw.width, sw.val_v);
      }
      r->nets.items[i].driver_v = cur;
   }
}

static void split_writable_nets(flat_ctx_t *fc)
{
   core_region_t *r = fc->r;
   const unsigned orig_nets = r->nets.count;

   bool any = false;
   for (unsigned i = 0; i < orig_nets; i++) {
      const core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to < 0 && !net->is_mem
          && (net->flags & CORE_NET_WRITABLE) != 0
          && (net->flags & CORE_NET_INPUT) == 0) {
         any = true;
         break;
      }
   }
   if (!any)
      return;

   int32_t *wr_in_nid LOCAL = xmalloc_array(orig_nets, sizeof(int32_t));
   uint32_t *wr_mat_idx LOCAL = xmalloc_array(orig_nets, sizeof(uint32_t));
   for (unsigned i = 0; i < orig_nets; i++) {
      wr_in_nid[i] = -1;
      wr_mat_idx[i] = UINT32_MAX;
   }

   for (unsigned i = 0; i < orig_nets; i++) {
      if (r->nets.items[i].alias_to >= 0 || r->nets.items[i].is_mem)
         continue;
      if ((r->nets.items[i].flags & CORE_NET_WRITABLE) == 0
          || (r->nets.items[i].flags & CORE_NET_INPUT) != 0)
         continue;

      uint32_t mat_idx = UINT32_MAX;
      int mat_score = -1;
      for (unsigned m = 0; m < r->mat_nets.count; m++) {
         const core_mat_t *cm = &(r->mat_nets.items[m]);
         if (cm->decl != NULL && !cm->is_mem && !cm->is_scalarised
             && core_net_find(r, cm->raw_nid) == (int32_t)i) {
            const blk_node_t *cbn = (fc->idx != NULL && cm->block != NULL)
               ? hash_get(fc->idx->block_map, cm->block) : NULL;
            const bool is_wr_decl = cbn != NULL && cbn->wr_decls != NULL
               && cm->decl != NULL && hset_contains(cbn->wr_decls, cm->decl);
            const bool is_obs = (cm->block != NULL
                                 && svcore_find_obs_block(cm->block, NULL) != NULL);
            int score = 0;
            if (!is_obs)                    score += 8;
            if (is_wr_decl)                 score += 4;
            if (!cm->dump_only)             score += 2;
            if (cm->raw_nid == (int32_t)i)  score += 1;
            if (score > mat_score) {
               mat_score = score;
               mat_idx = m;
            }
         }
      }
      if (mat_idx == UINT32_MAX)
         continue;

      const uint32_t fl = r->nets.items[i].flags;
      const bool has_int_driver = (fl & (CORE_NET_FF | CORE_NET_LATCH)) != 0
         || r->nets.items[i].driver_v >= 0 || r->nets.items[i].init_v >= 0;

      uint32_t out_idx = UINT32_MAX;
      if (has_int_driver) {
         for (unsigned k = 0; k < r->outputs.count; k++) {
            if (core_net_find(r, r->outputs.items[k]) == (int32_t)i) {
               out_idx = k;
               break;
            }
         }
         if (out_idx == UINT32_MAX) {
            out_idx = r->outputs.count;
            r->nets.items[i].flags |= CORE_NET_OUTPUT;
            APUSH(r->outputs, (int32_t)i);
            APUSH(r->output_ports, NULL);
         }
      }

      const bool is_undriven_var = r->nets.items[i].driver_v < 0
         && r->nets.items[i].decl != NULL
         && vlog_kind(r->nets.items[i].decl) == V_VAR_DECL;
      const bool is_proc_var = has_int_driver
         && (((fl & (CORE_NET_FF | CORE_NET_LATCH | CORE_NET_PROC_COMB)) != 0)
             || is_undriven_var);

      const int32_t in_nid = (int32_t)r->nets.count;
      const core_net_t orig = r->nets.items[i];
      core_net_t inet = {
         .id           = in_nid,
         .width        = orig.width,
         .is_signed    = orig.is_signed,
         .is_two_state = orig.is_two_state,
         .flags        = CORE_NET_INPUT | CORE_NET_WRITABLE | CORE_NET_SV_SIG
                         | (orig.flags & (CORE_NET_CLOCK | CORE_NET_ASYNC_RST)),
         .block        = orig.block,
         .decl         = orig.decl,
         .hier_name    = ident_sprintf("%s$wr_in", istr(orig.hier_name)),
         .alias_to     = -1,
         .driver_v     = -1,
         .init_v       = -1,
         .rd_vert      = -1,
      };
      APUSH(r->nets, inet);

      const uint32_t in_idx = r->inputs.count;
      APUSH(r->inputs, in_nid);
      APUSH(r->input_ports, NULL);

      r->nets.items[i].rd_vert = -1;
      wr_in_nid[i] = in_nid;
      wr_mat_idx[i] = mat_idx;

      core_writable_t cw = {
         .out_idx     = out_idx,
         .in_idx      = in_idx,
         .mat_idx     = mat_idx,
         .is_proc_var = is_proc_var,
      };
      APUSH(r->writables, cw);
   }

   // Rewrite all internal consumers to read the cut-point input net
   for (unsigned vi = 0; vi < r->verts.count; vi++) {
      core_vert_t *v = &(r->verts.items[vi]);
      if (v->op == CORE_OP_NET_RD && v->a >= 0) {
         const int32_t cn = core_net_find(r, v->a);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0)
            v->a = wr_in_nid[cn];
      }
   }
   for (unsigned fi = 0; fi < r->ffs.count; fi++) {
      core_ff_t *ff = &(r->ffs.items[fi]);
      if (ff->clk_net >= 0) {
         const int32_t cn = core_net_find(r, ff->clk_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            ff->clk_net = wr_in_nid[cn];
            r->nets.items[ff->clk_net].flags |= CORE_NET_CLOCK;
         }
      }
      if (ff->rst_net >= 0) {
         const int32_t cn = core_net_find(r, ff->rst_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            ff->rst_net = wr_in_nid[cn];
            r->nets.items[ff->rst_net].flags |= CORE_NET_ASYNC_RST;
         }
      }
      if (ff->xedge_rst_net >= 0) {
         const int32_t cn = core_net_find(r, ff->xedge_rst_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            ff->xedge_rst_net = wr_in_nid[cn];
            r->nets.items[ff->xedge_rst_net].flags |= CORE_NET_ASYNC_RST;
         }
      }
   }
   for (unsigned mi = 0; mi < r->memwrs.count; mi++) {
      core_memwr_t *mw = &(r->memwrs.items[mi]);
      if (mw->clk_net >= 0) {
         const int32_t cn = core_net_find(r, mw->clk_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            mw->clk_net = wr_in_nid[cn];
            r->nets.items[mw->clk_net].flags |= CORE_NET_CLOCK;
         }
      }
      if (mw->rst_net >= 0) {
         const int32_t cn = core_net_find(r, mw->rst_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            mw->rst_net = wr_in_nid[cn];
            r->nets.items[mw->rst_net].flags |= CORE_NET_ASYNC_RST;
         }
      }
      if (mw->xedge_rst_net >= 0) {
         const int32_t cn = core_net_find(r, mw->xedge_rst_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            mw->xedge_rst_net = wr_in_nid[cn];
            r->nets.items[mw->xedge_rst_net].flags |= CORE_NET_ASYNC_RST;
         }
      }
   }
   for (unsigned vi = 0; vi < r->viols.count; vi++) {
      core_viol_t *vl = &(r->viols.items[vi]);
      if (vl->clk_net >= 0) {
         const int32_t cn = core_net_find(r, vl->clk_net);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0) {
            vl->clk_net = wr_in_nid[cn];
            r->nets.items[vl->clk_net].flags |= CORE_NET_CLOCK;
         }
      }
   }
   for (unsigned ai = 0; ai < r->astars.count; ai++) {
      core_astar_t *as = &(r->astars.items[ai]);
      for (unsigned k = 0; k < as->sens_nets.count; k++) {
         const int32_t cn = core_net_find(r, as->sens_nets.items[k]);
         if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0)
            as->sens_nets.items[k] = wr_in_nid[cn];
      }
   }
   for (unsigned mi = 0; mi < r->mat_nets.count; mi++) {
      core_mat_t *cm = &(r->mat_nets.items[mi]);
      if (cm->is_mem || cm->is_scalarised)
         continue;
      const int32_t cn = core_net_find(r, cm->raw_nid);
      if (cn >= 0 && (uint32_t)cn < orig_nets && wr_in_nid[cn] >= 0
          && wr_mat_idx[cn] != mi)
         cm->raw_nid = wr_in_nid[cn];
   }
}

static void emit_multi_nba_pulse_ffs(flat_ctx_t *fc)
{
   core_region_t *r = fc->r;
   if ((r->astars.count == 0 && r->viols.count == 0)
       || fc->multi_nba_pulses.count == 0)
      return;

   const uint32_t orig_nets = r->nets.count;
   const uint32_t orig_verts = r->verts.count;
   uint32_t *seen_net = xcalloc_array(MAX(1u, orig_nets), sizeof(uint32_t));
   uint32_t *seen_vert = xcalloc_array(MAX(1u, orig_verts), sizeof(uint32_t));
   A(int32_t) work = AINIT;
   A(comb_sens_slice_t) direct_slices = AINIT;
   uint32_t stamp = 0;

   for (unsigned ai = 0; ai < r->astars.count; ai++) {
      stamp++;
      work.count = 0;
      direct_slices.count = 0;
      const unsigned orig_sens = r->astars.items[ai].sens_nets.count;
      for (unsigned k = 0; k < orig_sens; k++) {
         const int32_t snid = core_net_find(
            r, r->astars.items[ai].sens_nets.items[k]);
         if (snid < 0 || (uint32_t)snid >= orig_nets)
            continue;
         if (seen_net[snid] == stamp)
            continue;
         seen_net[snid] = stamp;
         // Same-delta multi-NBA pulses commit in the NBA region before any
         // continuous assign or combinational always block runs in the next
         // Active region, so combinational nets never propagate a transient
         // NBA glitch when their final value is unchanged.  Only direct FF
         // sensitivities (or chains of synthetic $astar_sl_* / direct signal-
         // slice input port connections onto an FF) can observe the pulse.
         int32_t cur_nid = snid;
         uint32_t acc_lo = 0;
         uint32_t acc_w = r->nets.items[snid].width;
         unsigned hops = 0;
         while (cur_nid >= 0 && (uint32_t)cur_nid < orig_nets && hops++ < 64) {
            const core_net_t *cn = &(r->nets.items[cur_nid]);
            if (!(cn->flags & CORE_NET_DIRECT_SLICE) || cn->is_mem
                || cn->driver_v < 0)
               break;
            const core_vert_t *dv = &(r->verts.items[cn->driver_v]);
            int32_t next_nid = -1;
            if (dv->op == CORE_OP_EXTRACT && dv->a >= 0
                && r->verts.items[dv->a].op == CORE_OP_NET_RD
                && r->verts.items[dv->a].a >= 0) {
               acc_lo += dv->bit_lo;
               if (dv->width < acc_w)
                  acc_w = dv->width;
               next_nid = core_net_find(r, r->verts.items[dv->a].a);
            }
            else if (dv->op == CORE_OP_NET_RD && dv->a >= 0) {
               next_nid = core_net_find(r, dv->a);
            }
            else
               break;
            if (next_nid < 0 || (uint32_t)next_nid >= orig_nets)
               break;
            if (r->nets.items[next_nid].flags & CORE_NET_FF) {
               if (acc_lo == 0 && acc_w >= r->nets.items[next_nid].width)
                  seen_net[next_nid] = stamp;
               else {
                  comb_sens_slice_t sl = {
                     .net_id    = next_nid,
                     .bit_lo    = acc_lo,
                     .bit_width = acc_w,
                  };
                  APUSH(direct_slices, sl);
               }
               break;
            }
            cur_nid = next_nid;
         }
      }

      for (unsigned pi = 0; pi < fc->multi_nba_pulses.count; pi++) {
         multi_nba_pulse_t *mp = &(fc->multi_nba_pulses.items[pi]);
         const int32_t nid = core_net_find(r, mp->net_id);
         if (nid < 0 || (uint32_t)nid >= orig_nets)
            continue;
         if (seen_net[nid] == stamp) {
            if (mp->ff_nid < 0) {
               const int32_t pnid = (int32_t)r->nets.count;
               char sname[32];
               snprintf(sname, sizeof(sname), "$mnba_pulse_%d", pnid);
               core_net_t pnet = {
                  .id           = pnid,
                  .width        = 1,
                  .is_signed    = false,
                  .is_two_state = true,
                  .flags        = CORE_NET_FF,
                  .block        = r->root_block,
                  .hier_name    = ident_prefix(r->root_name, ident_new(sname), '.'),
                  .alias_to     = -1,
                  .driver_v     = -1,
                  .init_v       = fc->v_const0_1,
                  .rd_vert      = -1,
               };
               APUSH(r->nets, pnet);
               const int32_t prd = emit_net_rd(fc, pnid);
               const int32_t d_v = emit_binary(fc, CORE_OP_OR, prd, mp->pulse_v,
                                               1, false);
               const int32_t en_v = (mp->rst_net >= 0)
                  ? emit_mux_if(fc, mp->rst_cond_v, fc->v_const0_1, fc->v_const1_1)
                  : -1;
               const int32_t fid = alloc_vert(fc, CORE_OP_FF, 1, false, true);
               const int32_t aux = (int32_t)r->ffs.count;
               core_ff_t ff = {
                  .vert_id        = fid,
                  .net_id         = pnid,
                  .clk_net        = mp->clk_net,
                  .clk_bit        = mp->clk_bit,
                  .clk_edge       = mp->clk_edge,
                  .rst_net        = -1,
                  .rst_bit        = 0,
                  .rst_edge       = CORE_EDGE_NONE,
                  .rst_val_v      = -1,
                  .en_v           = en_v,
                  .d_v            = d_v,
                  .xedge_rst_net  = -1,
                  .xedge_rst_bit  = 0,
                  .xedge_rst_edge = CORE_EDGE_NONE,
                  .xedge_d_v      = -1,
               };
               APUSH(r->ffs, ff);
               r->verts.items[fid].aux_id = aux;
               r->verts.items[fid].a = d_v;
               r->verts.items[fid].b = en_v;
               r->verts.items[fid].c = -1;
               mp->ff_nid = pnid;
            }
            bool dup = false;
            for (unsigned k = 0; k < r->astars.items[ai].sens_nets.count; k++) {
               if (r->astars.items[ai].sens_nets.items[k] == mp->ff_nid) {
                  dup = true;
                  break;
               }
            }
            if (!dup)
               APUSH(r->astars.items[ai].sens_nets, mp->ff_nid);
            continue;
         }

         for (unsigned si = 0; si < direct_slices.count; si++) {
            const comb_sens_slice_t sl = direct_slices.items[si];
            if (sl.net_id != nid)
               continue;
            int32_t spulse = mp->pulse_v;
            if (!mp->pulse_prev_ovf && mp->n_pulse_prevs > 0) {
               const int32_t cur_sl =
                  emit_extract(fc, emit_net_rd(fc, nid), sl.bit_lo, sl.bit_width);
               spulse = fc->v_const0_1;
               for (uint8_t k = 0; k < mp->n_pulse_prevs; k++) {
                  const int32_t prev_sl =
                     emit_extract(fc, mp->pulse_prevs[k], sl.bit_lo, sl.bit_width);
                  const int32_t diff_sl =
                     emit_binary(fc, CORE_OP_CNEQ, prev_sl, cur_sl, 1, false);
                  spulse = (k == 0) ? diff_sl
                     : emit_binary(fc, CORE_OP_OR, spulse, diff_sl, 1, false);
               }
            }
            const int32_t pnid = (int32_t)r->nets.count;
            char sname[32];
            snprintf(sname, sizeof(sname), "$mnba_slp_%d", pnid);
            core_net_t pnet = {
               .id           = pnid,
               .width        = 1,
               .is_signed    = false,
               .is_two_state = true,
               .flags        = CORE_NET_FF,
               .block        = r->root_block,
               .hier_name    = ident_prefix(r->root_name, ident_new(sname), '.'),
               .alias_to     = -1,
               .driver_v     = -1,
               .init_v       = fc->v_const0_1,
               .rd_vert      = -1,
            };
            APUSH(r->nets, pnet);
            const int32_t prd = emit_net_rd(fc, pnid);
            const int32_t d_v = emit_binary(fc, CORE_OP_OR, prd, spulse,
                                            1, false);
            const int32_t en_v = (mp->rst_net >= 0)
               ? emit_mux_if(fc, mp->rst_cond_v, fc->v_const0_1, fc->v_const1_1)
               : -1;
            const int32_t fid = alloc_vert(fc, CORE_OP_FF, 1, false, true);
            const int32_t aux = (int32_t)r->ffs.count;
            core_ff_t ff = {
               .vert_id        = fid,
               .net_id         = pnid,
               .clk_net        = mp->clk_net,
               .clk_bit        = mp->clk_bit,
               .clk_edge       = mp->clk_edge,
               .rst_net        = -1,
               .rst_bit        = 0,
               .rst_edge       = CORE_EDGE_NONE,
               .rst_val_v      = -1,
               .en_v           = en_v,
               .d_v            = d_v,
               .xedge_rst_net  = -1,
               .xedge_rst_bit  = 0,
               .xedge_rst_edge = CORE_EDGE_NONE,
               .xedge_d_v      = -1,
            };
            APUSH(r->ffs, ff);
            r->verts.items[fid].aux_id = aux;
            r->verts.items[fid].a = d_v;
            r->verts.items[fid].b = en_v;
            r->verts.items[fid].c = -1;
            APUSH(r->astars.items[ai].sens_nets, pnid);
         }
      }
   }

   // Also wire multi-NBA glitch pulses into combinational unique/priority
   // violation sensitivity hashes using 1-bit toggling FFs so repeated
   // same-value NBA glitches re-trigger violation reports on each clock edge.
   A(int32_t) extra_parts = AINIT;
   for (unsigned vi = 0; vi < r->viols.count; vi++) {
      const core_viol_t vl = r->viols.items[vi];
      if (vl.is_seq || vl.sel_v < 0)
         continue;

      stamp++;
      work.count = 0;
      direct_slices.count = 0;
      extra_parts.count = 0;

      const core_vert_t sv = r->verts.items[vl.sel_v];
      const unsigned nparts = (sv.op == CORE_OP_CONCAT) ? sv.nargs : 1u;
      for (unsigned p = 0; p < nparts; p++) {
         const int32_t pv = (sv.op == CORE_OP_CONCAT)
            ? r->arg_pool.items[sv.arg_off + p] : vl.sel_v;
         if (pv < 0 || (uint32_t)pv >= orig_verts)
            continue;
         const core_vert_t *pvv = &(r->verts.items[pv]);
         if (pvv->op == CORE_OP_EXTRACT && pvv->a >= 0
             && r->verts.items[pvv->a].op == CORE_OP_NET_RD
             && r->verts.items[pvv->a].a >= 0) {
            const int32_t bnid = core_net_find(r, r->verts.items[pvv->a].a);
            if (bnid >= 0 && (uint32_t)bnid < orig_nets
                && (r->nets.items[bnid].flags & CORE_NET_FF) != 0) {
               comb_sens_slice_t sl = {
                  .net_id    = bnid,
                  .bit_lo    = pvv->bit_lo,
                  .bit_width = pvv->width,
               };
               APUSH(direct_slices, sl);
               continue;
            }
         }
         APUSH(work, pv);
      }

      while (work.count > 0) {
         const int32_t vid = APOP(work);
         if (vid < 0 || (uint32_t)vid >= orig_verts || seen_vert[vid] == stamp)
            continue;
         seen_vert[vid] = stamp;
         const core_vert_t *v = &(r->verts.items[vid]);
         if (v->op == CORE_OP_NET_RD) {
            if (v->a >= 0) {
               const int32_t nid = core_net_find(r, v->a);
               if (nid >= 0 && (uint32_t)nid < orig_nets)
                  seen_net[nid] = stamp;
            }
            continue;
         }
         if (v->op == CORE_OP_MEM_RD) {
            if (v->b >= 0) APUSH(work, v->b);
            continue;
         }
         if (v->op == CORE_OP_CONST || v->op == CORE_OP_FF
             || v->op == CORE_OP_LATCH || v->op == CORE_OP_MEM_WR
             || v->op == CORE_OP_OPAQUE)
            continue;
         if (v->a >= 0) APUSH(work, v->a);
         if (v->b >= 0) APUSH(work, v->b);
         if (v->c >= 0) APUSH(work, v->c);
         for (uint32_t j = 0; j < v->nargs; j++) {
            const int32_t av = r->arg_pool.items[v->arg_off + j];
            if (av >= 0) APUSH(work, av);
         }
      }

      for (unsigned pi = 0; pi < fc->multi_nba_pulses.count; pi++) {
         const multi_nba_pulse_t mp = fc->multi_nba_pulses.items[pi];
         const int32_t nid = core_net_find(r, mp.net_id);
         if (nid < 0 || (uint32_t)nid >= orig_nets)
            continue;

         if (seen_net[nid] == stamp) {
            const int32_t pnid = (int32_t)r->nets.count;
            char sname[32];
            snprintf(sname, sizeof(sname), "$mnba_vtog_%d", pnid);
            core_net_t pnet = {
               .id           = pnid,
               .width        = 1,
               .is_signed    = false,
               .is_two_state = true,
               .flags        = CORE_NET_FF,
               .block        = r->root_block,
               .hier_name    = ident_prefix(r->root_name, ident_new(sname), '.'),
               .alias_to     = -1,
               .driver_v     = -1,
               .init_v       = fc->v_const0_1,
               .rd_vert      = -1,
            };
            APUSH(r->nets, pnet);
            const int32_t prd = emit_net_rd(fc, pnid);
            const int32_t d_v = emit_binary(fc, CORE_OP_XOR, prd, mp.pulse_v,
                                            1, false);
            const int32_t en_v = (mp.rst_net >= 0)
               ? emit_mux_if(fc, mp.rst_cond_v, fc->v_const0_1, fc->v_const1_1)
               : -1;
            const int32_t fid = alloc_vert(fc, CORE_OP_FF, 1, false, true);
            const int32_t aux = (int32_t)r->ffs.count;
            core_ff_t ff = {
               .vert_id        = fid,
               .net_id         = pnid,
               .clk_net        = mp.clk_net,
               .clk_bit        = mp.clk_bit,
               .clk_edge       = mp.clk_edge,
               .rst_net        = -1,
               .rst_bit        = 0,
               .rst_edge       = CORE_EDGE_NONE,
               .rst_val_v      = -1,
               .en_v           = en_v,
               .d_v            = d_v,
               .xedge_rst_net  = -1,
               .xedge_rst_bit  = 0,
               .xedge_rst_edge = CORE_EDGE_NONE,
               .xedge_d_v      = -1,
            };
            APUSH(r->ffs, ff);
            r->verts.items[fid].aux_id = aux;
            r->verts.items[fid].a = d_v;
            r->verts.items[fid].b = en_v;
            r->verts.items[fid].c = -1;
            APUSH(extra_parts, prd);
            continue;
         }

         for (unsigned si = 0; si < direct_slices.count; si++) {
            const comb_sens_slice_t sl = direct_slices.items[si];
            if (sl.net_id != nid)
               continue;
            int32_t spulse = mp.pulse_v;
            if (!mp.pulse_prev_ovf && mp.n_pulse_prevs > 0) {
               const int32_t cur_sl =
                  emit_extract(fc, emit_net_rd(fc, nid), sl.bit_lo, sl.bit_width);
               spulse = fc->v_const0_1;
               for (uint8_t k = 0; k < mp.n_pulse_prevs; k++) {
                  const int32_t prev_sl =
                     emit_extract(fc, mp.pulse_prevs[k], sl.bit_lo, sl.bit_width);
                  const int32_t diff_sl =
                     emit_binary(fc, CORE_OP_CNEQ, prev_sl, cur_sl, 1, false);
                  spulse = (k == 0) ? diff_sl
                     : emit_binary(fc, CORE_OP_OR, spulse, diff_sl, 1, false);
               }
            }
            const int32_t pnid = (int32_t)r->nets.count;
            char sname[32];
            snprintf(sname, sizeof(sname), "$mnba_vsl_%d", pnid);
            core_net_t pnet = {
               .id           = pnid,
               .width        = 1,
               .is_signed    = false,
               .is_two_state = true,
               .flags        = CORE_NET_FF,
               .block        = r->root_block,
               .hier_name    = ident_prefix(r->root_name, ident_new(sname), '.'),
               .alias_to     = -1,
               .driver_v     = -1,
               .init_v       = fc->v_const0_1,
               .rd_vert      = -1,
            };
            APUSH(r->nets, pnet);
            const int32_t prd = emit_net_rd(fc, pnid);
            const int32_t d_v = emit_binary(fc, CORE_OP_XOR, prd, spulse,
                                            1, false);
            const int32_t en_v = (mp.rst_net >= 0)
               ? emit_mux_if(fc, mp.rst_cond_v, fc->v_const0_1, fc->v_const1_1)
               : -1;
            const int32_t fid = alloc_vert(fc, CORE_OP_FF, 1, false, true);
            const int32_t aux = (int32_t)r->ffs.count;
            core_ff_t ff = {
               .vert_id        = fid,
               .net_id         = pnid,
               .clk_net        = mp.clk_net,
               .clk_bit        = mp.clk_bit,
               .clk_edge       = mp.clk_edge,
               .rst_net        = -1,
               .rst_bit        = 0,
               .rst_edge       = CORE_EDGE_NONE,
               .rst_val_v      = -1,
               .en_v           = en_v,
               .d_v            = d_v,
               .xedge_rst_net  = -1,
               .xedge_rst_bit  = 0,
               .xedge_rst_edge = CORE_EDGE_NONE,
               .xedge_d_v      = -1,
            };
            APUSH(r->ffs, ff);
            r->verts.items[fid].aux_id = aux;
            r->verts.items[fid].a = d_v;
            r->verts.items[fid].b = en_v;
            r->verts.items[fid].c = -1;
            APUSH(extra_parts, prd);
         }
      }

      if (extra_parts.count > 0) {
         A(int32_t) all = AINIT;
         APUSH(all, vl.sel_v);
         for (unsigned e = 0; e < extra_parts.count; e++)
            APUSH(all, extra_parts.items[e]);
         r->viols.items[vi].sel_v = emit_concat(fc, all.items, all.count);
         ACLEAR(all);
      }
   }

   ACLEAR(extra_parts);
   ACLEAR(direct_slices);
   ACLEAR(work);
   free(seen_net);
   free(seen_vert);
}

static bool add_cutout_shell(core_region_t *r, hset_t *shell_set, tree_t block)
{
   if (hset_contains(shell_set, block))
      return false;
   hset_insert(shell_set, block);
   APUSH(r->cutout_shells, block);
   return true;
}

static void wire_cutout_children(flat_ctx_t *fc, blk_node_t *root_bn,
                                 blk_node_t *bn, hset_t *shell_set)
{
   core_region_t *r = fc->r;
   blk_env_t *penv = hash_get(fc->bn_to_env, bn);

   for (unsigned ci = 0; ci < bn->children.count; ci++) {
      blk_node_t *ch = bn->children.items[ci];
      if (ch->region_id == (fc->is_fused_sv_child ? INT32_MAX : r->id)) {
         wire_cutout_children(fc, root_bn, ch, shell_set);
         continue;
      }

      if (ch->is_vhdl_fused) {
         tree_t b_vhdl = find_vhdl_shim_entity(ch->block);
         const unsigned n_shim_ports = (unsigned)tree_ports(ch->block);
         int32_t *shim_port_nids = n_shim_ports > 0
            ? xmalloc_array(n_shim_ports, sizeof(int32_t)) : NULL;
         for (unsigned p = 0; p < n_shim_ports; p++)
            shim_port_nids[p] = -1;

         const unsigned bdecls = tree_decls(ch->block);
         for (unsigned j = 0; j < bdecls; j++) {
            tree_t td = tree_decl(ch->block, j);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm))
               continue;
            vlog_node_t formal = vlog_ref(pm);
            int port_idx = -1;
            for (unsigned p = 0; p < n_shim_ports; p++) {
               vlog_node_t pref = vlog_port(ch->body, p);
               if (vlog_kind(pref) == V_REF && vlog_ref(pref) == formal) {
                  port_idx = (int)p;
                  break;
               }
            }
            if (port_idx < 0)
               continue;

            uint32_t fw = 1, fmd = 0;
            int64_t fmlo = 0;
            bool fsg = false, fts = false, fim = false, fmu = true;
            if (!decl_type_info(formal, &fw, &fsg, &fts, &fim, &fmd, &fmlo, &fmu)
                || fim)
               continue;

            const unsigned pk = vlog_subkind(formal);
            vlog_node_t actual = vlog_has_value(pm) ? vlog_value(pm) : NULL;
            if (pk == V_PORT_INPUT) {
               if (actual != NULL) {
                  const int32_t pnid = whole_net_ref(fc, penv, actual);
                  if (pnid >= 0 && r->nets.items[pnid].width == fw
                      && r->nets.items[pnid].is_two_state == fts) {
                     shim_port_nids[port_idx] = pnid;
                     continue;
                  }
               }
               const int32_t syn_nid = (int32_t)r->nets.count;
               core_net_t snet = {
                  .id           = syn_nid,
                  .width        = fw,
                  .is_signed    = fsg,
                  .is_two_state = fts,
                  .flags        = CORE_NET_SV_SIG,
                  .block        = ch->block,
                  .decl         = formal,
                  .hier_name    = ident_prefix(ch->hier_name, vlog_ident(formal), '.'),
                  .alias_to     = -1,
                  .driver_v     = -1,
                  .init_v       = -1,
                  .rd_vert      = -1,
               };
               APUSH(r->nets, snet);
               if (actual != NULL) {
                  int32_t rhs_v = lower_rhs_expr(fc, penv, NULL, actual, fw);
                  rhs_v = emit_resize(fc, rhs_v, fw,
                                      r->verts.items[rhs_v].is_signed != 0);
                  r->nets.items[syn_nid].driver_v = rhs_v;
                  if (r->verts.items[rhs_v].op == CORE_OP_CONST)
                     r->nets.items[syn_nid].flags |= CORE_NET_CONST;
               }
               shim_port_nids[port_idx] = syn_nid;
            }
            else if (pk == V_PORT_OUTPUT) {
               const int32_t syn_nid = (int32_t)r->nets.count;
               core_net_t snet = {
                  .id           = syn_nid,
                  .width        = fw,
                  .is_signed    = fsg,
                  .is_two_state = fts,
                  .flags        = CORE_NET_SV_SIG,
                  .block        = ch->block,
                  .decl         = formal,
                  .hier_name    = ident_prefix(ch->hier_name, vlog_ident(formal), '.'),
                  .alias_to     = -1,
                  .driver_v     = -1,
                  .init_v       = -1,
                  .rd_vert      = -1,
               };
               APUSH(r->nets, snet);
               shim_port_nids[port_idx] = syn_nid;
               if (actual != NULL) {
                  const int32_t rhs_v = emit_net_rd(fc, syn_nid);
                  record_cont_assign_lhs(fc, penv, actual, rhs_v);
               }
            }
         }

         if ((r->flags & CORE_REG_MIXED_FUSED) == 0
             && !r->vhdl_fusion_unpromotable)
            r->flags |= CORE_REG_VHDL_PROMOTABLE;

         g_fuse_depth++;
         const bool fused_ok = (b_vhdl != NULL)
            && vhdl_core_flatten_into_region(r, ch->block, b_vhdl,
                                             shim_port_nids, n_shim_ports,
                                             fc->absorbed_blocks);
         g_fuse_depth--;
         free(shim_port_nids);

         if (fused_ok) {
            r->flags |= CORE_REG_VHDL | CORE_REG_MIXED_FUSED;
            if (!fc->is_fused_sv_child)
               r->flags |= CORE_REG_SV_ROOT;
            APUSH(r->blocks, ch->block);
            if (fc->absorbed_blocks != NULL) {
               hset_insert(fc->absorbed_blocks, ch->block);
               hset_insert(fc->absorbed_blocks, b_vhdl);
            }
            continue;
         }
         // Unexpected fallback to M1b cutout (should not happen after dry-run)
         emit_opaque(fc, 1, "vhdl fusion failed", NULL, ch->block);
         continue;
      }

      // Cut-out child boundary: record ancestor shells up to root_bn
      for (blk_node_t *anc = bn; anc != NULL && anc != root_bn; anc = anc->parent) {
         if (!add_cutout_shell(r, shell_set, anc->block))
            break;
      }

      core_cutout_t co = {
         .block     = ch->block,
         .hier_name = ch->hier_name,
      };

      const unsigned bdecls = tree_decls(ch->block);
      for (unsigned j = 0; j < bdecls; j++) {
         tree_t td = tree_decl(ch->block, j);
         if (tree_kind(td) != T_VERILOG)
            continue;
         vlog_node_t pm = tree_vlog(td);
         if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm)
             || !vlog_has_value(pm))
            continue;

         vlog_node_t formal = vlog_ref(pm);
         vlog_node_t actual = vlog_value(pm);
         const unsigned pk = vlog_subkind(formal);

         uint32_t fw = 1, fmd = 0;
         int64_t fmlo = 0;
         bool fsg = false, fts = false, fim = false, fmu = true;
         if (!decl_type_info(formal, &fw, &fsg, &fts, &fim, &fmd, &fmlo, &fmu)
             || fim)
            continue;

         if (pk == V_PORT_INPUT) {
            // Check for zero-delta passthrough to a root V_PORT_INPUT port
            vlog_node_t pt_port = NULL;
            uint32_t pt_off = 0;

            const int32_t pnid = whole_net_ref(fc, penv, actual);
            if (pnid >= 0) {
               const core_net_t *pnet = &(r->nets.items[pnid]);
               if ((pnet->flags & CORE_NET_INPUT) && pnet->width == fw
                   && pnet->is_two_state == fts) {
                  for (unsigned k = 0; k < r->inputs.count; k++) {
                     if (r->input_ports.items[k] != NULL
                         && core_net_find(r, r->inputs.items[k]) == pnid) {
                        pt_port = r->input_ports.items[k];
                        pt_off = 0;
                        break;
                     }
                  }
               }
            }
            if (pt_port == NULL) {
               blk_node_t *owner = NULL;
               vlog_node_t decl = NULL;
               uint64_t lo64 = 0, hi64 = 0;
               bool exact = false;
               if (target_static_range(bn, actual, &owner, &decl, NULL,
                                       &lo64, &hi64, false, &exact)
                   && exact && owner == root_bn && hi64 - lo64 + 1 == fw) {
                  vlog_node_t rp = find_block_port_for_decl(root_bn, decl);
                  if (rp != NULL && vlog_subkind(rp) == V_PORT_INPUT) {
                     uint32_t rw = 1, rmd = 0;
                     int64_t rmlo = 0;
                     bool rsg = false, rts = false, rim = false, rmu = true;
                     if (decl_type_info(rp, &rw, &rsg, &rts, &rim, &rmd,
                                        &rmlo, &rmu)
                         && !rim && rts == fts && hi64 < rw) {
                        pt_port = rp;
                        pt_off = (uint32_t)(rw - (hi64 + 1));
                     }
                  }
               }
            }

            if (find_vhdl_shim_entity(ch->block) != NULL
                || fc->is_fused_sv_child || root_bn->has_fused_vhdl
                || (r->flags & CORE_REG_MIXED_FUSED) != 0)
               pt_port = NULL;
            if (pt_port != NULL) {
               const uint32_t pt_idx = r->passthroughs.count;
               APUSH(r->passthroughs, ((core_passthrough_t){
                  .root_port  = pt_port,
                  .sig_offset = pt_off,
               }));
               APUSH(co.ports, ((core_cutout_port_t){
                  .formal = formal,
                  .kind   = CORE_CUTOUT_PASSTHROUGH,
                  .io_idx = pt_idx,
               }));
            }
            else {
               const int32_t syn_nid = (int32_t)r->nets.count;
               core_net_t snet = {
                  .id           = syn_nid,
                  .width        = fw,
                  .is_signed    = fsg,
                  .is_two_state = fts,
                  .flags        = CORE_NET_OUTPUT | CORE_NET_SV_SIG,
                  .block        = ch->block,
                  .decl         = formal,
                  .hier_name    = ident_prefix(ch->hier_name, vlog_ident(formal), '.'),
                  .alias_to     = -1,
                  .driver_v     = -1,
                  .init_v       = -1,
                  .rd_vert      = -1,
               };
               APUSH(r->nets, snet);
               const uint32_t out_idx = r->outputs.count;
               APUSH(r->outputs, syn_nid);
               APUSH(r->output_ports, NULL);
               APUSH(co.ports, ((core_cutout_port_t){
                  .formal = formal,
                  .kind   = CORE_CUTOUT_INPUT,
                  .io_idx = out_idx,
               }));

               int32_t rhs_v = lower_rhs_expr(fc, penv, NULL, actual, fw);
               rhs_v = emit_resize(fc, rhs_v, fw,
                                   r->verts.items[rhs_v].is_signed != 0);
               r->nets.items[syn_nid].driver_v = rhs_v;
               if (r->verts.items[rhs_v].op == CORE_OP_CONST)
                  r->nets.items[syn_nid].flags |= CORE_NET_CONST;
            }
         }
         else if (pk == V_PORT_OUTPUT) {
            const int32_t syn_nid = (int32_t)r->nets.count;
            core_net_t snet = {
               .id           = syn_nid,
               .width        = fw,
               .is_signed    = fsg,
               .is_two_state = fts,
               .flags        = CORE_NET_INPUT | CORE_NET_SV_SIG,
               .block        = ch->block,
               .decl         = formal,
               .hier_name    = ident_prefix(ch->hier_name, vlog_ident(formal), '.'),
               .alias_to     = -1,
               .driver_v     = -1,
               .init_v       = -1,
               .rd_vert      = -1,
            };
            APUSH(r->nets, snet);
            const uint32_t in_idx = r->inputs.count;
            APUSH(r->inputs, syn_nid);
            APUSH(r->input_ports, NULL);
            APUSH(co.ports, ((core_cutout_port_t){
               .formal = formal,
               .kind   = CORE_CUTOUT_OUTPUT,
               .io_idx = in_idx,
            }));

            const int32_t rhs_v = emit_net_rd(fc, syn_nid);
            record_cont_assign_lhs(fc, penv, actual, rhs_v);

            // A whole net or variable connected to the port is the port
            // (IEEE 1800-2017 23.3.3.7): the kernel has no process of its
            // own for the connection and no event for it at time zero
            const int32_t anid = whole_net_ref(fc, penv, actual);
            if (anid >= 0 && r->nets.items[anid].width == fw
                && r->nets.items[anid].driver_v == rhs_v)
               r->nets.items[anid].flags |= CORE_NET_PORT_COPY;
         }
         else if (pk == V_PORT_INOUT) {
            if (find_vhdl_shim_entity(ch->block) != NULL
                || fc->is_fused_sv_child || root_bn->has_fused_vhdl
                || (r->flags & CORE_REG_MIXED_FUSED) != 0) {
               emit_opaque(fc, 1, "cutout inout in fused mixed region", pm, ch->block);
               continue;
            }
            blk_node_t *owner = NULL;
            vlog_node_t decl = NULL;
            uint64_t lo64 = 0, hi64 = 0;
            bool exact = false;
            if (!target_static_range(bn, actual, &owner, &decl, NULL,
                                     &lo64, &hi64, false, &exact)
                || !exact || owner != root_bn) {
               emit_opaque(fc, 1, "cutout inout non-root", pm, ch->block);
               continue;
            }
            vlog_node_t rp = find_block_port_for_decl(root_bn, decl);
            if (rp == NULL) {
               emit_opaque(fc, 1, "cutout inout missing root port", pm, ch->block);
               continue;
            }
            uint32_t rw = 1, rmd = 0;
            int64_t rmlo = 0;
            bool rsg = false, rts = false, rim = false, rmu = true;
            decl_type_info(rp, &rw, &rsg, &rts, &rim, &rmd, &rmlo, &rmu);
            const uint32_t pt_idx = r->passthroughs.count;
            APUSH(r->passthroughs, ((core_passthrough_t){
               .root_port  = rp,
               .sig_offset = (uint32_t)(rw - (hi64 + 1)),
            }));
            APUSH(co.ports, ((core_cutout_port_t){
               .formal = formal,
               .kind   = CORE_CUTOUT_PASSTHROUGH,
               .io_idx = pt_idx,
            }));
         }
      }

      APUSH(r->cutouts, co);
   }
}

static void collect_obs_blocks_walk(core_region_t *r, blk_node_t *bn,
                                    hset_t *need_obs)
{
   if (bn->region_id != r->id)
      return;
   if (bn->obs_stmts.count > 0 || bn->obs_sva_decls.count > 0) {
      hset_insert(need_obs, bn);
      if (bn->is_gen) {
         for (blk_node_t *anc = bn->parent;
              anc != NULL && anc->region_id == r->id; anc = anc->parent) {
            hset_insert(need_obs, anc);
            if (!anc->is_gen)
               break;
         }
      }
   }
   for (unsigned i = 0; i < bn->children.count; i++)
      collect_obs_blocks_walk(r, bn->children.items[i], need_obs);
}

static void emit_obs_blocks_walk(core_region_t *r, blk_node_t *root_bn,
                                 blk_node_t *bn, hset_t *need_obs,
                                 hset_t *shell_set)
{
   if (bn->region_id != r->id)
      return;
   if (hset_contains(need_obs, bn)) {
      if (bn != root_bn) {
         if (add_cutout_shell(r, shell_set, bn->block)) {
            for (blk_node_t *anc = bn->parent;
                 anc != NULL && anc != root_bn; anc = anc->parent) {
               if (!add_cutout_shell(r, shell_set, anc->block))
                  break;
            }
         }
      }
      core_obs_block_t ob = {
         .block     = bn->block,
         .hier_name = bn->hier_name,
         .is_gen    = bn->is_gen,
      };
      if (bn->is_gen && bn->parent != NULL)
         ob.parent_obs_unit = ident_prefix(bn->parent->hier_name,
                                           ident_new("$core_obs"), '$');
      for (unsigned i = 0; i < bn->obs_stmts.count; i++) {
         APUSH(ob.stmts, bn->obs_stmts.items[i]);
         APUSH(ob.sva_indices, UINT32_MAX);
      }
      for (unsigned i = 0; i < bn->obs_sva_decls.count; i++)
         APUSH(ob.sva_decls, bn->obs_sva_decls.items[i]);
      for (unsigned i = 0; i < bn->obs_funcs.count; i++)
         APUSH(ob.funcs, bn->obs_funcs.items[i]);
      for (unsigned mi = 0; mi < r->mat_nets.count; mi++) {
         if (r->mat_nets.items[mi].block == bn->block)
            APUSH(ob.mat_indices, mi);
      }
      APUSH(r->obs_blocks, ob);
   }
   for (unsigned i = 0; i < bn->children.count; i++)
      emit_obs_blocks_walk(r, root_bn, bn->children.items[i], need_obs,
                           shell_set);
}

static void wire_observer_blocks(core_region_t *r, blk_node_t *root_bn,
                                 hset_t *shell_set)
{
   hset_t *need_obs = hset_new(16);
   collect_obs_blocks_walk(r, root_bn, need_obs);
   emit_obs_blocks_walk(r, root_bn, root_bn, need_obs, shell_set);
   hset_free(need_obs);
}

static void wire_mat_shells(build_index_t *idx, core_region_t *r,
                            blk_node_t *root_bn, hset_t *shell_set)
{
   for (unsigned i = 0; i < r->mat_nets.count; i++) {
      tree_t mb = r->mat_nets.items[i].block;
      if (mb == NULL || mb == root_bn->block)
         continue;
      if (hset_contains(shell_set, mb))
         continue;
      blk_node_t *mbn = hash_get(idx->block_map, mb);
      if (mbn == NULL)
         continue;
      for (blk_node_t *anc = mbn; anc != NULL && anc != root_bn; anc = anc->parent) {
         if (!add_cutout_shell(r, shell_set, anc->block))
            break;
      }
   }
}

static void lower_region_svas_walk(flat_ctx_t *fc, blk_node_t *bn,
                                   hash_t *sampled_map)
{
   if (bn->region_id != fc->r->id)
      return;

   if (bn->fused_svas.count > 0) {
      blk_env_t *env = hash_get(fc->bn_to_env, bn);
      core_obs_block_t *ob = NULL;
      for (unsigned i = 0; i < fc->r->obs_blocks.count; i++) {
         if (fc->r->obs_blocks.items[i].block == bn->block) {
            ob = &(fc->r->obs_blocks.items[i]);
            break;
         }
      }

      if (env != NULL && ob != NULL) {
         for (unsigned i = 0; i < bn->fused_svas.count; i++) {
            const blk_fused_sva_t *fs = &(bn->fused_svas.items[i]);
            int32_t clk_net = -1;
            uint32_t clk_bit = 0;
            core_edge_t clk_edge = CORE_EDGE_NONE;
            if (!event_to_net_bit(fc, env, fs->clk_ev, &clk_net, &clk_bit,
                                  &clk_edge)) {
               emit_opaque(fc, 1, "sva clock resolve", fs->stmt, bn->block);
               continue;
            }

            const uint32_t sva_idx = fc->r->svas.count;
            int32_t leaf_vs[SVA_DFA_MAX_LEAVES];
            const unsigned nleaves = fs->leaves.count;
            assert(nleaves >= 1 && nleaves <= SVA_DFA_MAX_LEAVES);

            fc->in_sva_leaf = true;
            fc->sva_cur_idx = sva_idx;
            fc->sva_sampled_to_src = sampled_map;
            for (unsigned k = 0; k < nleaves; k++) {
               vlog_node_t lf = fs->leaves.items[k];
               uint32_t lw = 1;
               bool lsg = false;
               expr_self_type(fc, env, lf, &lw, &lsg);
               const int32_t lv = lower_expr(fc, env, NULL, lf, lw, lsg);
               const int32_t red = emit_unary(fc, CORE_OP_RED_OR, lv, 1, false);
               const int32_t truth = emit_binary(fc, CORE_OP_CEQ, red,
                                                 fc->v_const1_1, 1, false);
               leaf_vs[nleaves - 1u - k] = truth;
            }
            fc->in_sva_leaf = false;
            fc->sva_sampled_to_src = NULL;

            const int32_t leaf_mask_v = emit_concat(fc, leaf_vs, nleaves);

            int32_t dis_v = -1;
            if (fs->has_disable && fs->disable_expr != NULL) {
               uint32_t dw = 1;
               bool dsg = false;
               expr_self_type(fc, env, fs->disable_expr, &dw, &dsg);
               const int32_t dv = lower_expr(fc, env, NULL, fs->disable_expr,
                                             dw, dsg);
               const int32_t red = emit_unary(fc, CORE_OP_RED_OR, dv, 1, false);
               dis_v = emit_binary(fc, CORE_OP_CEQ, red, fc->v_const1_1, 1, false);
            }

            core_sva_t sv = {
               .block       = bn->block,
               .stmt        = fs->stmt,
               .clk_net     = clk_net,
               .clk_bit     = clk_bit,
               .clk_edge    = clk_edge,
               .clk_t0      = 0,
               .nleaves     = (uint8_t)nleaves,
               .leaf_mask_v = leaf_mask_v,
               .dis_v       = dis_v,
               .has_disable = fs->has_disable,
               .is_cover    = fs->is_cover,
               .is_assume   = fs->is_assume,
               .has_pass    = fs->has_pass,
            };
            APUSH(fc->r->svas, sv);

            for (unsigned m = 0; m < ob->stmts.count; m++) {
               if (ob->stmts.items[m] == fs->stmt) {
                  ob->sva_indices.items[m] = sva_idx;
                  break;
               }
            }
         }
      }
   }

   for (unsigned i = 0; i < bn->children.count; i++)
      lower_region_svas_walk(fc, bn->children.items[i], sampled_map);
}

static core_region_t *flatten_region(build_index_t *idx, blk_node_t *root_bn,
                                     int32_t region_id,
                                     hset_t *absorbed_blocks)
{
   core_region_t *r = xcalloc(sizeof(core_region_t));
   r->id = region_id;
   r->root_block = root_bn->block;
   r->root_name = root_bn->hier_name;
   r->two_state_mode = (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS);

   flat_ctx_t fc = {
      .idx             = idx,
      .r               = r,
      .bn_to_env       = hash_new(64),
      .const1_map      = ihash_new(256),
      .extract_map     = ihash_new(1024),
      .unary_map       = ihash_new(1024),
      .max_unroll      = core_max_unroll(),
      .override_net_id = -1,
      .override_val_v  = -1,
      .absorbed_blocks = absorbed_blocks,
   };

   fc.v_const0_1 = emit_const_u64(&fc, 1, 0, 0, false);
   fc.v_const1_1 = emit_const_u64(&fc, 1, 1, 0, false);

   // 1. Create nets & parameter/genvar environments across the region
   populate_block_nets(&fc, root_bn, NULL, true);

   // 2. Collapse whole-net V_PORT_MAP connections via union-find
   collapse_port_maps(&fc, root_bn, true);

   // Canonicalise region->inputs / region->outputs through union-find
   for (unsigned i = 0; i < r->inputs.count; i++)
      r->inputs.items[i] = core_net_find(r, r->inputs.items[i]);
   for (unsigned i = 0; i < r->outputs.count; i++)
      r->outputs.items[i] = core_net_find(r, r->outputs.items[i]);

   // 2b-2d. Wire cut-outs, observer blocks, and materialised ancestor shells
   hset_t *shell_set = hset_new(64);
   wire_cutout_children(&fc, root_bn, root_bn, shell_set);
   wire_observer_blocks(r, root_bn, shell_set);
   wire_mat_shells(idx, r, root_bn, shell_set);
   hset_free(shell_set);

   // 3. Lower non-collapsed V_PORT_MAPs as continuous assignments
   for (unsigned i = 0; i < fc.port_assigns.count; i++) {
      const port_assign_t *pa = &(fc.port_assigns.items[i]);
      const int32_t raw_cnid = env_lookup_net(pa->child_env, pa->formal);
      if (raw_cnid < 0)
         continue;
      const int32_t cnid = core_net_find(r, raw_cnid);
      const core_net_t *cnet = &(r->nets.items[cnid]);

      if (vlog_subkind(pa->formal) == V_PORT_INPUT) {
         int32_t rhs_v = lower_rhs_expr(&fc, pa->parent_env, NULL, pa->actual,
                                        cnet->width);
         rhs_v = emit_resize(&fc, rhs_v, cnet->width,
                             r->verts.items[rhs_v].is_signed != 0);
         r->nets.items[cnid].driver_v = rhs_v;
         if (r->verts.items[rhs_v].op == CORE_OP_CONST)
            r->nets.items[cnid].flags |= CORE_NET_CONST;
         // Direct signal or constant-slice port connection aliases the parent
         // signal bits in IEEE 1800 (unlike an operator expression or assign).
         vlog_node_t base = pa->actual;
         while (base != NULL
                && (vlog_kind(base) == V_BIT_SELECT
                    || vlog_kind(base) == V_PART_SELECT))
            base = vlog_value(base);
         if (base != NULL
             && (vlog_kind(base) == V_REF || vlog_kind(base) == V_HIER_REF)) {
            const core_vert_t *rv = &(r->verts.items[rhs_v]);
            if (rv->op == CORE_OP_NET_RD
                || (rv->op == CORE_OP_EXTRACT && rv->a >= 0
                    && r->verts.items[rv->a].op == CORE_OP_NET_RD))
               r->nets.items[cnid].flags |= CORE_NET_DIRECT_SLICE;
         }
      }
      else if (vlog_subkind(pa->formal) == V_PORT_OUTPUT) {
         const int32_t rhs_v = emit_net_rd(&fc, cnid);
         record_cont_assign_lhs(&fc, pa->parent_env, pa->actual, rhs_v);
      }
   }

   // 4. Lower all continuous assigns, gates, and always blocks
   lower_block_body(&fc, root_bn);

   // 5. Assemble multi-slice continuous assigns into CONCAT/PART_INSERT
   assemble_slice_drivers(&fc);

   // 5a. Apply IEEE 1800 pull-0/pull-1 semantics to single/zero-driver tri0/tri1
   for (unsigned i = 0; i < r->nets.count; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0 || net->is_mem || !(net->flags & CORE_NET_SV_SIG)
          || net->decl == NULL || vlog_kind(net->decl) != V_NET_DECL)
         continue;
      const vlog_net_kind_t nk = vlog_subkind(net->decl);
      if (nk != V_NET_TRI0 && nk != V_NET_TRI1)
         continue;
      if (net->driver_v < 0) {
         if (!(net->flags & (CORE_NET_INPUT | CORE_NET_WRITABLE))) {
            net->driver_v = (nk == V_NET_TRI0)
               ? emit_const_fill(&fc, net->width, 0, 0)
               : emit_const_fill(&fc, net->width, UINT64_MAX, 0);
            net->flags |= CORE_NET_CONST;
         }
      }
      else {
         const core_op_t op = (nk == V_NET_TRI0) ? CORE_OP_TRI0 : CORE_OP_TRI1;
         net->driver_v = emit_unary(&fc, op, net->driver_v, net->width,
                                    net->is_signed);
      }
   }

   // 5b. Materialize exact 4-state multi-NBA pulse FFs feeding any always-@*
   emit_multi_nba_pulse_ffs(&fc);

   // 6. Merge multiple FFs targeting disjoint slices of the same net (resolving
   //    pure wire/buffer clock & reset chains such as bypass clock-gate cells).
   merge_duplicate_ffs(&fc);

   // 6b. Split nets that mix FF/latch slices with combinational slice drivers
   //     so the combinational slices remain live on top of the state net.
   split_mixed_state_comb_nets(&fc);

   // 6b2. Split writable cut-point nets into (output driver -> rt_signal_t -> input watch)
   split_writable_nets(&fc);

   // 6b3. Lower absorbed concurrent SVA-DFA leaf/disable expressions into svcore IR
   lower_region_svas_walk(&fc, root_bn, root_bn->sva_sampled_map);

   // 6c. Reject explicit always @(sens_list) blocks that read mutable nets
   //     outside their sensitivity list (constant/unwritten ROM regs are OK).
   for (unsigned i = 0; i < fc.explicit_sens_uncov.count; i++) {
      const explicit_sens_uncov_t u = fc.explicit_sens_uncov.items[i];
      const int32_t nid = core_net_find(r, u.net_id);
      const core_net_t *net = &(r->nets.items[nid]);
      bool is_mutable =
         (net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH)) != 0
         || (net->driver_v >= 0 && !(net->flags & CORE_NET_CONST));
      if (!is_mutable && net->is_mem) {
         for (unsigned m = 0; m < r->memwrs.count; m++) {
            if (core_net_find(r, r->memwrs.items[m].mem_id) == nid) {
               is_mutable = true;
               break;
            }
         }
      }
      if (is_mutable) {
         emit_opaque(&fc, 1, "incomplete explicit sensitivity", u.stmt, u.block);
         break;
      }
   }

   // 7. Coerce 4-state expressions feeding any 2-state net/FF/latch/memwr so
   //    downstream wire-substitution and slice-bypass passes stay sound.
   for (unsigned i = 0; i < r->nets.count; i++) {
      if (r->nets.items[i].alias_to < 0 && r->nets.items[i].is_two_state) {
         if (r->nets.items[i].driver_v >= 0) {
            const int32_t cv = emit_coerce_2s(&fc, r->nets.items[i].driver_v);
            r->nets.items[i].driver_v = cv;
         }
         if (r->nets.items[i].init_v >= 0) {
            const int32_t cv = emit_coerce_2s(&fc, r->nets.items[i].init_v);
            r->nets.items[i].init_v = cv;
         }
      }
   }
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const int32_t qn = core_net_find(r, r->ffs.items[i].net_id);
      if (r->nets.items[qn].is_two_state) {
         const int32_t dv = emit_coerce_2s(&fc, r->ffs.items[i].d_v);
         r->ffs.items[i].d_v = dv;
         if (r->ffs.items[i].rst_val_v >= 0) {
            const int32_t rv = emit_coerce_2s(&fc, r->ffs.items[i].rst_val_v);
            r->ffs.items[i].rst_val_v = rv;
         }
      }
   }
   for (unsigned i = 0; i < r->latches.count; i++) {
      const int32_t qn = core_net_find(r, r->latches.items[i].net_id);
      if (r->nets.items[qn].is_two_state) {
         const int32_t dv = emit_coerce_2s(&fc, r->latches.items[i].d_v);
         r->latches.items[i].d_v = dv;
         if (r->latches.items[i].vert_id >= 0)
            r->verts.items[r->latches.items[i].vert_id].b = dv;
      }
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const int32_t mn = core_net_find(r, r->memwrs.items[i].mem_id);
      if (r->nets.items[mn].is_two_state) {
         const int32_t dv = emit_coerce_2s(&fc, r->memwrs.items[i].data_v);
         r->memwrs.items[i].data_v = dv;
      }
   }

   if (r->flags & CORE_REG_MIXED_FUSED) {
      r->flags |= CORE_REG_VHDL | CORE_REG_SV_ROOT;
      svcore_append_sv_state_binds(r, 0, 0, 0);
      if (r->vhdl_fusion_unpromotable)
         r->flags &= ~CORE_REG_VHDL_PROMOTABLE;
   }

   // Clean up transient flattening state
   for (unsigned i = 0; i < fc.envs.count; i++) {
      if (fc.envs.items[i]->net_map != NULL)
         hash_free(fc.envs.items[i]->net_map);
      if (fc.envs.items[i]->unpacked_map != NULL)
         hash_free(fc.envs.items[i]->unpacked_map);
      if (fc.envs.items[i]->const_map != NULL)
         hash_free(fc.envs.items[i]->const_map);
      free(fc.envs.items[i]);
   }
   ACLEAR(fc.envs);
   for (unsigned i = 0; i < fc.unpacked_arrs.count; i++)
      free(fc.unpacked_arrs.items[i]);
   ACLEAR(fc.unpacked_arrs);
   for (unsigned i = 0; i < fc.const_vals.count; i++) {
      free(fc.const_vals.items[i]->a_wide);
      free(fc.const_vals.items[i]->b_wide);
      free(fc.const_vals.items[i]);
   }
   ACLEAR(fc.const_vals);
   ACLEAR(fc.port_assigns);
   ACLEAR(fc.locals);
   ACLEAR(fc.comb_rbw_nets);
   ACLEAR(fc.comb_sens_slices);
   ACLEAR(fc.explicit_sens_uncov);
   ACLEAR(fc.multi_nba_pulses);
   if (fc.local_map != NULL)
      hash_free(fc.local_map);
   hash_free(fc.bn_to_env);
   ihash_free(fc.const1_map);
   ihash_free(fc.extract_map);
   ihash_free(fc.unary_map);

   return r;
}

////////////////////////////////////////////////////////////////////////////////
// Reporting & Public Entry Point

static void print_core_report(const core_design_t *d, const build_index_t *idx,
                              bool dump_detail)
{
   uint64_t tot_verts = 0, tot_expr = 0, tot_const = 0, tot_rd = 0, tot_memrd = 0;
   uint64_t tot_ff = 0, tot_latch = 0, tot_mem = 0, tot_memwr = 0, tot_opq = 0;
   uint64_t tot_nets = 0, tot_coll = 0, tot_in = 0, tot_out = 0, tot_mat = 0;
   uint64_t tot_blocks = 0;

   for (unsigned i = 0; i < d->regions.count; i++) {
      const core_region_t *r = d->regions.items[i];
      tot_blocks += r->blocks.count;
      tot_verts  += r->verts.count;
      tot_expr   += r->n_expr_verts;
      tot_const  += r->n_const_verts;
      tot_rd     += r->n_net_rd_verts;
      tot_memrd  += r->n_mem_rd_verts;
      tot_ff     += r->ffs.count;
      tot_latch  += r->latches.count;
      tot_mem    += r->memories.count;
      tot_memwr  += r->memwrs.count;
      tot_opq    += r->opaques.count;
      tot_nets   += r->nets.count;
      tot_coll   += r->n_collapsed_nets;
      tot_in     += r->inputs.count;
      tot_out    += r->outputs.count;
      tot_mat    += r->n_materialised;
   }

   printf("SVCORE: %u regions (%"PRIu64" blocks) built in %.1fms: "
          "verts=%"PRIu64" (expr=%"PRIu64" const=%"PRIu64" rd=%"PRIu64
          " memrd=%"PRIu64" ff=%"PRIu64" latch=%"PRIu64" memwr=%"PRIu64
          " opaque=%"PRIu64") mems=%"PRIu64" nets=%"PRIu64" (collapsed=%"PRIu64
          " in=%"PRIu64" out=%"PRIu64" mat=%"PRIu64")\n",
          d->regions.count, tot_blocks, (double)d->build_us / 1000.0,
          tot_verts, tot_expr, tot_const, tot_rd, tot_memrd,
          tot_ff, tot_latch, tot_memwr, tot_opq,
          tot_mem, tot_nets, tot_coll, tot_in, tot_out, tot_mat);

   if (dump_detail) {
      for (unsigned i = 0; i < d->regions.count; i++) {
         const core_region_t *r = d->regions.items[i];
         printf("  region[%u] %s: blocks=%u verts=%u (expr=%u const=%u rd=%u "
                "memrd=%u ff=%u latch=%u memwr=%u opaque=%u) mems=%u "
                "nets=%u (collapsed=%u in=%u out=%u mat=%u cut=%u%s)\n",
                i, istr(r->root_name), r->blocks.count, r->verts.count,
                r->n_expr_verts, r->n_const_verts, r->n_net_rd_verts,
                r->n_mem_rd_verts, r->ffs.count, r->latches.count,
                r->memwrs.count, r->opaques.count, r->memories.count,
                r->nets.count, r->n_collapsed_nets, r->inputs.count,
                r->outputs.count, r->n_materialised, r->cutouts.count,
                (r->flags & CORE_REG_MIXED_FUSED) ? " mixed_fused=1" : "");

         if (r->opaques.count > 0) {
            const unsigned show = MIN(r->opaques.count, 10u);
            for (unsigned j = 0; j < show; j++) {
               const core_opaque_t *op = &(r->opaques.items[j]);
               printf("    opaque[%u]: %s (%s in %s)\n", j, op->reason,
                      op->node != NULL ? vlog_kind_str(vlog_kind(op->node)) : "?",
                      op->block != NULL ? istr(block_hier_name(op->block)) : "?");
            }
         }

         if (i == 0) {
            uint32_t op_cnt[CORE_OP_COUNT] = {};
            for (unsigned v = 0; v < r->verts.count; v++)
               if (r->verts.items[v].op < CORE_OP_COUNT)
                  op_cnt[r->verts.items[v].op]++;
            printf("    region[0] op histogram:");
            for (unsigned o = 0; o < CORE_OP_COUNT; o++) {
               if (op_cnt[o] > 0)
                  printf(" %s=%u", core_op_name((core_op_t)o), op_cnt[o]);
            }
            printf("\n");
            for (unsigned n = 0; n < r->nets.count; n++) {
               if (r->nets.items[n].flags & CORE_NET_MATERIALISED)
                  printf("    mat net[%u]: %s (alias_to=%d)\n", n,
                         istr(r->nets.items[n].hier_name),
                         r->nets.items[n].alias_to);
            }
         }
      }

      // Histogram of the first disqualification reason of each block,
      // by reason and module
      {
         char (*key)[256] = xcalloc(512 * sizeof(*key));
         unsigned *cnt = xcalloc(512 * sizeof(unsigned)), nk = 0;
         for (unsigned i = 0; i < idx->all_blocks.count; i++) {
            const blk_node_t *bn = idx->all_blocks.items[i];
            if (bn->eligible || bn->disq_reason == NULL)
               continue;
            char buf[256];
            snprintf(buf, sizeof(buf), "%s (%s)", bn->disq_reason,
                     bn->body != NULL && vlog_has_ident(bn->body)
                     ? istr(vlog_ident(bn->body)) : "?");
            unsigned k = 0;
            while (k < nk && strcmp(key[k], buf) != 0)
               k++;
            if (k == nk && nk < 512) {
               strcpy(key[nk], buf);
               nk++;
            }
            if (k < nk)
               cnt[k]++;
         }
         for (unsigned shown_k = 0; shown_k < 40; shown_k++) {
            unsigned best = nk;
            for (unsigned k = 0; k < nk; k++) {
               if (cnt[k] > 0 && (best == nk || cnt[k] > cnt[best]))
                  best = k;
            }
            if (best == nk)
               break;
            printf("  disqualified-by-reason: %u x %s\n", cnt[best], key[best]);
            cnt[best] = 0;
         }
         free(key);
         free(cnt);
      }

      unsigned shown = 0;
      for (unsigned i = 0; i < idx->all_blocks.count && shown < 25; i++) {
         const blk_node_t *bn = idx->all_blocks.items[i];
         if (!bn->eligible && bn->disq_reason != NULL) {
            printf("  disqualified %s: %s\n", istr(bn->hier_name),
                   bn->disq_reason);
            shown++;
         }
      }
   }

   fflush(stdout);
}

static bool core_sva_collect_leaves(vlog_node_t v, vlog_node_list_t *leaves)
{
   if (vlog_kind(v) != V_SVA_OP) {
      if (leaves->count >= SVA_DFA_MAX_LEAVES)
         return false;
      APUSH(*leaves, v);
      return true;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int nparams = vlog_params(v);
   switch (op) {
   case V_SVA_DELAY:
      if (nparams == 2 && !core_sva_collect_leaves(vlog_param(v, 0), leaves))
         return false;
      return core_sva_collect_leaves(vlog_param(v, nparams - 1), leaves);

   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
   case V_SVA_FIRST_MATCH:
   case V_SVA_NOT:
   case V_SVA_STRONG:
   case V_SVA_WEAK:
   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
   case V_SVA_EVENTUALLY:
   case V_SVA_S_EVENTUALLY:
      return nparams >= 1 && core_sva_collect_leaves(vlog_param(v, 0), leaves);

   case V_SVA_THROUGHOUT:
   case V_SVA_AND:
   case V_SVA_OR:
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
   case V_SVA_UNTIL:
   case V_SVA_S_UNTIL:
   case V_SVA_UNTIL_WITH:
   case V_SVA_S_UNTIL_WITH:
   case V_SVA_IMPLIES:
   case V_SVA_IFF:
      return nparams >= 2
         && core_sva_collect_leaves(vlog_param(v, 0), leaves)
         && core_sva_collect_leaves(vlog_param(v, 1), leaves);

   case V_SVA_IF:
      if (leaves->count >= SVA_DFA_MAX_LEAVES)
         return false;
      APUSH(*leaves, vlog_value(v));
      if (nparams < 1 || !core_sva_collect_leaves(vlog_param(v, 0), leaves))
         return false;
      if (nparams > 1 && !core_sva_collect_leaves(vlog_param(v, 1), leaves))
         return false;
      return true;

   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      if (leaves->count >= SVA_DFA_MAX_LEAVES)
         return false;
      APUSH(*leaves, vlog_value(v));
      return nparams >= 1 && core_sva_collect_leaves(vlog_param(v, 0), leaves);

   case V_SVA_MATCH:
   case V_SVA_CLOCKED:
   default:
      return false;
   }
}

static void core_sva_scan_local_cb(vlog_node_t v, void *ctx)
{
   bool *has_local = ctx;
   if (*has_local)
      return;
   if (vlog_kind(v) == V_SVA_OP && vlog_subkind(v) == V_SVA_MATCH) {
      *has_local = true;
      return;
   }
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t ref = vlog_ref(v);
      if ((vlog_kind(ref) == V_VAR_DECL || vlog_kind(ref) == V_LOCAL_DECL)
          && (vlog_flags(ref) & VLOG_F_SVA_LOCAL))
         *has_local = true;
   }
}

static void core_sva_scan_action_sampled_cb(vlog_node_t v, void *ctx)
{
   bool *has_sf = ctx;
   if (*has_sf)
      return;
   if (core_sva_sf_kind(v) != CORE_SVA_SF_NONE)
      *has_sf = true;
}

static bool core_sva_same_clk_ev(vlog_node_t ev_ctrl, vlog_node_t ref_clk_ev)
{
   if (ev_ctrl == NULL || vlog_kind(ev_ctrl) != V_EVENT_CONTROL
       || vlog_params(ev_ctrl) != 1 || ref_clk_ev == NULL)
      return false;
   vlog_node_t ev = vlog_param(ev_ctrl, 0);
   if (vlog_kind(ev) != V_EVENT || vlog_has_left(ev)
       || vlog_subkind(ev) != vlog_subkind(ref_clk_ev))
      return false;
   vlog_node_t va = vlog_value(ev), vb = vlog_value(ref_clk_ev);
   if (vlog_kind(va) != V_REF || vlog_kind(vb) != V_REF
       || !vlog_has_ref(va) || !vlog_has_ref(vb))
      return false;
   if (canonical_decl(vlog_ref(va)) == canonical_decl(vlog_ref(vb)))
      return true;
   const char *na = istr(vlog_ident(va));
   const char *nb = istr(vlog_ident(vb));
   if (strncmp(na, "$sampled.", 9) == 0) na += 9;
   if (strncmp(nb, "$sampled.", 9) == 0) nb += 9;
   return strcmp(na, nb) == 0;
}

static bool core_sva_expr_eligible(build_index_t *idx, blk_node_t *bn,
                                   int32_t rid, hash_t *sampled_to_src,
                                   vlog_node_t clk_ev, bool in_disable,
                                   int sf_depth, vlog_node_t e)
{
   if (e == NULL)
      return true;

   switch (vlog_kind(e)) {
   case V_NUMBER:
   case V_EMPTY:
      return true;

   case V_REF:
      {
         if (!vlog_has_ref(e))
            return false;
         vlog_node_t raw = vlog_ref(e);
         switch (vlog_kind(raw)) {
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            return vlog_ranges(raw) == 0;
         case V_GENVAR_DECL:
         case V_ENUM_NAME:
            return true;
         case V_PORT_DECL:
         case V_NET_DECL:
         case V_VAR_DECL:
            break;
         default:
            return false;
         }
         if ((vlog_kind(raw) == V_VAR_DECL || vlog_kind(raw) == V_LOCAL_DECL)
             && (vlog_flags(raw) & VLOG_F_SVA_LOCAL))
            return false;

         vlog_node_t cd = canonical_decl(raw);
         if (sampled_to_src != NULL) {
            vlog_node_t src = hash_get(sampled_to_src, cd);
            if (src != NULL)
               cd = src;
         }
         if (is_synth_sva_decl(cd) || is_pca_decl(cd))
            return false;

         blk_node_t *owner = blk_find_decl_owner(bn, cd);
         if (owner == NULL || owner->region_id != rid)
            return false;

         uint32_t w = 1, md = 0;
         int64_t mlo = 0;
         bool sg = false, ts = false, im = false, mu = true;
         if (!decl_type_info(cd, &w, &sg, &ts, &im, &md, &mlo, &mu) || im)
            return false;
         return true;
      }

   case V_BINARY:
      return core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                    in_disable, sf_depth, vlog_left(e))
         && core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                   in_disable, sf_depth, vlog_right(e));

   case V_UNARY:
   case V_CAST:
      return !vlog_has_value(e)
         || core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                   in_disable, sf_depth, vlog_value(e));

   case V_COND_EXPR:
      return core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                    in_disable, sf_depth, vlog_value(e))
         && core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                   in_disable, sf_depth, vlog_left(e))
         && core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                   in_disable, sf_depth, vlog_right(e));

   case V_BIT_SELECT:
      if (!core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                  in_disable, sf_depth, vlog_value(e)))
         return false;
      for (unsigned i = 0; i < vlog_params(e); i++) {
         if (!core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                     in_disable, sf_depth, vlog_param(e, i)))
            return false;
      }
      return true;

   case V_PART_SELECT:
      return core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                    in_disable, sf_depth, vlog_value(e))
         && core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                   in_disable, sf_depth, vlog_left(e))
         && core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                   in_disable, sf_depth, vlog_right(e));

   case V_CONCAT:
      if (vlog_has_value(e)
          && !core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                     in_disable, sf_depth, vlog_value(e)))
         return false;
      for (unsigned i = 0; i < vlog_params(e); i++) {
         if (!core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                     in_disable, sf_depth, vlog_param(e, i)))
            return false;
      }
      return true;

   case V_INSIDE:
      if (!core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                  in_disable, sf_depth, vlog_value(e)))
         return false;
      for (unsigned i = 0; i < vlog_params(e); i++) {
         if (!core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                     in_disable, sf_depth, vlog_param(e, i)))
            return false;
      }
      return true;

   case V_INSIDE_RANGE:
      return (!vlog_has_left(e)
              || core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                        in_disable, sf_depth, vlog_left(e)))
         && (!vlog_has_right(e)
             || core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                       in_disable, sf_depth, vlog_right(e)));

   case V_SYS_FCALL:
      {
         switch (vlog_subkind(e)) {
         case V_SYSTF_SIGNED:
         case V_SYSTF_UNSIGNED:
            return vlog_params(e) == 1
               && core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                         in_disable, sf_depth, vlog_param(e, 0));
         case V_SYSTF_CLOG2:
         case V_SYSTF_BITS:
            return true;
         default:
            break;
         }

         const core_sva_sf_t sf = core_sva_sf_kind(e);
         if (sf == CORE_SVA_SF_NONE || in_disable || vlog_params(e) < 1)
            return false;
         if (sf == CORE_SVA_SF_SAMPLED)
            return core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                          false, sf_depth, vlog_param(e, 0));
         if (sf_depth > 0)
            return false;

         const unsigned np = vlog_params(e);
         vlog_node_t last = vlog_param(e, np - 1);
         if (vlog_kind(last) == V_EVENT_CONTROL
             && !core_sva_same_clk_ev(last, clk_ev))
            return false;

         vlog_node_t arg = vlog_param(e, 0);
         if (!core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                     false, sf_depth + 1, arg))
            return false;

         vlog_node_t at = safe_expr_type(arg);
         if (at != NULL && vlog_size(at) > 64)
            return false;

         if (sf == CORE_SVA_SF_PAST) {
            vlog_node_t ticks = core_sva_past_param(e, 1);
            int64_t depth = 1;
            if (ticks != NULL) {
               if (!blk_eval_const_int(bn, ticks, &depth)
                   || depth < 1 || depth > 64)
                  return false;
            }
            vlog_node_t gate = core_sva_past_param(e, 2);
            if (gate != NULL
                && !core_sva_expr_eligible(idx, bn, rid, sampled_to_src, clk_ev,
                                           false, sf_depth + 1, gate))
               return false;
         }
         return true;
      }

   default:
      return false;
   }
}

static void core_sva_collect_sva_decl_refs_cb(vlog_node_t v, void *ctx)
{
   hset_t *used = ctx;
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t cd = canonical_decl(vlog_ref(v));
      if (is_synth_sva_decl(cd))
         hset_insert(used, cd);
   }
}

typedef struct {
   blk_node_t *bn;
   vlog_node_t stmt;
   vlog_node_t target_decl;
} core_sva_helper_rec_t;

static void svcore_discover_fused_svas(build_index_t *idx,
                                       const blk_list_t *region_roots)
{
   for (unsigned ri = 0; ri < region_roots->count; ri++) {
      blk_node_t *root_bn = region_roots->items[ri];
      const int32_t rid = root_bn->region_id;
      if (rid < 0)
         continue;

      blk_list_t rblks = AINIT;
      for (unsigned i = 0; i < idx->all_blocks.count; i++) {
         blk_node_t *bn = idx->all_blocks.items[i];
         if (bn->region_id == rid)
            APUSH(rblks, bn);
      }

      hash_t *sampled_to_src = hash_new(32);
      hset_t *helper_stmts = hset_new(32);
      A(core_sva_helper_rec_t) helpers = AINIT;

      for (unsigned bi = 0; bi < rblks.count; bi++) {
         blk_node_t *bn = rblks.items[bi];
         for (unsigned si = 0; si < bn->obs_stmts.count; si++) {
            vlog_node_t s = bn->obs_stmts.items[si];
            if (!is_synth_sva_proc(s) || vlog_stmts(s) < 1)
               continue;
            const char *pname = istr(vlog_ident(s));
            vlog_node_t target_decl = NULL;
            if (strncmp(pname, "$postponed_a", 12) == 0) {
               vlog_node_t st = vlog_stmt(s, 0);
               if (vlog_kind(st) == V_SEQ_BLOCK && vlog_stmts(st) >= 1)
                  st = vlog_stmt(st, 0);
               if (vlog_kind(st) != V_BASSIGN)
                  continue;
               vlog_node_t tgt = vlog_target(st), val = vlog_value(st);
               if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
                  continue;
               vlog_node_t dst = canonical_decl(vlog_ref(tgt));
               if (dst == NULL || !vlog_has_ident(dst)
                   || strncmp(istr(vlog_ident(dst)), "$sampled.", 9) != 0)
                  continue;
               if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
                  vlog_node_t src = canonical_decl(vlog_ref(val));
                  if (src != NULL)
                     hash_put(sampled_to_src, dst, src);
               }
               target_decl = dst;
            }
            else if (strncmp(pname, "$tick_sync", 10) == 0) {
               vlog_node_t timing = vlog_stmt(s, 0);
               if (vlog_kind(timing) != V_TIMING || vlog_stmts(timing) < 1)
                  continue;
               vlog_node_t nba = vlog_stmt(timing, 0);
               if (vlog_kind(nba) != V_NBASSIGN)
                  continue;
               vlog_node_t tgt = vlog_target(nba);
               if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
                  continue;
               vlog_node_t td = canonical_decl(vlog_ref(tgt));
               if (td == NULL || !vlog_has_ident(td)
                   || strncmp(istr(vlog_ident(td)), "$tick", 5) != 0)
                  continue;
               target_decl = td;
            }
            else if (strncmp(pname, "$disable_watch", 14) == 0) {
               vlog_node_t timing = vlog_stmt(s, 0);
               if (vlog_kind(timing) != V_TIMING || vlog_stmts(timing) < 1)
                  continue;
               vlog_node_t ifs = vlog_stmt(timing, 0);
               if (vlog_kind(ifs) != V_IF || vlog_conds(ifs) < 1)
                  continue;
               vlog_node_t c0 = vlog_cond(ifs, 0);
               if (vlog_stmts(c0) < 1)
                  continue;
               vlog_node_t set = vlog_stmt(c0, 0);
               if (vlog_kind(set) != V_BASSIGN)
                  continue;
               vlog_node_t tgt = vlog_target(set);
               if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
                  continue;
               vlog_node_t dd = canonical_decl(vlog_ref(tgt));
               if (dd == NULL || !vlog_has_ident(dd)
                   || strncmp(istr(vlog_ident(dd)), "$disable", 8) != 0)
                  continue;
               target_decl = dd;
            }

            if (target_decl != NULL) {
               core_sva_helper_rec_t hr = {
                  .bn          = bn,
                  .stmt        = s,
                  .target_decl = target_decl,
               };
               APUSH(helpers, hr);
               hset_insert(helper_stmts, s);
            }
         }
      }

      unsigned n_fused = 0;
      for (unsigned bi = 0; bi < rblks.count; bi++) {
         blk_node_t *bn = rblks.items[bi];
         for (unsigned si = 0; si < bn->obs_stmts.count; si++) {
            vlog_node_t s = bn->obs_stmts.items[si];
            if (hset_contains(helper_stmts, s))
               continue;
            if (vlog_kind(s) != V_ALWAYS || vlog_subkind(s) != V_ALWAYS_PLAIN
                || vlog_stmts(s) != 1 || !vlog_has_ident(s))
               continue;

            vlog_node_t timing = vlog_stmt(s, 0);
            if (vlog_kind(timing) != V_TIMING || vlog_stmts(timing) < 1)
               continue;

            bool trailing_ok = true;
            for (unsigned ti = 1; ti < vlog_stmts(timing); ti++) {
               vlog_node_t ts = vlog_stmt(timing, ti);
               if (vlog_kind(ts) != V_BASSIGN
                   || vlog_kind(vlog_value(ts)) != V_NUMBER) {
                  trailing_ok = false;
                  break;
               }
            }
            if (!trailing_ok)
               continue;

            vlog_node_t astmt = vlog_stmt(timing, 0);
            const vlog_kind_t ak = vlog_kind(astmt);
            if (ak != V_ASSERT && ak != V_ASSUME && ak != V_COVER)
               continue;
            const unsigned ask = vlog_subkind(astmt);
            if (ask != V_ASSERT_CONCURRENT && ask != V_ASSERT_COVER_SEQ)
               continue;
            if (!vlog_has_value(astmt)
                || vlog_kind(vlog_value(astmt)) != V_PROP_SPEC)
               continue;

            vlog_node_t spec = vlog_value(astmt);
            if (!vlog_has_target(spec))
               continue;

            vlog_node_t clk_ctrl = vlog_target(spec);
            if (vlog_kind(clk_ctrl) != V_EVENT_CONTROL
                || vlog_params(clk_ctrl) != 1)
               continue;
            vlog_node_t clk_ev = vlog_param(clk_ctrl, 0);
            if (vlog_kind(clk_ev) != V_EVENT || vlog_has_left(clk_ev))
               continue;
            const v_event_kind_t cek = vlog_subkind(clk_ev);
            if (cek != V_EVENT_POSEDGE && cek != V_EVENT_NEGEDGE)
               continue;

            blk_node_t *clk_owner = NULL;
            vlog_node_t clk_decl = NULL;
            int64_t clk_elem = -1;
            uint64_t clk_lo = 0, clk_hi = 0;
            if (!target_static_range(bn, vlog_value(clk_ev), &clk_owner,
                                     &clk_decl, &clk_elem, &clk_lo, &clk_hi,
                                     false, NULL)
                || clk_owner == NULL || clk_owner->region_id != rid
                || clk_hi != clk_lo)
               continue;

            bool action_has_sf = false;
            const unsigned nconds = vlog_conds(astmt);
            for (unsigned c = 0; c < nconds && !action_has_sf; c++)
               vlog_visit(vlog_cond(astmt, c), core_sva_scan_action_sampled_cb,
                          &action_has_sf);
            if (action_has_sf)
               continue;

            vlog_node_t pbody = vlog_value(spec);
            if (vlog_kind(pbody) == V_SVA_OP
                && vlog_subkind(pbody) == V_SVA_DISABLE)
               pbody = vlog_param(pbody, 0);

            bool has_local = false;
            vlog_visit(pbody, core_sva_scan_local_cb, &has_local);
            if (has_local)
               continue;

            const bool is_cover_seq =
               (ak == V_COVER && ask == V_ASSERT_COVER_SEQ);
            if (!is_cover_seq && sva_has_liveness(pbody))
               continue;

            vlog_node_list_t leaves = AINIT;
            if (!core_sva_collect_leaves(pbody, &leaves) || leaves.count == 0) {
               ACLEAR(leaves);
               continue;
            }

            bool leaves_ok = true;
            for (unsigned k = 0; k < leaves.count && leaves_ok; k++)
               leaves_ok = core_sva_expr_eligible(idx, bn, rid, sampled_to_src,
                                                  clk_ev, false, 0,
                                                  leaves.items[k]);
            if (!leaves_ok) {
               ACLEAR(leaves);
               continue;
            }

            const bool has_disable = vlog_has_left(spec);
            vlog_node_t disable_expr = NULL;
            vlog_node_t dis_flag_decl = NULL;
            if (has_disable) {
               vlog_node_t cond = vlog_left(spec);
               if (vlog_kind(cond) == V_BINARY
                   && vlog_subkind(cond) == V_BINARY_LOG_OR
                   && vlog_kind(vlog_right(cond)) == V_REF
                   && vlog_has_ref(vlog_right(cond))
                   && ident_starts_with(vlog_ident(vlog_ref(vlog_right(cond))),
                                        ident_new("$disable"))) {
                  dis_flag_decl = canonical_decl(vlog_ref(vlog_right(cond)));
                  cond = vlog_left(cond);
               }
               disable_expr = cond;
               if (!core_sva_expr_eligible(idx, bn, rid, NULL, clk_ev,
                                           true, 1, disable_expr)) {
                  ACLEAR(leaves);
                  continue;
               }
            }

            sva_auto_ctx_t ac;
            sva_auto_init(&ac, false);
            sva_auto_collect_leaves(&ac, pbody);
            bool dfa_ok = !ac.failed && ac.nleaves <= SVA_DFA_MAX_LEAVES;
            for (int l = 0; l < ac.nleaves && dfa_ok; l++) {
               bool found = false;
               for (unsigned k = 0; k < leaves.count; k++) {
                  if (leaves.items[k] == ac.leaves[l]) {
                     found = true;
                     break;
                  }
               }
               if (!found)
                  dfa_ok = false;
            }
            if (dfa_ok) {
               ac.nvals = 1 << ac.nleaves;
               if (is_cover_seq) {
                  ac.cover_seq = true;
                  sva_auto_seq_t *seq = sva_auto_compile_seq(&ac, pbody);
                  dfa_ok = (seq != NULL && !ac.failed
                            && seq->nstates >= 1
                            && seq->nstates <= SVA_DFA_MAX_STATES);
                  sva_auto_seq_free(seq);
               }
               else {
                  sva_auto_pa_t *pa = sva_auto_compile_prop(&ac, pbody, false);
                  dfa_ok = (pa != NULL && !ac.failed
                            && pa->nstates >= 1
                            && pa->nstates <= SVA_DFA_MAX_STATES);
                  sva_auto_pa_free(pa);
               }
            }
            sva_auto_fini(&ac);

            if (!dfa_ok) {
               ACLEAR(leaves);
               continue;
            }

            vlog_node_t tick_decl = NULL;
            vlog_node_t tctrl = vlog_value(timing);
            if (vlog_kind(tctrl) == V_EVENT_CONTROL && vlog_params(tctrl) == 1) {
               vlog_node_t tev = vlog_param(tctrl, 0);
               if (vlog_kind(tev) == V_EVENT
                   && vlog_subkind(tev) == V_EVENT_LEVEL
                   && vlog_kind(vlog_value(tev)) == V_REF
                   && vlog_has_ref(vlog_value(tev))) {
                  vlog_node_t td = canonical_decl(vlog_ref(vlog_value(tev)));
                  if (td != NULL && vlog_has_ident(td)
                      && ident_starts_with(vlog_ident(td), ident_new("$tick")))
                     tick_decl = td;
               }
            }

            const bool has_pass =
               (nconds > 0 && vlog_stmts(vlog_cond(astmt, 0)) > 0);

            blk_fused_sva_t fs = {
               .stmt          = s,
               .assert_stmt   = astmt,
               .clk_ev        = clk_ev,
               .disable_expr  = disable_expr,
               .tick_decl     = tick_decl,
               .dis_flag_decl = dis_flag_decl,
               .leaves        = leaves,
               .has_disable   = has_disable,
               .is_cover      = (ak == V_COVER),
               .is_assume     = (ak == V_ASSUME),
               .has_pass      = has_pass,
            };
            APUSH(bn->fused_svas, fs);
            if (bn->fused_sva_set == NULL)
               bn->fused_sva_set = hset_new(8);
            hset_insert(bn->fused_sva_set, s);
            n_fused++;
         }
      }

      if (n_fused > 0) {
         root_bn->sva_sampled_map = sampled_to_src;
         sampled_to_src = NULL;

         hset_t *needed_sva_decls = hset_new(32);
         for (unsigned bi = 0; bi < rblks.count; bi++) {
            blk_node_t *bn = rblks.items[bi];
            for (unsigned si = 0; si < bn->obs_stmts.count; si++) {
               vlog_node_t s = bn->obs_stmts.items[si];
               if (hset_contains(helper_stmts, s))
                  continue;
               if (bn->fused_sva_set != NULL
                   && hset_contains(bn->fused_sva_set, s)) {
                  vlog_node_t astmt = vlog_stmt(vlog_stmt(s, 0), 0);
                  for (unsigned c = 0; c < vlog_conds(astmt); c++)
                     vlog_visit(vlog_cond(astmt, c),
                                core_sva_collect_sva_decl_refs_cb,
                                needed_sva_decls);
                  continue;
               }
               vlog_visit(s, core_sva_collect_sva_decl_refs_cb,
                          needed_sva_decls);
            }
         }

         hset_t *retired_helpers = hset_new(32);
         hset_t *retired_decls = hset_new(32);
         for (unsigned hi = 0; hi < helpers.count; hi++) {
            const core_sva_helper_rec_t *hr = &(helpers.items[hi]);
            if (!hset_contains(needed_sva_decls, hr->target_decl)) {
               hset_insert(retired_helpers, hr->stmt);
               hset_insert(retired_decls, hr->target_decl);
            }
         }

         for (unsigned bi = 0; bi < rblks.count; bi++) {
            blk_node_t *bn = rblks.items[bi];
            bool changed = (bn->fused_svas.count > 0);

            unsigned keep_s = 0;
            for (unsigned si = 0; si < bn->obs_stmts.count; si++) {
               vlog_node_t s = bn->obs_stmts.items[si];
               if (hset_contains(retired_helpers, s)) {
                  changed = true;
                  continue;
               }
               bn->obs_stmts.items[keep_s++] = s;
            }
            bn->obs_stmts.count = keep_s;

            unsigned keep_d = 0;
            for (unsigned di = 0; di < bn->obs_sva_decls.count; di++) {
               vlog_node_t d = bn->obs_sva_decls.items[di];
               if (hset_contains(retired_decls, canonical_decl(d))) {
                  changed = true;
                  continue;
               }
               bn->obs_sva_decls.items[keep_d++] = d;
            }
            bn->obs_sva_decls.count = keep_d;

            if (!changed)
               continue;

            if (bn->obs_stmt_set != NULL) {
               hset_free(bn->obs_stmt_set);
               bn->obs_stmt_set = hset_new(MAX(8u, bn->obs_stmts.count * 2));
               for (unsigned si = 0; si < bn->obs_stmts.count; si++)
                  hset_insert(bn->obs_stmt_set, bn->obs_stmts.items[si]);
            }

            bn->obs_refs.count = 0;
            for (unsigned si = 0; si < bn->obs_stmts.count; si++) {
               vlog_node_t s = bn->obs_stmts.items[si];
               obs_check_ctx_t oc = {
                  .idx        = idx,
                  .bn         = bn,
                  .locals     = hset_new(16),
                  .seen_funcs = hset_new(8),
                  .refs       = AINIT,
                  .wr_refs    = AINIT,
                  .cut_assign_refs = AINIT,
                  .funcs      = AINIT,
                  .allow_delay = true,
                  .allow_cutpoint = true,
                  .allow_cut_assign_lhs = true,
                  .ok         = true,
               };
               if (bn->fused_sva_set != NULL
                   && hset_contains(bn->fused_sva_set, s)) {
                  vlog_node_t astmt = vlog_stmt(vlog_stmt(s, 0), 0);
                  for (unsigned c = 0; c < vlog_conds(astmt); c++)
                     obs_check_node(&oc, vlog_cond(astmt, c), false);
               }
               else {
                  const vlog_kind_t sk = vlog_kind(s);
                  if (sk == V_ALWAYS) {
                     const unsigned nst = vlog_stmts(s);
                     if (nst == 1 && vlog_kind(vlog_stmt(s, 0)) == V_TIMING) {
                        vlog_node_t t = vlog_stmt(s, 0);
                        if (vlog_has_value(t))
                           obs_check_node(&oc, vlog_value(t), false);
                        for (unsigned j = 0; j < vlog_stmts(t); j++)
                           obs_check_node(&oc, vlog_stmt(t, j), false);
                     }
                     else if (nst == 1 && vlog_kind(vlog_stmt(s, 0)) == V_SEQ_BLOCK) {
                        vlog_node_t sb = vlog_stmt(s, 0);
                        for (unsigned j = 0; j < vlog_decls(sb); j++) {
                           vlog_node_t ld = vlog_decl(sb, j);
                           if (vlog_kind(ld) == V_VAR_DECL
                               || vlog_kind(ld) == V_LOCAL_DECL) {
                              hset_insert(oc.locals, ld);
                              if (vlog_has_value(ld))
                                 obs_check_node(&oc, vlog_value(ld), false);
                           }
                        }
                        for (unsigned j = 0; j < vlog_stmts(sb); j++) {
                           vlog_node_t st = vlog_stmt(sb, j);
                           if (vlog_kind(st) == V_TIMING) {
                              if (vlog_has_value(st))
                                 obs_check_node(&oc, vlog_value(st), false);
                              for (unsigned k = 0; k < vlog_stmts(st); k++)
                                 obs_check_node(&oc, vlog_stmt(st, k), false);
                           }
                           else
                              obs_check_node(&oc, st, false);
                        }
                     }
                     else {
                        for (unsigned j = 0; j < nst; j++)
                           obs_check_node(&oc, vlog_stmt(s, j), false);
                     }
                  }
                  else if (sk == V_INITIAL || sk == V_FINAL) {
                     for (unsigned j = 0; j < vlog_stmts(s); j++)
                        obs_check_node(&oc, vlog_stmt(s, j), false);
                  }
                  else if (sk == V_ASSIGN) {
                     if (vlog_has_value(s))
                        obs_check_node(&oc, vlog_value(s), false);
                  }
               }
               for (unsigned k = 0; k < oc.refs.count; k++)
                  APUSH(bn->obs_refs, oc.refs.items[k]);
               ACLEAR(oc.refs);
               ACLEAR(oc.wr_refs);
               ACLEAR(oc.cut_assign_refs);
               ACLEAR(oc.funcs);
               hset_free(oc.locals);
               hset_free(oc.seen_funcs);
            }
            for (unsigned di = 0; di < bn->obs_sva_decls.count; di++) {
               vlog_node_t d = bn->obs_sva_decls.items[di];
               if (vlog_has_value(d)) {
                  obs_check_ctx_t oc = {
                     .idx        = idx,
                     .bn         = bn,
                     .locals     = hset_new(8),
                     .seen_funcs = hset_new(4),
                     .refs       = AINIT,
                     .wr_refs    = AINIT,
                     .cut_assign_refs = AINIT,
                     .funcs      = AINIT,
                     .ok         = true,
                  };
                  obs_check_node(&oc, vlog_value(d), false);
                  for (unsigned k = 0; k < oc.refs.count; k++)
                     APUSH(bn->obs_refs, oc.refs.items[k]);
                  ACLEAR(oc.refs);
                  ACLEAR(oc.wr_refs);
                  ACLEAR(oc.cut_assign_refs);
                  ACLEAR(oc.funcs);
                  hset_free(oc.locals);
                  hset_free(oc.seen_funcs);
               }
            }
         }

         hset_free(retired_helpers);
         hset_free(retired_decls);
         hset_free(needed_sva_decls);
      }

      if (sampled_to_src != NULL)
         hash_free(sampled_to_src);
      hset_free(helper_stmts);
      ACLEAR(helpers);
      ACLEAR(rblks);
   }
}

static void free_build_index(build_index_t *idx)
{
   for (unsigned i = 0; i < idx->drv_pool.count; i++) {
      ACLEAR(idx->drv_pool.items[i]->ranges);
      free(idx->drv_pool.items[i]);
   }
   ACLEAR(idx->drv_pool);
   for (unsigned i = 0; i < idx->const_pool.count; i++)
      free(idx->const_pool.items[i]);
   ACLEAR(idx->const_pool);
   for (unsigned i = 0; i < idx->all_blocks.count; i++) {
      blk_node_t *bn = idx->all_blocks.items[i];
      ACLEAR(bn->children);
      free(bn->norm_path);
      if (bn->decl_set != NULL) hset_free(bn->decl_set);
      if (bn->const_cache != NULL) hash_free(bn->const_cache);
      if (bn->drv_map != NULL) hash_free(bn->drv_map);
      if (bn->dyn_wr_mems != NULL) hset_free(bn->dyn_wr_mems);
      if (bn->mat_decls != NULL) hset_free(bn->mat_decls);
      if (bn->nd_decls != NULL) hset_free(bn->nd_decls);
      if (bn->wr_decls != NULL) hset_free(bn->wr_decls);
      if (bn->cut_assign_decls != NULL) hset_free(bn->cut_assign_decls);
      if (bn->ext_wr_decls != NULL) hset_free(bn->ext_wr_decls);
      if (bn->forced_decls != NULL) hset_free(bn->forced_decls);
      if (bn->inout_passthru_ports != NULL) hset_free(bn->inout_passthru_ports);
      ACLEAR(bn->obs_stmts);
      if (bn->obs_stmt_set != NULL) hset_free(bn->obs_stmt_set);
      for (unsigned j = 0; j < bn->fused_svas.count; j++)
         ACLEAR(bn->fused_svas.items[j].leaves);
      ACLEAR(bn->fused_svas);
      if (bn->fused_sva_set != NULL) hset_free(bn->fused_sva_set);
      if (bn->sva_sampled_map != NULL) hash_free(bn->sva_sampled_map);
      ACLEAR(bn->obs_sva_decls);
      ACLEAR(bn->obs_refs);
      ACLEAR(bn->obs_wr_refs);
      ACLEAR(bn->obs_funcs);
      free(bn);
   }
   ACLEAR(idx->all_blocks);
   ACLEAR(idx->roots);
   ACLEAR(idx->hrefs);
   ACLEAR(idx->ext_rd_refs);
   ACLEAR(idx->dump_refs);
   hash_free(idx->block_map);
   shash_free(idx->path_map);
}

static tree_t resolve_vlog_child_block(tree_t block)
{
   if (block == NULL || tree_kind(block) != T_BLOCK)
      return NULL;
   if (tree_decls(block) > 0) {
      tree_t h = tree_decl(block, 0);
      if (h != NULL && tree_kind(h) == T_HIER && tree_subkind(h) == T_VERILOG)
         return block;
   }
   if (tree_stmts(block) == 1 && tree_kind(tree_stmt(block, 0)) == T_BLOCK) {
      tree_t ch = tree_stmt(block, 0);
      if (tree_decls(ch) > 0) {
         tree_t chh = tree_decl(ch, 0);
         if (chh != NULL && tree_kind(chh) == T_HIER
             && tree_subkind(chh) == T_VERILOG)
            return ch;
      }
   }
   return NULL;
}

static bool vlog_block_ports_fusable(tree_t b_comp_or_vlog, tree_t b_vlog)
{
   vlog_node_t body = block_body(b_vlog);
   if (body == NULL || vlog_kind(body) != V_INST_BODY)
      return false;
   const unsigned np = (unsigned)vlog_ports(body);
   if ((int)np != tree_ports(b_vlog))
      return false;
   bool has_comp_wrap = (b_comp_or_vlog != b_vlog);
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t pref = vlog_port(body, i);
      if (vlog_kind(pref) != V_REF)
         return false;
      vlog_node_t pd = vlog_ref(pref);
      if (vlog_kind(pd) != V_PORT_DECL)
         return false;
      const unsigned pk = vlog_subkind(pd);
      if (pk != V_PORT_INPUT && pk != V_PORT_OUTPUT)
         return false;
      uint32_t pw = 1, pmd = 0;
      int64_t pmlo = 0;
      bool psg = false, pts = false, pim = false, pmu = true;
      if (!decl_type_info(pd, &pw, &psg, &pts, &pim, &pmd, &pmlo, &pmu) || pim)
         return false;
      if (has_comp_wrap && pk == V_PORT_INPUT && vlog_has_value(pd)) {
         tree_t tp = tree_port(b_vlog, (int)i);
         bool assoc = false;
         const int nparams = tree_params(b_vlog);
         for (int k = 0; k < nparams; k++) {
            tree_t pm = tree_param(b_vlog, k);
            tree_t fport = NULL;
            if (tree_subkind(pm) == P_POS) {
               if (tree_pos(pm) < (unsigned)tree_ports(b_vlog))
                  fport = tree_port(b_vlog, (int)tree_pos(pm));
            }
            else {
               tree_t nm = tree_name(pm);
               while (tree_kind(nm) == T_TYPE_CONV || tree_kind(nm) == T_CONV_FUNC)
                  nm = tree_value(nm);
               if (tree_kind(nm) != T_REF)
                  return false;
               fport = tree_ref(nm);
            }
            if (fport == tp) {
               if (tree_kind(tree_value(pm)) != T_OPEN)
                  assoc = true;
               break;
            }
         }
         if (!assoc)
            return false;
      }
   }
   if (has_comp_wrap) {
      const int nparams = tree_params(b_vlog);
      for (int k = 0; k < nparams; k++) {
         tree_t pm = tree_param(b_vlog, k);
         if (tree_subkind(pm) != P_POS) {
            tree_t nm = tree_name(pm);
            while (tree_kind(nm) == T_TYPE_CONV || tree_kind(nm) == T_CONV_FUNC)
               nm = tree_value(nm);
            if (tree_kind(nm) != T_REF)
               return false;
         }
      }
   }
   return true;
}

static bool fused_sv_subtree_ok(build_index_t *idx, blk_node_t *rb)
{
   if (!rb->subtree_eligible || rb->must_be_root)
      return false;
   for (unsigned i = 0; i < idx->all_blocks.count; i++) {
      blk_node_t *bn = idx->all_blocks.items[i];
      if (bn->is_vhdl_fused || (bn->parent != NULL && bn->parent->is_vhdl_fused))
         continue;
      if (bn->obs_stmts.count > 0 || bn->wr_decls != NULL
          || bn->obs_wr_refs.count > 0 || bn->fused_svas.count > 0)
         return false;
      for (unsigned c = 0; c < bn->children.count; c++) {
         blk_node_t *ch = bn->children.items[c];
         if (!ch->subtree_eligible && !ch->is_vhdl_fused)
            return false;
      }
      if (g_top_idx != NULL) {
         blk_node_t *tbn = hash_get(g_top_idx->block_map, bn->block);
         if (tbn != NULL && tbn->forced_decls != NULL)
            return false;
      }
   }
   if (g_top_idx != NULL) {
      for (unsigned i = 0; i < g_top_idx->hrefs.count; i++) {
         const href_rec_t *hr = &(g_top_idx->hrefs.items[i]);
         if (hr->target_bn == NULL)
            continue;
         if (hash_get(idx->block_map, hr->target_bn->block) == NULL)
            continue;
         if (hr->is_write || hr->src_bn == NULL
             || hash_get(idx->block_map, hr->src_bn->block) == NULL)
            return false;
      }
      for (unsigned i = 0; i < g_top_idx->ext_rd_refs.count; i++) {
         const obs_ref_t ref = g_top_idx->ext_rd_refs.items[i];
         if (ref.owner != NULL
             && hash_get(idx->block_map, ref.owner->block) != NULL)
            return false;
      }
   }
   return true;
}

bool svcore_can_fuse_into_vhdl(tree_t b_comp_or_vlog)
{
   if (g_fuse_depth >= 16)
      return false;
   const int sv_eng = opt_get_int(OPT_SV_ENGINE);
   if (sv_eng != SV_ENGINE_CORE && sv_eng != SV_ENGINE_AUTO)
      return false;
   if (access_is_full(NULL) || access_has_wave_specs()
       || access_has_implied_full())
      return false;
   tree_t b_vlog = resolve_vlog_child_block(b_comp_or_vlog);
   if (b_vlog == NULL || find_vhdl_shim_entity(b_vlog) != NULL)
      return false;
   if (!vlog_block_ports_fusable(b_comp_or_vlog, b_vlog))
      return false;

   build_index_t idx = {
      .block_map             = hash_new(32),
      .path_map              = shash_new(32),
      .allow_fused_vlog_root = true,
   };
   g_fuse_depth++;
   blk_node_t *rb = index_build_walk(&idx, b_vlog, NULL);
   APUSH(idx.roots, rb);
   for (unsigned i = 0; i < idx.all_blocks.count; i++)
      check_block_local_eligibility(&idx, idx.all_blocks.items[i]);
   compute_subtree_eligibility(&idx, rb);
   g_fuse_depth--;

   const bool ok = fused_sv_subtree_ok(&idx, rb);
   free_build_index(&idx);
   return ok;
}

bool svcore_flatten_into_vhdl_region(core_region_t *r, tree_t b_comp_or_vlog,
                                     const int32_t *comp_port_nids,
                                     unsigned n_comp_ports,
                                     hset_t *absorbed_blocks)
{
   if (r == NULL || g_fuse_depth >= 16)
      return false;
   tree_t b_vlog = resolve_vlog_child_block(b_comp_or_vlog);
   if (b_vlog == NULL || !vlog_block_ports_fusable(b_comp_or_vlog, b_vlog))
      return false;
   const bool has_comp_wrap = (b_vlog != b_comp_or_vlog);

   build_index_t idx = {
      .block_map             = hash_new(32),
      .path_map              = shash_new(32),
      .allow_fused_vlog_root = true,
   };
   g_fuse_depth++;
   blk_node_t *rb = index_build_walk(&idx, b_vlog, NULL);
   APUSH(idx.roots, rb);
   for (unsigned i = 0; i < idx.all_blocks.count; i++)
      check_block_local_eligibility(&idx, idx.all_blocks.items[i]);
   compute_subtree_eligibility(&idx, rb);
   if (!fused_sv_subtree_ok(&idx, rb)) {
      g_fuse_depth--;
      free_build_index(&idx);
      return false;
   }

   const int32_t fuse_rid = INT32_MAX;
   blk_list_t dummy_roots = AINIT;
   mark_region_blocks(rb, fuse_rid, &dummy_roots);
   ACLEAR(dummy_roots);

   const unsigned prev_ffs = r->ffs.count;
   const unsigned prev_mems = r->memories.count;
   const unsigned prev_latches = r->latches.count;
   const unsigned prev_opaques = r->opaques.count;

   flat_ctx_t fc = {
      .idx               = &idx,
      .r                 = r,
      .bn_to_env         = hash_new(32),
      .const1_map        = ihash_new(64),
      .extract_map       = ihash_new(256),
      .unary_map         = ihash_new(256),
      .max_unroll        = core_max_unroll(),
      .override_net_id   = -1,
      .override_val_v    = -1,
      .is_fused_sv_child = true,
      .absorbed_blocks   = absorbed_blocks,
   };
   fc.v_const0_1 = emit_const_u64(&fc, 1, 0, 0, false);
   fc.v_const1_1 = emit_const_u64(&fc, 1, 1, 0, false);

   // 1. Populate nets for the SV child subtree (without creating region IOs)
   populate_block_nets(&fc, rb, NULL, true);

   // 2. Wire b_vlog's V_PORT_DECLs directly to comp_port_nids[]
   blk_env_t *rb_env = hash_get(fc.bn_to_env, rb);
   vlog_node_t body = rb->body;
   const unsigned np = (unsigned)vlog_ports(body);
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t pref = vlog_port(body, i);
      vlog_node_t pd = vlog_ref(pref);
      const int32_t raw_cnid = env_lookup_net(rb_env, pd);
      if (raw_cnid < 0)
         continue;
      const int32_t cnid = core_net_find(r, raw_cnid);

      int32_t parent_nid = -1;
      if (!has_comp_wrap) {
         if (i < n_comp_ports)
            parent_nid = comp_port_nids[i];
      }
      else {
         tree_t tp = tree_port(b_vlog, (int)i);
         const int nparams = tree_params(b_vlog);
         for (int k = 0; k < nparams; k++) {
            tree_t pm = tree_param(b_vlog, k);
            tree_t fport = NULL;
            if (tree_subkind(pm) == P_POS) {
               if (tree_pos(pm) < (unsigned)tree_ports(b_vlog))
                  fport = tree_port(b_vlog, (int)tree_pos(pm));
            }
            else {
               tree_t nm = tree_name(pm);
               while (tree_kind(nm) == T_TYPE_CONV || tree_kind(nm) == T_CONV_FUNC)
                  nm = tree_value(nm);
               if (tree_kind(nm) == T_REF)
                  fport = tree_ref(nm);
            }
            if (fport != tp)
               continue;
            tree_t val = tree_value(pm);
            if (tree_kind(val) == T_OPEN)
               break;
            while (tree_kind(val) == T_CONV_FUNC || tree_kind(val) == T_TYPE_CONV)
               val = tree_value(val);
            if (tree_kind(val) == T_REF) {
               tree_t cport = tree_ref(val);
               const unsigned nc = (unsigned)tree_ports(b_comp_or_vlog);
               for (unsigned j = 0; j < nc && j < n_comp_ports; j++) {
                  if (tree_port(b_comp_or_vlog, (int)j) == cport) {
                     parent_nid = comp_port_nids[j];
                     break;
                  }
               }
            }
            break;
         }
      }
      if (parent_nid < 0)
         continue;
      parent_nid = core_net_find(r, parent_nid);

      core_net_t *cnet = &(r->nets.items[cnid]);
      core_net_t *pnet = &(r->nets.items[parent_nid]);
      const unsigned pk = vlog_subkind(pd);
      const bool same_lang = (cnet->flags & CORE_NET_SV_SIG)
         == (pnet->flags & CORE_NET_SV_SIG);

      if (pk == V_PORT_INPUT) {
         if (same_lang
             && cnet->width == pnet->width
             && cnet->is_two_state == pnet->is_two_state
             && cnet->driver_v < 0 && cnet->slice_wrs.count == 0) {
            r->nets.items[cnid].alias_to = parent_nid;
            r->n_collapsed_nets++;
         }
         else {
            int32_t v = emit_net_rd(&fc, parent_nid);
            if (cnet->is_two_state && r->verts.items[v].is_two_state == 0)
               v = emit_coerce_2s(&fc, v);
            else if (!cnet->is_two_state
                     && (cnet->flags & CORE_NET_SV_SIG)
                     && !(pnet->flags & CORE_NET_SV_SIG)
                     && r->verts.items[v].is_two_state == 0) {
               // Map VHDL 'U' (0,1) -> SV 'X' (1,1) via v | (v ^ v)
               const uint32_t vw = r->verts.items[v].width;
               const int32_t xv = emit_binary(&fc, CORE_OP_XOR, v, v, vw, false);
               v = emit_binary(&fc, CORE_OP_OR, v, xv, vw, false);
            }
            v = emit_resize(&fc, v, cnet->width, cnet->is_signed);
            r->nets.items[cnid].driver_v = v;
         }
      }
      else if (pk == V_PORT_OUTPUT) {
         int32_t v = emit_net_rd(&fc, cnid);
         if (pnet->is_two_state && r->verts.items[v].is_two_state == 0)
            v = emit_coerce_2s(&fc, v);
         v = emit_resize(&fc, v, pnet->width, cnet->is_signed);
         r->nets.items[parent_nid].driver_v = v;
      }
   }

   // 3. Collapse internal SV child port maps & wire cutouts / fused VHDL children
   collapse_port_maps(&fc, rb, true);

   hset_t *shell_set = hset_new(32);
   wire_cutout_children(&fc, rb, rb, shell_set);
   hset_free(shell_set);

   for (unsigned i = 0; i < fc.port_assigns.count; i++) {
      const port_assign_t *pa = &(fc.port_assigns.items[i]);
      const int32_t raw_cnid = env_lookup_net(pa->child_env, pa->formal);
      if (raw_cnid < 0)
         continue;
      const int32_t cnid = core_net_find(r, raw_cnid);
      const core_net_t *cnet = &(r->nets.items[cnid]);
      if (vlog_subkind(pa->formal) == V_PORT_INPUT) {
         int32_t rhs_v = lower_rhs_expr(&fc, pa->parent_env, NULL, pa->actual,
                                        cnet->width);
         rhs_v = emit_resize(&fc, rhs_v, cnet->width,
                             r->verts.items[rhs_v].is_signed != 0);
         r->nets.items[cnid].driver_v = rhs_v;
         if (r->verts.items[rhs_v].op == CORE_OP_CONST)
            r->nets.items[cnid].flags |= CORE_NET_CONST;
      }
      else if (vlog_subkind(pa->formal) == V_PORT_OUTPUT) {
         const int32_t rhs_v = emit_net_rd(&fc, cnid);
         record_cont_assign_lhs(&fc, pa->parent_env, pa->actual, rhs_v);
      }
   }

   // 4. Lower SV body, slice assembly, tri0/tri1 pulls, FF merge, and 2-state coercion
   lower_block_body(&fc, rb);
   assemble_slice_drivers(&fc);

   for (unsigned i = 0; i < r->nets.count; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0 || net->is_mem || !(net->flags & CORE_NET_SV_SIG)
          || net->decl == NULL || vlog_kind(net->decl) != V_NET_DECL)
         continue;
      const vlog_net_kind_t nk = vlog_subkind(net->decl);
      if (nk != V_NET_TRI0 && nk != V_NET_TRI1)
         continue;
      if (net->driver_v < 0) {
         if (!(net->flags & (CORE_NET_INPUT | CORE_NET_WRITABLE))) {
            net->driver_v = (nk == V_NET_TRI0)
               ? emit_const_fill(&fc, net->width, 0, 0)
               : emit_const_fill(&fc, net->width, UINT64_MAX, 0);
            net->flags |= CORE_NET_CONST;
         }
      }
      else {
         const core_op_t op = (nk == V_NET_TRI0) ? CORE_OP_TRI0 : CORE_OP_TRI1;
         net->driver_v = emit_unary(&fc, op, net->driver_v, net->width,
                                    net->is_signed);
      }
   }

   emit_multi_nba_pulse_ffs(&fc);
   merge_duplicate_ffs(&fc);
   split_mixed_state_comb_nets(&fc);

   for (unsigned i = 0; i < fc.explicit_sens_uncov.count; i++) {
      const explicit_sens_uncov_t u = fc.explicit_sens_uncov.items[i];
      const int32_t nid = core_net_find(r, u.net_id);
      const core_net_t *net = &(r->nets.items[nid]);
      bool is_mutable =
         (net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH)) != 0
         || (net->driver_v >= 0 && !(net->flags & CORE_NET_CONST));
      if (!is_mutable && net->is_mem) {
         for (unsigned m = 0; m < r->memwrs.count; m++) {
            if (core_net_find(r, r->memwrs.items[m].mem_id) == nid) {
               is_mutable = true;
               break;
            }
         }
      }
      if (is_mutable) {
         emit_opaque(&fc, 1, "incomplete explicit sensitivity", u.stmt, u.block);
         break;
      }
   }

   for (unsigned i = 0; i < r->nets.count; i++) {
      if (r->nets.items[i].alias_to < 0 && r->nets.items[i].is_two_state
          && (r->nets.items[i].flags & CORE_NET_SV_SIG)) {
         if (r->nets.items[i].driver_v >= 0) {
            const int32_t cv = emit_coerce_2s(&fc, r->nets.items[i].driver_v);
            r->nets.items[i].driver_v = cv;
         }
         if (r->nets.items[i].init_v >= 0) {
            const int32_t cv = emit_coerce_2s(&fc, r->nets.items[i].init_v);
            r->nets.items[i].init_v = cv;
         }
      }
   }
   for (unsigned i = prev_ffs; i < r->ffs.count; i++) {
      const int32_t qn = core_net_find(r, r->ffs.items[i].net_id);
      if (r->nets.items[qn].is_two_state) {
         const int32_t dv = emit_coerce_2s(&fc, r->ffs.items[i].d_v);
         r->ffs.items[i].d_v = dv;
         if (r->ffs.items[i].rst_val_v >= 0) {
            const int32_t rv = emit_coerce_2s(&fc, r->ffs.items[i].rst_val_v);
            r->ffs.items[i].rst_val_v = rv;
         }
      }
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const int32_t mn = core_net_find(r, r->memwrs.items[i].mem_id);
      if (r->nets.items[mn].is_two_state
          && (r->nets.items[mn].flags & CORE_NET_SV_SIG)) {
         const int32_t dv = emit_coerce_2s(&fc, r->memwrs.items[i].data_v);
         r->memwrs.items[i].data_v = dv;
      }
   }

   // 5. Register SV FF & memory state bindings for Mode-B <-> core switching
   svcore_append_sv_state_binds(r, prev_ffs, prev_mems, prev_latches);
   r->flags |= CORE_REG_MIXED_FUSED;

   const bool ok = (r->opaques.count == prev_opaques);
   if (ok && absorbed_blocks != NULL) {
      hset_insert(absorbed_blocks, b_comp_or_vlog);
      for (unsigned i = 0; i < idx.all_blocks.count; i++) {
         blk_node_t *bn = idx.all_blocks.items[i];
         if (bn->region_id == fuse_rid)
            hset_insert(absorbed_blocks, bn->block);
      }
   }

   for (unsigned i = 0; i < fc.envs.count; i++) {
      if (fc.envs.items[i]->net_map != NULL)
         hash_free(fc.envs.items[i]->net_map);
      if (fc.envs.items[i]->unpacked_map != NULL)
         hash_free(fc.envs.items[i]->unpacked_map);
      if (fc.envs.items[i]->const_map != NULL)
         hash_free(fc.envs.items[i]->const_map);
      free(fc.envs.items[i]);
   }
   ACLEAR(fc.envs);
   for (unsigned i = 0; i < fc.unpacked_arrs.count; i++)
      free(fc.unpacked_arrs.items[i]);
   ACLEAR(fc.unpacked_arrs);
   for (unsigned i = 0; i < fc.const_vals.count; i++) {
      free(fc.const_vals.items[i]->a_wide);
      free(fc.const_vals.items[i]->b_wide);
      free(fc.const_vals.items[i]);
   }
   ACLEAR(fc.const_vals);
   ACLEAR(fc.port_assigns);
   ACLEAR(fc.locals);
   ACLEAR(fc.comb_rbw_nets);
   ACLEAR(fc.comb_sens_slices);
   ACLEAR(fc.explicit_sens_uncov);
   ACLEAR(fc.multi_nba_pulses);
   if (fc.local_map != NULL)
      hash_free(fc.local_map);
   hash_free(fc.bn_to_env);
   ihash_free(fc.const1_map);
   ihash_free(fc.extract_map);
   ihash_free(fc.unary_map);

   g_fuse_depth--;
   free_build_index(&idx);
   return ok;
}

core_design_t *svcore_build_regions(tree_t top)
{
   assert(tree_kind(top) == T_ELAB);

   svcore_reset();

   const uint64_t t0 = get_timestamp_us();

   build_index_t idx = {
      .top       = top,
      .block_map = hash_new(256),
      .path_map  = shash_new(256),
   };

   // Phase 1: Build block tree index
   const unsigned ntops = tree_stmts(top);
   for (unsigned i = 0; i < ntops; i++) {
      tree_t s = tree_stmt(top, i);
      if (tree_kind(s) == T_BLOCK) {
         blk_node_t *root = index_build_walk(&idx, s, NULL);
         APUSH(idx.roots, root);
      }
   }

   core_design_t *design = NULL;
   blk_list_t region_roots = AINIT;

   // Pure VHDL designs have no Verilog blocks: skip Verilog core analysis
   const int sv_eng = opt_get_int(OPT_SV_ENGINE);
   const bool sv_on = (sv_eng == SV_ENGINE_CORE || sv_eng == SV_ENGINE_AUTO);
   if (idx.n_vlog_blocks == 0 || !sv_on) {
      if (vhdl_core_is_enabled(NULL)) {
         vhdl_core_build_regions(top, &design);
         if (design != NULL && design->regions.count > 0) {
            design->build_us = get_timestamp_us() - t0;
            current_design = design;
         }
         else if (design != NULL) {
            core_design_free(design);
            design = NULL;
         }
      }
      goto cleanup;
   }

   // Scan all V_HIER_REF reads and writes
   scan_all_hrefs(&idx);

   // Scan VHDL external names referencing Verilog signals (read & force/write)
   scan_vhdl_enames(&idx);

   // Scan svsim_plan external/tool visibility (--access, uvm_hdl_*, --wave).
   // Only include wave/$dumpvars observability when a waveform dump is active
   // (--wave), so dormant or conditional $dumpvars calls do not pin internal
   // nets when no dumper is running.
   scan_plan_observability(&idx, access_has_wave_specs());

   // Propagate local force/release targets across child port boundaries
   for (unsigned i = 0; i < idx.roots.count; i++)
      propagate_forced_ports(idx.roots.items[i]);

   g_top_idx = &idx;

   // Phase 2: Local eligibility check + bottom-up subtree eligibility
   for (unsigned i = 0; i < idx.all_blocks.count; i++)
      check_block_local_eligibility(&idx, idx.all_blocks.items[i]);

   for (unsigned i = 0; i < idx.roots.count; i++)
      compute_subtree_eligibility(&idx, idx.roots.items[i]);

   for (unsigned i = 0; i < idx.roots.count; i++)
      check_boundary_output_drivers(&idx, idx.roots.items[i]);

   // Select maximal eligible subtrees
   for (unsigned i = 0; i < idx.roots.count; i++)
      select_regions_walk(idx.roots.items[i], &region_roots);

   // Mark nets read via V_HIER_REF from outside their region as MATERIALISED
   for (unsigned i = 0; i < idx.hrefs.count; i++) {
      const href_rec_t *hr = &(idx.hrefs.items[i]);
      if (hr->is_write || hr->target_bn == NULL || hr->target_decl == NULL)
         continue;
      if (hr->target_bn->region_id >= 0
          && (hr->src_bn == NULL
              || hr->src_bn->region_id != hr->target_bn->region_id)) {
         if (hr->target_bn->mat_decls == NULL)
            hr->target_bn->mat_decls = hset_new(8);
         hset_insert(hr->target_bn->mat_decls, hr->target_decl);
         mat_decl_not_dump_only(hr->target_bn, hr->target_decl);
      }
   }

   // Absorb eligible single-clock LV-free DFA concurrent SVAs into svcore
   // and retire their kernel helpers before observer signal materialisation
   svcore_discover_fused_svas(&idx, &region_roots);

   // Mark nets read by coexisting read-only observer processes as MATERIALISED
   for (unsigned i = 0; i < idx.all_blocks.count; i++) {
      const blk_node_t *bn = idx.all_blocks.items[i];
      if (bn->region_id < 0 || bn->obs_refs.count == 0)
         continue;
      for (unsigned j = 0; j < bn->obs_refs.count; j++) {
         const obs_ref_t ref = bn->obs_refs.items[j];
         if (ref.owner != NULL && ref.owner->region_id >= 0
             && ref.decl != NULL) {
            if (ref.owner->mat_decls == NULL)
               ref.owner->mat_decls = hset_new(8);
            hset_insert(ref.owner->mat_decls, ref.decl);
            mat_decl_not_dump_only(ref.owner, ref.decl);
         }
      }
   }

   // Mark externally observed (VHDL external names, --access, uvm_hdl_*) as MATERIALISED
   for (unsigned i = 0; i < idx.ext_rd_refs.count; i++) {
      const obs_ref_t ref = idx.ext_rd_refs.items[i];
      if (ref.owner != NULL && ref.owner->region_id >= 0 && ref.decl != NULL) {
         if (ref.owner->mat_decls == NULL)
            ref.owner->mat_decls = hset_new(8);
         hset_insert(ref.owner->mat_decls, ref.decl);
         mat_decl_not_dump_only(ref.owner, ref.decl);
      }
   }

   // Nets which only a waveform dump reads
   for (unsigned i = 0; i < idx.dump_refs.count; i++) {
      const obs_ref_t ref = idx.dump_refs.items[i];
      if (ref.owner != NULL && ref.owner->region_id >= 0 && ref.decl != NULL) {
         if (ref.owner->mat_decls == NULL)
            ref.owner->mat_decls = hset_new(8);
         hset_insert(ref.owner->mat_decls, ref.decl);
      }
   }

   // Mark nets written by ejected statement-level cut points as writable + mat
   for (unsigned i = 0; i < idx.all_blocks.count; i++) {
      const blk_node_t *bn = idx.all_blocks.items[i];
      if (bn->region_id < 0 || bn->obs_wr_refs.count == 0)
         continue;
      for (unsigned j = 0; j < bn->obs_wr_refs.count; j++) {
         const obs_ref_t ref = bn->obs_wr_refs.items[j];
         if (ref.owner != NULL && ref.owner->region_id >= 0
             && ref.decl != NULL) {
            blk_add_wr_decl(ref.owner, ref.decl);
            if (ref.owner->mat_decls == NULL)
               ref.owner->mat_decls = hset_new(8);
            hset_insert(ref.owner->mat_decls, ref.decl);
            mat_decl_not_dump_only(ref.owner, ref.decl);
         }
      }
   }

   // Every writable cut-point decl must also be MATERIALISED
   for (unsigned i = 0; i < idx.all_blocks.count; i++) {
      blk_node_t *bn = idx.all_blocks.items[i];
      if (bn->region_id < 0 || bn->wr_decls == NULL || bn->body == NULL)
         continue;
      const unsigned ndecls = vlog_decls(bn->body);
      for (unsigned j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(bn->body, j);
         if (hset_contains(bn->wr_decls, d)) {
            if (bn->mat_decls == NULL)
               bn->mat_decls = hset_new(8);
            hset_insert(bn->mat_decls, d);
            mat_decl_not_dump_only(bn, d);
         }
      }
   }

   // Phase 3: Flatten each region into a word-level 4-state DFG
   const bool is_auto = (opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_AUTO);
   const bool dump_detail = core_dump_enabled();
   hset_t *absorbed_blocks = hset_new(64);
   design = xcalloc(sizeof(core_design_t));
   design->top = top;

   for (unsigned i = 0; i < region_roots.count; i++) {
      blk_node_t *rb = region_roots.items[i];
      if (is_auto && !rb->subtree_has_seq) {
         if (dump_detail)
            printf("SVCORE-AUTO: skip %s (no sequential state)\n",
                   istr(rb->hier_name));
         continue;
      }
      core_region_t *r = flatten_region(&idx, rb, rb->region_id,
                                        absorbed_blocks);
      if (is_auto && !(r->flags & CORE_REG_MIXED_FUSED)) {
         const char *why = NULL;
         if (!core_auto_pre_opt_ok(r, &why)) {
            if (dump_detail)
               printf("SVCORE-AUTO: reject %s (%s: ff=%u latch=%u nets=%u "
                      "in=%u out=%u mat=%u cut=%u)\n",
                      istr(r->root_name), why, r->ffs.count, r->latches.count,
                      r->nets.count, r->inputs.count, r->outputs.count,
                      r->n_materialised, r->cutouts.count);
            core_region_free(r);
            continue;
         }
      }
      r->id = (int32_t)design->regions.count;
      APUSH(design->regions, r);
   }

   if (vhdl_core_is_enabled(NULL))
      vhdl_core_build_regions_ex(top, &design, absorbed_blocks);
   hset_free(absorbed_blocks);

   if (is_auto && design->regions.count == 0) {
      core_design_free(design);
      design = NULL;
      goto cleanup;
   }

   design->build_us = get_timestamp_us() - t0;
   current_design = design;

   if (dump_detail || opt_get_int(OPT_ELAB_STATS) || opt_get_int(OPT_RT_STATS)
       || opt_get_int(OPT_VERBOSE))
      print_core_report(design, &idx, dump_detail);

 cleanup:
   g_top_idx = NULL;
   // Free index structures
   ACLEAR(region_roots);
   free_build_index(&idx);

   return design;
}
