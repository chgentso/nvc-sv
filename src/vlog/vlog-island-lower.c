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
#include "array.h"
#include "thread.h"
#include "hash.h"
#include "ident.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "rt/island.h"
#include "vlog/vlog-island-lower.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <string.h>

typedef struct {
   mir_unit_t          *inst_mu;
   const vlog_island_t *isl;
   hash_t              *sig_map;   // vlog_node_t decl -> island_sig_t *
   hset_t              *local_vars;
   hset_t              *indexed_refs;
   hset_t              *pattern_keys;
   hset_t              *allowed_timings;
   hset_t              *checked_funcs;
   A(vlog_node_t)       active_funcs;
   bool                 allow_nbassign;
   bool                 allow_report;
   bool                 allow_dly_nba;   // island_proc_t dly_writes
   vlog_node_t          dly_skip;        // Delay of such an assignment
   unsigned             skip_depth;
   bool                 in_func;
   bool                 ok;
} m2_check_t;

static void m2_check_subtree(vlog_node_t root, m2_check_t *mc);

static bool m2_func_is_pure(m2_check_t *mc, vlog_node_t fn)
{
   if (hset_contains(mc->checked_funcs, fn))
      return true;
   for (unsigned i = 0; i < mc->active_funcs.count; i++) {
      if (mc->active_funcs.items[i] == fn)
         return false;
   }

   APUSH(mc->active_funcs, fn);

   bool saved_ok = mc->ok;
   bool saved_in_func = mc->in_func;
   bool saved_nba = mc->allow_nbassign;
   bool saved_rep = mc->allow_report;
   unsigned saved_skip = mc->skip_depth;
   hset_t *saved_locals = mc->local_vars;
   mc->local_vars = hset_new(16);
   const int nd = vlog_decls(fn);
   for (int i = 0; i < nd; i++)
      hset_insert(mc->local_vars, vlog_decl(fn, i));

   mc->in_func = true;
   mc->allow_nbassign = false;
   mc->allow_report = false;
   mc->skip_depth = 0;
   mc->ok = true;

   const int nstmts = vlog_stmts(fn);
   for (int i = 0; i < nstmts && mc->ok; i++)
      m2_check_subtree(vlog_stmt(fn, i), mc);

   const bool pure = mc->ok;
   hset_free(mc->local_vars);
   mc->local_vars = saved_locals;
   mc->in_func = saved_in_func;
   mc->allow_nbassign = saved_nba;
   mc->allow_report = saved_rep;
   mc->skip_depth = saved_skip;
   mc->ok = saved_ok;
   APOP(mc->active_funcs);

   if (pure)
      hset_insert(mc->checked_funcs, fn);
   return pure;
}

// Declarations whose kernel signals the instance lowering has put off
// until svsim decided which of them it needs (vlog_island_set_pending)
static __thread hset_t *m2_pending_decls = NULL;

void vlog_island_set_pending(hset_t *decls)
{
   m2_pending_decls = decls;
}

static bool m2_var_is_signal(mir_unit_t *inst_mu, mir_value_t var, int hops)
{
   if (mir_is_null(var))
      return false;
   if (hops > 0)
      var = mir_build_var_upref(inst_mu, hops, var.id);
   return mir_points_to(inst_mu, var, MIR_TYPE_SIGNAL);
}

static bool m2_decl_in_island_ex(mir_unit_t *inst_mu, hash_t *sig_map,
                                 vlog_node_t decl, bool allow_upref)
{
   const island_sig_t *isig = hash_get(sig_map, decl);
   if (isig == NULL || isig->width == 0 || isig->nelems == 0)
      return false;

   if (isig->gen_path != NULL)
      return true;   // Generate-local signal attached when child block runs
   else if (m2_pending_decls != NULL && hset_contains(m2_pending_decls, decl))
      return true;   // Signal made later if needed

   int hops = 0;
   mir_value_t var = mir_search_object(inst_mu, decl, &hops);
   if (mir_is_null(var) || (hops != 0 && !allow_upref))
      return false;

   if (!m2_var_is_signal(inst_mu, var, hops))
      return false;

   return true;
}

static bool m2_decl_in_island(mir_unit_t *inst_mu, hash_t *sig_map,
                              vlog_node_t decl)
{
   return m2_decl_in_island_ex(inst_mu, sig_map, decl, false);
}

static void m2_check_ref_decl(m2_check_t *mc, vlog_node_t ref_node,
                              bool is_indexed)
{
   if (!vlog_has_ref(ref_node)) {
      mc->ok = false;
      return;
   }

   vlog_node_t decl = vlog_ref(ref_node);
   if (vlog_kind(decl) == V_PORT_DECL)
      decl = vlog_ref(decl);

   switch (vlog_kind(decl)) {
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_ENUM_NAME:
   case V_GENVAR_DECL:
   case V_LOCAL_DECL:
   case V_TF_PORT_DECL:
      return;

   case V_VAR_DECL:
   case V_NET_DECL:
      {
         if (mc->local_vars != NULL && hset_contains(mc->local_vars, decl))
            return;
         else if (vlog_kind(decl) == V_VAR_DECL
                  && vlog_lower_is_const_var(decl))
            return;   // Read as its constant initial value
         // Static package/class vars have ident2 set -> allow as global const/var
         if (vlog_kind(decl) == V_VAR_DECL && vlog_has_ident2(decl))
            return;
         if (!m2_decl_in_island(mc->inst_mu, mc->sig_map, decl)) {
            mc->ok = false;
            return;
         }
         const island_sig_t *isig = hash_get(mc->sig_map, decl);
         if (isig->nelems > 1 && !is_indexed)
            mc->ok = false;
      }
      return;

   case V_FUNC_DECL:
      // The implicit variable holding the result of the function being
      // checked
      if (!mc->in_func || mc->active_funcs.count == 0
          || mc->active_funcs.items[mc->active_funcs.count - 1] != decl)
         mc->ok = false;
      return;

   default:
      mc->ok = false;
      return;
   }
}

static void m2_check_pre_cb(vlog_node_t v, void *arg)
{
   m2_check_t *mc = arg;
   if (!mc->ok)
      return;

   const vlog_kind_t k = vlog_kind(v);
   if (mc->skip_depth > 0) {
      mc->skip_depth++;
      return;
   }
   if (mc->allow_report && k == V_SYS_TCALL) {
      mc->skip_depth = 1;
      return;
   }
   if (v == mc->dly_skip) {
      // The constant delay of a non-blocking assignment the runtime makes
      // later (delayed_nba_target)
      mc->skip_depth = 1;
      return;
   }

   switch (k) {
   case V_NBASSIGN:
      if (mc->allow_dly_nba && vlog_has_delay(v))
         mc->dly_skip = vlog_delay(v);
      break;

   case V_SEQ_BLOCK:
   case V_FOR_INIT:
      {
         const int nd = vlog_decls(v);
         for (int i = 0; i < nd; i++)
            hset_insert(mc->local_vars, vlog_decl(v, i));
      }
      break;

   case V_BIT_SELECT:
      {
         vlog_node_t val = vlog_value(v);
         if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
            vlog_node_t decl = vlog_ref(val);
            if (vlog_kind(decl) == V_PORT_DECL)
               decl = vlog_ref(decl);
            const island_sig_t *isig = hash_get(mc->sig_map, decl);
            if (isig != NULL && isig->nelems > 1) {
               const int nunpacked = vlog_ranges(decl);
               if (nunpacked > 0 && vlog_params(v) >= nunpacked)
                  hset_insert(mc->indexed_refs, val);
            }
            else
               hset_insert(mc->indexed_refs, val);
         }
      }
      break;

   case V_PART_SELECT:
   case V_MEMBER_REF:
      {
         vlog_node_t val = vlog_value(v);
         if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
            vlog_node_t decl = vlog_ref(val);
            if (vlog_kind(decl) == V_PORT_DECL)
               decl = vlog_ref(decl);
            const island_sig_t *isig = hash_get(mc->sig_map, decl);
            if (isig == NULL || isig->nelems == 1)
               hset_insert(mc->indexed_refs, val);
         }
      }
      break;

   case V_PATTERN_EXPR:
      if (vlog_has_type(v)) {
         vlog_node_t bt = vlog_get_type(vlog_type(v));
         if (bt != NULL && (vlog_kind(bt) == V_STRUCT_DECL
                            || vlog_kind(bt) == V_UNION_DECL)) {
            const int np = vlog_params(v);
            for (int i = 0; i < np; i++) {
               vlog_node_t item = vlog_param(v, i);
               if (vlog_kind(item) == V_PATTERN_ITEM && vlog_has_left(item)
                   && vlog_kind(vlog_left(item)) == V_REF)
                  hset_insert(mc->pattern_keys, vlog_left(item));
            }
         }
      }
      break;

   case V_PATTERN_ITEM:
      if (vlog_has_left(v) && vlog_kind(vlog_left(v)) == V_REF) {
         vlog_node_t key = vlog_left(v);
         if (vlog_subkind(v) == 3 || !vlog_has_ref(key))
            hset_insert(mc->pattern_keys, key);
      }
      break;

   default:
      break;
   }
}

static void m2_check_post_cb(vlog_node_t v, void *arg)
{
   m2_check_t *mc = arg;
   if (!mc->ok)
      return;

   if (mc->skip_depth > 0) {
      mc->skip_depth--;
      return;
   }

   const vlog_kind_t k = vlog_kind(v);
   switch (k) {
   case V_HIER_REF:
   case V_FORCE:
   case V_RELEASE:
   case V_DISABLE:
   case V_FORK:
   case V_WAIT:
   case V_DELAY_CONTROL:
   case V_USER_TCALL:
   case V_COVER:
      mc->ok = false;
      return;

   case V_SYS_TCALL:
      if (!mc->allow_report)
         mc->ok = false;
      return;

   case V_ASSERT:
   case V_ASSUME:
      if (!mc->allow_report || vlog_subkind(v) != V_ASSERT_SIMPLE
          || vlog_kind(vlog_value(v)) == V_PROP_SPEC)
         mc->ok = false;
      return;

   case V_NBASSIGN:
      if (!mc->allow_nbassign || mc->in_func
          || (vlog_has_delay(v) && !mc->allow_dly_nba))
         mc->ok = false;
      return;

   case V_REF:
      if (hset_contains(mc->pattern_keys, v))
         return;
      m2_check_ref_decl(mc, v, hset_contains(mc->indexed_refs, v));
      return;

   case V_USER_FCALL:
      if (!vlog_has_ref(v) || !m2_func_is_pure(mc, vlog_ref(v)))
         mc->ok = false;
      return;

   case V_ASSIGN:
      if (vlog_has_delay(v) || vlog_params(v) > 0)
         mc->ok = false;
      return;

   case V_TIMING:
      if (vlog_stmts(v) > 0 && !hset_contains(mc->allowed_timings, v))
         mc->ok = false;
      return;

   default:
      return;
   }
}

static void m2_check_subtree(vlog_node_t root, m2_check_t *mc)
{
   if (root == NULL || !mc->ok)
      return;

   vlog_visit_prepost(root, m2_check_pre_cb, m2_check_post_cb, mc);
}

static void m2_check_init_stmt(vlog_node_t stmt, m2_check_t *mc);

static bool m2_proc_eligible(const vlog_island_t *isl,
                             const island_proc_t *ip, hash_t *sig_map,
                             mir_unit_t *inst_mu)
{
   if (ip->kind != IPROC_ASSIGN && ip->kind != IPROC_COMB
       && ip->kind != IPROC_FF)
      return false;
   if (ip->self_loop || ip->no_fuse)
      return false;

   if (ip->kind == IPROC_FF) {
      if (ip->domain_id < 0 || (uint32_t)ip->domain_id >= isl->ndomains)
         return false;
      const island_domain_t *dom = &(isl->domains[ip->domain_id]);
      if (dom->clk_sig < 0 || (uint32_t)dom->clk_sig >= isl->nsigs)
         return false;
      if (!m2_decl_in_island(inst_mu, sig_map, isl->sigs[dom->clk_sig].decl))
         return false;
      if (dom->rst_sig >= 0) {
         if ((uint32_t)dom->rst_sig >= isl->nsigs)
            return false;
         if (!m2_decl_in_island(inst_mu, sig_map, isl->sigs[dom->rst_sig].decl))
            return false;
      }
   }

   for (uint32_t i = 0; i < ip->nreads; i++) {
      const uint32_t sidx = ip->reads[i];
      if (sidx >= isl->nsigs)
         return false;
      const island_sig_t *isig = &(isl->sigs[sidx]);
      if (isig->width == 0 || isig->nelems == 0)
         return false;
   }
   for (uint32_t i = 0; i < ip->nwrites; i++) {
      const uint32_t sidx = ip->writes[i];
      if (sidx >= isl->nsigs)
         return false;
      const island_sig_t *isig = &(isl->sigs[sidx]);
      if (isig->width == 0 || isig->nelems == 0)
         return false;
      if (isig->eject_reason == ISIG_EJ_MULTI_DRIVER
          || isig->eject_reason == ISIG_EJ_FORCE_TARGET
          || isig->eject_reason == ISIG_EJ_INOUT_PORT
          || isig->eject_reason == ISIG_EJ_NETTYPE
          || isig->eject_reason == ISIG_EJ_ALIAS
          || (isig->eject_reason == ISIG_EJ_FORCE_HELD
              && ip->kind != IPROC_FF))
         return false;
   }

   m2_check_t mc = {
      .inst_mu         = inst_mu,
      .isl             = isl,
      .sig_map         = sig_map,
      .local_vars      = hset_new(16),
      .indexed_refs    = hset_new(32),
      .pattern_keys    = hset_new(16),
      .allowed_timings = hset_new(4),
      .checked_funcs   = hset_new(8),
      .allow_nbassign  = (ip->kind == IPROC_FF
                          || (ip->kind == IPROC_COMB && ip->has_nba)),
      .allow_dly_nba   = (ip->kind == IPROC_FF && ip->ndly_writes > 0),
      .ok              = true,
   };

   if (((ip->kind == IPROC_COMB && vlog_subkind(ip->stmt) == V_ALWAYS_PLAIN)
        || ip->kind == IPROC_FF)
       && vlog_kind(ip->stmt) == V_ALWAYS && vlog_stmts(ip->stmt) > 0) {
      vlog_node_t top = vlog_stmt(ip->stmt, 0);
      vlog_node_t timing = top;
      if (vlog_stmts(ip->stmt) == 1 && vlog_kind(top) == V_SEQ_BLOCK
          && vlog_stmts(top) > 0)
         timing = vlog_stmt(top, 0);
      if (vlog_kind(timing) == V_TIMING)
         hset_insert(mc.allowed_timings, timing);
   }

   if (ip->delayed) {
      // The delay is constant (delayed_assign_ok)
      m2_check_subtree(vlog_target(ip->stmt), &mc);
      m2_check_subtree(vlog_value(ip->stmt), &mc);
   }
   else if (ip->init) {
      // Blocking assignments of constants (init_block_ok)
      m2_check_init_stmt(vlog_stmt(ip->stmt, 0), &mc);
   }
   else if (vlog_kind(ip->stmt) == V_GATE_INST) {
      // The terminals of a gate primitive (gate_flat_ok)
      m2_check_subtree(vlog_target(ip->stmt), &mc);
      const int nparams = vlog_params(ip->stmt);
      for (int i = 0; i < nparams; i++) {
         vlog_node_t p = vlog_param(ip->stmt, i);
         if (vlog_kind(p) != V_STRENGTH)
            m2_check_subtree(p, &mc);
      }
   }
   else if (vlog_kind(ip->stmt) == V_UDP_TABLE) {
      // The ports of a combinational table (check_udp_proc)
      for (uint32_t i = 0; i < ip->nreads && mc.ok; i++)
         mc.ok = m2_decl_in_island(inst_mu, sig_map,
                                   isl->sigs[ip->reads[i]].decl);
      for (uint32_t i = 0; i < ip->nwrites && mc.ok; i++)
         mc.ok = m2_decl_in_island(inst_mu, sig_map,
                                   isl->sigs[ip->writes[i]].decl);
   }
   else if (vlog_kind(ip->stmt) == V_NET_DECL) {
      mc.ok = m2_decl_in_island(inst_mu, sig_map, ip->stmt);
      if (mc.ok)
         m2_check_subtree(vlog_value(ip->stmt), &mc);
   }
   else
      m2_check_subtree(ip->stmt, &mc);
   const bool ok = mc.ok;
   hset_free(mc.local_vars);
   hset_free(mc.indexed_refs);
   hset_free(mc.pattern_keys);
   hset_free(mc.allowed_timings);
   hset_free(mc.checked_funcs);
   ACLEAR(mc.active_funcs);
   return ok;
}

static void m2_check_init_stmt(vlog_node_t stmt, m2_check_t *mc)
{
   switch (vlog_kind(stmt)) {
   case V_EMPTY:
      break;
   case V_SEQ_BLOCK:
      for (int i = 0; i < vlog_stmts(stmt); i++)
         m2_check_init_stmt(vlog_stmt(stmt, i), mc);
      break;
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         if (vlog_has_value(c)) {
            bool ct = false;
            if (!vlog_eval_const_truth(vlog_value(c), &ct)) {
               mc->ok = false;
               return;
            }
            if (!ct)
               continue;
         }
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            m2_check_init_stmt(vlog_stmt(c, j), mc);
         return;
      }
      break;
   case V_FOR_LOOP:
      {
         vlog_node_t init = vlog_left(stmt);
         vlog_node_t lvar = NULL;
         if (vlog_kind(init) == V_FOR_INIT && vlog_stmts(init) == 1) {
            vlog_node_t is0 = vlog_stmt(init, 0);
            if (vlog_kind(is0) == V_BASSIGN
                && vlog_kind(vlog_target(is0)) == V_REF
                && vlog_has_ref(vlog_target(is0)))
               lvar = vlog_ref(vlog_target(is0));
         }
         if (lvar == NULL) {
            mc->ok = false;
            return;
         }
         hset_t *saved_locals = mc->local_vars;
         hset_t *inner = hset_new(16);
         const void *k;
         hash_iter_t it = HASH_BEGIN;
         while (hset_iter(saved_locals, &it, &k))
            hset_insert(inner, k);
         hset_insert(inner, lvar);
         mc->local_vars = inner;
         m2_check_subtree(vlog_left(stmt), mc);
         m2_check_subtree(vlog_value(stmt), mc);
         m2_check_subtree(vlog_right(stmt), mc);
         for (int i = 0; i < vlog_stmts(stmt) && mc->ok; i++)
            m2_check_init_stmt(vlog_stmt(stmt, i), mc);
         mc->local_vars = saved_locals;
         hset_free(inner);
      }
      break;
   case V_BASSIGN:
      m2_check_subtree(vlog_target(stmt), mc);
      m2_check_subtree(vlog_value(stmt), mc);
      break;
   default:
      mc->ok = false;
      break;
   }
}

bool vlog_island_proc_lowerable(const vlog_island_t *isl,
                                const island_proc_t *ip, hash_t *sig_map,
                                mir_unit_t *inst_mu)
{
   return m2_proc_eligible(isl, ip, sig_map, inst_mu);
}

static bool m2_stmt_uncond_report(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_SYS_TCALL:
      return true;
   case V_ALWAYS:
   case V_TIMING:
   case V_SEQ_BLOCK:
      {
         const int ns = vlog_stmts(v);
         for (int i = 0; i < ns; i++) {
            if (m2_stmt_uncond_report(vlog_stmt(v, i)))
               return true;
         }
      }
      return false;
   default:
      return false;
   }
}

bool vlog_island_report_lowerable(const vlog_island_t *isl,
                                  const island_proc_t *ip, hash_t *sig_map,
                                  mir_unit_t *inst_mu)
{
   if (ip->kind != IPROC_REPORT || ip->report_comb || ip->nwrites != 0)
      return false;

   vlog_node_t reg = ip->orig_stmt != NULL ? ip->orig_stmt : ip->stmt;
   if (reg == NULL || !vlog_has_ident(reg) || !vlog_always_is_static_wait(reg))
      return false;

   // An unconditional report (e.g. always @(posedge clk) $display(...))
   // hits on every edge; owning it in an engine cannot skip any wakeup.
   if (!ip->report_dead && m2_stmt_uncond_report(ip->stmt))
      return false;

   if (ip->domain_id < 0 || (uint32_t)ip->domain_id >= isl->ndomains)
      return false;
   const island_domain_t *dom = &(isl->domains[ip->domain_id]);
   if (dom->clk_sig < 0 || (uint32_t)dom->clk_sig >= isl->nsigs)
      return false;
   if (!m2_decl_in_island(inst_mu, sig_map, isl->sigs[dom->clk_sig].decl))
      return false;
   if (dom->rst_sig >= 0) {
      if ((uint32_t)dom->rst_sig >= isl->nsigs)
         return false;
      if (!m2_decl_in_island(inst_mu, sig_map, isl->sigs[dom->rst_sig].decl))
         return false;
   }

   for (uint32_t i = 0; i < ip->nreads; i++) {
      const uint32_t sidx = ip->reads[i];
      if (sidx >= isl->nsigs)
         return false;
      const island_sig_t *isig = &(isl->sigs[sidx]);
      if (isig->width == 0 || isig->nelems == 0)
         return false;
   }

   m2_check_t mc = {
      .inst_mu         = inst_mu,
      .isl             = isl,
      .sig_map         = sig_map,
      .local_vars      = hset_new(16),
      .indexed_refs    = hset_new(32),
      .pattern_keys    = hset_new(16),
      .allowed_timings = hset_new(4),
      .checked_funcs   = hset_new(8),
      .allow_nbassign  = false,
      .allow_report    = true,
      .ok              = true,
   };

   if (vlog_kind(ip->stmt) == V_ALWAYS && vlog_stmts(ip->stmt) > 0) {
      vlog_node_t top = vlog_stmt(ip->stmt, 0);
      vlog_node_t timing = top;
      if (vlog_stmts(ip->stmt) == 1 && vlog_kind(top) == V_SEQ_BLOCK
          && vlog_stmts(top) > 0)
         timing = vlog_stmt(top, 0);
      if (vlog_kind(timing) == V_TIMING)
         hset_insert(mc.allowed_timings, timing);
   }

   m2_check_subtree(ip->stmt, &mc);
   const bool ok = mc.ok;
   hset_free(mc.local_vars);
   hset_free(mc.indexed_refs);
   hset_free(mc.pattern_keys);
   hset_free(mc.allowed_timings);
   hset_free(mc.checked_funcs);
   ACLEAR(mc.active_funcs);
   return ok;
}

static bool vlog_island_comb_report_lowerable(const vlog_island_t *isl,
                                              const island_proc_t *ip,
                                              hash_t *sig_map,
                                              mir_unit_t *inst_mu)
{
   if (ip->kind != IPROC_REPORT || !ip->report_comb || ip->nwrites != 0)
      return false;

   vlog_node_t reg = ip->orig_stmt != NULL ? ip->orig_stmt : ip->stmt;
   if (reg == NULL || !vlog_has_ident(reg) || vlog_kind(reg) != V_ALWAYS)
      return false;

   const vlog_always_kind_t ak = vlog_subkind(reg);
   const bool is_comb = (ak == V_ALWAYS_COMB_DONE);
   if (is_comb) {
      if (vlog_stmts(reg) != 1)
         return false;
      vlog_node_t blk = vlog_stmt(reg, 0);
      if (vlog_kind(blk) != V_SEQ_BLOCK || vlog_has_ident(blk)
          || vlog_decls(blk) != 0 || vlog_stmts(blk) != 2)
         return false;
      vlog_node_t timing = vlog_stmt(blk, 1);
      if (vlog_kind(timing) != V_TIMING || vlog_stmts(timing) != 0)
         return false;
   }
   else if (!vlog_always_is_static_wait(reg))
      return false;

   if (ip->report_dead)
      return true;

   if (ip->no_fuse || (ip->arm_off == 0 && ip->guard_off == 0))
      return false;

   // An unconditional combinational report hits on every evaluation; owning
   // it cannot skip any wakeup.
   if (m2_stmt_uncond_report(ip->stmt))
      return false;

   for (uint32_t i = 0; i < ip->nreads; i++) {
      const uint32_t sidx = ip->reads[i];
      if (sidx >= isl->nsigs)
         return false;
      const island_sig_t *isig = &(isl->sigs[sidx]);
      if (isig->width == 0 || isig->nelems == 0
          || !m2_decl_in_island(inst_mu, sig_map, isig->decl))
         return false;
   }
   for (uint32_t k = 0; k < ip->n_arm; k++) {
      if (ip->arm_sig[k] >= isl->nsigs
          || !m2_decl_in_island(inst_mu, sig_map, isl->sigs[ip->arm_sig[k]].decl))
         return false;
   }
   for (uint32_t k = 0; k < ip->n_guard; k++) {
      if (ip->guard_sig[k] >= isl->nsigs
          || !m2_decl_in_island(inst_mu, sig_map, isl->sigs[ip->guard_sig[k]].decl))
         return false;
   }

   m2_check_t mc = {
      .inst_mu         = inst_mu,
      .isl             = isl,
      .sig_map         = sig_map,
      .local_vars      = hset_new(16),
      .indexed_refs    = hset_new(32),
      .pattern_keys    = hset_new(16),
      .allowed_timings = hset_new(4),
      .checked_funcs   = hset_new(8),
      .allow_nbassign  = false,
      .allow_report    = true,
      .ok              = true,
   };

   if (vlog_kind(ip->stmt) == V_ALWAYS && vlog_stmts(ip->stmt) > 0) {
      vlog_node_t top = vlog_stmt(ip->stmt, 0);
      if (is_comb && vlog_kind(top) == V_SEQ_BLOCK && vlog_stmts(top) == 2) {
         vlog_node_t timing = vlog_stmt(top, 1);
         if (vlog_kind(timing) == V_TIMING && vlog_stmts(timing) == 0)
            hset_insert(mc.allowed_timings, timing);
      }
      else {
         vlog_node_t timing = top;
         if (vlog_stmts(ip->stmt) == 1 && vlog_kind(top) == V_SEQ_BLOCK
             && vlog_stmts(top) > 0)
            timing = vlog_stmt(top, 0);
         if (vlog_kind(timing) == V_TIMING)
            hset_insert(mc.allowed_timings, timing);
      }
   }

   m2_check_subtree(ip->stmt, &mc);
   const bool ok = mc.ok;
   hset_free(mc.local_vars);
   hset_free(mc.indexed_refs);
   hset_free(mc.pattern_keys);
   hset_free(mc.allowed_timings);
   hset_free(mc.checked_funcs);
   ACLEAR(mc.active_funcs);
   return ok;
}

static void m2_compute_boundaries(vlog_island_m2_t *m2)
{
   const vlog_island_t *isl = m2->isl;
   const uint32_t nsigs = isl->nsigs;

   bool *read_fused LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));
   bool *write_fused LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));
   bool *read_comb LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));
   bool *write_comb LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));
   bool *read_other LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));
   bool *write_other LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));
   bool *net_init_fused LOCAL = xcalloc_array(MAX(1u, nsigs), sizeof(bool));

   for (uint32_t p = 0; p < isl->nprocs; p++) {
      const island_proc_t *ip = &(isl->procs[p]);
      if (m2->fused_proc[p]) {
         const bool is_comb = (ip->kind == IPROC_ASSIGN
                               || ip->kind == IPROC_COMB);
         for (uint32_t j = 0; j < ip->nreads; j++) {
            read_fused[ip->reads[j]] = true;
            if (is_comb)
               read_comb[ip->reads[j]] = true;
         }
         for (uint32_t j = 0; j < ip->nwrites; j++) {
            write_fused[ip->writes[j]] = true;
            if (is_comb)
               write_comb[ip->writes[j]] = true;
            if (ip->kind == IPROC_ASSIGN && vlog_kind(ip->stmt) == V_NET_DECL)
               net_init_fused[ip->writes[j]] = true;
         }
         if (ip->kind == IPROC_FF && ip->domain_id >= 0
             && (uint32_t)ip->domain_id < isl->ndomains) {
            const island_domain_t *dom = &(isl->domains[ip->domain_id]);
            // Ensure internally driven clk/rst are synced out to edge watches
            if (dom->clk_sig >= 0 && (uint32_t)dom->clk_sig < nsigs)
               read_other[dom->clk_sig] = true;
            if (dom->rst_sig >= 0 && (uint32_t)dom->rst_sig < nsigs)
               read_other[dom->rst_sig] = true;
         }
      }
      else if (m2->report_proc != NULL && m2->report_proc[p]) {
         if (!ip->report_dead) {
            for (uint32_t j = 0; j < ip->nreads; j++) {
               read_fused[ip->reads[j]] = true;
               if (ip->report_comb)
                  read_comb[ip->reads[j]] = true;
            }
            if (ip->domain_id >= 0 && (uint32_t)ip->domain_id < isl->ndomains) {
               const island_domain_t *dom = &(isl->domains[ip->domain_id]);
               if (dom->clk_sig >= 0 && (uint32_t)dom->clk_sig < nsigs)
                  read_other[dom->clk_sig] = true;
               if (dom->rst_sig >= 0 && (uint32_t)dom->rst_sig < nsigs)
                  read_other[dom->rst_sig] = true;
            }
         }
      }
      else {
         for (uint32_t j = 0; j < ip->nreads; j++)
            read_other[ip->reads[j]] = true;
         for (uint32_t j = 0; j < ip->nwrites; j++)
            write_other[ip->writes[j]] = true;
         if (ip->domain_id >= 0 && (uint32_t)ip->domain_id < isl->ndomains) {
            const island_domain_t *dom = &(isl->domains[ip->domain_id]);
            if (dom->clk_sig >= 0 && (uint32_t)dom->clk_sig < nsigs)
               read_other[dom->clk_sig] = true;
            if (dom->rst_sig >= 0 && (uint32_t)dom->rst_sig < nsigs)
               read_other[dom->rst_sig] = true;
         }
      }
   }

   if (m2->ccones != NULL) {
      for (uint32_t c = 0; c < isl->nccones; c++) {
         if (!m2->ccones[c].live)
            continue;
         const island_ccone_t *cc = &(isl->ccones[c]);
         for (uint32_t r = 0; r < cc->nread_decls; r++) {
            if (cc->read_sigs[r] >= 0 && (uint32_t)cc->read_sigs[r] < nsigs)
               read_fused[cc->read_sigs[r]] = true;
         }
         for (uint32_t r = 0; r < cc->ndisable_decls; r++) {
            if (cc->disable_sigs[r] >= 0
                && (uint32_t)cc->disable_sigs[r] < nsigs)
               read_fused[cc->disable_sigs[r]] = true;
         }
         if (cc->clk_sig >= 0 && (uint32_t)cc->clk_sig < nsigs)
            read_other[cc->clk_sig] = true;
      }
   }

   for (uint32_t i = 0; i < nsigs; i++) {
      const island_sig_t *s = &(isl->sigs[i]);
      const bool in_port = s->port != NULL
         && (vlog_subkind(s->port) == V_PORT_INPUT
             || vlog_subkind(s->port) == V_PORT_INOUT
             || vlog_subkind(s->port) == V_PORT_REF);
      const bool out_port = s->port != NULL
         && (vlog_subkind(s->port) == V_PORT_OUTPUT
             || vlog_subkind(s->port) == V_PORT_INOUT
             || vlog_subkind(s->port) == V_PORT_REF);
      const bool ext_w = write_other[i] || in_port
         || s->kind == ISIG_BOUNDARY_IN || s->kind == ISIG_BOUNDARY_INOUT
         || s->kind == ISIG_CLOCK || s->kind == ISIG_RESET
         || (s->is_external && s->port == NULL
             && s->kind != ISIG_BOUNDARY_OUT)
         || (vlog_kind(s->decl) == V_NET_DECL && vlog_has_value(s->decl)
             && !net_init_fused[i]);
      const bool ext_r = read_other[i] || out_port
         || s->kind == ISIG_BOUNDARY_OUT || s->kind == ISIG_BOUNDARY_INOUT
         || (s->is_external && s->port == NULL
             && s->kind != ISIG_BOUNDARY_IN);

      m2->sig_in[i] = read_fused[i] && (ext_w || !write_fused[i]);
      m2->sig_out[i] = write_fused[i] && ext_r;
      m2->sig_comb_w[i] = write_comb[i];
      m2->sig_comb_r[i] = read_comb[i];
      m2->sig_ext_w[i] = ext_w;
   }

   // Without islands an always_comb or always_latch block first runs at time
   // zero, whereas continuous assignments are settled before the start of
   // simulation.  Mark the signals written by such a block and those
   // computed from them by continuous assignments: the island must not
   // publish their values before time zero.  An explicit always @(...) or
   // always @* block does not run at time zero unless an input has an event,
   // so continuous assignments reading its variables still settle before time
   // zero.
   const bool two_state_t0 = opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS
      && vlog_two_state_time0();
   memset(m2->sig_proc_w, 0, MAX(1u, nsigs) * sizeof(bool));
   memset(m2->sig_late, 0, MAX(1u, nsigs) * sizeof(bool));
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      const island_proc_t *ip = &(isl->procs[p]);
      if (!m2->fused_proc[p] || ip->kind != IPROC_COMB)
         continue;
      const vlog_always_kind_t ak = vlog_subkind(ip->stmt);
      const bool late = ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE
         || ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE
         || (two_state_t0 && vlog_always_time0_2state(ip->stmt));
      for (uint32_t j = 0; j < ip->nwrites; j++) {
         m2->sig_proc_w[ip->writes[j]] = true;
         if (late)
            m2->sig_late[ip->writes[j]] = true;
      }
   }

   for (bool changed = true; changed; ) {
      changed = false;
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *ip = &(isl->procs[p]);
         if (!m2->fused_proc[p] || ip->kind != IPROC_ASSIGN)
            continue;
         bool late = false;
         for (uint32_t j = 0; j < ip->nreads && !late; j++)
            late = m2->sig_late[ip->reads[j]];
         if (!late)
            continue;
         for (uint32_t j = 0; j < ip->nwrites; j++) {
            if (!m2->sig_late[ip->writes[j]])
               m2->sig_late[ip->writes[j]] = changed = true;
         }
      }
   }
}

typedef struct _gen_local_attach {
   uint32_t                  island_idx;
   uint32_t                  sig_idx;
   struct _gen_local_attach *next;
} gen_local_attach_t;

typedef struct _island_shared_cache {
   mir_context_t                *mc;
   shash_t                      *canon_map;
   hash_t                       *gen_parent_map;   // gen_qual -> parent_qual
   hash_t                       *mod_fused_gen;    // root_qual -> hset_t * (stmt idents)
   hash_t                       *mod_gen_locals;   // root_qual -> shash_t * ("path:name" -> gen_local_attach_t *)
   hash_t                       *mod_engine_procs; // root_qual -> hash_t * (ident_t -> (void *)(uintptr_t)proc_id)
   A(hset_t *)                   owned_hsets;
   A(hash_t *)                   owned_hashes;
   A(shash_t *)                  owned_shashes;
   A(gen_local_attach_t *)       owned_attaches;
   uint32_t                      next_id;
   struct _island_shared_cache  *next;
} island_shared_cache_t;

static island_shared_cache_t *shared_caches = NULL;
static nvc_lock_t shared_lock = 0;

static void island_shared_cache_free(void *arg)
{
   SCOPED_LOCK(shared_lock);

   island_shared_cache_t *c = arg;
   for (island_shared_cache_t **pp = &shared_caches; *pp != NULL;
        pp = &((*pp)->next)) {
      if (*pp == c) {
         *pp = c->next;
         break;
      }
   }
   shash_free(c->canon_map);
   hash_free(c->gen_parent_map);
   hash_free(c->mod_fused_gen);
   hash_free(c->mod_gen_locals);
   hash_free(c->mod_engine_procs);
   for (unsigned i = 0; i < c->owned_hsets.count; i++)
      hset_free(c->owned_hsets.items[i]);
   for (unsigned i = 0; i < c->owned_hashes.count; i++)
      hash_free(c->owned_hashes.items[i]);
   for (unsigned i = 0; i < c->owned_shashes.count; i++)
      shash_free(c->owned_shashes.items[i]);
   for (unsigned i = 0; i < c->owned_attaches.count; i++)
      free(c->owned_attaches.items[i]);
   ACLEAR(c->owned_hsets);
   ACLEAR(c->owned_hashes);
   ACLEAR(c->owned_shashes);
   ACLEAR(c->owned_attaches);
   free(c);
}

static island_shared_cache_t *island_get_shared_cache(mir_context_t *mc)
{
   assert_lock_held(&shared_lock);

   for (island_shared_cache_t *c = shared_caches; c != NULL; c = c->next) {
      if (c->mc == mc)
         return c;
   }

   island_shared_cache_t *c = xcalloc(sizeof(island_shared_cache_t));
   c->mc = mc;
   c->canon_map = shash_new(64);
   c->gen_parent_map = hash_new(64);
   c->mod_fused_gen = hash_new(64);
   c->mod_gen_locals = hash_new(32);
   c->mod_engine_procs = hash_new(32);
   c->next = shared_caches;
   shared_caches = c;
   mir_context_on_free(mc, island_shared_cache_free, c);
   return c;
}

static ident_t island_find_gen_root(island_shared_cache_t *cache, ident_t qual,
                                    int *hops_out)
{
   assert_lock_held(&shared_lock);

   ident_t cur = qual;
   int hops = 0;
   while (cur != NULL) {
      ident_t parent = hash_get(cache->gen_parent_map, cur);
      if (parent == NULL)
         break;
      cur = parent;
      hops++;
      if (hops > 64)
         break;
   }
   if (hops_out != NULL)
      *hops_out = hops;
   return cur;
}

void vlog_island_register_gen_scope(mir_context_t *mc, ident_t qual,
                                    ident_t parent)
{
   if (mc == NULL || qual == NULL || parent == NULL)
      return;
   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);
   hash_put(cache->gen_parent_map, qual, parent);
}

bool vlog_island_gen_stmt_fused(mir_context_t *mc, ident_t qual,
                                vlog_node_t stmt)
{
   if (mc == NULL || qual == NULL || stmt == NULL || !vlog_has_ident(stmt))
      return false;
   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);
   ident_t root = island_find_gen_root(cache, qual, NULL);
   if (root == NULL)
      return false;
   hset_t *set = hash_get(cache->mod_fused_gen, root);
   return set != NULL && hset_contains(set, vlog_ident(stmt));
}

void vlog_island_add_gen_fused(mir_context_t *mc, ident_t qual,
                               vlog_node_t orig)
{
   if (orig == NULL || !vlog_has_ident(orig))
      return;
   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);
   hset_t *fgen = hash_get(cache->mod_fused_gen, qual);
   if (fgen == NULL) {
      fgen = hset_new(32);
      APUSH(cache->owned_hsets, fgen);
      hash_put(cache->mod_fused_gen, qual, fgen);
   }
   hset_insert(fgen, vlog_ident(orig));
}

ident_t vlog_island_gen_root(mir_context_t *mc, ident_t qual, int *hops)
{
   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);
   return island_find_gen_root(cache, qual, hops);
}

void vlog_island_register_engine_proc(mir_context_t *mc, ident_t qual,
                                      vlog_node_t stmt, uint32_t proc_id)
{
   if (mc == NULL || qual == NULL || stmt == NULL || !vlog_has_ident(stmt)
       || proc_id == 0)
      return;

   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);
   hash_t *map = hash_get(cache->mod_engine_procs, qual);
   if (map == NULL) {
      map = hash_new(16);
      APUSH(cache->owned_hashes, map);
      hash_put(cache->mod_engine_procs, qual, map);
   }
   hash_put(map, vlog_ident(stmt), (void *)(uintptr_t)proc_id);
}

uint32_t vlog_island_engine_proc_id(mir_context_t *mc, ident_t qual,
                                    vlog_node_t stmt, int *hops_out)
{
   if (mc == NULL || qual == NULL || stmt == NULL || !vlog_has_ident(stmt))
      return 0;

   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);

   // Check this scope directly first (e.g. generate bodies with their own
   // C-cone-only island), before walking up gen_parent_map to the module root.
   hash_t *local_map = hash_get(cache->mod_engine_procs, qual);
   if (local_map != NULL) {
      uintptr_t val = (uintptr_t)hash_get(local_map, vlog_ident(stmt));
      if (val != 0) {
         if (hops_out != NULL)
            *hops_out = 0;
         return (uint32_t)val;
      }
   }

   int hops = 0;
   ident_t root = island_find_gen_root(cache, qual, &hops);
   if (root == NULL || root == qual)
      return 0;

   hash_t *map = hash_get(cache->mod_engine_procs, root);
   if (map == NULL)
      return 0;

   uintptr_t val = (uintptr_t)hash_get(map, vlog_ident(stmt));
   if (val != 0 && hops_out != NULL)
      *hops_out = hops;
   return (uint32_t)val;
}

void vlog_island_export_persist_state(mir_context_t *mc,
                                      vlog_persist_state_t *out)
{
   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = NULL;
   for (island_shared_cache_t *c = shared_caches; c != NULL; c = c->next) {
      if (c->mc == mc) {
         cache = c;
         break;
      }
   }
   if (cache == NULL)
      return;

   if (cache->mod_engine_procs != NULL) {
      unsigned total = 0;
      const void *rkey;
      void *rmap;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(cache->mod_engine_procs, &it, &rkey, &rmap); )
         total += hash_members((hash_t *)rmap);

      if (total > 0) {
         out->engine_procs =
            xmalloc_array(total, sizeof(vlog_persist_engine_proc_t));
         unsigned pos = 0;
         for (hash_iter_t it = HASH_BEGIN;
              hash_iter(cache->mod_engine_procs, &it, &rkey, &rmap); ) {
            const void *skey;
            void *sval;
            for (hash_iter_t sit = HASH_BEGIN;
                 hash_iter((hash_t *)rmap, &sit, &skey, &sval); ) {
               out->engine_procs[pos++] = (vlog_persist_engine_proc_t){
                  .root    = (ident_t)rkey,
                  .stmt    = (ident_t)skey,
                  .proc_id = (uint32_t)(uintptr_t)sval,
               };
            }
         }
         assert(pos == total);
         out->nengine_procs = total;
      }
   }

   if (cache->gen_parent_map != NULL) {
      const unsigned n = hash_members(cache->gen_parent_map);
      if (n > 0) {
         out->gen_parents = xmalloc_array(n, sizeof(vlog_persist_gen_parent_t));
         unsigned pos = 0;
         const void *key;
         void *val;
         for (hash_iter_t it = HASH_BEGIN;
              hash_iter(cache->gen_parent_map, &it, &key, &val); ) {
            out->gen_parents[pos++] = (vlog_persist_gen_parent_t){
               .qual   = (ident_t)key,
               .parent = (ident_t)val,
            };
         }
         assert(pos == n);
         out->ngen_parents = n;
      }
   }
}

void vlog_island_import_persist_state(mir_context_t *mc,
                                      const vlog_persist_state_t *st)
{
   if (mc == NULL || st == NULL
       || (st->nengine_procs == 0 && st->ngen_parents == 0))
      return;

   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);

   for (unsigned i = 0; i < st->ngen_parents; i++)
      hash_put(cache->gen_parent_map, st->gen_parents[i].qual,
               st->gen_parents[i].parent);

   for (unsigned i = 0; i < st->nengine_procs; i++) {
      const vlog_persist_engine_proc_t *ep = &(st->engine_procs[i]);
      hash_t *map = hash_get(cache->mod_engine_procs, ep->root);
      if (map == NULL) {
         map = hash_new(16);
         APUSH(cache->owned_hashes, map);
         hash_put(cache->mod_engine_procs, ep->root, map);
      }
      hash_put(map, ep->stmt, (void *)(uintptr_t)ep->proc_id);
   }
}

static uint64_t island_gen_key_hash_from_path(ident_t gen_path,
                                              ident_t orig_name)
{
   const char *gp = istr(gen_path);
   if (gp[0] == '%')
      gp++;
   LOCAL_TEXT_BUF tb = tb_new();
   for (const char *p = gp; *p != '\0'; p++)
      tb_append(tb, *p == '%' ? '.' : *p);
   tb_append(tb, '.');
   tb_cat(tb, istr(orig_name));

   uint64_t h = UINT64_C(14695981039346656037);
   for (const unsigned char *p = (const unsigned char *)tb_get(tb); *p; p++) {
      h ^= (uint64_t)(*p);
      h *= UINT64_C(1099511628211);
   }
   return h ?: 1u;
}

void vlog_island_emit_gen_local_attaches(mir_context_t *mc, mir_unit_t *mu,
                                         vlog_node_t body, ident_t qual,
                                         ident_t parent)
{
   if (mc == NULL || mu == NULL || body == NULL || qual == NULL
       || parent == NULL)
      return;

   SCOPED_LOCK(shared_lock);

   island_shared_cache_t *cache = island_get_shared_cache(mc);
   int hops_to_root = 0;
   ident_t root = island_find_gen_root(cache, qual, &hops_to_root);
   if (root == NULL || hops_to_root <= 0)
      return;

   shash_t *lmap = hash_get(cache->mod_gen_locals, root);
   if (lmap == NULL)
      return;

   const char *qstr = istr(qual);
   const char *pct = strchr(qstr, '%');
   if (pct == NULL)
      return;

   mir_shape_t *root_shape = mir_get_shape(mc, root);
   if (root_shape == NULL)
      return;

   const bool is_shared = !!(vlog_flags(body) & VLOG_F_GEN_SHARED);
   mir_type_t t_offset = mir_offset_type(mu);
   ident_t attach_fn = ident_new("__sv_island_attach_sig");

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      const vlog_kind_t dk = vlog_kind(d);
      if (dk != V_VAR_DECL && dk != V_NET_DECL)
         continue;

      const gen_local_attach_t *att = NULL;
      if (!is_shared) {
         LOCAL_TEXT_BUF key_tb = tb_new();
         tb_printf(key_tb, "%s:%s", pct, istr(vlog_ident(d)));
         att = shash_get(lmap, tb_get(key_tb));
      }

      const gen_local_attach_t *wild = NULL;
      if (att == NULL) {
         LOCAL_TEXT_BUF wkey = tb_new();
         tb_printf(wkey, "*:%s", istr(vlog_ident(d)));
         wild = shash_get(lmap, tb_get(wkey));
      }

      if (att == NULL && wild == NULL)
         continue;

      int dhops = 0;
      mir_value_t dvar = mir_search_object(mu, d, &dhops);
      if (mir_is_null(dvar) || dhops != 0
          || !mir_points_to(mu, dvar, MIR_TYPE_SIGNAL))
         continue;

      mir_value_t sig_val = mir_build_load(mu, dvar);
      if (att != NULL) {
         ident_t hname = ident_sprintf("$island_h%u", att->island_idx);
         const int hslot = mir_find_slot(root_shape, hname);
         if (hslot < 0)
            continue;
         mir_value_t hptr = mir_build_var_upref(mu, hops_to_root, hslot);
         mir_value_t handle = mir_build_load(mu, hptr);
         mir_value_t a_args[] = {
            handle,
            mir_const(mu, t_offset, att->sig_idx),
            sig_val,
         };
         mir_value_t res = mir_build_fcall(mu, attach_fn, t_offset,
                                           MIR_NULL_STAMP, a_args,
                                           ARRAY_LEN(a_args));
         mir_build_consume(mu, res);
      }
      else {
         for (const gen_local_attach_t *w = wild; w != NULL; w = w->next) {
            ident_t hname = ident_sprintf("$island_h%u", w->island_idx);
            const int hslot = mir_find_slot(root_shape, hname);
            if (hslot < 0)
               continue;
            mir_value_t hptr = mir_build_var_upref(mu, hops_to_root, hslot);
            mir_value_t handle = mir_build_load(mu, hptr);
            mir_value_t a_args[] = {
               handle,
               mir_const(mu, t_offset, (int64_t)(uint32_t)UINT32_MAX),
               sig_val,
            };
            mir_value_t res = mir_build_fcall(mu, attach_fn, t_offset,
                                              MIR_NULL_STAMP, a_args,
                                              ARRAY_LEN(a_args));
            mir_build_consume(mu, res);
         }
      }
   }
}

typedef struct {
   vlog_node_t          body;
   ident_t              qual;
   const vlog_island_t *isl;
   bool                 pure;
} m2_pure_check_t;

static bool m2_sig_in_island(const vlog_island_t *isl, vlog_node_t d)
{
   if (isl == NULL)
      return false;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      if (isl->sigs[i].decl == d)
         return true;
   }
   return false;
}

static void m2_pure_state_cb(vlog_node_t v, void *arg)
{
   m2_pure_check_t *pc = arg;
   if (!pc->pure)
      return;

   switch (vlog_kind(v)) {
   case V_USER_FCALL:
      if (!vlog_has_ref(v)) {
         pc->pure = false;
         return;
      }
      {
         vlog_node_t fn = vlog_ref(v);
         if (!vlog_has_ident2(fn)
             || ident_starts_with(vlog_ident2(fn), pc->qual))
            pc->pure = false;
      }
      return;

   case V_SEQ_BLOCK:
      {
         const int nd = vlog_decls(v);
         for (int i = 0; i < nd; i++) {
            vlog_node_t d = vlog_decl(v, i);
            if (vlog_kind(d) == V_VAR_DECL && (vlog_flags(d) & VLOG_F_STATIC))
               pc->pure = false;
         }
      }
      return;

   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         if (vlog_kind(d) == V_GENVAR_DECL
             && (vlog_flags(pc->body) & VLOG_F_GEN_SHARED))
            pc->pure = false;
         else if (vlog_kind(d) == V_LOCALPARAM
                  && (vlog_flags(d) & VLOG_F_RUNTIME_PARAM))
            pc->pure = false;
         else if (vlog_kind(d) == V_VAR_DECL
                  && (vlog_flags(pc->body) & VLOG_F_PARAM_SHARED)
                  && vlog_lower_is_const_var(d))
            pc->pure = false;
         else if ((vlog_kind(d) == V_PARAM_DECL
                   || vlog_kind(d) == V_LOCALPARAM)
                  && vlog_ranges(d) > 0)
            pc->pure = false;
         else if (vlog_kind(d) == V_VAR_DECL && (vlog_flags(d) & VLOG_F_STATIC)
                  && !vlog_has_ident2(d) && !m2_sig_in_island(pc->isl, d))
            pc->pure = false;
      }
      return;

   default:
      return;
   }
}

static bool m2_serialize_type(text_buf_t *tb, vlog_node_t dt, int depth)
{
   if (dt == NULL) {
      tb_cat(tb, "null");
      return true;
   }
   if (depth > 16)
      return false;

   switch (vlog_kind(dt)) {
   case V_DATA_TYPE:
      tb_printf(tb, "dt(%d,%u,%u,", vlog_subkind(dt),
                (unsigned)(vlog_flags(dt) & VLOG_F_SIGNED), vlog_size(dt));
      {
         const int nr = vlog_ranges(dt);
         tb_printf(tb, "%d", nr);
         for (int i = 0; i < nr; i++) {
            vlog_node_t r = vlog_range(dt, i);
            int64_t lval = 0, rval = 0;
            if (!vlog_get_const(vlog_left(r), &lval)
                || !vlog_get_const(vlog_right(r), &rval))
               return false;
            tb_printf(tb, "[%" PRIi64 ":%" PRIi64 "]", lval, rval);
         }
      }
      tb_cat(tb, ",");
      if (vlog_has_type(dt) && !m2_serialize_type(tb, vlog_type(dt), depth + 1))
         return false;
      tb_cat(tb, ")");
      return true;

   case V_TYPE_DECL:
   case V_ENUM_DECL:
      {
         const loc_t *loc = vlog_loc(dt);
         tb_printf(tb, "td(%s,%u:%u:%u,",
                   vlog_has_ident(dt) ? istr(vlog_ident(dt)) : "",
                   loc->file_ref, loc->first_line, loc->first_column);
         if (vlog_has_type(dt)
             && !m2_serialize_type(tb, vlog_type(dt), depth + 1))
            return false;
         tb_cat(tb, ")");
      }
      return true;

   case V_STRUCT_DECL:
   case V_UNION_DECL:
      {
         const loc_t *loc = vlog_loc(dt);
         tb_printf(tb, "sd(%d,%u,%u,%u:%u:%u)", vlog_kind(dt),
                   (unsigned)(vlog_flags(dt) & VLOG_F_PACKED),
                   vlog_size(dt), loc->file_ref, loc->first_line,
                   loc->first_column);
      }
      return true;

   default:
      return false;
   }
}

static bool m2_append_module_spec(text_buf_t *tb, vlog_node_t body,
                                  const vlog_island_m2_t *m2)
{
   if (vlog_flags(body) & (VLOG_F_GEN_BODY | VLOG_F_GEN_SHARED
                           | VLOG_F_PARAM_SHARED | VLOG_F_INTERFACE))
      return false;

   const vlog_island_t *isl = m2->isl;
   ident_t unit_base = ident_runtil(vlog_ident(body), '#');
   tb_printf(tb, "%s|%s|sb=%u|ns=%u|np=%u",
             istr(unit_base),
             vlog_has_ident2(body) ? istr(vlog_ident2(body)) : "",
             isl->state_bytes, isl->nsigs, isl->nprocs);

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      const vlog_kind_t dk = vlog_kind(d);
      if (dk == V_IFACE_PORT)
         return false;
      if (dk == V_PARAM_DECL || dk == V_LOCALPARAM) {
         if (vlog_ranges(d) > 0)
            return false;
         tb_printf(tb, "|P:%s:", istr(vlog_ident(d)));
         if (vlog_has_type(d) && !m2_serialize_type(tb, vlog_type(d), 0))
            return false;
         if (vlog_has_value(d)) {
            vlog_node_t val = vlog_value(d);
            const vlog_kind_t vk = vlog_kind(val);
            if (vk == V_NUMBER || vk == V_STRING) {
               number_t num = vlog_number(val);
               tb_printf(tb, "=%u:%d:", number_width(num),
                         number_signed(num) ? 1 : 0);
               number_print(num, tb);
            }
            else {
               int64_t cval = 0;
               if (!vlog_get_const(val, &cval))
                  return false;
               tb_printf(tb, "=%" PRIi64, cval);
            }
         }
      }
      else if (dk == V_TYPE_DECL && (vlog_flags(d) & VLOG_F_TYPEPARAM)) {
         tb_printf(tb, "|T:%s:", istr(vlog_ident(d)));
         if (vlog_has_type(d) && !m2_serialize_type(tb, vlog_type(d), 0))
            return false;
      }
   }

   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const island_sig_t *s = &(isl->sigs[i]);
      tb_printf(tb, "|S%u:%s:%s:%u:%u:%d:%u:%u", i,
                s->gen_path != NULL ? istr(s->gen_path) : "", istr(s->name),
                s->width, s->nelems, s->two_state ? 1 : 0, s->a_off, s->b_off);
   }

   tb_cat(tb, "|F:");
   for (uint32_t p = 0; p < isl->nprocs; p++)
      tb_append(tb, m2->fused_proc[p] ? '1' : '0');

   if (m2->report_proc != NULL) {
      bool any_rep = false;
      for (uint32_t p = 0; p < isl->nprocs && !any_rep; p++)
         any_rep = m2->report_proc[p];
      if (any_rep) {
         tb_cat(tb, "|R:");
         for (uint32_t p = 0; p < isl->nprocs; p++)
            tb_append(tb, m2->report_proc[p]
                      ? (isl->procs[p].report_dead ? 'D' : '1') : '0');
      }
   }

   if (m2->ccones != NULL && m2->n_ccone_live > 0) {
      tb_cat(tb, "|CC:");
      for (uint32_t c = 0; c < isl->nccones; c++) {
         if (!m2->ccones[c].live)
            tb_append(tb, '0');
         else
            tb_append(tb, m2->ccones[c].disable_in_engine ? 'E' : 'K');
      }
   }

   return true;
}

static bool m2_ccone_pure_state(vlog_node_t body, ident_t qual,
                                const vlog_island_t *isl,
                                const island_ccone_t *cc)
{
   m2_pure_check_t pc = { .body = body, .qual = qual, .isl = isl, .pure = true };
   for (uint32_t i = 0; i < cc->nleaves && pc.pure; i++)
      vlog_visit(cc->leaves[i], m2_pure_state_cb, &pc);
   if (pc.pure && cc->has_disable && cc->disable_expr != NULL)
      vlog_visit(cc->disable_expr, m2_pure_state_cb, &pc);
   for (uint32_t i = 0; i < cc->nhists && pc.pure; i++) {
      vlog_visit(cc->hists[i].arg, m2_pure_state_cb, &pc);
      if (pc.pure && cc->hists[i].gate != NULL)
         vlog_visit(cc->hists[i].gate, m2_pure_state_cb, &pc);
   }
   return pc.pure;
}

static bool m2_ccone_eligible(const vlog_island_t *isl,
                              const island_ccone_t *cc, hash_t *sig_map,
                              mir_unit_t *inst_mu, bool allow_upref,
                              bool *dis_in_eng_out, int32_t *dis_sig_out)
{
   *dis_in_eng_out = false;
   *dis_sig_out = -1;

   if (cc->proc_id == 0 || cc->stmt == NULL)
      return false;
   vlog_node_t reg = cc->orig_stmt != NULL ? cc->orig_stmt : cc->stmt;
   if (!vlog_has_ident(reg))
      return false;

   if (cc->clk_sig < 0 || (uint32_t)cc->clk_sig >= isl->nsigs)
      return false;
   if (isl->sigs[cc->clk_sig].gen_path != NULL
       || !m2_decl_in_island_ex(inst_mu, sig_map, isl->sigs[cc->clk_sig].decl,
                                allow_upref))
      return false;

   for (uint32_t r = 0; r < cc->nread_decls; r++) {
      const int32_t sidx = cc->read_sigs[r];
      if (sidx < 0 || (uint32_t)sidx >= isl->nsigs)
         return false;
      const island_sig_t *isig = &(isl->sigs[sidx]);
      if (isig->width == 0 || isig->nelems == 0
          || !m2_decl_in_island_ex(inst_mu, sig_map, isig->decl, allow_upref))
         return false;
   }

   for (uint32_t h = 0; h < cc->nhists; h++) {
      if (cc->hists[h].width == 0 || cc->hists[h].depth < 1
          || cc->hists[h].depth > 64)
         return false;
   }

   if (cc->has_disable) {
      for (uint32_t r = 0; r < cc->ndisable_decls; r++) {
         const int32_t sidx = cc->disable_sigs[r];
         if (sidx < 0 || (uint32_t)sidx >= isl->nsigs)
            return false;
         const island_sig_t *isig = &(isl->sigs[sidx]);
         if (isig->width == 0 || isig->nelems == 0
             || !m2_decl_in_island_ex(inst_mu, sig_map, isig->decl, allow_upref))
            return false;
      }

      bool dis_eng = false;
      int32_t dis_sig = -1;
      if (cc->disable_in_engine) {
         dis_eng = true;
         if (cc->ndisable_decls == 1) {
            const int32_t ds = cc->disable_sigs[0];
            if (isl->sigs[ds].width == 1 && isl->sigs[ds].nelems == 1)
               dis_sig = ds;
         }
      }

      if (!dis_eng && cc->disable_flag_decl != NULL) {
         int hops = 0;
         mir_value_t var = mir_search_object(inst_mu, cc->disable_flag_decl,
                                             &hops);
         if (mir_is_null(var) || (hops != 0 && !allow_upref)
             || !m2_var_is_signal(inst_mu, var, hops))
            return false;
      }

      *dis_in_eng_out = dis_eng;
      *dis_sig_out = dis_sig;
   }

   return true;
}

static bool m2_procs_are_pure_state(vlog_node_t body, ident_t qual,
                                    const vlog_island_t *isl,
                                    const bool *fused_proc,
                                    const uint32_t *procs, uint32_t nprocs)
{
   m2_pure_check_t pc = { .body = body, .qual = qual, .isl = isl, .pure = true };
   for (uint32_t i = 0; i < nprocs && pc.pure; i++) {
      const uint32_t pidx = procs[i];
      if (!fused_proc[pidx])
         continue;
      vlog_visit(isl->procs[pidx].stmt, m2_pure_state_cb, &pc);
   }
   return pc.pure;
}

static ident_t m2_register_shared_sym(mir_context_t *mc, ident_t unit_base,
                                      const char *kind_tag, const char *key,
                                      bool *should_emit)
{
   SCOPED_LOCK(shared_lock);
   island_shared_cache_t *cache = island_get_shared_cache(mc);
   ident_t sym = shash_get(cache->canon_map, key);
   if (sym != NULL) {
      *should_emit = false;
      return sym;
   }

   sym = ident_sprintf("%s.$island_shared_%s_%u", istr(unit_base), kind_tag,
                       cache->next_id++);
   shash_put(cache->canon_map, key, sym);
   *should_emit = true;
   return sym;
}

static bool m2_scc_is_fusable(const vlog_island_t *isl, const bool *fused_proc,
                              uint32_t start, uint32_t end)
{
   const uint32_t k = end - start;
   if (k < 2 || k > NVC_ISLAND_MAX_SCC)
      return false;

   for (uint32_t i = start; i < end; i++) {
      if (!fused_proc[isl->topo_order[i]])
         return false;
   }

   bool *seen LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
   uint32_t snap_elems = 0;
   for (uint32_t u = 0; u < k; u++) {
      const island_proc_t *pu = &(isl->procs[isl->topo_order[start + u]]);
      for (uint32_t wi = 0; wi < pu->nwrites; wi++) {
         const uint32_t sidx = pu->writes[wi];
         if (sidx >= isl->nsigs || seen[sidx])
            continue;
         bool is_back = false;
         for (uint32_t v = 0; v <= u && !is_back; v++) {
            const island_proc_t *pv = &(isl->procs[isl->topo_order[start + v]]);
            for (uint32_t ri = 0; ri < pv->nreads; ri++) {
               if (pv->reads[ri] == sidx) {
                  is_back = true;
                  break;
               }
            }
         }
         if (is_back) {
            seen[sidx] = true;
            const island_sig_t *s = &(isl->sigs[sidx]);
            if (s->width == 0 || s->nelems == 0)
               return false;
            snap_elems += s->nelems;
            if (snap_elems > NVC_ISLAND_MAX_SCC_SNAP_ELEMS)
               return false;
         }
      }
   }

   return true;
}

// Speculative two-state variants (NVC_ISLAND_SPEC): a deopt in the middle
// of a call of a "$a" or "$ah" function is undone and the call made again
// with the four-state function, so the island functions may only change
// state the runtime can restore: the island state, and not a static
// variable of a process or function, which the call may read before it
// writes it.  A blocking assignment of a flip-flop process to an island
// signal writes the current state, which the runtime does not restore.

typedef struct {
   hash_t *sig_map;
   hset_t *funcs;
   bool    in_ff;
   bool    ok;
} m2_spec_check_t;

static void m2_spec_check_cb(vlog_node_t v, void *arg);

static void m2_spec_check_decls(vlog_node_t v, m2_spec_check_t *sc)
{
   const int nd = vlog_decls(v);
   for (int i = 0; i < nd; i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) == V_VAR_DECL && (vlog_flags(d) & VLOG_F_STATIC))
         sc->ok = false;
   }
}

static vlog_node_t m2_spec_target_decl(vlog_node_t target)
{
   for (;;) {
      switch (vlog_kind(target)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
      case V_MEMBER_REF:
         target = vlog_value(target);
         continue;
      case V_REF:
         if (!vlog_has_ref(target))
            return NULL;
         {
            vlog_node_t d = vlog_ref(target);
            if (vlog_kind(d) == V_PORT_DECL)
               d = vlog_ref(d);
            return d;
         }
      default:
         return NULL;
      }
   }
}

static void m2_spec_check_cb(vlog_node_t v, void *arg)
{
   m2_spec_check_t *sc = arg;
   if (!sc->ok)
      return;

   switch (vlog_kind(v)) {
   case V_SEQ_BLOCK:
   case V_FOR_INIT:
      m2_spec_check_decls(v, sc);
      break;

   case V_BASSIGN:
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
      if (sc->in_ff) {
         vlog_node_t target = vlog_target(v);
         if (vlog_kind(target) == V_CONCAT)
            sc->ok = false;   // Conservative
         else {
            vlog_node_t d = m2_spec_target_decl(target);
            if (d == NULL || hash_get(sc->sig_map, d) != NULL)
               sc->ok = false;
         }
      }
      break;

   case V_USER_FCALL:
   case V_USER_TCALL:
      if (!vlog_has_ref(v))
         sc->ok = false;
      else {
         vlog_node_t fn = vlog_ref(v);
         if (hset_contains(sc->funcs, fn))
            break;
         hset_insert(sc->funcs, fn);
         m2_spec_check_decls(fn, sc);
         const bool saved_ff = sc->in_ff;
         sc->in_ff = false;
         const int ns = vlog_stmts(fn);
         for (int i = 0; i < ns && sc->ok; i++)
            vlog_visit(vlog_stmt(fn, i), m2_spec_check_cb, sc);
         sc->in_ff = saved_ff;
      }
      break;

   default:
      break;
   }
}

static bool m2_spec_eligible(const vlog_island_m2_t *m2, hash_t *sig_map)
{
   const vlog_island_t *isl = m2->isl;
   m2_spec_check_t sc = {
      .sig_map = sig_map,
      .funcs   = hset_new(8),
      .ok      = true,
   };
   for (uint32_t p = 0; p < isl->nprocs && sc.ok; p++) {
      if (m2->fused_proc[p]) {
         sc.in_ff = isl->procs[p].kind == IPROC_FF;
         vlog_visit(isl->procs[p].stmt, m2_spec_check_cb, &sc);
      }
      else if (m2->report_proc != NULL && m2->report_proc[p]
               && !isl->procs[p].report_dead) {
         sc.in_ff = true;
         vlog_visit(isl->procs[p].stmt, m2_spec_check_cb, &sc);
      }
   }
   hset_free(sc.funcs);
   return sc.ok;
}

#define M2_FB_MAX_DEPTH 64

typedef struct {
   const vlog_island_t *isl;
   hash_t              *sig_map;
   vlog_node_t          skip[M2_FB_MAX_DEPTH];   // Assignment target bases
   int                  depth;
   bool                *defined;   // Assigned whole before any read
   bool                *early;     // Read before it is assigned whole
} m2_fb_scan_t;

static vlog_node_t m2_fb_target_base(vlog_node_t target)
{
   while (vlog_kind(target) == V_BIT_SELECT
          || vlog_kind(target) == V_PART_SELECT
          || vlog_kind(target) == V_MEMBER_REF)
      target = vlog_value(target);
   return target;
}

static const island_sig_t *m2_fb_ref_sig(m2_fb_scan_t *fs, vlog_node_t v)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return NULL;
   vlog_node_t d = vlog_ref(v);
   if (vlog_kind(d) == V_PORT_DECL)
      d = vlog_ref(d);
   return hash_get(fs->sig_map, d);
}

static void m2_fb_pre_cb(vlog_node_t v, void *arg)
{
   m2_fb_scan_t *fs = arg;
   switch (vlog_kind(v)) {
   case V_BASSIGN:
   case V_NBASSIGN:
      // The variable assigned (or a part of) is not read
      if (fs->depth < M2_FB_MAX_DEPTH)
         fs->skip[fs->depth] = m2_fb_target_base(vlog_target(v));
      fs->depth++;
      break;
   case V_REF:
      {
         for (int i = 0; i < MIN(fs->depth, M2_FB_MAX_DEPTH); i++) {
            if (fs->skip[i] == v)
               return;
         }
         const island_sig_t *isig = m2_fb_ref_sig(fs, v);
         if (isig != NULL && !fs->defined[isig - fs->isl->sigs])
            fs->early[isig - fs->isl->sigs] = true;
      }
      break;
   default:
      break;
   }
}

static void m2_fb_post_cb(vlog_node_t v, void *arg)
{
   m2_fb_scan_t *fs = arg;
   if (vlog_kind(v) == V_BASSIGN || vlog_kind(v) == V_NBASSIGN)
      fs->depth--;
}

// Statements of a comb process in order: a blocking assignment of a whole
// island signal at the top level defines it for the statements after it
static void m2_fb_scan_stmt(vlog_node_t s, m2_fb_scan_t *fs)
{
   switch (vlog_kind(s)) {
   case V_ALWAYS:
   case V_TIMING:
   case V_SEQ_BLOCK:
      {
         if (vlog_kind(s) == V_TIMING && vlog_has_value(s))
            vlog_visit_prepost(vlog_value(s), m2_fb_pre_cb, m2_fb_post_cb, fs);
         const int ns = vlog_stmts(s);
         for (int i = 0; i < ns; i++)
            m2_fb_scan_stmt(vlog_stmt(s, i), fs);
      }
      return;

   default:
      {
         vlog_visit_prepost(s, m2_fb_pre_cb, m2_fb_post_cb, fs);
         if (vlog_kind(s) != V_BASSIGN)
            return;
         vlog_node_t target = vlog_target(s);
         const island_sig_t *isig = m2_fb_ref_sig(fs, target);
         if (isig != NULL && isig->nelems == 1)
            fs->defined[isig - fs->isl->sigs] = true;
      }
      return;
   }
}

// The signals a call of the comb function may read after writing them:
// those a fused comb process reads before it assigns their whole value
// (in the order of its statements) and also writes, and those written and
// read within a fused cycle.  The runtime keeps their values before a call
// of a speculative variant to undo it (RT_ISIG_SPEC_FB).  A continuous
// assignment in no cycle never reads the bits it writes (self_loop).
static void m2_spec_feedback(vlog_island_m2_t *m2, hash_t *sig_map)
{
   const vlog_island_t *isl = m2->isl;
   m2->sig_spec_fb = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
   bool *w LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
   bool *defined LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
   bool *early LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));

   for (uint32_t p = 0; p < isl->nprocs; p++) {
      const island_proc_t *ip = &(isl->procs[p]);
      if (!m2->fused_proc[p] || ip->kind != IPROC_COMB || ip->in_cycle)
         continue;
      memset(defined, 0, MAX(1u, isl->nsigs) * sizeof(bool));
      memset(early, 0, MAX(1u, isl->nsigs) * sizeof(bool));
      m2_fb_scan_t fs = {
         .isl = isl, .sig_map = sig_map, .defined = defined, .early = early,
      };
      m2_fb_scan_stmt(ip->stmt, &fs);
      memset(w, 0, MAX(1u, isl->nsigs) * sizeof(bool));
      for (uint32_t k = 0; k < ip->nwrites; k++)
         w[ip->writes[k]] = true;
      for (uint32_t k = 0; k < ip->nreads; k++) {
         if (early[ip->reads[k]] && w[ip->reads[k]])
            m2->sig_spec_fb[ip->reads[k]] = true;
      }
   }

   for (uint32_t c = 0; c < isl->ntopo; ) {
      uint32_t end = c + 1;
      const island_proc_t *ip = &(isl->procs[isl->topo_order[c]]);
      if (ip->in_cycle) {
         while (end < isl->ntopo
                && isl->procs[isl->topo_order[end]].scc_id == ip->scc_id)
            end++;
      }
      memset(w, 0, MAX(1u, isl->nsigs) * sizeof(bool));
      for (uint32_t j = c; j < end; j++) {
         const uint32_t pidx = isl->topo_order[j];
         if (!m2->fused_proc[pidx])
            continue;
         const island_proc_t *pj = &(isl->procs[pidx]);
         for (uint32_t k = 0; k < pj->nwrites; k++)
            w[pj->writes[k]] = true;
      }
      for (uint32_t j = c; j < end && ip->in_cycle; j++) {
         const uint32_t pidx = isl->topo_order[j];
         if (!m2->fused_proc[pidx])
            continue;
         const island_proc_t *pj = &(isl->procs[pidx]);
         for (uint32_t k = 0; k < pj->nreads; k++) {
            if (w[pj->reads[k]])
               m2->sig_spec_fb[pj->reads[k]] = true;
         }
      }
      c = end;
   }
}

static bool vlog_stmt_has_inst_list(vlog_node_t s)
{
   switch (vlog_kind(s)) {
   case V_INST_LIST:
      return true;
   case V_GEN_BLOCK:
   case V_FOR_GENERATE:
      for (int i = 0; i < vlog_stmts(s); i++) {
         if (vlog_stmt_has_inst_list(vlog_stmt(s, i)))
            return true;
      }
      return false;
   case V_IF_GENERATE:
      for (int c = 0; c < vlog_conds(s); c++) {
         vlog_node_t cond = vlog_cond(s, c);
         for (int i = 0; i < vlog_stmts(cond); i++) {
            if (vlog_stmt_has_inst_list(vlog_stmt(cond, i)))
               return true;
         }
      }
      return false;
   default:
      return false;
   }
}

// Under explicit --sv-engine=islands, a small leaf-cell body whose clock
// comes from outside (matching svsim-auto's leaf-cell limits: no child
// module instances, <= 24 statements, <= 256 declared bits, <= 4 flops)
// must not be turned into an island of its own: every clock edge would
// cross the island/kernel boundary per cell instance.
// Under auto/fast such cells run in svsim; under explicit islands they stay
// in the kernel so --sv-engine=islands is never slower than --rtl-islands=off.
static bool vlog_body_is_leaf_cell_ext_clk(vlog_node_t body,
                                           const vlog_island_plan_t *plan)
{
   if (opt_get_int(OPT_SV_ENGINE) != SV_ENGINE_ISLANDS)
      return false;
   if (vlog_flags(body) & (VLOG_F_GEN_BODY | VLOG_F_INTERFACE))
      return false;
   if (vlog_ports(body) == 0)
      return false;
   if (plan->nccones > 0 || plan->nccone_helpers > 0)
      return false;

   uint32_t body_stmts = 0;
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_stmt_has_inst_list(s))
         return false;
      const vlog_kind_t k = vlog_kind(s);
      if (k != V_SPECIFY && k != V_DEFPARAM)
         body_stmts++;
   }
   if (body_stmts > 24)
      return false;

   uint32_t total_ff = 0;
   uint64_t total_bits = 0;
   for (uint32_t ii = 0; ii < plan->nislands; ii++) {
      const vlog_island_t *isl = plan->islands[ii];
      if (isl->n_report > 0 || isl->nccones > 0)
         return false;
      total_ff += isl->n_ff;
      if (total_ff > 4)
         return false;

      for (uint32_t i = 0; i < isl->nsigs; i++) {
         const island_sig_t *s = &(isl->sigs[i]);
         if (s->nelems > 1)
            return false;
         if (s->port != NULL && s->width > 1)
            return false;
         total_bits += s->width;
         if (total_bits > 256)
            return false;
      }

      if (isl->ndomains > 0) {
         bool *ext_clk LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
         for (uint32_t i = 0; i < isl->nsigs; i++) {
            const island_sig_t *s = &(isl->sigs[i]);
            if (s->port != NULL && vlog_subkind(s->port) == V_PORT_INPUT)
               ext_clk[i] = true;
         }
         bool changed = true;
         while (changed) {
            changed = false;
            for (uint32_t p = 0; p < isl->nprocs; p++) {
               const island_proc_t *ip = &(isl->procs[p]);
               if ((ip->kind != IPROC_ASSIGN && ip->kind != IPROC_COMB)
                   || ip->nreads == 0)
                  continue;
               bool all_ext = true;
               for (uint32_t r = 0; r < ip->nreads && all_ext; r++)
                  all_ext = ext_clk[ip->reads[r]];
               if (!all_ext)
                  continue;
               for (uint32_t w = 0; w < ip->nwrites; w++) {
                  if (!ext_clk[ip->writes[w]]) {
                     ext_clk[ip->writes[w]] = true;
                     changed = true;
                  }
               }
            }
         }
         for (uint32_t d = 0; d < isl->ndomains; d++) {
            const int32_t cs = isl->domains[d].clk_sig;
            if (cs < 0 || (uint32_t)cs >= isl->nsigs || !ext_clk[cs])
               return false;
         }
      }
   }

   return total_ff > 0;
}

static vlog_island_lower_ctx_t *
vlog_island_lower_prepare_internal(vlog_node_t body, bool is_mixed,
                                   mir_unit_t *inst_mu, bool cover_counts,
                                   bool assert_cover, bool defer_shared,
                                   vlog_island_plan_t *custom_plan)
{
   if (cover_counts) {
      vlog_island_plan_free(custom_plan);
      return NULL;
   }

   const bool allow_upref = (custom_plan != NULL);
   vlog_island_plan_t *plan = custom_plan != NULL
      ? custom_plan : vlog_island_analyze_ex(body, is_mixed, false, assert_cover);
   bool has_orphan_helper = false;
   if (plan != NULL) {
      for (uint32_t i = 0; i < plan->nccone_helpers && !has_orphan_helper; i++)
         has_orphan_helper = plan->ccone_helpers[i].dead_orphan;
   }
   if (plan == NULL || (plan->nislands == 0 && !has_orphan_helper)) {
      vlog_island_plan_free(plan);
      return NULL;
   }

   if (custom_plan == NULL && vlog_body_is_leaf_cell_ext_clk(body, plan)) {
      vlog_island_plan_free(plan);
      return NULL;
   }

   vlog_island_lower_ctx_t *ctx = xcalloc(sizeof(vlog_island_lower_ctx_t));
   ctx->refs = 1;
   ctx->plan = plan;
   ctx->islands = plan->nislands > 0
      ? xcalloc_array(plan->nislands, sizeof(vlog_island_m2_t)) : NULL;
   ctx->fused_stmts = hset_new(64);
   ctx->owned_ccone_stmts = hset_new(16);
   ctx->owned_helper_stmts = hset_new(16);

   ident_t qual = vlog_ident(body);
   uint32_t next_eng_proc_id = 1;
   hash_t *orig_proc_ids = hash_new(16);

   for (uint32_t ii = 0; ii < plan->nislands; ii++) {
      const vlog_island_t *isl = plan->islands[ii];
      vlog_island_m2_t *m2 = &(ctx->islands[ii]);
      m2->isl = isl;

      if ((isl->ntopo == 0 && isl->n_ff == 0 && isl->n_report == 0
           && isl->nccones == 0)
          || isl->state_bytes == 0)
         continue;

      hash_t *sig_map = hash_new(MAX(16u, isl->nsigs * 2));
      for (uint32_t i = 0; i < isl->nsigs; i++)
         hash_put(sig_map, isl->sigs[i].decl, (void *)&(isl->sigs[i]));

      m2->fused_proc = xcalloc_array(MAX(1u, isl->nprocs), sizeof(bool));
      m2->report_proc = xcalloc_array(MAX(1u, isl->nprocs), sizeof(bool));
      m2->report_proc_id = xcalloc_array(MAX(1u, isl->nprocs), sizeof(uint32_t));
      if (isl->nccones > 0) {
         m2->ccones = xcalloc_array(isl->nccones,
                                    sizeof(vlog_island_ccone_m5_t));
         for (uint32_t c = 0; c < isl->nccones; c++) {
            bool dis_eng = false;
            int32_t dis_sig = -1;
            if (m2_ccone_eligible(isl, &(isl->ccones[c]), sig_map, inst_mu,
                                  allow_upref, &dis_eng, &dis_sig)) {
               m2->ccones[c].live = true;
               m2->ccones[c].disable_in_engine = dis_eng;
               m2->ccones[c].dis_sig_idx = dis_sig;
            }
         }
      }
      m2->sig_in = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
      m2->sig_out = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
      m2->sig_comb_w = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
      m2->sig_comb_r = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
      m2->sig_ext_w = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
      m2->sig_proc_w = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
      m2->sig_late = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));

      for (uint32_t pidx = 0; pidx < isl->nprocs; pidx++) {
         const island_proc_t *ip = &(isl->procs[pidx]);
         if (m2_proc_eligible(isl, ip, sig_map, inst_mu))
            m2->fused_proc[pidx] = true;
         else if (ip->kind == IPROC_REPORT
                  && !(assert_cover && vlog_island_stmt_has_imm_assert(ip->stmt))
                  && (ip->report_comb
                      ? vlog_island_comb_report_lowerable(isl, ip, sig_map,
                                                          inst_mu)
                      : vlog_island_report_lowerable(isl, ip, sig_map,
                                                     inst_mu)))
            m2->report_proc[pidx] = true;
      }

      // Eject any proc whose outputs collide with external/non-fused drivers,
      // enforce all-or-nothing eligibility for small combinational SCCs and
      // generate-block templates, and keep gen-local signals purely internal.
      hset_t *ej_gen_orig = hset_new(16);
      bool changed;
      do {
         changed = false;
         for (uint32_t p = 0; p < isl->nprocs; p++) {
            if (isl->procs[p].from_gen && !m2->fused_proc[p]
                && !m2->report_proc[p])
               hset_insert(ej_gen_orig, isl->procs[p].orig_stmt);
         }
         for (uint32_t p = 0; p < isl->nprocs; p++) {
            if ((m2->fused_proc[p] || m2->report_proc[p])
                && isl->procs[p].from_gen
                && hset_contains(ej_gen_orig, isl->procs[p].orig_stmt)) {
               m2->fused_proc[p] = false;
               m2->report_proc[p] = false;
               changed = true;
            }
         }
         for (uint32_t c = 0; c < isl->ntopo; ) {
            const island_proc_t *ip = &(isl->procs[isl->topo_order[c]]);
            if (!ip->in_cycle) {
               c++;
               continue;
            }
            uint32_t end = c + 1;
            while (end < isl->ntopo
                   && isl->procs[isl->topo_order[end]].scc_id == ip->scc_id)
               end++;
            if (!m2_scc_is_fusable(isl, m2->fused_proc, c, end)) {
               for (uint32_t j = c; j < end; j++) {
                  const uint32_t pidx = isl->topo_order[j];
                  if (m2->fused_proc[pidx]) {
                     m2->fused_proc[pidx] = false;
                     if (isl->procs[pidx].from_gen)
                        hset_insert(ej_gen_orig, isl->procs[pidx].orig_stmt);
                     changed = true;
                  }
               }
            }
            c = end;
         }
         m2_compute_boundaries(m2);
         for (uint32_t p = 0; p < isl->nprocs; p++) {
            if (!m2->fused_proc[p] && !m2->report_proc[p])
               continue;
            const island_proc_t *ip = &(isl->procs[p]);
            bool ej = false;
            for (uint32_t j = 0; j < ip->nwrites && !ej; j++) {
               const uint32_t sidx = ip->writes[j];
               if (m2->sig_in[sidx] || m2->sig_ext_w[sidx])
                  ej = true;
               if (isl->sigs[sidx].gen_path != NULL && m2->sig_out[sidx])
                  ej = true;
            }
            for (uint32_t j = 0; j < ip->nreads && !ej; j++) {
               const uint32_t sidx = ip->reads[j];
               if (isl->sigs[sidx].gen_path != NULL
                   && (m2->sig_in[sidx] || m2->sig_ext_w[sidx]
                       || m2->sig_out[sidx]))
                  ej = true;
            }
            if (ej) {
               m2->fused_proc[p] = false;
               m2->report_proc[p] = false;
               if (ip->from_gen)
                  hset_insert(ej_gen_orig, ip->orig_stmt);
               changed = true;
            }
         }
         if (m2->ccones != NULL) {
            for (uint32_t c = 0; c < isl->nccones; c++) {
               if (!m2->ccones[c].live)
                  continue;
               const island_ccone_t *cc = &(isl->ccones[c]);
               bool ej = false;
               for (uint32_t r = 0; r < cc->nread_decls && !ej; r++) {
                  const int32_t sidx = cc->read_sigs[r];
                  if (isl->sigs[sidx].gen_path != NULL
                      && (m2->sig_in[sidx] || m2->sig_ext_w[sidx]))
                     ej = true;
               }
               for (uint32_t r = 0; r < cc->ndisable_decls && !ej; r++) {
                  const int32_t sidx = cc->disable_sigs[r];
                  if (isl->sigs[sidx].gen_path != NULL
                      && (m2->sig_in[sidx] || m2->sig_ext_w[sidx]))
                     ej = true;
               }
               if (ej) {
                  m2->ccones[c].live = false;
                  changed = true;
               }
            }
         }
         // Each non-blocking assignment is an update event, so a
         // combinational process of the island which is not fused wakes up
         // when one changes a register it reads and a later one of the
         // time step restores the old value.  The commit publishes only the
         // final value of a register without an overwritten value log
         // (glitch_off): its flip-flop processes are not fused either.  A
         // flip-flop process only samples the register at its clock edge.
         for (uint32_t p = 0; p < isl->nprocs; p++) {
            const island_proc_t *rp = &(isl->procs[p]);
            if (m2->fused_proc[p] || rp->kind == IPROC_FF
                || rp->kind == IPROC_REPORT)
               continue;
            for (uint32_t j = 0; j < rp->nreads; j++) {
               const island_sig_t *s = &(isl->sigs[rp->reads[j]]);
               if (!s->multi_nba || s->glitch_off != 0 || s->nelems != 1)
                  continue;
               for (uint32_t q = 0; q < isl->nprocs; q++) {
                  const island_proc_t *wp = &(isl->procs[q]);
                  if (!m2->fused_proc[q] || wp->kind != IPROC_FF)
                     continue;
                  bool writes = false;
                  for (uint32_t w = 0; w < wp->nwrites && !writes; w++)
                     writes = wp->writes[w] == rp->reads[j];
                  if (!writes)
                     continue;
                  m2->fused_proc[q] = false;
                  if (wp->from_gen)
                     hset_insert(ej_gen_orig, wp->orig_stmt);
                  changed = true;
               }
            }
         }
      } while (changed);
      hset_free(ej_gen_orig);

      mir_context_t *mc = mir_get_context(inst_mu);

      for (uint32_t pidx = 0; pidx < isl->nprocs; pidx++) {
         if (!m2->report_proc[pidx])
            continue;
         const island_proc_t *ip = &(isl->procs[pidx]);
         vlog_node_t reg = ip->orig_stmt != NULL ? ip->orig_stmt : ip->stmt;
         uint32_t id = (uint32_t)(uintptr_t)hash_get(orig_proc_ids, reg);
         if (id == 0) {
            id = next_eng_proc_id++;
            hash_put(orig_proc_ids, reg, (void *)(uintptr_t)id);
            vlog_island_register_engine_proc(mc, qual, reg, id);
         }
         m2->report_proc_id[pidx] = id;
         if (ip->report_dead)
            m2->n_report_dead++;
         else
            m2->n_report_live++;
      }

      m2->n_fused_comb = 0;
      for (uint32_t c = 0; c < isl->ntopo; c++) {
         const uint32_t pidx = isl->topo_order[c];
         if (m2->fused_proc[pidx]) {
            m2->n_fused_comb++;
            hset_insert(ctx->fused_stmts, isl->procs[pidx].stmt);
         }
      }

      m2->n_ccone_live = 0;
      if (m2->ccones != NULL) {
         for (uint32_t c = 0; c < isl->nccones; c++) {
            if (m2->ccones[c].live) {
               m2->n_ccone_live++;
               hset_insert(ctx->owned_ccone_stmts, isl->ccones[c].stmt);
               if (isl->ccones[c].orig_stmt != NULL)
                  hset_insert(ctx->owned_ccone_stmts, isl->ccones[c].orig_stmt);
            }
         }
      }

      if (m2->n_ccone_live > 0) {
         m2->shadow_a_off = xmalloc_array(MAX(1u, isl->nsigs), sizeof(uint32_t));
         m2->shadow_b_off = xmalloc_array(MAX(1u, isl->nsigs), sizeof(uint32_t));
         bool *sig_sampled LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
         vlog_node_t *samp_decl LOCAL =
            xcalloc_array(MAX(1u, isl->nsigs), sizeof(vlog_node_t));

         for (uint32_t c = 0; c < isl->nccones; c++) {
            if (!m2->ccones[c].live)
               continue;
            const island_ccone_t *cc = &(isl->ccones[c]);
            for (uint32_t r = 0; r < cc->nread_decls; r++) {
               const int32_t sidx = cc->read_sigs[r];
               if (sidx >= 0 && (uint32_t)sidx < isl->nsigs) {
                  sig_sampled[sidx] = true;
                  if (samp_decl[sidx] == NULL && cc->sampled_var_decls != NULL)
                     samp_decl[sidx] = cc->sampled_var_decls[r];
               }
            }
         }

         A(uint32_t) ssigs = AINIT;
         A(vlog_node_t) sdecls = AINIT;
         uint32_t soff = 0;
         for (uint32_t i = 0; i < isl->nsigs; i++) {
            const island_sig_t *s = &(isl->sigs[i]);
            if (sig_sampled[i]) {
               const uint32_t pbytes = s->nwords * s->nelems * 8u;
               m2->shadow_a_off[i] = soff;
               soff += pbytes;
               if (!s->two_state) {
                  m2->shadow_b_off[i] = soff;
                  soff += pbytes;
               }
               else
                  m2->shadow_b_off[i] = UINT32_MAX;
               APUSH(ssigs, i);
               APUSH(sdecls, samp_decl[i]);
            }
            else {
               m2->shadow_a_off[i] = s->a_off;
               m2->shadow_b_off[i] = s->b_off;
            }
         }
         m2->shadow_sigs = ssigs.items;
         m2->shadow_sampled_decls = sdecls.items;
         m2->n_shadow_sigs = ssigs.count;
         m2->shadow_bytes = soff;
      }

      LOCAL_TEXT_BUF spec_tb = tb_new();
      const bool can_share = m2_append_module_spec(spec_tb, body, m2);
      ident_t unit_base = ident_runtil(vlog_ident(body), '#');

      A(uint32_t) creps = AINIT;
      for (uint32_t pidx = 0; pidx < isl->nprocs; pidx++) {
         if (m2->report_proc[pidx] && isl->procs[pidx].report_comb
             && !isl->procs[pidx].report_dead)
            APUSH(creps, pidx);
      }
      m2->comb_report_procs = creps.items;
      m2->n_comb_report_live = creps.count;

      if (m2->n_fused_comb > 0 || m2->n_comb_report_live > 0) {
         bool has_always_comb = false, has_assign = false, has_arm = false;
         for (uint32_t c = 0; c < isl->ntopo; c++) {
            const uint32_t pidx = isl->topo_order[c];
            if (!m2->fused_proc[pidx])
               continue;
            if (isl->procs[pidx].kind == IPROC_COMB)
               has_always_comb = true;
            else
               has_assign = true;
            if (isl->procs[pidx].arm_off != 0
                || isl->procs[pidx].guard_star)
               has_arm = true;
         }
         for (uint32_t r = 0; r < m2->n_comb_report_live; r++) {
            const island_proc_t *rp = &(isl->procs[m2->comb_report_procs[r]]);
            has_always_comb = true;
            if (rp->arm_off != 0 || rp->guard_star)
               has_arm = true;
         }

         const bool pure_state = can_share
            && m2_procs_are_pure_state(body, qual, isl, m2->fused_proc,
                                       isl->topo_order, isl->ntopo)
            && (m2->n_comb_report_live == 0
                || m2_procs_are_pure_state(body, qual, isl, m2->report_proc,
                                           m2->comb_report_procs,
                                           m2->n_comb_report_live));
         if (pure_state) {
            LOCAL_TEXT_BUF key_tb = tb_new();
            tb_printf(key_tb, "comb:%u|%s|topo:", ii, tb_get(spec_tb));
            for (uint32_t c = 0; c < isl->ntopo; c++) {
               if (m2->fused_proc[isl->topo_order[c]])
                  tb_printf(key_tb, "%u,", isl->topo_order[c]);
            }
            if (m2->n_comb_report_live > 0) {
               tb_printf(key_tb, "|cr:%u:%u:", isl->comb_report_hit_off,
                         isl->comb_report_ran_off);
               for (uint32_t r = 0; r < m2->n_comb_report_live; r++)
                  tb_printf(key_tb, "%u,", m2->comb_report_procs[r]);
            }
            m2->comb_shared = true;
            if (defer_shared) {
               m2->comb_key = xstrdup(tb_get(key_tb));
               ctx->needs_shared_resolve = true;
            }
            else
               m2->eval_sym = m2_register_shared_sym(mc, unit_base, "comb",
                                                     tb_get(key_tb),
                                                     &m2->emit_comb);
         }
         else {
            m2->comb_shared = false;
            m2->emit_comb = true;
            m2->eval_sym = ident_sprintf("%s.$island_comb%u", istr(qual), ii);
         }

         // Without continuous assignments nothing settles before time
         // zero, but the reset function still records the values the event
         // controls of always @(...) blocks start from
         if (has_always_comb && !has_assign)
            m2->skip_sv_reset = true;

         if (has_always_comb && (has_assign || has_arm)) {
            if (pure_state) {
               LOCAL_TEXT_BUF rkey_tb = tb_new();
               tb_printf(rkey_tb, "rcomb:%u|%s|topo:", ii, tb_get(spec_tb));
               for (uint32_t c = 0; c < isl->ntopo; c++) {
                  if (m2->fused_proc[isl->topo_order[c]])
                     tb_printf(rkey_tb, "%u,", isl->topo_order[c]);
               }
               if (m2->n_comb_report_live > 0) {
                  tb_printf(rkey_tb, "|cr:");
                  for (uint32_t r = 0; r < m2->n_comb_report_live; r++)
                     tb_printf(rkey_tb, "%u,", m2->comb_report_procs[r]);
               }
               m2->reset_comb_shared = true;
               if (defer_shared) {
                  m2->reset_comb_key = xstrdup(tb_get(rkey_tb));
                  ctx->needs_shared_resolve = true;
               }
               else
                  m2->reset_eval_sym = m2_register_shared_sym(
                     mc, unit_base, "reset_comb", tb_get(rkey_tb),
                     &m2->emit_reset_comb);
            }
            else {
               m2->reset_comb_shared = false;
               m2->emit_reset_comb = true;
               m2->reset_eval_sym = ident_sprintf("%s.$island_reset_comb%u",
                                                  istr(qual), ii);
            }
         }
      }

      m2->n_fused_ff = 0;
      if (isl->ndomains > 0) {
         m2->doms = xcalloc_array(isl->ndomains, sizeof(vlog_island_dom_m3_t));
         bool *seen_w LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));

         for (uint32_t d = 0; d < isl->ndomains; d++) {
            const island_domain_t *dom = &(isl->domains[d]);
            vlog_island_dom_m3_t *dm = &(m2->doms[d]);
            memset(seen_w, 0, MAX(1u, isl->nsigs) * sizeof(bool));

            A(uint32_t) wsigs = AINIT;
            for (uint32_t f = 0; f < dom->nff_procs; f++) {
               const uint32_t pidx = dom->ff_procs[f];
               if (!m2->fused_proc[pidx])
                  continue;

               dm->n_fused_ff++;
               m2->n_fused_ff++;
               const island_proc_t *ip = &(isl->procs[pidx]);
               hset_insert(ctx->fused_stmts, ip->stmt);
               for (uint32_t j = 0; j < ip->nwrites; j++) {
                  const uint32_t sidx = ip->writes[j];
                  if (!seen_w[sidx]) {
                     seen_w[sidx] = true;
                     APUSH(wsigs, sidx);
                  }
               }
            }

            dm->write_sigs = wsigs.items;
            dm->n_write_sigs = wsigs.count;

            A(uint32_t) rprocs = AINIT;
            for (uint32_t r = 0; r < dom->nreport_procs; r++) {
               const uint32_t pidx = dom->report_procs[r];
               if (m2->report_proc[pidx] && !isl->procs[pidx].report_dead)
                  APUSH(rprocs, pidx);
            }
            dm->report_procs = rprocs.items;
            dm->n_report_live = rprocs.count;

            if (dm->n_fused_ff > 0 || dm->n_report_live > 0) {
               if (can_share
                   && m2_procs_are_pure_state(body, qual, isl, m2->fused_proc,
                                              dom->ff_procs, dom->nff_procs)
                   && m2_procs_are_pure_state(body, qual, isl, m2->report_proc,
                                              dom->report_procs,
                                              dom->nreport_procs)) {
                  LOCAL_TEXT_BUF key_tb = tb_new();
                  tb_printf(key_tb, "ff:%u:%u:%d:%d:%u|%s|procs:", ii, d,
                            dom->clk_sig, dom->rst_sig,
                            (dom->clk_posedge ? 1u : 0u)
                            | (dom->rst_posedge ? 2u : 0u),
                            tb_get(spec_tb));
                  for (uint32_t f = 0; f < dom->nff_procs; f++) {
                     if (m2->fused_proc[dom->ff_procs[f]])
                        tb_printf(key_tb, "%u,", dom->ff_procs[f]);
                  }
                  if (dm->n_report_live > 0) {
                     tb_printf(key_tb, "|r:%u:", dom->report_hit_off);
                     for (uint32_t r = 0; r < dm->n_report_live; r++)
                        tb_printf(key_tb, "%u,", dm->report_procs[r]);
                  }
                  dm->shared = true;
                  if (defer_shared) {
                     dm->ff_key = xstrdup(tb_get(key_tb));
                     ctx->needs_shared_resolve = true;
                  }
                  else
                     dm->ff_sym = m2_register_shared_sym(mc, unit_base, "ff",
                                                         tb_get(key_tb),
                                                         &dm->emit_fn);
               }
               else {
                  dm->shared = false;
                  dm->emit_fn = true;
                  dm->ff_sym = ident_sprintf("%s.$island_ff%u_%u",
                                             istr(qual), ii, d);
               }
            }
         }
      }

      if (m2->n_ccone_live > 0) {
         for (uint32_t c = 0; c < isl->nccones; c++) {
            vlog_island_ccone_m5_t *mc5 = &(m2->ccones[c]);
            if (!mc5->live)
               continue;
            const island_ccone_t *cc = &(isl->ccones[c]);

            if (cc->nhists > 0) {
               mc5->hist_a_off = xmalloc_array(cc->nhists, sizeof(uint32_t));
               mc5->hist_b_off = xmalloc_array(cc->nhists, sizeof(uint32_t));
               uint32_t hoff = 0;
               for (uint32_t h = 0; h < cc->nhists; h++) {
                  const uint32_t nw = (cc->hists[h].width + 63u) / 64u;
                  const uint32_t pbytes = (uint32_t)cc->hists[h].depth * nw * 8u;
                  mc5->hist_a_off[h] = hoff;
                  hoff += pbytes;
                  mc5->hist_b_off[h] = hoff;
                  hoff += pbytes;
               }
               mc5->hist_bytes = hoff;
            }

            const bool pure_cc = can_share
               && m2_ccone_pure_state(body, qual, isl, cc);
            if (pure_cc) {
               LOCAL_TEXT_BUF ekey = tb_new();
               tb_printf(ekey, "ccone:%u:%u|%s|sh=%u", ii, c, tb_get(spec_tb),
                         m2->shadow_bytes);
               mc5->eval_shared = true;
               if (defer_shared) {
                  mc5->eval_key = xstrdup(tb_get(ekey));
                  ctx->needs_shared_resolve = true;
               }
               else
                  mc5->eval_sym = m2_register_shared_sym(mc, unit_base, "ccone",
                                                         tb_get(ekey),
                                                         &mc5->emit_eval);

               if (cc->nhists > 0) {
                  LOCAL_TEXT_BUF hkey = tb_new();
                  tb_printf(hkey, "cchist:%u:%u|%s|sh=%u", ii, c,
                            tb_get(spec_tb), m2->shadow_bytes);
                  mc5->hist_init_shared = true;
                  if (defer_shared) {
                     mc5->hist_init_key = xstrdup(tb_get(hkey));
                     ctx->needs_shared_resolve = true;
                  }
                  else
                     mc5->hist_init_sym = m2_register_shared_sym(
                        mc, unit_base, "cchist", tb_get(hkey),
                        &mc5->emit_hist_init);
               }
               if (mc5->disable_in_engine && cc->has_disable
                   && cc->ndisable_decls > 0 && mc5->dis_sig_idx < 0) {
                  LOCAL_TEXT_BUF dkey = tb_new();
                  tb_printf(dkey, "ccdis:%u:%u|%s", ii, c, tb_get(spec_tb));
                  mc5->dis_eval_shared = true;
                  if (defer_shared) {
                     mc5->dis_eval_key = xstrdup(tb_get(dkey));
                     ctx->needs_shared_resolve = true;
                  }
                  else
                     mc5->dis_eval_sym = m2_register_shared_sym(
                        mc, unit_base, "ccdis", tb_get(dkey),
                        &mc5->emit_dis_eval);
               }
            }
            else {
               mc5->eval_shared = false;
               mc5->emit_eval = true;
               mc5->eval_sym = ident_sprintf("%s.$island_ccone%u_%u",
                                             istr(qual), ii, c);
               if (cc->nhists > 0) {
                  mc5->hist_init_shared = false;
                  mc5->emit_hist_init = true;
                  mc5->hist_init_sym = ident_sprintf("%s.$island_cchist%u_%u",
                                                     istr(qual), ii, c);
               }
               if (mc5->disable_in_engine && cc->has_disable
                   && cc->ndisable_decls > 0 && mc5->dis_sig_idx < 0) {
                  mc5->dis_eval_shared = false;
                  mc5->emit_dis_eval = true;
                  mc5->dis_eval_sym = ident_sprintf("%s.$island_ccdis%u_%u",
                                                    istr(qual), ii, c);
               }
            }
         }
      }

      if ((m2->n_fused_comb > 0 || m2->n_fused_ff > 0 || m2->n_report_live > 0)
          && opt_get_int(OPT_ISLAND_SPEC)
          && opt_get_int(OPT_TWO_STATE) < TWO_STATE_ISLANDS
          && m2_spec_eligible(m2, sig_map)) {
         m2->spec = true;
         if (m2->n_fused_comb > 0 || m2->n_comb_report_live > 0) {
            if (m2->eval_sym != NULL) {
               m2->eval_sym_a = ident_prefix(m2->eval_sym, ident_new("a"),
                                             '$');
               m2->eval_sym_ah = ident_prefix(m2->eval_sym, ident_new("ah"),
                                              '$');
            }
            m2_spec_feedback(m2, sig_map);
         }
         for (uint32_t d = 0; d < isl->ndomains; d++) {
            vlog_island_dom_m3_t *dm = &(m2->doms[d]);
            if ((dm->n_fused_ff == 0 && dm->n_report_live == 0)
                || dm->ff_sym == NULL)
               continue;
            dm->ff_sym_a = ident_prefix(dm->ff_sym, ident_new("a"), '$');
            dm->ff_sym_ah = ident_prefix(dm->ff_sym, ident_new("ah"), '$');
         }
      }

      if (m2->n_fused_comb > 0 || m2->n_fused_ff > 0 || m2->n_report_live > 0) {
         SCOPED_LOCK(shared_lock);
         island_shared_cache_t *cache = island_get_shared_cache(mc);
         hset_t *fgen = hash_get(cache->mod_fused_gen, qual);
         for (uint32_t p = 0; p < isl->nprocs; p++) {
            if (!m2->fused_proc[p] || !isl->procs[p].from_gen)
               continue;
            vlog_node_t orig = isl->procs[p].orig_stmt;
            if (orig != NULL && vlog_has_ident(orig)) {
               if (fgen == NULL) {
                  fgen = hset_new(32);
                  APUSH(cache->owned_hsets, fgen);
                  hash_put(cache->mod_fused_gen, qual, fgen);
               }
               hset_insert(fgen, vlog_ident(orig));
            }
         }

         shash_t *lmap = hash_get(cache->mod_gen_locals, qual);
         for (uint32_t i = 0; i < isl->nsigs; i++) {
            const island_sig_t *s = &(isl->sigs[i]);
            if (s->gen_path == NULL || s->orig_name == NULL)
               continue;
            if (lmap == NULL) {
               lmap = shash_new(32);
               APUSH(cache->owned_shashes, lmap);
               hash_put(cache->mod_gen_locals, qual, lmap);
            }
            LOCAL_TEXT_BUF key_tb = tb_new();
            tb_printf(key_tb, "%s:%s", istr(s->gen_path), istr(s->orig_name));
            gen_local_attach_t *att = xcalloc(sizeof(gen_local_attach_t));
            att->island_idx = ii;
            att->sig_idx = i;
            APUSH(cache->owned_attaches, att);
            shash_put(lmap, tb_get(key_tb), att);

            LOCAL_TEXT_BUF wkey = tb_new();
            tb_printf(wkey, "*:%s", istr(s->orig_name));
            gen_local_attach_t *head = shash_get(lmap, tb_get(wkey));
            bool seen_isl = false;
            for (gen_local_attach_t *w = head; w != NULL; w = w->next) {
               if (w->island_idx == ii) {
                  seen_isl = true;
                  break;
               }
            }
            if (!seen_isl) {
               gen_local_attach_t *wn = xcalloc(sizeof(gen_local_attach_t));
               wn->island_idx = ii;
               wn->sig_idx = UINT32_MAX;
               wn->next = head;
               APUSH(cache->owned_attaches, wn);
               shash_put(lmap, tb_get(wkey), wn);
            }
         }
      }

      hash_free(sig_map);
   }

   // Determine which replaceable SVA helpers are safe to claim: only those
   // whose target decl is used exclusively by claimed C-cones (and, for
   // $disable_watch, only when the consuming C-cone uses disable_in_engine).
   bool any_claimed_ccone = false;
   for (uint32_t ii = 0; ii < plan->nislands; ii++) {
      if (ctx->islands[ii].n_ccone_live > 0) {
         any_claimed_ccone = true;
         break;
      }
   }

   if (plan->nccone_helpers > 0 && (any_claimed_ccone || has_orphan_helper)) {
      hset_t *claimed_sampled = hset_new(32);
      hset_t *claimed_ticks = hset_new(16);
      hset_t *claimed_dis = hset_new(16);
      hset_t *unclaimed_sampled = hset_new(16);
      hset_t *unclaimed_ticks = hset_new(16);
      hset_t *unclaimed_dis = hset_new(16);

      // Map each claimed C-cone stmt -> whether it uses engine disable
      hset_t *eng_dis_stmts = hset_new(16);
      for (uint32_t ii = 0; ii < plan->nislands; ii++) {
         const vlog_island_m2_t *m2 = &(ctx->islands[ii]);
         if (m2->ccones == NULL)
            continue;
         for (uint32_t c = 0; c < m2->isl->nccones; c++) {
            if (m2->ccones[c].live && m2->ccones[c].disable_in_engine)
               hset_insert(eng_dis_stmts, m2->isl->ccones[c].stmt);
         }
      }

      for (uint32_t c = 0; c < plan->nccones; c++) {
         const island_ccone_t *cc = &(plan->ccones[c]);
         const bool claimed = hset_contains(ctx->owned_ccone_stmts, cc->stmt);
         for (uint32_t r = 0; r < cc->nread_decls; r++) {
            vlog_node_t sv = cc->sampled_var_decls != NULL
               ? cc->sampled_var_decls[r] : NULL;
            if (sv != NULL)
               hset_insert(claimed ? claimed_sampled : unclaimed_sampled, sv);
         }
         if (cc->tick_sync_stmt != NULL)
            hset_insert(claimed ? claimed_ticks : unclaimed_ticks,
                        cc->tick_sync_stmt);
         if (cc->disable_watch_stmt != NULL) {
            const bool dis_eng = claimed
               && hset_contains(eng_dis_stmts, cc->stmt);
            hset_insert(dis_eng ? claimed_dis : unclaimed_dis,
                        cc->disable_watch_stmt);
         }
      }

      A(uint32_t) hids = AINIT;
      for (uint32_t i = 0; i < plan->nccone_helpers; i++) {
         const island_ccone_helper_t *h = &(plan->ccone_helpers[i]);
         if (!h->replaceable || h->proc_id == 0)
            continue;
         bool safe = false;
         if (h->dead_orphan)
            safe = true;
         else {
            switch (h->kind) {
            case CCONE_HELPER_POSTPONED_SAMPLE:
               safe = h->target_decl != NULL
                  && hset_contains(claimed_sampled, h->target_decl)
                  && !hset_contains(unclaimed_sampled, h->target_decl);
               break;
            case CCONE_HELPER_TICK_SYNC:
               safe = hset_contains(claimed_ticks, h->stmt)
                  && !hset_contains(unclaimed_ticks, h->stmt);
               break;
            case CCONE_HELPER_DISABLE_WATCH:
               safe = hset_contains(claimed_dis, h->stmt)
                  && !hset_contains(unclaimed_dis, h->stmt);
               break;
            }
         }
         if (safe) {
            APUSH(hids, h->proc_id);
            hset_insert(ctx->owned_helper_stmts, h->stmt);
            if (h->orig_stmt != NULL)
               hset_insert(ctx->owned_helper_stmts, h->orig_stmt);
         }
      }

      ctx->claimed_helper_ids = hids.items;
      ctx->n_claimed_helper_ids = hids.count;

      hset_free(eng_dis_stmts);
      hset_free(claimed_sampled);
      hset_free(claimed_ticks);
      hset_free(claimed_dis);
      hset_free(unclaimed_sampled);
      hset_free(unclaimed_ticks);
      hset_free(unclaimed_dis);
   }

   hash_free(orig_proc_ids);
   return ctx;
}

vlog_island_lower_ctx_t *vlog_island_lower_prepare(vlog_node_t body,
                                                   bool is_mixed,
                                                   mir_unit_t *inst_mu,
                                                   bool cover_counts,
                                                   bool assert_cover)
{
   return vlog_island_lower_prepare_internal(body, is_mixed, inst_mu,
                                             cover_counts, assert_cover,
                                             false, NULL);
}

vlog_island_lower_ctx_t *vlog_island_lower_prepare_deferred(vlog_node_t body,
                                                            bool is_mixed,
                                                            mir_unit_t *inst_mu,
                                                            bool cover_counts,
                                                            bool assert_cover)
{
   return vlog_island_lower_prepare_internal(body, is_mixed, inst_mu,
                                             cover_counts, assert_cover,
                                             true, NULL);
}

vlog_island_lower_ctx_t *vlog_island_lower_prepare_gen_ccones(vlog_node_t body,
                                                              mir_unit_t *inst_mu,
                                                              bool cover_counts,
                                                              bool defer_shared)
{
   if (cover_counts)
      return NULL;
   vlog_island_plan_t *plan = vlog_island_analyze_gen_ccones(body);
   if (plan == NULL)
      return NULL;
   return vlog_island_lower_prepare_internal(body, false, inst_mu,
                                             cover_counts, false,
                                             defer_shared, plan);
}

void vlog_island_lower_resolve_shared(vlog_island_lower_ctx_t *ctx,
                                      mir_context_t *mc, vlog_node_t body)
{
   if (ctx == NULL || !ctx->needs_shared_resolve)
      return;

   ident_t unit_base = ident_runtil(vlog_ident(body), '#');

   for (uint32_t ii = 0; ii < ctx->plan->nislands; ii++) {
      vlog_island_m2_t *m2 = &(ctx->islands[ii]);
      if (m2->comb_key != NULL) {
         m2->eval_sym = m2_register_shared_sym(mc, unit_base, "comb",
                                               m2->comb_key, &m2->emit_comb);
         free(m2->comb_key);
         m2->comb_key = NULL;
      }
      if (m2->reset_comb_key != NULL) {
         m2->reset_eval_sym = m2_register_shared_sym(
            mc, unit_base, "reset_comb", m2->reset_comb_key,
            &m2->emit_reset_comb);
         free(m2->reset_comb_key);
         m2->reset_comb_key = NULL;
      }
      for (uint32_t d = 0; m2->doms != NULL && d < m2->isl->ndomains; d++) {
         vlog_island_dom_m3_t *dm = &(m2->doms[d]);
         if (dm->ff_key != NULL) {
            dm->ff_sym = m2_register_shared_sym(mc, unit_base, "ff",
                                                dm->ff_key, &dm->emit_fn);
            free(dm->ff_key);
            dm->ff_key = NULL;
         }
      }
      for (uint32_t c = 0; m2->ccones != NULL && c < m2->isl->nccones; c++) {
         vlog_island_ccone_m5_t *mc5 = &(m2->ccones[c]);
         if (mc5->eval_key != NULL) {
            mc5->eval_sym = m2_register_shared_sym(mc, unit_base, "ccone",
                                                   mc5->eval_key,
                                                   &mc5->emit_eval);
            free(mc5->eval_key);
            mc5->eval_key = NULL;
         }
         if (mc5->hist_init_key != NULL) {
            mc5->hist_init_sym = m2_register_shared_sym(mc, unit_base, "cchist",
                                                        mc5->hist_init_key,
                                                        &mc5->emit_hist_init);
            free(mc5->hist_init_key);
            mc5->hist_init_key = NULL;
         }
         if (mc5->dis_eval_key != NULL) {
            mc5->dis_eval_sym = m2_register_shared_sym(mc, unit_base, "ccdis",
                                                       mc5->dis_eval_key,
                                                       &mc5->emit_dis_eval);
            free(mc5->dis_eval_key);
            mc5->dis_eval_key = NULL;
         }
      }
      if (m2->spec) {
         if ((m2->n_fused_comb > 0 || m2->n_comb_report_live > 0)
             && m2->eval_sym != NULL && m2->eval_sym_a == NULL) {
            m2->eval_sym_a = ident_prefix(m2->eval_sym, ident_new("a"), '$');
            m2->eval_sym_ah = ident_prefix(m2->eval_sym, ident_new("ah"), '$');
         }
         for (uint32_t d = 0; m2->doms != NULL && d < m2->isl->ndomains; d++) {
            vlog_island_dom_m3_t *dm = &(m2->doms[d]);
            if ((dm->n_fused_ff > 0 || dm->n_report_live > 0)
                && dm->ff_sym != NULL && dm->ff_sym_a == NULL) {
               dm->ff_sym_a = ident_prefix(dm->ff_sym, ident_new("a"), '$');
               dm->ff_sym_ah = ident_prefix(dm->ff_sym, ident_new("ah"), '$');
            }
         }
      }
   }

   ctx->needs_shared_resolve = false;
}

// Registers the speculative variants of an island (rt_island_set_variant_a
// with a zero state size: the variants use the four-state layout)
static void vlog_island_emit_variant_init(const vlog_island_m2_t *m2,
                                          mir_unit_t *inst_mu,
                                          mir_value_t self,
                                          mir_value_t handle)
{
   const vlog_island_t *isl = m2->isl;
   mir_type_t t_offset = mir_offset_type(inst_mu);
   mir_value_t zero = mir_const(inst_mu, t_offset, 0);

   mir_value_t cl_a = zero, cl_ah = zero;
   if (m2->eval_sym_a != NULL) {
      mir_value_t cl_args[] = { self };
      cl_a = mir_build_closure(inst_mu, m2->eval_sym_a, t_offset, cl_args, 1);
      cl_ah = mir_build_closure(inst_mu, m2->eval_sym_ah, t_offset,
                                cl_args, 1);
   }

   mir_value_t v_args[] = { handle, cl_a, cl_ah, zero, zero, zero, zero };
   mir_value_t v_res = mir_build_fcall(
      inst_mu, ident_new("__sv_island_set_variant_a"), t_offset,
      MIR_NULL_STAMP, v_args, ARRAY_LEN(v_args));
   mir_build_consume(inst_mu, v_res);

   uint32_t rt_dom_idx = 0;
   for (uint32_t d = 0; d < isl->ndomains; d++) {
      const vlog_island_dom_m3_t *dm = &(m2->doms[d]);
      if (dm->n_fused_ff == 0 && dm->n_report_live == 0)
         continue;

      mir_value_t cl_args[] = { self };
      mir_value_t ff_a = mir_build_closure(inst_mu, dm->ff_sym_a, t_offset,
                                           cl_args, 1);
      mir_value_t ff_ah = mir_build_closure(inst_mu, dm->ff_sym_ah, t_offset,
                                            cl_args, 1);
      mir_value_t d_args[] = {
         handle, mir_const(inst_mu, t_offset, rt_dom_idx), ff_a, ff_ah,
      };
      mir_value_t d_res = mir_build_fcall(
         inst_mu, ident_new("__sv_island_add_domain_a"), t_offset,
         MIR_NULL_STAMP, d_args, ARRAY_LEN(d_args));
      mir_build_consume(inst_mu, d_res);
      rt_dom_idx++;
   }
}

static void vlog_island_emit_dead_claims(const vlog_island_m2_t *m2,
                                         mir_unit_t *inst_mu,
                                         mir_value_t self)
{
   if (m2->n_report_dead == 0)
      return;

   const vlog_island_t *isl = m2->isl;
   mir_type_t t_offset = mir_offset_type(inst_mu);
   ident_t claim_fn = ident_new("__sv_engine_claim_dead");

   for (uint32_t p = 0; p < isl->nprocs; p++) {
      if (!m2->report_proc[p] || !isl->procs[p].report_dead)
         continue;
      const uint32_t id = m2->report_proc_id[p];
      if (id == 0)
         continue;
      bool dup_or_live = false;
      for (uint32_t q = 0; q < isl->nprocs && !dup_or_live; q++) {
         if (!m2->report_proc[q] || m2->report_proc_id[q] != id)
            continue;
         if (!isl->procs[q].report_dead || q < p)
            dup_or_live = true;
      }
      if (dup_or_live)
         continue;

      mir_value_t c_args[] = {
         self,
         mir_const(inst_mu, t_offset, id),
      };
      mir_value_t c_res = mir_build_fcall(inst_mu, claim_fn, t_offset,
                                          MIR_NULL_STAMP, c_args,
                                          ARRAY_LEN(c_args));
      mir_build_consume(inst_mu, c_res);
   }
}

void vlog_island_lower_emit_init(vlog_island_lower_ctx_t *ctx,
                                 mir_unit_t *inst_mu, mir_value_t self)
{
   if (ctx == NULL)
      return;

   mir_type_t t_offset = mir_offset_type(inst_mu);
   mir_type_t t_ptr = mir_pointer_type(inst_mu, mir_int_type(inst_mu, 0, 255));

   for (uint32_t ii = 0; ii < ctx->plan->nislands; ii++) {
      const vlog_island_m2_t *m2 = &(ctx->islands[ii]);
      if (m2->n_fused_comb == 0 && m2->n_fused_ff == 0
          && m2->n_report_live == 0 && m2->n_ccone_live == 0) {
         vlog_island_emit_dead_claims(m2, inst_mu, self);
         continue;
      }

      const vlog_island_t *isl = m2->isl;

      uint32_t n_active_doms = 0;
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         if (m2->doms[d].n_fused_ff > 0 || m2->doms[d].n_report_live > 0)
            n_active_doms++;
      }

      mir_value_t closure;
      if (m2->n_fused_comb > 0 || m2->n_comb_report_live > 0) {
         mir_value_t cl_args[] = { self };
         closure = mir_build_closure(inst_mu, m2->eval_sym, t_offset,
                                     cl_args, 1);
      }
      else
         closure = mir_const(inst_mu, t_offset, 0);

      mir_value_t b_args[] = {
         closure,
         mir_const(inst_mu, t_offset, isl->state_bytes),
         mir_const(inst_mu, t_offset, isl->nsigs),
         mir_const(inst_mu, t_offset, n_active_doms),
      };
      mir_value_t handle = mir_build_fcall(inst_mu, ident_new("__sv_island_begin"),
                                           t_ptr, MIR_NULL_STAMP,
                                           b_args, ARRAY_LEN(b_args));

      if (m2->skip_sv_reset || m2->reset_eval_sym != NULL) {
         mir_value_t r_cl;
         if (m2->reset_eval_sym != NULL) {
            mir_value_t rcl_args[] = { self };
            r_cl = mir_build_closure(inst_mu, m2->reset_eval_sym, t_offset,
                                     rcl_args, 1);
         }
         else
            r_cl = mir_const(inst_mu, t_offset, 0);

         // An always_comb block runs at time zero even when it assigns
         // nothing the island publishes (only reports a violation); a fused
         // always @(...) or always @* block also needs the time-zero pass in
         // case its reset snapshot saw an initial event on an internal or
         // direct-linked signal (ISLAND_ARM_PENDING / ISLAND_GUARD_RUN).
         const bool two_state_t0 =
            opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS
            && vlog_two_state_time0();
         bool has_comb0 = false;
         for (uint32_t p = 0; p < isl->nprocs && !has_comb0; p++) {
            const island_proc_t *ip = &(isl->procs[p]);
            if (m2->fused_proc[p] && ip->kind == IPROC_COMB) {
               const vlog_always_kind_t ak = vlog_subkind(ip->stmt);
               has_comb0 = ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE
                  || ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE
                  || ip->arm_off != 0 || ip->guard_off != 0
                  || (two_state_t0 && vlog_always_time0_2state(ip->stmt));
            }
            else if (m2->report_proc[p] && ip->report_comb
                     && !ip->report_dead) {
               const vlog_always_kind_t ak = vlog_subkind(ip->stmt);
               has_comb0 = ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE
                  || ip->arm_off != 0 || ip->guard_off != 0
                  || (two_state_t0 && vlog_always_time0_2state(ip->stmt));
            }
         }
         const unsigned rflags = (m2->skip_sv_reset ? RT_ISLAND_RESET_SKIP : 0)
            | (has_comb0 ? RT_ISLAND_RESET_COMB0 : 0);
         mir_value_t r_args[] = {
            handle,
            r_cl,
            mir_const(inst_mu, t_offset, rflags),
         };
         mir_value_t r_res = mir_build_fcall(
            inst_mu, ident_new("__sv_island_set_reset_comb"),
            t_offset, MIR_NULL_STAMP, r_args, ARRAY_LEN(r_args));
         mir_build_consume(inst_mu, r_res);
      }

      bool has_gen_locals = false;
      for (uint32_t i = 0; i < isl->nsigs; i++) {
         if (isl->sigs[i].gen_path != NULL) {
            has_gen_locals = true;
            break;
         }
      }
      if (has_gen_locals) {
         ident_t hname = ident_sprintf("$island_h%u", ii);
         mir_value_t hvar = mir_add_var(inst_mu, t_ptr, MIR_NULL_STAMP,
                                        hname, 0);
         mir_build_store(inst_mu, hvar, handle);
      }

      for (uint32_t i = 0; i < isl->nsigs; i++) {
         const island_sig_t *s = &(isl->sigs[i]);
         uint32_t flags = 0;
         if (m2->sig_in[i])
            flags |= RT_ISIG_IN;
         if (m2->sig_out[i])
            flags |= RT_ISIG_OUT;
         if (m2->sig_comb_w[i])
            flags |= RT_ISIG_COMB_WRITTEN;
         if (m2->sig_comb_r[i])
            flags |= RT_ISIG_COMB_READ;
         if (s->two_state)
            flags |= RT_ISIG_TWO_STATE;
         if (vlog_kind(s->decl) == V_NET_DECL)
            flags |= RT_ISIG_IS_NET;
         if (m2->sig_proc_w[i])
            flags |= RT_ISIG_PROC_COMB;
         if (m2->sig_late[i])
            flags |= RT_ISIG_RESET_LATE;
         if (s->touch_off != 0 && !m2->sig_in[i] && !m2->sig_comb_w[i])
            flags |= RT_ISIG_TOUCH_LOG;
         if (s->glitch_off != 0 && !m2->sig_in[i] && !m2->sig_comb_w[i])
            flags |= RT_ISIG_GLITCH_LOG;
         if (m2->sig_spec_fb != NULL && m2->sig_spec_fb[i])
            flags |= RT_ISIG_SPEC_FB;
         if (s->arm_evt)
            flags |= RT_ISIG_ARM_EVT;

         mir_value_t bind_res;
         if (s->gen_path != NULL) {
            mir_value_t s_args[] = {
               handle,
               mir_const(inst_mu, t_offset, i),
               mir_build_null(inst_mu, t_ptr),
               mir_const(inst_mu, t_offset, 0),
               mir_const(inst_mu, t_offset, s->a_off),
               mir_const(inst_mu, t_offset,
                         s->two_state ? UINT32_MAX : s->b_off),
               mir_const(inst_mu, t_offset, s->width),
               mir_const(inst_mu, t_offset, s->nelems),
               mir_const(inst_mu, t_offset, flags),
            };
            bind_res = mir_build_fcall(inst_mu,
                                       ident_new("__sv_island_bind_sig"),
                                       t_offset, MIR_NULL_STAMP,
                                       s_args, ARRAY_LEN(s_args));
            mir_build_consume(inst_mu, bind_res);

            const uint64_t kh = island_gen_key_hash_from_path(s->gen_path,
                                                              s->orig_name);
            mir_value_t k_args[] = {
               handle,
               mir_const(inst_mu, t_offset, i),
               mir_const(inst_mu, t_offset, (int64_t)kh),
            };
            bind_res = mir_build_fcall(inst_mu,
                                       ident_new("__sv_island_set_gen_key"),
                                       t_offset, MIR_NULL_STAMP,
                                       k_args, ARRAY_LEN(k_args));
         }
         else {
            int hops = 0;
            mir_value_t var = mir_search_object(inst_mu, s->decl, &hops);
            assert(!mir_is_null(var));
            mir_value_t ptr = hops > 0
               ? mir_build_var_upref(inst_mu, hops, var.id) : var;
            mir_value_t sig_val = mir_build_load(inst_mu, ptr);

            mir_value_t s_args[] = {
               handle,
               mir_const(inst_mu, t_offset, i),
               sig_val,
               mir_const(inst_mu, t_offset, s->a_off),
               mir_const(inst_mu, t_offset,
                         s->two_state ? UINT32_MAX : s->b_off),
               mir_const(inst_mu, t_offset, s->width),
               mir_const(inst_mu, t_offset, s->nelems),
               mir_const(inst_mu, t_offset, flags),
            };
            bind_res = mir_build_fcall(inst_mu,
                                       ident_new("__sv_island_bind_sig"),
                                       t_offset, MIR_NULL_STAMP,
                                       s_args, ARRAY_LEN(s_args));
         }
         mir_build_consume(inst_mu, bind_res);
      }

      for (uint32_t i = 0; i < isl->ncopies; i++) {
         const island_copy_t *cp = &(isl->copies[i]);
         mir_value_t c_args[] = {
            handle,
            mir_const(inst_mu, t_offset, cp->dst),
            mir_const(inst_mu, t_offset, cp->src),
            mir_const(inst_mu, t_offset, cp->exclusive),
         };
         mir_value_t c_res = mir_build_fcall(
            inst_mu, ident_new("__sv_island_set_copy"), t_offset,
            MIR_NULL_STAMP, c_args, ARRAY_LEN(c_args));
         mir_build_consume(inst_mu, c_res);
      }

      uint32_t rt_dom_idx = 0;
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         const vlog_island_dom_m3_t *dm = &(m2->doms[d]);
         if (dm->n_fused_ff == 0 && dm->n_report_live == 0)
            continue;

         const island_domain_t *dom = &(isl->domains[d]);
         mir_value_t cl_args[] = { self };
         mir_value_t ff_cl = mir_build_closure(inst_mu, dm->ff_sym, t_offset,
                                               cl_args, 1);
         const uint32_t edge_flags =
            (dom->clk_posedge ? 1u : 0u) | (dom->rst_posedge ? 2u : 0u);

         mir_value_t d_args[] = {
            handle,
            mir_const(inst_mu, t_offset, rt_dom_idx),
            ff_cl,
            mir_const(inst_mu, t_offset, dom->clk_sig),
            mir_const(inst_mu, t_offset, dom->rst_sig),
            mir_const(inst_mu, t_offset, edge_flags),
            mir_const(inst_mu, t_offset, dm->n_write_sigs),
         };
         mir_value_t add_res =
            mir_build_fcall(inst_mu, ident_new("__sv_island_add_domain"),
                            t_offset, MIR_NULL_STAMP,
                            d_args, ARRAY_LEN(d_args));
         mir_build_consume(inst_mu, add_res);

         if (dom->clk_bit != 0 || dom->rst_bit != 0) {
            mir_value_t b_args[] = {
               handle,
               mir_const(inst_mu, t_offset, rt_dom_idx),
               mir_const(inst_mu, t_offset, dom->clk_bit),
               mir_const(inst_mu, t_offset, dom->rst_bit),
            };
            mir_value_t b_res =
               mir_build_fcall(inst_mu,
                               ident_new("__sv_island_set_domain_bits"),
                               t_offset, MIR_NULL_STAMP,
                               b_args, ARRAY_LEN(b_args));
            mir_build_consume(inst_mu, b_res);
         }

         for (uint32_t j = 0; j < dm->n_write_sigs; j++) {
            mir_value_t w_args[] = {
               handle,
               mir_const(inst_mu, t_offset, rt_dom_idx),
               mir_const(inst_mu, t_offset, dm->write_sigs[j]),
            };
            mir_value_t w_res =
               mir_build_fcall(inst_mu,
                               ident_new("__sv_island_add_domain_write"),
                               t_offset, MIR_NULL_STAMP,
                               w_args, ARRAY_LEN(w_args));
            mir_build_consume(inst_mu, w_res);
         }

         if (dm->n_report_live > 0) {
            mir_value_t sr_args[] = {
               handle,
               mir_const(inst_mu, t_offset, rt_dom_idx),
               mir_const(inst_mu, t_offset, dom->report_hit_off),
               mir_const(inst_mu, t_offset, dom->n_report_hit_words),
               mir_const(inst_mu, t_offset, dm->n_report_live),
            };
            mir_value_t sr_res = mir_build_fcall(
               inst_mu, ident_new("__sv_island_set_domain_reports"),
               t_offset, MIR_NULL_STAMP, sr_args, ARRAY_LEN(sr_args));
            mir_build_consume(inst_mu, sr_res);

            ident_t add_rep_fn = ident_new("__sv_island_add_domain_report");
            ident_t add_read_fn =
               ident_new("__sv_island_add_domain_report_read");
            for (uint32_t r = 0; r < dm->n_report_live; r++) {
               const uint32_t pidx = dm->report_procs[r];
               const island_proc_t *rp = &(isl->procs[pidx]);
               mir_value_t r_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, rt_dom_idx),
                  mir_const(inst_mu, t_offset, r),
                  mir_const(inst_mu, t_offset, m2->report_proc_id[pidx]),
                  mir_const(inst_mu, t_offset, rp->nreads),
               };
               mir_value_t r_res = mir_build_fcall(
                  inst_mu, add_rep_fn, t_offset, MIR_NULL_STAMP,
                  r_args, ARRAY_LEN(r_args));
               mir_build_consume(inst_mu, r_res);

               for (uint32_t j = 0; j < rp->nreads; j++) {
                  mir_value_t rd_args[] = {
                     handle,
                     mir_const(inst_mu, t_offset, rt_dom_idx),
                     mir_const(inst_mu, t_offset, r),
                     mir_const(inst_mu, t_offset, rp->reads[j]),
                  };
                  mir_value_t rd_res = mir_build_fcall(
                     inst_mu, add_read_fn, t_offset, MIR_NULL_STAMP,
                     rd_args, ARRAY_LEN(rd_args));
                  mir_build_consume(inst_mu, rd_res);
               }
            }
         }

         rt_dom_idx++;
      }

      // The inputs of the combinational process or the continuous
      // assignment that writes each variable (not the signals it writes):
      // a value put on the variable from VPI stays until one changes
      // (rt_island_add_comb_read)
      ident_t add_comb_read_fn = ident_new("__sv_island_add_comb_read");
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *ip = &(isl->procs[p]);
         if (!m2->fused_proc[p]
             || (ip->kind != IPROC_COMB && ip->kind != IPROC_ASSIGN))
            continue;
         for (uint32_t w = 0; w < ip->nwrites; w++) {
            vlog_node_t wdecl = isl->sigs[ip->writes[w]].decl;
            if (ip->kind == IPROC_ASSIGN
                && (wdecl == NULL || vlog_kind(wdecl) != V_VAR_DECL))
               continue;   // A net: its drivers' values (island_hold_net)
            for (uint32_t r = 0; r <= ip->nreads; r++) {
               uint32_t ridx = UINT32_MAX;   // The end of the list
               if (r < ip->nreads) {
                  bool own = false;
                  for (uint32_t k = 0; k < ip->nwrites && !own; k++)
                     own = ip->writes[k] == ip->reads[r];
                  if (own)
                     continue;
                  ridx = ip->reads[r];
               }
               mir_value_t cr_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, ip->writes[w]),
                  mir_const(inst_mu, t_offset, ridx),
               };
               mir_value_t cr_res = mir_build_fcall(
                  inst_mu, add_comb_read_fn, t_offset, MIR_NULL_STAMP,
                  cr_args, ARRAY_LEN(cr_args));
               mir_build_consume(inst_mu, cr_res);
            }
         }
      }

      if (m2->n_comb_report_live > 0) {
         mir_value_t sr_args[] = {
            handle,
            mir_const(inst_mu, t_offset, isl->comb_report_hit_off),
            mir_const(inst_mu, t_offset, isl->comb_report_ran_off),
            mir_const(inst_mu, t_offset, isl->n_comb_report_hit_words),
            mir_const(inst_mu, t_offset, m2->n_comb_report_live),
         };
         mir_value_t sr_res = mir_build_fcall(
            inst_mu, ident_new("__sv_island_set_comb_reports"),
            t_offset, MIR_NULL_STAMP, sr_args, ARRAY_LEN(sr_args));
         mir_build_consume(inst_mu, sr_res);

         ident_t add_rep_fn = ident_new("__sv_island_add_comb_report");
         ident_t add_read_fn = ident_new("__sv_island_add_comb_report_read");
         for (uint32_t r = 0; r < m2->n_comb_report_live; r++) {
            const uint32_t pidx = m2->comb_report_procs[r];
            const island_proc_t *rp = &(isl->procs[pidx]);
            mir_value_t r_args[] = {
               handle,
               mir_const(inst_mu, t_offset, r),
               mir_const(inst_mu, t_offset, m2->report_proc_id[pidx]),
               mir_const(inst_mu, t_offset, rp->nreads),
               mir_const(inst_mu, t_offset,
                         rp->guard_star ? 0u : rp->guard_off),
            };
            mir_value_t r_res = mir_build_fcall(
               inst_mu, add_rep_fn, t_offset, MIR_NULL_STAMP,
               r_args, ARRAY_LEN(r_args));
            mir_build_consume(inst_mu, r_res);

            for (uint32_t j = 0; j < rp->nreads; j++) {
               mir_value_t rd_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, r),
                  mir_const(inst_mu, t_offset, rp->reads[j]),
               };
               mir_value_t rd_res = mir_build_fcall(
                  inst_mu, add_read_fn, t_offset, MIR_NULL_STAMP,
                  rd_args, ARRAY_LEN(rd_args));
               mir_build_consume(inst_mu, rd_res);
            }
         }
      }

      vlog_island_emit_dead_claims(m2, inst_mu, self);

      if (m2->n_ccone_live > 0) {
         mir_value_t sc_args[] = {
            handle,
            mir_const(inst_mu, t_offset, m2->shadow_bytes),
            mir_const(inst_mu, t_offset, m2->n_shadow_sigs),
            mir_const(inst_mu, t_offset, m2->n_ccone_live),
         };
         mir_value_t sc_res = mir_build_fcall(
            inst_mu, ident_new("__sv_island_set_ccones"), t_offset,
            MIR_NULL_STAMP, sc_args, ARRAY_LEN(sc_args));
         mir_build_consume(inst_mu, sc_res);

         ident_t add_sh_fn = ident_new("__sv_island_add_shadow_copy");
         for (uint32_t k = 0; k < m2->n_shadow_sigs; k++) {
            const uint32_t sidx = m2->shadow_sigs[k];
            vlog_node_t sdecl = m2->shadow_sampled_decls[k];
            mir_value_t samp_val = MIR_NULL_VALUE;
            if (sdecl != NULL) {
               int shops = 0;
               mir_value_t svar = mir_search_object(inst_mu, sdecl, &shops);
               if (!mir_is_null(svar)) {
                  mir_value_t sptr = shops > 0
                     ? mir_build_var_upref(inst_mu, shops, svar.id) : svar;
                  if (mir_points_to(inst_mu, sptr, MIR_TYPE_SIGNAL))
                     samp_val = mir_build_load(inst_mu, sptr);
               }
            }
            if (!mir_is_null(samp_val)) {
               mir_value_t sh_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, k),
                  mir_const(inst_mu, t_offset, sidx),
                  mir_const(inst_mu, t_offset, m2->shadow_a_off[sidx]),
                  mir_const(inst_mu, t_offset, m2->shadow_b_off[sidx]),
                  samp_val,
               };
               mir_value_t sh_res = mir_build_fcall(
                  inst_mu, add_sh_fn, t_offset, MIR_NULL_STAMP,
                  sh_args, ARRAY_LEN(sh_args));
               mir_build_consume(inst_mu, sh_res);
            }
            else {
               mir_value_t sh_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, k),
                  mir_const(inst_mu, t_offset, sidx),
                  mir_const(inst_mu, t_offset, m2->shadow_a_off[sidx]),
                  mir_const(inst_mu, t_offset, m2->shadow_b_off[sidx]),
                  mir_build_null(inst_mu, t_ptr),
                  mir_const(inst_mu, t_offset, 0),
               };
               mir_value_t sh_res = mir_build_fcall(
                  inst_mu, add_sh_fn, t_offset, MIR_NULL_STAMP,
                  sh_args, ARRAY_LEN(sh_args));
               mir_build_consume(inst_mu, sh_res);
            }
         }

         ident_t add_cc_fn = ident_new("__sv_island_add_ccone");
         ident_t set_df_fn = ident_new("__sv_island_set_ccone_disable_flag");
         ident_t set_de_fn = ident_new("__sv_island_set_ccone_dis_eval");
         ident_t add_ds_fn = ident_new("__sv_island_add_ccone_dis_sig");
         uint32_t rt_cc_idx = 0;
         for (uint32_t c = 0; c < isl->nccones; c++) {
            const vlog_island_ccone_m5_t *mc5 = &(m2->ccones[c]);
            if (!mc5->live)
               continue;
            const island_ccone_t *cc = &(isl->ccones[c]);
            uint32_t cflags = 0;
            if (cc->clk_posedge)
               cflags |= RT_ICCONE_CLK_POSEDGE;
            if (cc->has_disable)
               cflags |= RT_ICCONE_HAS_DISABLE;
            if (mc5->disable_in_engine)
               cflags |= RT_ICCONE_DISABLE_IN_ENGINE;
            if (cc->has_pass_action)
               cflags |= RT_ICCONE_HAS_PASS_ACTION;
            if (cc->is_cover)
               cflags |= RT_ICCONE_IS_COVER;

            mir_value_t cl_args[] = { self };
            mir_value_t eval_cl = mir_build_closure(inst_mu, mc5->eval_sym,
                                                    t_offset, cl_args, 1);
            mir_value_t hist_cl = mc5->hist_init_sym != NULL
               ? mir_build_closure(inst_mu, mc5->hist_init_sym, t_offset,
                                   cl_args, 1)
               : mir_const(inst_mu, t_offset, 0);

            mir_value_t cc_args[] = {
               handle,
               mir_const(inst_mu, t_offset, rt_cc_idx),
               mir_const(inst_mu, t_offset, cc->proc_id),
               mir_const(inst_mu, t_offset, cc->clk_sig),
               mir_const(inst_mu, t_offset, cflags),
               eval_cl,
               hist_cl,
               mir_const(inst_mu, t_offset, mc5->hist_bytes),
               mir_const(inst_mu, t_offset, mc5->dis_sig_idx),
            };
            mir_value_t cc_res = mir_build_fcall(
               inst_mu, add_cc_fn, t_offset, MIR_NULL_STAMP,
               cc_args, ARRAY_LEN(cc_args));
            mir_build_consume(inst_mu, cc_res);

            if (cc->has_disable && !mc5->disable_in_engine
                && cc->disable_flag_decl != NULL) {
               int dshops = 0;
               mir_value_t dfvar = mir_search_object(inst_mu,
                                                     cc->disable_flag_decl,
                                                     &dshops);
               assert(!mir_is_null(dfvar));
               mir_value_t dfptr = dshops > 0
                  ? mir_build_var_upref(inst_mu, dshops, dfvar.id) : dfvar;
               mir_value_t df_val = mir_build_load(inst_mu, dfptr);
               mir_value_t df_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, rt_cc_idx),
                  df_val,
               };
               mir_value_t df_res = mir_build_fcall(
                  inst_mu, set_df_fn, t_offset, MIR_NULL_STAMP,
                  df_args, ARRAY_LEN(df_args));
               mir_build_consume(inst_mu, df_res);
            }

            if (mc5->disable_in_engine && mc5->dis_eval_sym != NULL) {
               mir_value_t de_cl = mir_build_closure(inst_mu, mc5->dis_eval_sym,
                                                     t_offset, cl_args, 1);
               mir_value_t de_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, rt_cc_idx),
                  de_cl,
               };
               mir_value_t de_res = mir_build_fcall(
                  inst_mu, set_de_fn, t_offset, MIR_NULL_STAMP,
                  de_args, ARRAY_LEN(de_args));
               mir_build_consume(inst_mu, de_res);
            }

            for (uint32_t k = 0; k < cc->ndisable_decls; k++) {
               mir_value_t ds_args[] = {
                  handle,
                  mir_const(inst_mu, t_offset, rt_cc_idx),
                  mir_const(inst_mu, t_offset, cc->disable_sigs[k]),
               };
               mir_value_t ds_res = mir_build_fcall(
                  inst_mu, add_ds_fn, t_offset, MIR_NULL_STAMP,
                  ds_args, ARRAY_LEN(ds_args));
               mir_build_consume(inst_mu, ds_res);
            }

            rt_cc_idx++;
         }
      }

      if (m2->spec)
         vlog_island_emit_variant_init(m2, inst_mu, self, handle);

      mir_value_t f_args[] = { handle };
      mir_value_t fin_res =
         mir_build_fcall(inst_mu, ident_new("__sv_island_finish"),
                         t_offset, MIR_NULL_STAMP,
                         f_args, ARRAY_LEN(f_args));
      mir_build_consume(inst_mu, fin_res);
   }

   if (ctx->n_claimed_helper_ids > 0) {
      ident_t claim_fn = ident_new("__sv_engine_claim_proc");
      for (uint32_t i = 0; i < ctx->n_claimed_helper_ids; i++) {
         mir_value_t c_args[] = {
            self,
            mir_const(inst_mu, t_offset, ctx->claimed_helper_ids[i]),
         };
         mir_value_t c_res = mir_build_fcall(inst_mu, claim_fn, t_offset,
                                             MIR_NULL_STAMP, c_args,
                                             ARRAY_LEN(c_args));
         mir_build_consume(inst_mu, c_res);
      }
   }
}

// A speculative variant of an island function is lowered the first time
// the runtime calls it: most islands never call "$ah" and some are never
// promoted.  The specialised copies of the processes and signals of
// generate blocks (expand_gen_node) live in the arena of the lowering: they
// are deferred too when the lowering at the start of a run keeps that arena
// (vlog_island_lower_lazy_gen, vlog_island_lower_keep_arena), and lowered
// at once otherwise (elaboration frees what the design does not reference).
// NVC_DUMP_ISLANDS lowers them all at once.
typedef struct {
   vlog_island_lower_ctx_t *ctx;
   vlog_node_t              body;
   ident_t                  qual;
   uint32_t                 island;
   int                      dom;    // Flip-flop domain or -1 for comb
   vlog_island_spec_t       spec;
} vlog_island_lazy_t;

static hash_t     *lazy_map;    // Function name to vlog_island_lazy_t
static nvc_lock_t  lazy_lock;
static bool        lazy_gen;    // A deferred variant reads generate copies
static bool        lazy_gen_ok; // vlog_island_lower_lazy_gen
static bool        eager_variants;   // Materialise $a/$ah up front for persist
static __thread bool tls_lazy_gen = false;

static void vlog_island_ctx_release(vlog_island_lower_ctx_t *ctx);

static mir_unit_t *vlog_island_build_variant(mir_context_t *mc,
                                             vlog_island_lower_ctx_t *ctx,
                                             vlog_node_t body, ident_t qual,
                                             uint32_t ii, int dom,
                                             vlog_island_spec_t spec,
                                             ident_t name)
{
   const vlog_island_m2_t *m2 = &(ctx->islands[ii]);
   if (dom < 0)
      return vlog_lower_island_comb_unit(mc, body, qual, name, m2->isl,
                                         m2->fused_proc, m2->report_proc,
                                         m2->comb_shared, spec);
   else
      return vlog_lower_island_ff_unit(mc, body, qual, name, m2->isl, dom,
                                       m2->fused_proc, m2->report_proc,
                                       m2->doms[dom].shared, spec);
}

static void vlog_island_lazy_build(mir_unit_t *mu, object_t *obj)
{
   SCOPED_LOCK(lazy_lock);
   (void)obj;

   ident_t name = mir_get_unit_name(mu);
   vlog_island_lazy_t *lz = hash_get(lazy_map, name);
   assert(lz != NULL);

   // Built under another name: the deferred one is still registered
   mir_context_t *mc = mir_get_context(mu);
   ident_t tmp_name = ident_prefix(name, ident_new("lazy"), '$');
   mir_unit_t *real = vlog_island_build_variant(mc, lz->ctx, lz->body,
                                                lz->qual, lz->island, lz->dom,
                                                lz->spec, tmp_name);
   mir_unit_move(mu, real);

   hash_put(lazy_map, name, NULL);
   vlog_island_ctx_release(lz->ctx);
   free(lz);
}

static void vlog_island_lower_variant(mir_context_t *mc,
                                      vlog_island_lower_ctx_t *ctx,
                                      vlog_node_t body, ident_t qual,
                                      uint32_t ii, int dom,
                                      vlog_island_spec_t spec, ident_t name)
{
   const vlog_island_m2_t *m2 = &(ctx->islands[ii]);
   bool gen = false;
   for (uint32_t p = 0; p < m2->isl->nprocs && !gen; p++)
      gen = (m2->fused_proc[p]
             || (m2->report_proc != NULL && m2->report_proc[p]))
         && m2->isl->procs[p].from_gen;
   for (uint32_t i = 0; i < m2->isl->nsigs && !gen; i++)
      gen = m2->isl->sigs[i].gen_path != NULL;

   if (atomic_load(&eager_variants) || opt_get_int(OPT_DUMP_ISLANDS)
       || (gen && !atomic_load(&lazy_gen_ok))) {
      mir_put_unit(mc, vlog_island_build_variant(mc, ctx, body, qual, ii,
                                                 dom, spec, name));
      return;
   }

   SCOPED_LOCK(lazy_lock);

   if (lazy_map == NULL)
      lazy_map = hash_new(256);
   else if (hash_get(lazy_map, name) != NULL)
      return;

   vlog_island_lazy_t *lz = xmalloc(sizeof(vlog_island_lazy_t));
   lz->ctx    = ctx;
   lz->body   = body;
   lz->qual   = qual;
   lz->island = ii;
   lz->dom    = dom;
   lz->spec   = spec;
   hash_put(lazy_map, name, lz);

   lazy_gen |= gen;
   if (gen)
      tls_lazy_gen = true;

   atomic_add(&(ctx->refs), 1);
   mir_defer(mc, name, NULL, MIR_UNIT_FUNCTION, vlog_island_lazy_build,
             vlog_to_object(body));
}

void vlog_island_lower_emit_funcs(vlog_island_lower_ctx_t *ctx,
                                  mir_context_t *mc, vlog_node_t body,
                                  ident_t qual)
{
   if (ctx == NULL)
      return;

   for (uint32_t ii = 0; ii < ctx->plan->nislands; ii++) {
      const vlog_island_m2_t *m2 = &(ctx->islands[ii]);
      if ((m2->n_fused_comb > 0 || m2->n_comb_report_live > 0)
          && m2->emit_comb) {
         vlog_lower_island_comb_fn(mc, body, qual, m2->eval_sym,
                                   m2->isl, m2->fused_proc, m2->report_proc,
                                   m2->comb_shared, VLOG_ISLAND_SPEC_NONE);
         if (m2->spec) {
            vlog_island_lower_variant(mc, ctx, body, qual, ii, -1,
                                      VLOG_ISLAND_SPEC_UNCHECKED,
                                      m2->eval_sym_a);
            vlog_island_lower_variant(mc, ctx, body, qual, ii, -1,
                                      VLOG_ISLAND_SPEC_CHECKED,
                                      m2->eval_sym_ah);
         }
      }

      if (m2->reset_eval_sym != NULL && m2->emit_reset_comb)
         vlog_lower_island_reset_comb_fn(mc, body, qual, m2->reset_eval_sym,
                                         m2->isl, m2->fused_proc,
                                         m2->report_proc,
                                         m2->reset_comb_shared);

      for (uint32_t d = 0; m2->doms != NULL && d < m2->isl->ndomains; d++) {
         const vlog_island_dom_m3_t *dm = &(m2->doms[d]);
         if ((dm->n_fused_ff == 0 && dm->n_report_live == 0) || !dm->emit_fn)
            continue;
         vlog_lower_island_ff_fn(mc, body, qual, dm->ff_sym, m2->isl, d,
                                 m2->fused_proc, m2->report_proc, dm->shared,
                                 VLOG_ISLAND_SPEC_NONE);
         if (m2->spec) {
            vlog_island_lower_variant(mc, ctx, body, qual, ii, d,
                                      VLOG_ISLAND_SPEC_UNCHECKED,
                                      dm->ff_sym_a);
            vlog_island_lower_variant(mc, ctx, body, qual, ii, d,
                                      VLOG_ISLAND_SPEC_CHECKED,
                                      dm->ff_sym_ah);
         }
      }

      for (uint32_t c = 0; m2->ccones != NULL && c < m2->isl->nccones; c++) {
         const vlog_island_ccone_m5_t *mc5 = &(m2->ccones[c]);
         if (!mc5->live)
            continue;
         const vlog_ccone_eval_cfg_t cfg = {
            .isl          = m2->isl,
            .ccone        = &(m2->isl->ccones[c]),
            .shadow_a_off = m2->shadow_a_off,
            .shadow_b_off = m2->shadow_b_off,
            .hist_a_off   = mc5->hist_a_off,
            .hist_b_off   = mc5->hist_b_off,
         };
         if (mc5->emit_eval && mc5->eval_sym != NULL)
            mir_put_unit(mc, vlog_lower_island_ccone_eval_unit(
                            mc, body, qual, mc5->eval_sym, &cfg,
                            mc5->eval_shared));
         if (mc5->emit_hist_init && mc5->hist_init_sym != NULL)
            mir_put_unit(mc, vlog_lower_island_ccone_hist_init_unit(
                            mc, body, qual, mc5->hist_init_sym, &cfg,
                            mc5->hist_init_shared));
         if (mc5->emit_dis_eval && mc5->dis_eval_sym != NULL)
            mir_put_unit(mc, vlog_lower_island_ccone_disable_unit(
                            mc, body, qual, mc5->dis_eval_sym, &cfg,
                            mc5->dis_eval_shared));
      }
   }
}

// The lowering that follows may defer the variants of islands with generate
// block processes or signals: its caller keeps the arena of the lowering
// for the run if vlog_island_lower_keep_arena then says so
void vlog_island_lower_lazy_gen(bool allow)
{
   SCOPED_LOCK(lazy_lock);
   atomic_store(&lazy_gen_ok, allow);
}

void vlog_island_lower_eager_variants(bool eager)
{
   SCOPED_LOCK(lazy_lock);
   atomic_store(&eager_variants, eager);
}

// The design is lowered again in a new MIR context (--sv-engine=auto with
// -e and -r in one command): the variants deferred in the old one are never
// built and must be deferred again
void vlog_island_lower_forget(void)
{
   SCOPED_LOCK(lazy_lock);
   atomic_store(&eager_variants, false);

   if (lazy_map == NULL)
      return;

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(lazy_map, &it, &key, &value); ) {
      vlog_island_lazy_t *lz = value;
      if (lz != NULL) {
         vlog_island_ctx_release(lz->ctx);
         free(lz);
      }
   }

   hash_free(lazy_map);
   lazy_map = NULL;
   lazy_gen = false;
}

// The arena that holds the copies of generate block processes and signals
// must stay: a deferred variant lowered later reads them
bool vlog_island_lower_keep_arena(void)
{
   SCOPED_LOCK(lazy_lock);
   return lazy_gen;
}

bool vlog_island_lower_thread_kept_arena(void)
{
   return tls_lazy_gen;
}

void vlog_island_lower_reset_thread_kept_arena(void)
{
   tls_lazy_gen = false;
}

void vlog_island_lower_free(vlog_island_lower_ctx_t *ctx)
{
   if (ctx == NULL)
      return;

   SCOPED_LOCK(lazy_lock);
   vlog_island_ctx_release(ctx);
}

static void vlog_island_ctx_release(vlog_island_lower_ctx_t *ctx)
{
   if (--(ctx->refs) > 0)
      return;

   for (uint32_t ii = 0; ii < ctx->plan->nislands; ii++) {
      const vlog_island_m2_t *m2 = &(ctx->islands[ii]);
      if (m2->doms != NULL) {
         for (uint32_t d = 0; d < m2->isl->ndomains; d++) {
            free(m2->doms[d].write_sigs);
            free(m2->doms[d].report_procs);
            free(m2->doms[d].ff_key);
         }
         free(m2->doms);
      }
      if (m2->ccones != NULL) {
         for (uint32_t c = 0; c < m2->isl->nccones; c++) {
            free(m2->ccones[c].hist_a_off);
            free(m2->ccones[c].hist_b_off);
            free(m2->ccones[c].eval_key);
            free(m2->ccones[c].hist_init_key);
            free(m2->ccones[c].dis_eval_key);
         }
         free(m2->ccones);
      }
      free(m2->shadow_a_off);
      free(m2->shadow_b_off);
      free(m2->shadow_sigs);
      free(m2->shadow_sampled_decls);
      free(m2->comb_key);
      free(m2->reset_comb_key);
      free(m2->fused_proc);
      free(m2->report_proc);
      free(m2->report_proc_id);
      free(m2->comb_report_procs);
      free(m2->sig_in);
      free(m2->sig_out);
      free(m2->sig_comb_w);
      free(m2->sig_comb_r);
      free(m2->sig_proc_w);
      free(m2->sig_late);
      free(m2->sig_ext_w);
      free(m2->sig_spec_fb);
   }
   free(ctx->islands);
   if (ctx->fused_stmts != NULL)
      hset_free(ctx->fused_stmts);
   if (ctx->owned_ccone_stmts != NULL)
      hset_free(ctx->owned_ccone_stmts);
   if (ctx->owned_helper_stmts != NULL)
      hset_free(ctx->owned_helper_stmts);
   free(ctx->claimed_helper_ids);
   vlog_island_plan_free(ctx->plan);
   free(ctx);
}
