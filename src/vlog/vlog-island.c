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
#include "hash.h"
#include "ident.h"
#include "object.h"
#include "option.h"
#include "rt/island.h"
#include "rt/sva.h"
#include "svsim/svsim-plan.h"
#include "thread.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static __thread vlog_find_mod_fn_t island_find_mod = NULL;
static __thread void *island_find_mod_ctx = NULL;
static __thread vlog_node_t island_find_body = NULL;
static __thread vlog_node_t last_analyzed_body = NULL;
static __thread bool last_analyzed_is_mixed = false;

vlog_node_t vlog_island_inst_mod(vlog_node_t list, vlog_node_t inst)
{
   return island_find_mod != NULL
      ? (*island_find_mod)(list, inst, island_find_mod_ctx) : NULL;
}

void vlog_island_set_find_mod(vlog_find_mod_fn_t fn, void *ctx)
{
   island_find_mod = fn;
   island_find_mod_ctx = ctx;
   if (fn == NULL) {
      island_find_body = NULL;
      last_analyzed_body = NULL;
      last_analyzed_is_mixed = false;
   }
}

void vlog_island_set_find_body(vlog_node_t body)
{
   island_find_body = body;
}

vlog_node_t vlog_island_find_body(void)
{
   return island_find_body;
}

bool vlog_island_body_is_mixed(vlog_node_t body)
{
   return body != NULL && body == last_analyzed_body && last_analyzed_is_mixed;
}

typedef struct {
   vlog_node_t               decl;
   vlog_node_t               orig_decl;
   vlog_node_t               port;
   ident_t                   name;
   ident_t                   gen_path;
   ident_t                   orig_name;
   uint32_t                  width;
   uint32_t                  nelems;
   bool                      two_state;
   bool                      eligible;
   bool                      is_gen_local;
   bool                      is_external;
   bool                      is_inout;
   bool                      is_input_port;
   bool                      is_output_port;
   bool                      ext_read;
   bool                      ext_written;
   bool                      level_watched;
   uint32_t                  driver_count;
   uint32_t                  init_write_count;
   vlog_node_t               tri_pull_stmt;
   island_sig_eject_reason_t eject_reason;
} sig_meta_t;

typedef struct {
   uint32_t sig_idx;
   uint64_t bit_lo;
   uint64_t bit_hi;
} sv_write_range_t;

typedef struct {
   vlog_node_t stmt;
   vlog_node_t orig_stmt;
} gen_proc_item_t;

typedef struct {
   vlog_node_t                stmt;
   vlog_node_t                orig_stmt;
   bool                       eligible;
   bool                       from_gen;
   island_proc_kind_t         kind;
   island_proc_eject_reason_t eject_reason;
   uint32_t                   node_count;
   A(uint32_t)                reads;
   A(uint32_t)                writes;
   A(sv_write_range_t)        write_ranges;
   int                        clk_sig_idx;   // Index into sig_metas[]
   uint32_t                   clk_bit;       // MSB-first bit index in clk_sig
   bool                       clk_posedge;
   int                        rst_sig_idx;   // Index into sig_metas[] or -1
   uint32_t                   rst_bit;       // MSB-first bit index in rst_sig
   bool                       rst_posedge;
   bool                       report_dead;
   bool                       report_comb;
   bool                       delayed;
   bool                       init;         // See island_proc_t
   bool                       has_nba;      // See island_proc_t
   bool                       is_tri_pull;
   bool                       elided_pull_proc;
   vlog_node_t                elided_pull;  // See island_proc_t
   A(uint32_t)                dly_writes;   // See island_proc_t
   int                        island_idx;
} proc_meta_t;

typedef struct {
   vlog_node_t        body;
   bool               is_mixed;
   sig_meta_t        *sigs;
   uint32_t           nsigs;
   uint32_t           cap_sigs;
   hash_t            *decl_map;      // vlog_node_t -> (void *)(uintptr_t)(idx + 1)
   proc_meta_t       *procs;
   uint32_t           nprocs;
   uint32_t           cap_procs;
   A(gen_proc_item_t) gen_procs;
   A(vlog_node_t)     gen_ext_stmts;
   hset_t            *expanded_gens;
   hash_t            *gen_orig_map;
   bool               flat;             // One island, no size budget
   hset_t            *init_stmts;       // Initial blocks of init_block_ok
   bool               gen_ccone;        // C-cone-only generate-body analysis
   bool               no_assert_report; // Keep immediate assert/assume in kernel
   A(island_replay_t)    replays;
   A(island_ff_staged_t) ff_staged;
} analyze_ctx_t;

const char *vlog_island_sig_eject_str(island_sig_eject_reason_t r)
{
   switch (r) {
   case ISIG_EJ_NONE:             return "none";
   case ISIG_EJ_MULTI_DRIVER:     return "multi_driver";
   case ISIG_EJ_INOUT_PORT:       return "inout_port";
   case ISIG_EJ_NETTYPE:          return "nettype";
   case ISIG_EJ_ALIAS:            return "alias";
   case ISIG_EJ_FORCE_TARGET:     return "force_target";
   case ISIG_EJ_HIER_REF:         return "hier_ref";
   case ISIG_EJ_DYNAMIC_TYPE:     return "dynamic_type";
   case ISIG_EJ_REAL_TYPE:        return "real_type";
   case ISIG_EJ_MIXED_PORT:       return "mixed_vhdl_port";
   case ISIG_EJ_SHARED_EJECTED:   return "shared_ejected";
   case ISIG_EJ_UNSUPPORTED_TYPE: return "unsupported_type";
   case ISIG_EJ_FORCE_HELD:       return "force_held";
   default:                       return "unknown";
   }
}

const char *vlog_island_proc_eject_str(island_proc_eject_reason_t r)
{
   switch (r) {
   case IPROC_EJ_NONE:                return "none";
   case IPROC_EJ_INITIAL:             return "initial";
   case IPROC_EJ_FINAL:               return "final";
   case IPROC_EJ_DELAY:               return "delay";
   case IPROC_EJ_EVENT_OR_WAIT:       return "event_or_wait";
   case IPROC_EJ_FORK_JOIN:           return "fork_join";
   case IPROC_EJ_FORCE_RELEASE:       return "force_release";
   case IPROC_EJ_SVA_HELPER:          return "sva_helper";
   case IPROC_EJ_SVA_KERNEL:          return "sva_kernel";
   case IPROC_EJ_REPORT:              return "report";
   case IPROC_EJ_SYSCALL:             return "syscall";
   case IPROC_EJ_UNSUPPORTED_STMT:    return "unsupported_stmt";
   case IPROC_EJ_UNSUPPORTED_EXPR:    return "unsupported_expr";
   case IPROC_EJ_HIER_REF:            return "hier_ref";
   case IPROC_EJ_DYNAMIC_OP:          return "dynamic_op";
   case IPROC_EJ_MULTI_CLOCK:         return "multi_clock";
   case IPROC_EJ_NON_RTL_SENSITIVITY: return "non_rtl_sensitivity";
   case IPROC_EJ_MIXED_ASSIGN_IN_FF:  return "mixed_assign_in_ff";
   case IPROC_EJ_LATCH:               return "latch";
   case IPROC_EJ_GATE_OR_UDP:         return "gate_or_udp";
   case IPROC_EJ_MULTI_DRIVER_TARGET: return "multi_driver_target";
   case IPROC_EJ_TOO_LARGE:           return "too_large";
   default:                           return "unknown";
   }
}

static vlog_node_t unwrap_decl(vlog_node_t d)
{
   if (d != NULL && vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      return vlog_ref(d);
   return d;
}

static int find_sig_idx(const analyze_ctx_t *ctx, vlog_node_t d)
{
   d = unwrap_decl(d);
   if (d == NULL)
      return -1;
   uintptr_t v = (uintptr_t)hash_get(ctx->decl_map, d);
   return v == 0 ? -1 : (int)(v - 1);
}

// Counts the non-blocking assignment sites of each signal in the
// flip-flop processes of an island: a register with more than one (or one
// in a loop) may be assigned several times in one time step and gets an
// overwritten value log (RT_ISIG_GLITCH_LOG in rt/island.h)
typedef struct {
   const analyze_ctx_t *ctx;
   uint8_t                   *sites;
   uint8_t                    weight;
} nba_count_ctx_t;

static void nba_count_target(nba_count_ctx_t *nc, vlog_node_t lhs)
{
   for (;;) {
      switch (vlog_kind(lhs)) {
      case V_BIT_SELECT:
      case V_PART_SELECT:
      case V_MEMBER_REF:
         lhs = vlog_value(lhs);
         continue;
      case V_CONCAT:
         for (unsigned i = 0; i < vlog_params(lhs); i++)
            nba_count_target(nc, vlog_param(lhs, i));
         return;
      case V_REF:
         if (vlog_has_ref(lhs)) {
            const int idx = find_sig_idx(nc->ctx, vlog_ref(lhs));
            if (idx >= 0)
               nc->sites[idx] = MIN(255, nc->sites[idx] + nc->weight);
         }
         return;
      default:
         return;
      }
   }
}

static void nba_count_cb(vlog_node_t v, void *context)
{
   // An assignment with an intra-assignment delay updates its target in a
   // later time step, on its own (island_proc_t dly_writes)
   if (!vlog_has_delay(v))
      nba_count_target(context, vlog_target(v));
}

static void nba_count_loop_cb(vlog_node_t v, void *context)
{
   // A site in a loop may run more than once
   vlog_visit_only(v, nba_count_cb, context, V_NBASSIGN);
}

// The most non-blocking assignments to signal IDX that one activation of
// STMT can run: the branches of an if or case statement exclude each other,
// a loop may repeat
static int nba_path_count(const analyze_ctx_t *ctx, vlog_node_t v, int idx)
{
   if (v == NULL)
      return 0;

   switch (vlog_kind(v)) {
   case V_NBASSIGN:
      if (vlog_has_delay(v))
         return 0;   // Updates in a later time step (nba_count_cb)
      else {
         uint8_t site = 0;
         // Count the parts of the target that are IDX
         vlog_node_t lhs = vlog_target(v);
         A(vlog_node_t) work = AINIT;
         APUSH(work, lhs);
         while (work.count > 0) {
            vlog_node_t t = work.items[--work.count];
            switch (vlog_kind(t)) {
            case V_BIT_SELECT:
            case V_PART_SELECT:
            case V_MEMBER_REF:
               APUSH(work, vlog_value(t));
               break;
            case V_CONCAT:
               for (unsigned i = 0; i < vlog_params(t); i++)
                  APUSH(work, vlog_param(t, i));
               break;
            case V_REF:
               if (vlog_has_ref(t) && find_sig_idx(ctx, vlog_ref(t)) == idx)
                  site++;
               break;
            default:
               break;
            }
         }
         ACLEAR(work);
         return site;
      }
   case V_ALWAYS:
   case V_INITIAL:
   case V_SEQ_BLOCK:
   case V_TIMING:
      {
         int sum = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++)
            sum += nba_path_count(ctx, vlog_stmt(v, i), idx);
         return sum;
      }
   case V_IF:
      {
         int most = 0;
         for (unsigned i = 0; i < vlog_conds(v); i++) {
            vlog_node_t c = vlog_cond(v, i);
            int sum = 0;
            for (unsigned j = 0; j < vlog_stmts(c); j++)
               sum += nba_path_count(ctx, vlog_stmt(c, j), idx);
            most = MAX(most, sum);
         }
         return most;
      }
   case V_CASE:
      {
         int most = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++) {
            vlog_node_t item = vlog_stmt(v, i);
            int sum = 0;
            for (unsigned j = 0; j < vlog_stmts(item); j++)
               sum += nba_path_count(ctx, vlog_stmt(item, j), idx);
            most = MAX(most, sum);
         }
         return most;
      }
   case V_FOR_LOOP:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREACH:
   case V_FOREVER:
      {
         int sum = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++)
            sum += nba_path_count(ctx, vlog_stmt(v, i), idx);
         return sum > 0 ? 2 : 0;   // May run more than once
      }
   default:
      return 0;
   }
}

static int comb_write_path_count(const analyze_ctx_t *ctx, vlog_node_t v,
                                 int idx)
{
   if (v == NULL)
      return 0;

   switch (vlog_kind(v)) {
   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
   case V_ASSIGN:
      {
         int site = 0;
         A(vlog_node_t) work = AINIT;
         APUSH(work, vlog_target(v));
         while (work.count > 0) {
            vlog_node_t t = work.items[--work.count];
            switch (vlog_kind(t)) {
            case V_BIT_SELECT:
            case V_PART_SELECT:
            case V_MEMBER_REF:
               APUSH(work, vlog_value(t));
               break;
            case V_CONCAT:
               for (unsigned i = 0; i < vlog_params(t); i++)
                  APUSH(work, vlog_param(t, i));
               break;
            case V_REF:
               if (vlog_has_ref(t) && find_sig_idx(ctx, vlog_ref(t)) == idx)
                  site++;
               break;
            default:
               break;
            }
         }
         ACLEAR(work);
         return site;
      }
   case V_ALWAYS:
   case V_INITIAL:
   case V_SEQ_BLOCK:
   case V_TIMING:
   case V_FOR_INIT:
   case V_FOR_STEP:
      {
         int sum = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++)
            sum += comb_write_path_count(ctx, vlog_stmt(v, i), idx);
         return sum;
      }
   case V_IF:
      {
         int most = 0;
         for (unsigned i = 0; i < vlog_conds(v); i++) {
            vlog_node_t c = vlog_cond(v, i);
            int sum = 0;
            for (unsigned j = 0; j < vlog_stmts(c); j++)
               sum += comb_write_path_count(ctx, vlog_stmt(c, j), idx);
            most = MAX(most, sum);
         }
         return most;
      }
   case V_CASE:
      {
         int most = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++) {
            vlog_node_t item = vlog_stmt(v, i);
            int sum = 0;
            for (unsigned j = 0; j < vlog_stmts(item); j++)
               sum += comb_write_path_count(ctx, vlog_stmt(item, j), idx);
            most = MAX(most, sum);
         }
         return most;
      }
   case V_FOR_LOOP:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREACH:
   case V_FOREVER:
      {
         int sum = 0;
         if (vlog_kind(v) == V_FOR_LOOP) {
            if (vlog_has_left(v))
               sum += comb_write_path_count(ctx, vlog_left(v), idx);
            if (vlog_has_right(v))
               sum += comb_write_path_count(ctx, vlog_right(v), idx);
         }
         for (unsigned i = 0; i < vlog_stmts(v); i++)
            sum += comb_write_path_count(ctx, vlog_stmt(v, i), idx);
         return sum > 0 ? 2 : 0;   // May run more than once
      }
   case V_EMPTY:
   case V_VAR_DECL:
   case V_LOCALPARAM:
   case V_PARAM_DECL:
   case V_TYPE_DECL:
      return 0;
   default:
      return 2;
   }
}

static void count_nba_sites(const analyze_ctx_t *ctx, vlog_node_t stmt,
                            uint8_t *sites)
{
   // Sites of this process alone, then the most of them one activation
   // can run (branches that exclude each other do not both run)
   uint8_t *local LOCAL = xcalloc_array(MAX(1u, ctx->nsigs), sizeof(uint8_t));
   nba_count_ctx_t nc = { .ctx = ctx, .sites = local, .weight = 1 };
   vlog_visit_only(stmt, nba_count_cb, &nc, V_NBASSIGN);
   static const vlog_kind_t loops[] = {
      V_FOR_LOOP, V_WHILE, V_DO_WHILE, V_REPEAT, V_FOREACH, V_FOREVER,
   };
   nc.weight = 2;
   for (size_t i = 0; i < ARRAY_LEN(loops); i++)
      vlog_visit_only(stmt, nba_count_loop_cb, &nc, loops[i]);

   for (unsigned i = 0; i < ctx->nsigs; i++) {
      if (local[i] > 1)
         local[i] = MIN(255, nba_path_count(ctx, stmt, (int)i));
      sites[i] = MIN(255, sites[i] + local[i]);
   }
}

static void mark_sig_external(sig_meta_t *s, island_sig_eject_reason_t reason)
{
   s->is_external = true;
   if (s->eject_reason == ISIG_EJ_NONE)
      s->eject_reason = reason;
}

static bool sig_type_is_two_state(vlog_node_t type)
{
   if (type == NULL)
      return false;
   if (vlog_kind(type) == V_ENUM_DECL) {
      if (!vlog_has_type(type))
         return true;
      return sig_type_is_two_state(vlog_get_type(vlog_type(type)));
   }
   if (vlog_kind(type) == V_TYPE_DECL)
      return sig_type_is_two_state(vlog_type(type));
   return vlog_is_two_state(type);
}

static bool sig_type_is_nettype(vlog_node_t decl)
{
   if (vlog_kind(decl) == V_VAR_DECL && (vlog_flags(decl) & VLOG_F_USERNET))
      return true;
   if (!vlog_has_type(decl))
      return false;
   vlog_node_t t = vlog_type(decl);
   return vlog_kind(t) == V_TYPE_DECL && (vlog_flags(t) & VLOG_F_NETTYPE);
}

static bool check_sig_type_eligible(vlog_node_t decl, uint32_t *width_out,
                                    uint32_t *nelems_out, bool *two_state_out,
                                    island_sig_eject_reason_t *reason_out)
{
   if (!vlog_has_type(decl)) {
      *reason_out = ISIG_EJ_UNSUPPORTED_TYPE;
      return false;
   }

   if (vlog_is_real(decl)) {
      *reason_out = ISIG_EJ_REAL_TYPE;
      return false;
   }

   if (vlog_sparse_is(decl)) {
      *reason_out = ISIG_EJ_DYNAMIC_TYPE;
      return false;
   }

   vlog_node_t t = vlog_type(decl);
   if (vlog_is_dynamic_type(t)) {
      *reason_out = ISIG_EJ_DYNAMIC_TYPE;
      return false;
   }

   // Unwrap typedefs to check underlying type kind
   vlog_node_t base = t;
   while (base != NULL && vlog_kind(base) == V_TYPE_DECL
          && vlog_has_type(base))
      base = vlog_type(base);

   if (base == NULL) {
      *reason_out = ISIG_EJ_UNSUPPORTED_TYPE;
      return false;
   }

   if (vlog_kind(base) == V_UNION_DECL && (vlog_flags(base) & VLOG_F_TAGGED)) {
      *reason_out = ISIG_EJ_UNSUPPORTED_TYPE;
      return false;
   }

   if (vlog_kind(base) == V_DATA_TYPE) {
      switch (vlog_subkind(base)) {
      case DT_IMPLICIT:
      case DT_LOGIC:
      case DT_INTEGER:
      case DT_BYTE:
      case DT_SHORTINT:
      case DT_INT:
      case DT_LONGINT:
      case DT_TIME:
      case DT_BIT:
         break;
      default:
         *reason_out = ISIG_EJ_UNSUPPORTED_TYPE;
         return false;
      }
   }

   const int nranges = vlog_ranges(decl);
   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(decl, i);
      if (vlog_subkind(r) != V_DIM_UNPACKED || vlog_size(r) == 0) {
         *reason_out = ISIG_EJ_DYNAMIC_TYPE;
         return false;
      }
   }

   const unsigned w = vlog_size(t);
   const unsigned n = vlog_size(decl);
   if (w == 0 || n == 0) {
      *reason_out = ISIG_EJ_UNSUPPORTED_TYPE;
      return false;
   }

   *width_out = w;
   *nelems_out = n;
   *two_state_out = sig_type_is_two_state(t);
   return true;
}

static void collect_module_sigs(analyze_ctx_t *ctx)
{
   const int ndecls = vlog_decls(ctx->body);
   ctx->cap_sigs = MAX(16, ndecls);
   ctx->sigs = xcalloc_array(ctx->cap_sigs, sizeof(sig_meta_t));
   ctx->decl_map = hash_new(MAX(16, ndecls * 2));

   // The ports of a combinational table svsim runs are its signals
   const bool udp_ports = ctx->flat && vlog_udp_svsim_ok(ctx->body);

   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(ctx->body, i);
      const vlog_kind_t k = vlog_kind(d);
      if (k != V_NET_DECL && k != V_VAR_DECL
          && !(udp_ports && k == V_PORT_DECL && !vlog_has_ref(d)))
         continue;

      uint32_t idx = ctx->nsigs++;
      if (idx >= ctx->cap_sigs) {
         ctx->cap_sigs *= 2;
         ctx->sigs = xrealloc_array(ctx->sigs, ctx->cap_sigs, sizeof(sig_meta_t));
      }

      sig_meta_t *s = &(ctx->sigs[idx]);
      memset(s, 0, sizeof(*s));
      s->decl = d;
      s->name = vlog_ident(d);

      hash_put(ctx->decl_map, d, (void *)(uintptr_t)(idx + 1));

      if (sig_type_is_nettype(d)) {
         s->eligible = false;
         mark_sig_external(s, ISIG_EJ_NETTYPE);
      }
      else {
         island_sig_eject_reason_t r = ISIG_EJ_NONE;
         if (check_sig_type_eligible(d, &s->width, &s->nelems, &s->two_state,
                                     &r)) {
            s->eligible = true;
         }
         else {
            s->eligible = false;
            mark_sig_external(s, r);
         }
      }
   }

   const int nports = vlog_ports(ctx->body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t ref = vlog_port(ctx->body, i);
      if (!vlog_has_ref(ref))
         continue;
      vlog_node_t p = vlog_ref(ref);
      if (vlog_kind(p) != V_PORT_DECL)
         continue;

      const int idx = find_sig_idx(ctx, p);
      if (idx < 0)
         continue;

      sig_meta_t *s = &(ctx->sigs[idx]);
      s->port = p;

      switch (vlog_subkind(p)) {
      case V_PORT_INPUT:
         s->is_input_port = true;
         break;
      case V_PORT_OUTPUT:
         s->is_output_port = true;
         break;
      case V_PORT_INOUT:
      case V_PORT_REF:
         if (ctx->flat && vlog_subkind(p) == V_PORT_INOUT
             && svsim_plan_current() != NULL) {
            const svsim_inout_mode_t iom =
               svsim_plan_inout_mode(svsim_plan_current(), ctx->body, p);
            if (iom == SVSIM_INOUT_READ_ONLY) {
               s->is_input_port = true;
               break;
            }
            else if (iom == SVSIM_INOUT_SOLE_DRIVER) {
               s->is_output_port = true;
               break;
            }
         }
         s->is_inout = true;
         mark_sig_external(s, ISIG_EJ_INOUT_PORT);
         break;
      }

      if (ctx->is_mixed)
         mark_sig_external(s, ISIG_EJ_MIXED_PORT);
   }
}

typedef struct {
   analyze_ctx_t *ctx;
   bool           mark_ext_read;
   bool           mark_ext_written;
   bool           add_driver;
   island_sig_eject_reason_t force_reason;
   hset_t        *seen_once;
} ref_scan_t;

static void scan_apply_ref(sig_meta_t *s, island_sig_eject_reason_t reason,
                           bool mark_read, bool mark_written, bool add_driver,
                           hset_t *seen_once)
{
   if (reason != ISIG_EJ_NONE)
      mark_sig_external(s, reason);
   if (mark_read)
      s->ext_read = true;
   if (mark_written)
      s->ext_written = true;
   if (add_driver && (seen_once == NULL || !hset_contains(seen_once, s->decl))) {
      if (seen_once != NULL)
         hset_insert(seen_once, s->decl);
      s->driver_count++;
   }
}

static void scan_apply_href(analyze_ctx_t *ctx, vlog_node_t v,
                            island_sig_eject_reason_t reason,
                            bool mark_read, bool mark_written, bool add_driver,
                            hset_t *seen_once)
{
   if (!vlog_has_ref(v))
      return;

   vlog_node_t refd = unwrap_decl(vlog_ref(v));
   const int idx = find_sig_idx(ctx, refd);
   if (idx >= 0)
      scan_apply_ref(&ctx->sigs[idx], reason, mark_read, mark_written,
                     add_driver, seen_once);
   else {
      for (uint32_t i = 0; i < ctx->nsigs; i++) {
         if (ctx->sigs[i].is_gen_local && ctx->sigs[i].orig_decl == refd)
            scan_apply_ref(&ctx->sigs[i], reason, mark_read, mark_written,
                           add_driver, seen_once);
      }
   }
}

static void scan_refs_cb(vlog_node_t v, void *arg)
{
   ref_scan_t *rs = arg;
   const vlog_kind_t k = vlog_kind(v);

   if (k == V_HIER_REF) {
      const bool mark_read = rs->mark_ext_read || !rs->mark_ext_written;
      const island_sig_eject_reason_t reason =
         rs->force_reason != ISIG_EJ_NONE ? rs->force_reason : ISIG_EJ_HIER_REF;
      scan_apply_href(rs->ctx, v, reason, mark_read, rs->mark_ext_written,
                      rs->add_driver, rs->seen_once);
      return;
   }

   if (k != V_REF || !vlog_has_ref(v))
      return;

   const int idx = find_sig_idx(rs->ctx, vlog_ref(v));
   if (idx >= 0)
      scan_apply_ref(&rs->ctx->sigs[idx], rs->force_reason,
                     rs->mark_ext_read, rs->mark_ext_written,
                     rs->add_driver, rs->seen_once);
}

static void scan_lvalue_refs(analyze_ctx_t *ctx, vlog_node_t lhs,
                             bool mark_ext_read, bool mark_ext_written,
                             bool add_driver, hset_t *driver_once)
{
   if (lhs == NULL)
      return;

   switch (vlog_kind(lhs)) {
   case V_REF:
      if (vlog_has_ref(lhs)) {
         const int idx = find_sig_idx(ctx, vlog_ref(lhs));
         if (idx >= 0)
            scan_apply_ref(&ctx->sigs[idx], ISIG_EJ_NONE, mark_ext_read,
                           mark_ext_written, add_driver, driver_once);
      }
      break;
   case V_HIER_REF:
      scan_apply_href(ctx, lhs, ISIG_EJ_HIER_REF, mark_ext_read,
                      mark_ext_written, add_driver, driver_once);
      break;
   case V_BIT_SELECT:
      scan_lvalue_refs(ctx, vlog_value(lhs), mark_ext_read, mark_ext_written,
                       add_driver, driver_once);
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = mark_ext_read };
         vlog_visit(vlog_param(lhs, i), scan_refs_cb, &rs);
      }
      break;
   case V_PART_SELECT:
      scan_lvalue_refs(ctx, vlog_value(lhs), mark_ext_read, mark_ext_written,
                       add_driver, driver_once);
      {
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = mark_ext_read };
         vlog_visit(vlog_left(lhs), scan_refs_cb, &rs);
         if (vlog_has_right(lhs))
            vlog_visit(vlog_right(lhs), scan_refs_cb, &rs);
      }
      break;
   case V_MEMBER_REF:
      scan_lvalue_refs(ctx, vlog_value(lhs), mark_ext_read, mark_ext_written,
                       add_driver, driver_once);
      break;
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(lhs); i++)
         scan_lvalue_refs(ctx, vlog_param(lhs, i), mark_ext_read,
                          mark_ext_written, add_driver, driver_once);
      break;
   default:
      break;
   }
}

static void collect_stmt_writes_only(analyze_ctx_t *ctx, vlog_node_t stmt,
                                     hset_t *driver_once)
{
   switch (vlog_kind(stmt)) {
   case V_ASSIGN:
   case V_NBASSIGN:
   case V_BASSIGN:
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
      if (vlog_has_target(stmt))
         scan_lvalue_refs(ctx, vlog_target(stmt), false, false, true,
                          driver_once);
      break;
   case V_ALWAYS:
   case V_INITIAL:
   case V_FINAL:
   case V_SEQ_BLOCK:
   case V_TIMING:
   case V_FOREACH:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREVER:
   case V_FOR_LOOP:
   case V_CASE:
   case V_CASE_ITEM:
   case V_FORK:
      for (unsigned i = 0; i < vlog_stmts(stmt); i++)
         collect_stmt_writes_only(ctx, vlog_stmt(stmt, i), driver_once);
      if (vlog_kind(stmt) == V_FOR_LOOP) {
         if (vlog_has_left(stmt))
            collect_stmt_writes_only(ctx, vlog_left(stmt), driver_once);
         if (vlog_has_right(stmt))
            collect_stmt_writes_only(ctx, vlog_right(stmt), driver_once);
      }
      break;
   case V_FOR_INIT:
   case V_FOR_STEP:
      for (unsigned i = 0; i < vlog_stmts(stmt); i++)
         collect_stmt_writes_only(ctx, vlog_stmt(stmt, i), driver_once);
      break;
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            collect_stmt_writes_only(ctx, vlog_stmt(c, j), driver_once);
      }
      break;
   default:
      break;
   }
}

static void scan_mutating_sysf_cb(vlog_node_t v, void *arg)
{
   analyze_ctx_t *ctx = arg;
   if (vlog_kind(v) != V_SYS_FCALL || !vlog_has_ident(v))
      return;

   ident_t id = vlog_ident(v);
   const unsigned np = vlog_params(v);
   if (id == ident_new("$fscanf") || id == ident_new("$sscanf")) {
      for (unsigned i = 2; i < np; i++)
         scan_lvalue_refs(ctx, vlog_param(v, i), false, true, false, NULL);
   }
   else if (id == ident_new("$value$plusargs")) {
      if (np >= 2)
         scan_lvalue_refs(ctx, vlog_param(v, 1), false, true, false, NULL);
   }
   else if (id == ident_new("$fgets") || id == ident_new("$fread")) {
      if (np >= 1)
         scan_lvalue_refs(ctx, vlog_param(v, 0), false, true, false, NULL);
   }
}

typedef struct {
   vlog_node_t items[8];
   int         count;
} init_lvars_t;

static bool init_lvars_has(const init_lvars_t *lv, vlog_node_t d)
{
   for (int i = 0; i < lv->count; i++) {
      if (lv->items[i] == d)
         return true;
   }
   return false;
}

static bool init_for_loop_bounds(vlog_node_t v, vlog_node_t *var_out,
                                 int64_t *iters_out);

static bool init_expr_const_ex(vlog_node_t v, const init_lvars_t *loop_vars)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
      return true;
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      {
         vlog_node_t d = vlog_ref(v);
         if (loop_vars != NULL && init_lvars_has(loop_vars, d))
            return true;
         switch (vlog_kind(d)) {
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            return true;
         default:
            return false;
         }
      }
   case V_UNARY:
      return init_expr_const_ex(vlog_value(v), loop_vars);
   case V_BINARY:
      return init_expr_const_ex(vlog_left(v), loop_vars)
         && init_expr_const_ex(vlog_right(v), loop_vars);
   case V_COND_EXPR:
      return init_expr_const_ex(vlog_value(v), loop_vars)
         && init_expr_const_ex(vlog_left(v), loop_vars)
         && init_expr_const_ex(vlog_right(v), loop_vars);
   case V_PART_SELECT:
      return init_expr_const_ex(vlog_value(v), loop_vars)
         && init_expr_const_ex(vlog_left(v), loop_vars)
         && init_expr_const_ex(vlog_right(v), loop_vars);
   case V_BIT_SELECT:
      if (!init_expr_const_ex(vlog_value(v), loop_vars))
         return false;
      for (int i = 0; i < vlog_params(v); i++) {
         if (!init_expr_const_ex(vlog_param(v, i), loop_vars))
            return false;
      }
      return true;
   default:
      return false;
   }
}

static bool init_stmt_ok(const analyze_ctx_t *ctx, vlog_node_t stmt,
                         hset_t *seen_decls, init_lvars_t *loop_vars,
                         int64_t iter_mult, int *n_assigns)
{
   switch (vlog_kind(stmt)) {
   case V_EMPTY:
      return true;
   case V_SEQ_BLOCK:
      if (vlog_decls(stmt) > 0 || (vlog_flags(stmt) & VLOG_F_NAMED_DISABLE))
         return false;
      for (int i = 0; i < vlog_stmts(stmt); i++) {
         if (!init_stmt_ok(ctx, vlog_stmt(stmt, i), seen_decls, loop_vars,
                           iter_mult, n_assigns))
            return false;
      }
      return true;
   case V_IF:
      if (vlog_flags(stmt) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))
         return false;
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         if (vlog_has_value(c)) {
            bool ct = false;
            if (!vlog_eval_const_truth(vlog_value(c), &ct))
               return false;
            if (!ct)
               continue;
            for (unsigned j = 0; j < vlog_stmts(c); j++) {
               if (!init_stmt_ok(ctx, vlog_stmt(c, j), seen_decls, loop_vars,
                                 iter_mult, n_assigns))
                  return false;
            }
            return true;
         }
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            if (!init_stmt_ok(ctx, vlog_stmt(c, j), seen_decls, loop_vars,
                              iter_mult, n_assigns))
               return false;
         }
         return true;
      }
      return true;
   case V_FOR_LOOP:
      {
         vlog_node_t lvar = NULL;
         int64_t iters = 0;
         if (!init_for_loop_bounds(stmt, &lvar, &iters))
            return false;
         if (init_lvars_has(loop_vars, lvar))
            return false;
         if (iters < 0 || iter_mult > 4096
             || (iters > 0 && iter_mult > 4096 / iters))
            return false;
         if (loop_vars->count >= 8)
            return false;
         const int64_t next_mult = (iters == 0) ? 0 : iter_mult * iters;
         const int saved_n = loop_vars->count;
         loop_vars->items[loop_vars->count++] = lvar;
         bool ok = true;
         for (int i = 0; i < vlog_stmts(stmt) && ok; i++)
            ok = init_stmt_ok(ctx, vlog_stmt(stmt, i), seen_decls, loop_vars,
                              next_mult, n_assigns);
         loop_vars->count = saved_n;
         return ok;
      }
   case V_BASSIGN:
      {
         if (vlog_has_delay(stmt)
             || !init_expr_const_ex(vlog_value(stmt), loop_vars))
            return false;

         vlog_node_t t = vlog_target(stmt);
         if (vlog_kind(t) == V_REF && vlog_has_ref(t)) {
            vlog_node_t d = vlog_ref(t);
            if (init_lvars_has(loop_vars, d))
               return false;
            if (vlog_kind(d) != V_VAR_DECL || vlog_has_value(d))
               return false;

            const int idx = find_sig_idx(ctx, d);
            if (idx < 0 || !ctx->sigs[idx].eligible
                || ctx->sigs[idx].nelems != 1)
               return false;

            if (hset_contains(seen_decls, d))
               return false;
            hset_insert(seen_decls, d);
            (*n_assigns)++;
            return true;
         }
         if (vlog_kind(t) == V_BIT_SELECT && vlog_params(t) == 1
             && vlog_kind(vlog_value(t)) == V_REF
             && vlog_has_ref(vlog_value(t))
             && init_expr_const_ex(vlog_param(t, 0), loop_vars)) {
            vlog_node_t d = vlog_ref(vlog_value(t));
            if (vlog_kind(d) != V_VAR_DECL || vlog_has_value(d)
                || vlog_ranges(d) != 1)
               return false;

            const int idx = find_sig_idx(ctx, d);
            if (idx < 0 || !ctx->sigs[idx].eligible
                || ctx->sigs[idx].nelems <= 1)
               return false;

            (*n_assigns)++;
            return true;
         }
         return false;
      }
   default:
      return false;
   }
}

static void init_mark_writes(analyze_ctx_t *ctx, vlog_node_t stmt)
{
   switch (vlog_kind(stmt)) {
   case V_SEQ_BLOCK:
      for (int i = 0; i < vlog_stmts(stmt); i++)
         init_mark_writes(ctx, vlog_stmt(stmt, i));
      break;
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         if (vlog_has_value(c)) {
            bool ct = false;
            if (!vlog_eval_const_truth(vlog_value(c), &ct))
               break;
            if (!ct)
               continue;
         }
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            init_mark_writes(ctx, vlog_stmt(c, j));
         break;
      }
      break;
   case V_FOR_LOOP:
      for (int i = 0; i < vlog_stmts(stmt); i++)
         init_mark_writes(ctx, vlog_stmt(stmt, i));
      break;
   case V_BASSIGN:
      {
         vlog_node_t t = vlog_target(stmt);
         if (vlog_kind(t) == V_BIT_SELECT)
            t = vlog_value(t);
         const int idx = find_sig_idx(ctx, vlog_ref(t));
         if (idx >= 0)
            ctx->sigs[idx].init_write_count++;
      }
      break;
   default:
      break;
   }
}

static bool init_block_ok(const analyze_ctx_t *ctx, vlog_node_t s)
{
   if (vlog_stmts(s) != 1)
      return false;

   hset_t *seen = hset_new(8);
   init_lvars_t loop_vars = {};
   int n_assigns = 0;
   const bool ok = init_stmt_ok(ctx, vlog_stmt(s, 0), seen, &loop_vars,
                                1, &n_assigns) && n_assigns > 0;
   hset_free(seen);
   return ok;
}

static bool vlog_fmt_has_strength(vlog_node_t v)
{
   number_t n = vlog_number(v);
   const int len = number_width(n) / 8;
   for (int i = len - 1; i >= 0; i--) {
      if (number_byte(n, i) != '%')
         continue;
      if (--i < 0)
         break;
      uint8_t c = number_byte(n, i);
      if (c == '%')
         continue;
      while (i >= 0 && (c == '-' || c == '+' || c == ' '
                        || (c >= '0' && c <= '9'))) {
         if (--i < 0)
            return false;
         c = number_byte(n, i);
      }
      if (c == 'v' || c == 'V')
         return true;
   }
   return false;
}

static void collect_stmt_writes_ext_rec(analyze_ctx_t *ctx, vlog_node_t stmt,
                                        hset_t *seen_tasks)
{
   switch (vlog_kind(stmt)) {
   case V_ASSIGN:
   case V_NBASSIGN:
   case V_BASSIGN:
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
   case V_GATE_INST:
      if (vlog_has_target(stmt))
         scan_lvalue_refs(ctx, vlog_target(stmt), false, true, false, NULL);
      break;
   case V_SYS_TCALL:
      if (vlog_has_ident(stmt)) {
         ident_t id = vlog_ident(stmt);
         const unsigned np = vlog_params(stmt);
         if (id == ident_new("$readmemh") || id == ident_new("$readmemb")
             || id == ident_new("$value$plusargs")) {
            if (np >= 2)
               scan_lvalue_refs(ctx, vlog_param(stmt, 1), false, true, false, NULL);
         }
         else if (id == ident_new("$fscanf") || id == ident_new("$sscanf")) {
            for (unsigned i = 2; i < np; i++)
               scan_lvalue_refs(ctx, vlog_param(stmt, i), false, true, false, NULL);
         }
         else if (id == ident_new("$fgets") || id == ident_new("$fread")
                  || id == ident_new("$sformat") || id == ident_new("$swrite")
                  || id == ident_new("$swriteb") || id == ident_new("$swriteo")
                  || id == ident_new("$swriteh")) {
            if (np >= 1)
               scan_lvalue_refs(ctx, vlog_param(stmt, 0), false, true, false, NULL);
         }
         // A %v strength format reads the kernel net's strength bits, which
         // svsim's 4-state deposit does not carry: keep its drivers in kernel.
         bool has_v = false;
         for (unsigned i = 0; i < np && !has_v; i++) {
            vlog_node_t p = vlog_param(stmt, i);
            if (vlog_kind(p) == V_STRING && vlog_fmt_has_strength(p))
               has_v = true;
         }
         if (has_v) {
            ref_scan_t rs = {
               .ctx              = ctx,
               .mark_ext_read    = true,
               .mark_ext_written = true,
               .force_reason     = ISIG_EJ_NETTYPE,
            };
            for (unsigned i = 0; i < np; i++)
               vlog_visit(vlog_param(stmt, i), scan_refs_cb, &rs);
         }
      }
      break;
   case V_USER_TCALL:
      if (vlog_has_ref(stmt) && vlog_kind(vlog_ref(stmt)) == V_TASK_DECL) {
         vlog_node_t task = vlog_ref(stmt);
         const unsigned nports = vlog_ports(task);
         const unsigned np = vlog_params(stmt);
         for (unsigned i = 0; i < np && i < nports; i++) {
            vlog_node_t p = vlog_port(task, i);
            if (vlog_kind(p) == V_TF_PORT_DECL
                && vlog_subkind(p) != V_PORT_INPUT)
               scan_lvalue_refs(ctx, vlog_param(stmt, i), false, true, false, NULL);
         }
         if (!hset_contains(seen_tasks, task)) {
            hset_insert(seen_tasks, task);
            for (unsigned i = 0; i < vlog_stmts(task); i++)
               collect_stmt_writes_ext_rec(ctx, vlog_stmt(task, i), seen_tasks);
         }
      }
      break;
   case V_ALWAYS:
   case V_INITIAL:
   case V_FINAL:
   case V_SEQ_BLOCK:
   case V_TIMING:
   case V_FOREACH:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREVER:
   case V_FOR_LOOP:
   case V_CASE:
   case V_CASE_ITEM:
   case V_FORK:
      for (unsigned i = 0; i < vlog_stmts(stmt); i++)
         collect_stmt_writes_ext_rec(ctx, vlog_stmt(stmt, i), seen_tasks);
      if (vlog_kind(stmt) == V_FOR_LOOP) {
         if (vlog_has_left(stmt))
            collect_stmt_writes_ext_rec(ctx, vlog_left(stmt), seen_tasks);
         if (vlog_has_right(stmt))
            collect_stmt_writes_ext_rec(ctx, vlog_right(stmt), seen_tasks);
      }
      break;
   case V_FOR_INIT:
   case V_FOR_STEP:
      for (unsigned i = 0; i < vlog_stmts(stmt); i++)
         collect_stmt_writes_ext_rec(ctx, vlog_stmt(stmt, i), seen_tasks);
      break;
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         for (unsigned j = 0; j < vlog_stmts(c); j++)
            collect_stmt_writes_ext_rec(ctx, vlog_stmt(c, j), seen_tasks);
      }
      break;
   default:
      break;
   }
}

static void collect_stmt_writes_ext(analyze_ctx_t *ctx, vlog_node_t stmt)
{
   hset_t *seen_tasks = hset_new(8);
   collect_stmt_writes_ext_rec(ctx, stmt, seen_tasks);
   hset_free(seen_tasks);
   vlog_visit_only(stmt, scan_mutating_sysf_cb, ctx, V_SYS_FCALL);
}

static bool gate_flat_ok(analyze_ctx_t *ctx, vlog_node_t s);
static bool pull_gate_flat_ok(analyze_ctx_t *ctx, vlog_node_t s);

// Modules whose combinational cones may stay in the kernel because of
// module paths (see elab_path_scan): returns a bitmask where bit 0 is
// VLOG_F_PATH_COMB (outputs/child-inputs may feed a module path) and
// bit 1 is VLOG_F_PATH_ALL (this body owns active module paths).
static int body_path_kernel(vlog_node_t body)
{
   if (opt_get_int(OPT_NO_SPECIFY) || vlog_kind(body) != V_INST_BODY)
      return 0;

   const vlog_flags_t flags = vlog_flags(body);
   int mask = 0;
   if (flags & VLOG_F_PATH_COMB)
      mask |= 1;
   if (flags & VLOG_F_PATH_ALL)
      mask |= 2;
   return mask;
}

static bool specify_has_checks(vlog_node_t body, vlog_node_t s)
{
   // Specparams are not simulated, so a specify block is only a process
   // when it holds a timing check (see elab_verilog_processes).  The module
   // paths are followed by a process of the instance which reads the
   // signals they name
   const bool sdf_paths = !!(vlog_flags(body) & VLOG_F_SDF_PATH);
   const bool sdf_tchecks = !!(vlog_flags(body) & VLOG_F_SDF_TCHECK);
   const int nstmts = vlog_stmts(s);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t stmt = vlog_stmt(s, i);
      if (vlog_kind(stmt) == V_TCHECK
          && (sdf_tchecks || !vlog_tcheck_inert(stmt)))
         return true;
      else if (vlog_kind(stmt) == V_PATH
               && !(vlog_subkind(stmt) & V_PATH_PULSE)
               && (!vlog_path_inert(stmt) || sdf_paths)
               && !opt_get_int(OPT_NO_SPECIFY))
         return true;
   }

   return false;
}

static ref_scan_t inst_conn_scan(analyze_ctx_t *ctx, vlog_node_t mod,
                                 vlog_node_t port, bool udp_inst,
                                 bool seen_named, int pos)
{
   // How the actual of a port connection is accessed from the parent

   bool is_in = false, is_out = false;
   if (udp_inst && !seen_named) {
      // The first port of a UDP is its output, the others inputs
      is_out = pos == 0;
      is_in = !is_out;
   }
   else if (port != NULL && vlog_kind(port) == V_PORT_DECL) {
      switch (vlog_subkind(port)) {
      case V_PORT_INPUT:
         is_in = true;
         if (mod != NULL && vlog_lower_port_drives_actual(mod, port))
            is_out = true;
         break;
      case V_PORT_OUTPUT: is_out = true; break;
      default:            is_in = is_out = true; break;
      }
   }
   else {
      // Direction not bound yet: mark shared read/written so boundary
      // ports are promoted safely without inflating single-driver count
      // on parent inputs
      is_in = true;
      is_out = true;
   }

   ref_scan_t rs = {
      .ctx              = ctx,
      .mark_ext_read    = is_in,
      .mark_ext_written = is_out,
      .add_driver       = ((port != NULL || udp_inst) && is_out),
   };
   return rs;
}

static void scan_wildcard_conns(analyze_ctx_t *ctx, vlog_node_t inst,
                                vlog_node_t mod, vlog_node_t wildcard)
{
   // A wildcard connects each port not connected by name to the
   // declaration with the same name in the scope of the instance (IEEE
   // 1800-2017 23.3.2.4): the connection has no value until the instance
   // is elaborated so look the actual up here like an explicit named
   // connection

   vlog_node_t wscope =
      vlog_has_ref(wildcard) ? vlog_ref(wildcard) : ctx->body;

   const int nconns = vlog_params(inst);
   const int nports = vlog_ports(mod);
   for (int k = 0; k < nports; k++) {
      vlog_node_t pr = vlog_port(mod, k);
      vlog_node_t port = vlog_kind(pr) == V_REF && vlog_has_ref(pr)
         ? vlog_ref(pr) : pr;
      if (port == NULL || vlog_kind(port) != V_PORT_DECL)
         continue;

      ident_t pname = vlog_ident(port);

      bool named = false;
      for (int p = 0; p < nconns && !named; p++) {
         vlog_node_t conn = vlog_param(inst, p);
         named = vlog_kind(conn) == V_PORT_CONN && vlog_has_ident(conn)
            && vlog_ident(conn) == pname;
      }
      if (named)
         continue;

      vlog_node_t actual = NULL;
      vlog_node_t scopes[] = { ctx->body, wscope };
      for (int i = 0; i < 2 && actual == NULL; i++) {
         if (i == 1 && wscope == ctx->body)
            break;
         const int ndecls = vlog_decls(scopes[i]);
         for (int j = 0; j < ndecls; j++) {
            vlog_node_t d = vlog_decl(scopes[i], j);
            const vlog_kind_t dk = vlog_kind(d);
            if ((dk == V_NET_DECL || dk == V_VAR_DECL || dk == V_PORT_DECL)
                && vlog_ident(d) == pname) {
               actual = d;
               break;
            }
         }
      }

      if (actual == NULL)
         continue;

      const int idx = find_sig_idx(ctx, actual);
      if (idx < 0)
         continue;

      ref_scan_t rs = inst_conn_scan(ctx, mod, port, false, true, k);
      scan_apply_ref(&ctx->sigs[idx], rs.force_reason, rs.mark_ext_read,
                     rs.mark_ext_written, rs.add_driver, rs.seen_once);
   }
}

static void scan_level_watch_cb(vlog_node_t v, void *arg)
{
   analyze_ctx_t *ctx = arg;
   if (vlog_kind(v) != V_EVENT || vlog_subkind(v) != V_EVENT_LEVEL)
      return;
   vlog_node_t val = vlog_value(v);
   while (vlog_kind(val) == V_BIT_SELECT || vlog_kind(val) == V_PART_SELECT
          || vlog_kind(val) == V_MEMBER_REF)
      val = vlog_value(val);
   if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
      const int idx = find_sig_idx(ctx, vlog_ref(val));
      if (idx >= 0)
         ctx->sigs[idx].level_watched = true;
   }
}

static void prescan_class_decl(analyze_ctx_t *ctx, vlog_node_t cls)
{
   // Class declarations inside a module (including generated covergroup
   // classes) always run in the kernel, so any module signal they read,
   // write, or wait on must cross the island boundary.
   ref_scan_t rs = {
      .ctx           = ctx,
      .mark_ext_read = true,
   };
   vlog_visit(cls, scan_refs_cb, &rs);
   vlog_visit_only(cls, scan_level_watch_cb, ctx, V_EVENT);

   const int ndecls = vlog_decls(cls);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(cls, i);
      switch (vlog_kind(d)) {
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CONSTRUCTOR:
         for (unsigned j = 0; j < vlog_stmts(d); j++)
            collect_stmt_writes_ext(ctx, vlog_stmt(d, j));
         break;
      case V_CLASS_DECL:
         prescan_class_decl(ctx, d);
         break;
      default:
         break;
      }
   }
}

static void prescan_stmt_drivers(analyze_ctx_t *ctx, vlog_node_t s,
                                 bool in_generate)
{
   const vlog_kind_t k = vlog_kind(s);
   switch (k) {
   case V_ASSIGN:
      if (in_generate) {
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
         vlog_visit(s, scan_refs_cb, &rs);
         hset_t *once = hset_new(8);
         scan_lvalue_refs(ctx, vlog_target(s), false, true, true, once);
         hset_free(once);
      }
      else {
         hset_t *once = hset_new(8);
         scan_lvalue_refs(ctx, vlog_target(s), false, false, true, once);
         hset_free(once);
      }
      break;

   case V_ALWAYS:
      if (in_generate) {
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
         vlog_visit(s, scan_refs_cb, &rs);
         collect_stmt_writes_ext(ctx, s);
         hset_t *once = hset_new(8);
         collect_stmt_writes_only(ctx, s, once);
         hset_free(once);
      }
      else {
         hset_t *once = hset_new(8);
         collect_stmt_writes_only(ctx, s, once);
         hset_free(once);
      }
      break;

   case V_INITIAL:
      if (ctx->flat && init_block_ok(ctx, s)) {
         // Its cone sets the variables at time zero (check_init_procs)
         if (ctx->init_stmts == NULL)
            ctx->init_stmts = hset_new(16);
         hset_insert(ctx->init_stmts, s);
         init_mark_writes(ctx, vlog_stmt(s, 0));
         break;
      }
      // Fall-through
   case V_FINAL:
      {
         // Mark writes as external without inflating multi-driver counts
         ref_scan_t rs = {
            .ctx           = ctx,
            .mark_ext_read = true,
         };
         vlog_visit(s, scan_refs_cb, &rs);
         collect_stmt_writes_ext(ctx, s);
      }
      break;

   case V_GATE_INST:
      {
         // The template of an array of gate instances is not elaborated:
         // vlog_trans added one gate per element
         if (vlog_gate_dimension(s) != NULL)
            break;

         if (vlog_subkind(s) == V_GATE_ALIAS) {
            hset_t *once = hset_new(8);
            ref_scan_t rs = {
               .ctx              = ctx,
               .mark_ext_read    = true,
               .mark_ext_written = true,
               .add_driver       = true,
               .force_reason     = ISIG_EJ_ALIAS,
               .seen_once        = once,
            };
            vlog_visit(s, scan_refs_cb, &rs);
            if (vlog_has_target(s))
               scan_lvalue_refs(ctx, vlog_target(s), true, true, true, once);
            hset_free(once);
            break;
         }

         hset_t *once = hset_new(8);
         if (ctx->flat && gate_flat_ok(ctx, s)) {
            // Runs as a continuous assignment (check_gate_proc)
            scan_lvalue_refs(ctx, vlog_target(s), false, false, true, once);
            hset_free(once);
            break;
         }
         if (ctx->flat && pull_gate_flat_ok(ctx, s)) {
            // Synthesized pull gate for tri0/tri1: checked after all procs
            // (check_tri_pull_procs) so it does not inflate driver_count
            vlog_node_t decl = unwrap_decl(vlog_ref(vlog_target(s)));
            const int idx = find_sig_idx(ctx, decl);
            if (idx >= 0 && ctx->sigs[idx].tri_pull_stmt == NULL) {
               ctx->sigs[idx].tri_pull_stmt = s;
               hset_free(once);
               break;
            }
         }
         if (vlog_has_target(s))
            scan_lvalue_refs(ctx, vlog_target(s), false, true, true, once);
         for (unsigned j = 0; j < vlog_params(s); j++) {
            vlog_node_t p = vlog_param(s, j);
            ref_scan_t rs = {
               .ctx              = ctx,
               .mark_ext_read    = true,
               .mark_ext_written = (vlog_subkind(s) >= V_GATE_TRAN
                                    && vlog_subkind(s) <= V_GATE_RTRANIF1),
               .add_driver       = (vlog_subkind(s) >= V_GATE_TRAN
                                    && vlog_subkind(s) <= V_GATE_RTRANIF1),
               .seen_once        = once,
            };
            vlog_visit(p, scan_refs_cb, &rs);
         }
         hset_free(once);
      }
      break;

   case V_UDP_TABLE:
      if (ctx->flat && vlog_udp_svsim_ok(ctx->body)) {
         // Runs as a continuous assignment to the output (check_udp_proc)
         const int idx = find_sig_idx(ctx, vlog_ref(vlog_port(ctx->body, 0)));
         if (idx >= 0)
            ctx->sigs[idx].driver_count++;
         break;
      }
      // Fall-through
   case V_SPECIFY:
      if (vlog_kind(s) == V_SPECIFY) {
         if (!specify_has_checks(ctx->body, s))
            break;

         // A timing check may write its notifier but the process which
         // follows the module paths only reads the ports and the nets of
         // the conditions
         ref_scan_t rt = {
            .ctx              = ctx,
            .mark_ext_read    = true,
            .mark_ext_written = true,
         };
         ref_scan_t rp = {
            .ctx              = ctx,
            .mark_ext_read    = true,
         };

         const int nspec = vlog_stmts(s);
         for (int j = 0; j < nspec; j++) {
            vlog_node_t item = vlog_stmt(s, j);
            if (vlog_kind(item) == V_TCHECK)
               vlog_visit(item, scan_refs_cb, &rt);
            else if (vlog_kind(item) == V_PATH
                     && !(vlog_subkind(item) & V_PATH_PULSE))
               vlog_visit(item, scan_refs_cb, &rp);
         }

         break;
      }

      {
         ref_scan_t rs = {
            .ctx              = ctx,
            .mark_ext_read    = true,
            .mark_ext_written = true,
         };
         vlog_visit(s, scan_refs_cb, &rs);
      }
      break;

   case V_INST_LIST:
      {
         const int ninst = vlog_stmts(s);
         for (int j = 0; j < ninst; j++) {
            vlog_node_t inst = vlog_stmt(s, j);
            if (vlog_kind(inst) != V_MOD_INST)
               continue;

            // A configuration may bind each instance to another module
            vlog_node_t mod = vlog_island_inst_mod(s, inst);

            // The first port of a UDP is its output, the others inputs
            const bool udp_inst = mod != NULL && vlog_kind(mod) == V_PRIMITIVE;
            if (mod != NULL && vlog_kind(mod) != V_MODULE)
               mod = NULL;

            bool has_iface = false;
            int nmod_ports = 0;
            if (mod != NULL) {
               nmod_ports = vlog_ports(mod);
               const int ndecls = vlog_decls(mod);
               for (int d = 0; d < ndecls; d++) {
                  if (vlog_kind(vlog_decl(mod, d)) == V_IFACE_PORT) {
                     has_iface = true;
                     break;
                  }
               }
            }

            bool seen_named = false;
            const int nconns = vlog_params(inst);
            for (int p = 0; p < nconns; p++) {
               vlog_node_t conn = vlog_param(inst, p);
               if (vlog_kind(conn) != V_PORT_CONN)
                  continue;
               if ((vlog_flags(conn) & VLOG_F_WILDCARD) && mod != NULL) {
                  scan_wildcard_conns(ctx, inst, mod, conn);
                  continue;
               }
               if (vlog_has_ident(conn))
                  seen_named = true;
               if (!vlog_has_value(conn))
                  continue;

               vlog_node_t port = NULL;
               if (vlog_has_ref(conn)
                   && vlog_kind(vlog_ref(conn)) == V_PORT_DECL)
                  port = vlog_ref(conn);
               else if (mod != NULL) {
                  if (vlog_has_ident(conn)) {
                     ident_t cname = vlog_ident(conn);
                     for (int k = 0; k < nmod_ports; k++) {
                        vlog_node_t pr = vlog_port(mod, k);
                        if (vlog_has_ref(pr)
                            && vlog_ident(vlog_ref(pr)) == cname) {
                           port = vlog_ref(pr);
                           break;
                        }
                     }
                  }
                  else if (!seen_named && !has_iface && p < nmod_ports) {
                     vlog_node_t pr = vlog_port(mod, p);
                     if (vlog_has_ref(pr))
                        port = vlog_ref(pr);
                  }
               }

               ref_scan_t rs = inst_conn_scan(ctx, mod, port, udp_inst,
                                              seen_named, p);
               vlog_visit(vlog_value(conn), scan_refs_cb, &rs);
            }
         }
      }
      break;

   case V_GEN_BLOCK:
      {
         const int ndecls = vlog_decls(s);
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
         for (int j = 0; j < ndecls; j++) {
            vlog_node_t d = vlog_decl(s, j);
            const vlog_kind_t dk = vlog_kind(d);
            if ((dk == V_NET_DECL || dk == V_VAR_DECL) && vlog_has_value(d))
               vlog_visit(vlog_value(d), scan_refs_cb, &rs);
            else if (dk == V_CLASS_DECL)
               prescan_class_decl(ctx, d);
         }
         const int nstmts = vlog_stmts(s);
         for (int j = 0; j < nstmts; j++)
            prescan_stmt_drivers(ctx, vlog_stmt(s, j), true);
      }
      break;

   case V_IF_GENERATE:
      {
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
         const int nconds = vlog_conds(s);
         for (int c = 0; c < nconds; c++) {
            vlog_node_t cond = vlog_cond(s, c);
            if (vlog_has_value(cond))
               vlog_visit(vlog_value(cond), scan_refs_cb, &rs);
            const int nstmts = vlog_stmts(cond);
            for (int j = 0; j < nstmts; j++)
               prescan_stmt_drivers(ctx, vlog_stmt(cond, j), true);
         }
      }
      break;

   case V_FOR_GENERATE:
      {
         ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
         if (vlog_has_left(s))
            vlog_visit(vlog_left(s), scan_refs_cb, &rs);
         if (vlog_has_value(s))
            vlog_visit(vlog_value(s), scan_refs_cb, &rs);
         if (vlog_has_right(s))
            vlog_visit(vlog_right(s), scan_refs_cb, &rs);
         const int nstmts = vlog_stmts(s);
         for (int j = 0; j < nstmts; j++)
            prescan_stmt_drivers(ctx, vlog_stmt(s, j), true);
      }
      break;

   default:
      break;
   }
}

static void prescan_external_and_drivers(analyze_ctx_t *ctx)
{
   // Scan force/release and hier refs across the whole module body
   ref_scan_t href_scan = {
      .ctx          = ctx,
      .force_reason = ISIG_EJ_NONE,
   };
   vlog_visit_only(ctx->body, scan_refs_cb, &href_scan, V_HIER_REF);

   // Inline net assignments (wire w = expr;) and non-const var initializers
   for (uint32_t i = 0; i < ctx->nsigs; i++) {
      sig_meta_t *s = &(ctx->sigs[i]);
      if (s->is_gen_local)
         continue;
      if (vlog_kind(s->decl) == V_NET_DECL
          && vlog_lower_is_href_inout(s->decl)) {
         s->ext_written = true;
         s->driver_count++;
      }
      if (vlog_kind(s->decl) == V_NET_DECL && vlog_has_value(s->decl)) {
         if (!s->is_input_port)
            s->driver_count++;
         if (!ctx->flat) {
            s->ext_written = true;
            ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
            vlog_visit(vlog_value(s->decl), scan_refs_cb, &rs);
         }
      }
      else if (vlog_kind(s->decl) == V_VAR_DECL && vlog_has_value(s->decl)) {
         vlog_node_t init = vlog_value(s->decl);
         if (!vlog_is_runtime_const(init)) {
            s->ext_written = true;
            ref_scan_t rs = { .ctx = ctx, .mark_ext_read = true };
            vlog_visit(init, scan_refs_cb, &rs);
         }
      }
   }

   const int ndecls = vlog_decls(ctx->body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(ctx->body, i);
      switch (vlog_kind(d)) {
      case V_CLASS_DECL:
         prescan_class_decl(ctx, d);
         break;
      case V_TASK_DECL:
      case V_FUNC_DECL:
         {
            ref_scan_t rs = {
               .ctx           = ctx,
               .mark_ext_read = true,
            };
            vlog_visit(d, scan_refs_cb, &rs);
            vlog_visit_only(d, scan_level_watch_cb, ctx, V_EVENT);
            for (unsigned j = 0; j < vlog_stmts(d); j++)
               collect_stmt_writes_ext(ctx, vlog_stmt(d, j));
         }
         break;
      default:
         break;
      }
   }

   const int nstmts = vlog_stmts(ctx->body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(ctx->body, i);
      if (ctx->expanded_gens != NULL && hset_contains(ctx->expanded_gens, s))
         continue;
      prescan_stmt_drivers(ctx, s, false);
   }

   for (unsigned i = 0; i < ctx->gen_procs.count; i++)
      prescan_stmt_drivers(ctx, ctx->gen_procs.items[i].stmt, false);
   for (unsigned i = 0; i < ctx->gen_ext_stmts.count; i++)
      prescan_stmt_drivers(ctx, ctx->gen_ext_stmts.items[i], true);
}

#define NVC_ISLAND_MAX_GEN_ITERS 1024
#define NVC_ISLAND_MAX_GEN_PROCS 2048

typedef struct {
   vlog_node_t decl;
   int64_t     val;
   vlog_node_t lp;
} gen_env_entry_t;

typedef A(gen_env_entry_t) gen_env_t;

static int64_t gen_bit_position(vlog_node_t sel, int64_t idx)
{
   // Position, counted from the least significant bit, of the one bit a
   // constant select of a genvar or parameter picks, or -1 if the select
   // does not pick exactly one bit: an index of a parameter with several
   // packed dimensions selects an element wider than one bit, and the
   // index counts from the declared range, not from zero

   vlog_node_t pfx = vlog_value(sel);
   if (vlog_kind(pfx) != V_REF || !vlog_has_ref(pfx))
      return -1;

   vlog_node_t d = vlog_ref(pfx);
   switch (vlog_kind(d)) {
   case V_GENVAR_DECL:
      return idx >= 0 && idx < 32 ? idx : -1;
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      break;
   default:
      return -1;
   }

   if (!vlog_has_type(d))
      return idx >= 0 ? idx : -1;   // Implicit [N-1:0]
   else if (vlog_ranges(d) > 0 || vlog_width(sel) != 1)
      return -1;   // Unpacked array, or an element wider than one bit

   int64_t pos = idx;
   vlog_node_t dim = vlog_get_dim(pfx, 0);
   if (dim != NULL) {
      int64_t left, right;
      if (!vlog_bounds(dim, &left, &right))
         return -1;
      pos = left >= right ? idx - right : right - idx;
   }

   const unsigned width = vlog_width(pfx);
   return pos >= 0 && width > 0 && pos < width ? pos : -1;
}

static bool gen_eval_number(vlog_node_t v, const gen_env_t *env, number_t *out)
{
   if (v == NULL)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_STRING:
      *out = vlog_number(v);
      return number_is_defined(*out);
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      {
         vlog_node_t d = vlog_ref(v);
         if (env != NULL) {
            for (int i = (int)env->count - 1; i >= 0; i--) {
               if (env->items[i].decl == d) {
                  *out = number_from_int(env->items[i].val);
                  return true;
               }
            }
         }
         if ((vlog_kind(d) == V_PARAM_DECL || vlog_kind(d) == V_LOCALPARAM)
             && vlog_has_value(d))
            return gen_eval_number(vlog_value(d), env, out);
         return false;
      }
   default:
      return false;
   }
}

typedef struct {
   int64_t  val;
   uint32_t width;
   bool     is_signed;
} gen_val_t;

static inline uint64_t gen_mask_u64(uint32_t width)
{
   return width >= 64 ? ~UINT64_C(0) : (UINT64_C(1) << width) - 1u;
}

static bool gen_numbers_eq(number_t a, number_t b, bool *eq_out)
{
   if (!number_is_defined(a) || !number_is_defined(b))
      return false;

   const unsigned wa = number_width(a), wb = number_width(b);
   if (wa == 0 || wb == 0)
      return false;

   const bool both_signed = number_signed(a) && number_signed(b);
   const uint64_t ext_a =
      (both_signed && number_bit(a, wa - 1) == LOGIC_1) ? ~UINT64_C(0) : 0;
   const uint64_t ext_b =
      (both_signed && number_bit(b, wb - 1) == LOGIC_1) ? ~UINT64_C(0) : 0;

   const unsigned nw_a = (wa + 63) / 64;
   const unsigned nw_b = (wb + 63) / 64;
   const unsigned nwords = MAX(nw_a, nw_b);

   const uint64_t *aa, *ab, *ba, *bb;
   number_get(a, &aa, &ab);
   number_get(b, &ba, &bb);

   for (unsigned i = 0; i < nwords; i++) {
      uint64_t aw = i < nw_a ? aa[i] : ext_a;
      if (i == nw_a - 1 && (wa % 64) != 0) {
         const uint64_t mask = (UINT64_C(1) << (wa % 64)) - 1u;
         aw = (aw & mask) | (ext_a & ~mask);
      }

      uint64_t bw = i < nw_b ? ba[i] : ext_b;
      if (i == nw_b - 1 && (wb % 64) != 0) {
         const uint64_t mask = (UINT64_C(1) << (wb % 64)) - 1u;
         bw = (bw & mask) | (ext_b & ~mask);
      }

      if (aw != bw) {
         *eq_out = false;
         return true;
      }
   }

   *eq_out = true;
   return true;
}

static bool gen_eval_val(vlog_node_t v, const gen_env_t *env, gen_val_t *out)
{
   if (v == NULL)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      {
         number_t n = vlog_number(v);
         if (!number_is_defined(n))
            return false;
         const unsigned w = number_width(n);
         if (w == 0 || w > 64)
            return false;
         out->val = number_integer(n);
         out->width = w;
         out->is_signed = number_signed(n);
         return true;
      }

   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      {
         vlog_node_t d = vlog_ref(v);
         if (env != NULL) {
            for (int i = (int)env->count - 1; i >= 0; i--) {
               if (env->items[i].decl == d) {
                  const int64_t iv = env->items[i].val;
                  out->val = iv;
                  out->width = (iv >= INT32_MIN && iv <= INT32_MAX) ? 32 : 64;
                  out->is_signed = true;
                  return true;
               }
            }
         }
         switch (vlog_kind(d)) {
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            return vlog_has_value(d) && gen_eval_val(vlog_value(d), env, out);
         case V_ENUM_NAME:
            {
               int64_t iv;
               if (!vlog_get_const(v, &iv))
                  return false;
               out->val = iv;
               out->width = (iv >= INT32_MIN && iv <= INT32_MAX) ? 32 : 64;
               out->is_signed = true;
               return true;
            }
         default:
            return false;
         }
      }

   case V_UNARY:
      {
         gen_val_t a;
         if (!gen_eval_val(vlog_value(v), env, &a))
            return false;
         const uint64_t ua = (uint64_t)a.val & gen_mask_u64(a.width);
         switch (vlog_subkind(v)) {
         case V_UNARY_IDENTITY:
            *out = a;
            return true;
         case V_UNARY_NEG:
            out->val = (int64_t)(-(uint64_t)a.val);
            out->width = a.width;
            out->is_signed = a.is_signed;
            return true;
         case V_UNARY_NOT:
            out->val = (ua == 0);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_UNARY_BITNEG:
            out->val = a.is_signed ? ~a.val
               : (int64_t)((~ua) & gen_mask_u64(a.width));
            out->width = a.width;
            out->is_signed = a.is_signed;
            return true;
         case V_UNARY_OR:
            out->val = (ua != 0);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_UNARY_NOR:
            out->val = (ua == 0);
            out->width = 1;
            out->is_signed = false;
            return true;
         default:
            return false;
         }
      }

   case V_BINARY:
      {
         const vlog_binary_t op = vlog_subkind(v);
         const bool is_eq = (op == V_BINARY_LOG_EQ || op == V_BINARY_CASE_EQ
                             || op == V_BINARY_WILD_EQ);
         const bool is_neq = (op == V_BINARY_LOG_NEQ || op == V_BINARY_CASE_NEQ
                              || op == V_BINARY_WILD_NEQ);
         if (is_eq || is_neq) {
            number_t na, nb;
            bool eq;
            if (gen_eval_number(vlog_left(v), env, &na)
                && gen_eval_number(vlog_right(v), env, &nb)
                && gen_numbers_eq(na, nb, &eq)) {
               out->val = is_eq ? eq : !eq;
               out->width = 1;
               out->is_signed = false;
               return true;
            }
         }

         gen_val_t a, b;
         if (!gen_eval_val(vlog_left(v), env, &a)
             || !gen_eval_val(vlog_right(v), env, &b))
            return false;

         const bool both_signed = a.is_signed && b.is_signed;
         const uint64_t ua = (uint64_t)a.val & gen_mask_u64(a.width);
         const uint64_t ub = (uint64_t)b.val & gen_mask_u64(b.width);
         const uint32_t maxw = MAX(a.width, b.width);

         // Bail out on mixed signed/unsigned negative widening where
         // extension semantics differ from simple masked comparison
         const bool mixed_neg_widen =
            (a.is_signed != b.is_signed)
            && ((a.is_signed && a.val < 0 && a.width < b.width)
                || (b.is_signed && b.val < 0 && b.width < a.width));

         switch (op) {
         case V_BINARY_PLUS:
            out->val = (int64_t)((uint64_t)a.val + (uint64_t)b.val);
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_MINUS:
            out->val = (int64_t)((uint64_t)a.val - (uint64_t)b.val);
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_TIMES:
            out->val = (int64_t)((uint64_t)a.val * (uint64_t)b.val);
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_DIVIDE:
            if (mixed_neg_widen)
               return false;
            if (both_signed) {
               if (b.val == 0 || (a.val == INT64_MIN && b.val == -1))
                  return false;
               out->val = a.val / b.val;
            }
            else {
               if (ub == 0)
                  return false;
               out->val = (int64_t)(ua / ub);
            }
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_MOD:
            if (mixed_neg_widen)
               return false;
            if (both_signed) {
               if (b.val == 0 || (a.val == INT64_MIN && b.val == -1))
                  return false;
               out->val = a.val % b.val;
            }
            else {
               if (ub == 0)
                  return false;
               out->val = (int64_t)(ua % ub);
            }
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_EXP:
            if (b.is_signed && b.val < 0)
               return false;
            if (ub > 62)
               return false;
            {
               uint64_t r = 1, base = (uint64_t)a.val;
               uint64_t e = ub;
               while (e > 0) {
                  if (e & 1) r *= base;
                  e >>= 1;
                  if (e > 0) base *= base;
               }
               out->val = (int64_t)r;
               out->width = a.width;
               out->is_signed = a.is_signed;
               return true;
            }
         case V_BINARY_SHIFT_LL:
         case V_BINARY_SHIFT_LA:
            if ((b.is_signed && b.val < 0) || ub >= 63)
               return false;
            out->val = (int64_t)((uint64_t)a.val << ub);
            out->width = a.width;
            out->is_signed = a.is_signed;
            return true;
         case V_BINARY_SHIFT_RL:
            if ((b.is_signed && b.val < 0) || ub >= 63)
               return false;
            out->val = (int64_t)(ua >> ub);
            out->width = a.width;
            out->is_signed = a.is_signed;
            return true;
         case V_BINARY_SHIFT_RA:
            if ((b.is_signed && b.val < 0) || ub >= 63)
               return false;
            out->val = a.is_signed ? (a.val >> ub) : (int64_t)(ua >> ub);
            out->width = a.width;
            out->is_signed = a.is_signed;
            return true;
         case V_BINARY_LT:
            if (mixed_neg_widen)
               return false;
            out->val = both_signed ? (a.val < b.val) : (ua < ub);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_LEQ:
            if (mixed_neg_widen)
               return false;
            out->val = both_signed ? (a.val <= b.val) : (ua <= ub);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_GT:
            if (mixed_neg_widen)
               return false;
            out->val = both_signed ? (a.val > b.val) : (ua > ub);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_GEQ:
            if (mixed_neg_widen)
               return false;
            out->val = both_signed ? (a.val >= b.val) : (ua >= ub);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_LOG_EQ:
         case V_BINARY_CASE_EQ:
         case V_BINARY_WILD_EQ:
            if (mixed_neg_widen)
               return false;
            out->val = both_signed ? (a.val == b.val) : (ua == ub);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_LOG_NEQ:
         case V_BINARY_CASE_NEQ:
         case V_BINARY_WILD_NEQ:
            if (mixed_neg_widen)
               return false;
            out->val = both_signed ? (a.val != b.val) : (ua != ub);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_AND:
            out->val = a.val & b.val;
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_OR:
            out->val = a.val | b.val;
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_XOR:
            out->val = a.val ^ b.val;
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_XNOR:
            out->val = both_signed ? ~(a.val ^ b.val)
               : (int64_t)((~(ua ^ ub)) & gen_mask_u64(maxw));
            out->width = maxw;
            out->is_signed = both_signed;
            return true;
         case V_BINARY_LOG_AND:
            out->val = (ua != 0) && (ub != 0);
            out->width = 1;
            out->is_signed = false;
            return true;
         case V_BINARY_LOG_OR:
            out->val = (ua != 0) || (ub != 0);
            out->width = 1;
            out->is_signed = false;
            return true;
         default:
            return false;
         }
      }

   case V_COND_EXPR:
      {
         gen_val_t c;
         if (!gen_eval_val(vlog_value(v), env, &c))
            return false;
         const uint64_t uc = (uint64_t)c.val & gen_mask_u64(c.width);
         return gen_eval_val(uc ? vlog_left(v) : vlog_right(v), env, out);
      }

   case V_CONCAT:
      if (!vlog_has_value(v) && vlog_params(v) == 1)
         return gen_eval_val(vlog_param(v, 0), env, out);
      if (vlog_has_value(v) && vlog_params(v) == 1) {
         gen_val_t rep, elem;
         if (gen_eval_val(vlog_value(v), env, &rep)
             && gen_eval_val(vlog_param(v, 0), env, &elem)
             && rep.val >= 1 && rep.val <= 63) {
            const uint32_t ew = vlog_width(vlog_param(v, 0));
            if (ew == 1) {
               const uint64_t mask = (rep.val == 64) ? ~UINT64_C(0)
                  : ((UINT64_C(1) << rep.val) - 1u);
               out->val = (elem.val & 1) ? (int64_t)mask : 0;
               out->width = (uint32_t)rep.val;
               out->is_signed = false;
               return true;
            }
         }
      }
      return false;

   case V_BIT_SELECT:
      if (vlog_params(v) == 1) {
         gen_val_t idx;
         if (!gen_eval_val(vlog_param(v, 0), env, &idx))
            return false;
         const int64_t pos = gen_bit_position(v, idx.val);
         if (pos < 0)
            return false;
         number_t num;
         if (gen_eval_number(vlog_value(v), env, &num)) {
            if ((uint64_t)pos >= number_width(num))
               return false;
            const vlog_logic_t b = number_bit(num, (unsigned)pos);
            if (b != LOGIC_0 && b != LOGIC_1)
               return false;
            out->val = (b == LOGIC_1) ? 1 : 0;
            out->width = 1;
            out->is_signed = false;
            return true;
         }
         gen_val_t base;
         if (pos < 63 && gen_eval_val(vlog_value(v), env, &base)) {
            out->val = ((uint64_t)base.val >> pos) & 1u;
            out->width = 1;
            out->is_signed = false;
            return true;
         }
      }
      return false;

   case V_CAST:
      if (vlog_subkind(v) == V_CAST_SIGN || vlog_subkind(v) == V_CAST_WIDTH
          || vlog_subkind(v) == V_CAST_TYPE)
         return gen_eval_val(vlog_value(v), env, out);
      return false;

   case V_SYS_FCALL:
      if (vlog_params(v) == 1) {
         gen_val_t a;
         if (!gen_eval_val(vlog_param(v, 0), env, &a))
            return false;
         const uint64_t ua = (uint64_t)a.val & gen_mask_u64(a.width);
         switch (vlog_subkind(v)) {
         case V_SYSTF_SIGNED:
            out->val = (a.width < 64)
               ? ((int64_t)(ua << (64 - a.width)) >> (64 - a.width))
               : (int64_t)ua;
            out->width = a.width;
            out->is_signed = true;
            return true;
         case V_SYSTF_UNSIGNED:
            out->val = (int64_t)ua;
            out->width = a.width;
            out->is_signed = false;
            return true;
         case V_SYSTF_CLOG2:
            if ((a.is_signed && a.val <= 1) || (!a.is_signed && ua <= 1)) {
               out->val = 0;
               out->width = 32;
               out->is_signed = true;
               return true;
            }
            {
               uint64_t u = (a.is_signed ? (uint64_t)a.val : ua) - 1u;
               int64_t lg = 0;
               while (u > 0) {
                  lg++;
                  u >>= 1;
               }
               out->val = lg;
               out->width = 32;
               out->is_signed = true;
               return true;
            }
         default:
            return false;
         }
      }
      return false;

   default:
      return false;
   }
}

static bool gen_eval_const(vlog_node_t v, const gen_env_t *env, int64_t *out)
{
   gen_val_t gv;
   if (!gen_eval_val(v, env, &gv))
      return false;
   *out = gv.val;
   return true;
}

static bool init_for_expr_strict_ok(vlog_node_t v, int depth)
{
   if (v == NULL || depth > 16)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return !(vlog_flags(v) & VLOG_F_FILL);
   case V_CAST:
      return false;
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      {
         vlog_node_t d = vlog_ref(v);
         switch (vlog_kind(d)) {
         case V_ENUM_NAME:
            return true;
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            if ((vlog_flags(d) & VLOG_F_RUNTIME_PARAM)
                || vlog_ranges(d) > 0 || vlog_is_real(d)
                || !vlog_has_value(d))
               return false;
            {
               vlog_node_t val = vlog_value(d);
               if (vlog_kind(val) == V_NUMBER
                   || vlog_kind(val) == V_STRING
                   || vlog_kind(val) == V_REF) {
                  number_t n;
                  return vlog_eval_const_num(v, &n);
               }
               vlog_node_t vt = vlog_has_type(d) ? vlog_type(d) : NULL;
               if (vt != NULL
                   && (!is_implicit_data_type(vt) || vlog_ranges(vt) > 0
                       || (vlog_flags(vt) & (VLOG_F_SIGNED | VLOG_F_UNSIGNED))))
                  return false;
               return init_for_expr_strict_ok(val, depth + 1);
            }
         default:
            return false;
         }
      }
   case V_UNARY:
      return init_for_expr_strict_ok(vlog_value(v), depth + 1);
   case V_BINARY:
      return init_for_expr_strict_ok(vlog_left(v), depth + 1)
         && init_for_expr_strict_ok(vlog_right(v), depth + 1);
   case V_COND_EXPR:
      return init_for_expr_strict_ok(vlog_value(v), depth + 1)
         && init_for_expr_strict_ok(vlog_left(v), depth + 1)
         && init_for_expr_strict_ok(vlog_right(v), depth + 1);
   case V_CONCAT:
      if (vlog_has_value(v)
          && !init_for_expr_strict_ok(vlog_value(v), depth + 1))
         return false;
      for (int i = 0; i < vlog_params(v); i++) {
         if (!init_for_expr_strict_ok(vlog_param(v, i), depth + 1))
            return false;
      }
      return vlog_params(v) > 0;
   case V_BIT_SELECT:
      if (!init_for_expr_strict_ok(vlog_value(v), depth + 1))
         return false;
      for (int i = 0; i < vlog_params(v); i++) {
         if (!init_for_expr_strict_ok(vlog_param(v, i), depth + 1))
            return false;
      }
      return true;
   case V_SYS_FCALL:
      for (int i = 0; i < vlog_params(v); i++) {
         if (!init_for_expr_strict_ok(vlog_param(v, i), depth + 1))
            return false;
      }
      return true;
   default:
      return false;
   }
}

static bool init_for_loop_bounds(vlog_node_t v, vlog_node_t *var_out,
                                 int64_t *iters_out)
{
   if (vlog_kind(v) != V_FOR_LOOP || !vlog_has_left(v)
       || !vlog_has_value(v) || !vlog_has_right(v))
      return false;

   vlog_node_t init = vlog_left(v);
   vlog_node_t cond = vlog_value(v);
   vlog_node_t step = vlog_right(v);
   if (vlog_kind(init) != V_FOR_INIT || vlog_kind(step) != V_FOR_STEP)
      return false;
   if (vlog_stmts(init) != 1 || vlog_stmts(step) != 1)
      return false;

   vlog_node_t is0 = vlog_stmt(init, 0);
   if (vlog_kind(is0) != V_BASSIGN || vlog_has_delay(is0))
      return false;
   vlog_node_t itgt = vlog_target(is0);
   if (vlog_kind(itgt) != V_REF || !vlog_has_ref(itgt))
      return false;
   vlog_node_t lvar = vlog_ref(itgt);
   if (vlog_kind(lvar) != V_VAR_DECL && vlog_kind(lvar) != V_LOCAL_DECL)
      return false;
   if (vlog_width(lvar) != 32 || !vlog_is_signed(lvar))
      return false;

   int64_t start = 0;
   if (!init_for_expr_strict_ok(vlog_value(is0), 0)
       || !gen_eval_const(vlog_value(is0), NULL, &start)
       || start < -65536 || start > 65536)
      return false;

   if (vlog_kind(cond) != V_BINARY)
      return false;
   const vlog_binary_t cop = vlog_subkind(cond);
   if (cop != V_BINARY_LT && cop != V_BINARY_LEQ
       && cop != V_BINARY_GT && cop != V_BINARY_GEQ
       && cop != V_BINARY_LOG_NEQ)
      return false;
   if (vlog_kind(vlog_left(cond)) != V_REF
       || !vlog_has_ref(vlog_left(cond))
       || vlog_ref(vlog_left(cond)) != lvar)
      return false;
   if (!vlog_is_signed(vlog_left(cond)) || !vlog_is_signed(vlog_right(cond)))
      return false;
   int64_t limit = 0;
   if (!init_for_expr_strict_ok(vlog_right(cond), 0)
       || !gen_eval_const(vlog_right(cond), NULL, &limit)
       || limit < -65536 || limit > 65536)
      return false;

   vlog_node_t ss0 = vlog_stmt(step, 0);
   int64_t delta = 0;
   if (vlog_kind(ss0) == V_PREFIX || vlog_kind(ss0) == V_POSTFIX) {
      vlog_node_t stgt = vlog_target(ss0);
      if (vlog_kind(stgt) != V_REF || !vlog_has_ref(stgt)
          || vlog_ref(stgt) != lvar)
         return false;
      delta = (vlog_subkind(ss0) == V_INCDEC_PLUS) ? 1 : -1;
   }
   else if ((vlog_kind(ss0) == V_BASSIGN && !vlog_has_delay(ss0))
            || (vlog_kind(ss0) == V_OP_ASSIGN
                && vlog_subkind(ss0) == V_ASSIGN_EQUALS)) {
      vlog_node_t stgt = vlog_target(ss0);
      vlog_node_t srhs = vlog_value(ss0);
      if (vlog_kind(stgt) != V_REF || !vlog_has_ref(stgt)
          || vlog_ref(stgt) != lvar || vlog_kind(srhs) != V_BINARY)
         return false;
      const vlog_binary_t sop = vlog_subkind(srhs);
      if (sop != V_BINARY_PLUS && sop != V_BINARY_MINUS)
         return false;
      if (vlog_kind(vlog_left(srhs)) != V_REF
          || !vlog_has_ref(vlog_left(srhs))
          || vlog_ref(vlog_left(srhs)) != lvar)
         return false;
      if (!init_for_expr_strict_ok(vlog_right(srhs), 0)
          || !gen_eval_const(vlog_right(srhs), NULL, &delta))
         return false;
      if (sop == V_BINARY_MINUS)
         delta = -delta;
   }
   else
      return false;

   if (delta == 0 || delta < -65536 || delta > 65536)
      return false;

   int64_t iters = 0;
   if (delta > 0 && (cop == V_BINARY_LT || cop == V_BINARY_LEQ
                     || cop == V_BINARY_LOG_NEQ)) {
      if (cop == V_BINARY_LT)
         iters = (limit > start) ? (limit - start + delta - 1) / delta : 0;
      else if (cop == V_BINARY_LEQ)
         iters = (limit >= start) ? (limit - start) / delta + 1 : 0;
      else {
         if (limit < start || ((limit - start) % delta) != 0)
            return false;
         iters = (limit - start) / delta;
      }
   }
   else if (delta < 0 && (cop == V_BINARY_GT || cop == V_BINARY_GEQ
                          || cop == V_BINARY_LOG_NEQ)) {
      const int64_t ad = -delta;
      if (cop == V_BINARY_GT)
         iters = (start > limit) ? (start - limit + ad - 1) / ad : 0;
      else if (cop == V_BINARY_GEQ)
         iters = (start >= limit) ? (start - limit) / ad + 1 : 0;
      else {
         if (limit > start || ((start - limit) % ad) != 0)
            return false;
         iters = (start - limit) / ad;
      }
   }
   else
      return false;

   if (iters < 0 || iters > 4096)
      return false;

   if (var_out != NULL)
      *var_out = lvar;
   if (iters_out != NULL)
      *iters_out = iters;
   return true;
}

typedef struct {
   vlog_node_t      root;
   hash_t          *subst;
   const gen_env_t *env;
   hset_t          *in_stmt;
   hash_t          *orig_map;
} gen_copy_ctx_t;

typedef struct {
   hset_t           *in_stmt;
   hset_t           *seen_arenas;
   A(object_t *)     roots;
} gen_stmt_scan_t;

static void gen_stmt_scan_cb(vlog_node_t v, void *arg)
{
   gen_stmt_scan_t *gs = arg;
   hset_insert(gs->in_stmt, v);
   object_t *obj = vlog_to_object(v);
   object_arena_t *a = object_arena(obj);
   if (!hset_contains(gs->seen_arenas, a)) {
      hset_insert(gs->seen_arenas, a);
      APUSH(gs->roots, obj);
   }
}

static bool gen_stmt_copy_pred(vlog_node_t v, void *arg)
{
   const gen_copy_ctx_t *gc = arg;
   if (!hset_contains(gc->in_stmt, v))
      return false;

   switch (vlog_kind(v)) {
   case V_REF:
      return vlog_has_ref(v)
          && (hash_get(gc->subst, vlog_ref(v)) != NULL
              || hset_contains(gc->in_stmt, vlog_ref(v)));
   case V_PART_SELECT:
   case V_BIT_SELECT:
   case V_CONCAT:
   case V_CAST:
      return true;
   default:
      return v == gc->root;
   }
}

static inline void note_gen_orig(hash_t *map, vlog_node_t copy, vlog_node_t orig)
{
   if (map == NULL || copy == NULL || orig == NULL)
      return;
   vlog_node_t prev = hash_get(map, orig);
   hash_put(map, copy, prev ?: orig);
}

static vlog_node_t make_gen_number(int64_t val, const loc_t *loc)
{
   vlog_node_t num = vlog_new(V_NUMBER);
   vlog_set_number(num, number_from_int(val));
   vlog_set_loc(num, loc);
   return num;
}

static vlog_node_t gen_stmt_rewrite_cb(vlog_node_t v, void *arg)
{
   const gen_copy_ctx_t *gc = arg;
   switch (vlog_kind(v)) {
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t repl = hash_get(gc->subst, vlog_ref(v));
         if (repl != NULL)
            vlog_set_ref(v, repl);
      }
      return v;

   case V_PART_SELECT:
      {
         int64_t cval;
         if (vlog_kind(vlog_left(v)) != V_NUMBER
             && gen_eval_const(vlog_left(v), gc->env, &cval)) {
            vlog_node_t old = vlog_left(v);
            vlog_node_t num = make_gen_number(cval, vlog_loc(old));
            note_gen_orig(gc->orig_map, num, old);
            vlog_set_left(v, num);
         }
         if (vlog_has_right(v) && vlog_kind(vlog_right(v)) != V_NUMBER
             && gen_eval_const(vlog_right(v), gc->env, &cval)) {
            vlog_node_t old = vlog_right(v);
            vlog_node_t num = make_gen_number(cval, vlog_loc(old));
            note_gen_orig(gc->orig_map, num, old);
            vlog_set_right(v, num);
         }
      }
      return v;

   case V_BIT_SELECT:
      {
         const unsigned np = vlog_params(v);
         for (unsigned i = 0; i < np; i++) {
            vlog_node_t p = vlog_param(v, i);
            int64_t cval;
            if (vlog_kind(p) != V_NUMBER && gen_eval_const(p, gc->env, &cval)) {
               vlog_node_t num = make_gen_number(cval, vlog_loc(p));
               note_gen_orig(gc->orig_map, num, p);
               vlog_set_param(v, i, num);
            }
         }
      }
      return v;

   case V_CONCAT:
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) != V_NUMBER) {
         int64_t cval;
         if (gen_eval_const(vlog_value(v), gc->env, &cval)) {
            vlog_node_t old = vlog_value(v);
            vlog_node_t num = make_gen_number(cval, vlog_loc(old));
            note_gen_orig(gc->orig_map, num, old);
            vlog_set_value(v, num);
         }
      }
      return v;

   case V_CAST:
      if (vlog_subkind(v) == V_CAST_WIDTH && vlog_has_left(v)
          && vlog_kind(vlog_left(v)) != V_NUMBER) {
         int64_t cval;
         if (gen_eval_const(vlog_left(v), gc->env, &cval)) {
            vlog_node_t old = vlog_left(v);
            vlog_node_t num = make_gen_number(cval, vlog_loc(old));
            note_gen_orig(gc->orig_map, num, old);
            vlog_set_left(v, num);
         }
      }
      return v;

   default:
      return v;
   }
}

static vlog_node_t specialize_gen_stmt(analyze_ctx_t *ctx, vlog_node_t s,
                                       const gen_env_t *env,
                                       hash_t *subst, bool has_subst)
{
   if (!has_subst)
      return s;

   if (ctx->gen_orig_map == NULL)
      ctx->gen_orig_map = hash_new(64);

   gen_stmt_scan_t gs = {
      .in_stmt     = hset_new(32),
      .seen_arenas = hset_new(8),
      .roots       = AINIT,
   };
   object_t *root_obj = vlog_to_object(s);
   hset_insert(gs.seen_arenas, object_arena(root_obj));
   APUSH(gs.roots, root_obj);
   vlog_visit(s, gen_stmt_scan_cb, &gs);

   gen_copy_ctx_t gc = {
      .root     = s,
      .subst    = subst,
      .env      = env,
      .in_stmt  = gs.in_stmt,
      .orig_map = ctx->gen_orig_map,
   };

   object_copy_ctx_t *copy = xcalloc_flex(sizeof(object_copy_ctx_t),
                                          gs.roots.count, sizeof(object_t *));
   copy->generation   = object_next_generation();
   copy->pred_context = &gc;
   copy->orig_map     = ctx->gen_orig_map;
   copy->nroots       = gs.roots.count;
   for (unsigned i = 0; i < gs.roots.count; i++)
      copy->roots[i] = gs.roots.items[i];
   copy->should_copy[OBJECT_TAG_VLOG] = (object_copy_pred_t)gen_stmt_copy_pred;

   object_copy_begin(copy);
   object_copy_finish(copy);

   vlog_node_t copied = vlog_from_object(copy->roots[0]);
   free(copy);
   ACLEAR(gs.roots);
   hset_free(gs.seen_arenas);
   hset_free(gs.in_stmt);

   return vlog_rewrite(copied, NULL, gen_stmt_rewrite_cb, &gc);
}

static vlog_node_t make_gen_localparam(hash_t *orig_map, vlog_node_t orig,
                                       int64_t val)
{
   vlog_node_t lp = vlog_new(V_LOCALPARAM);
   vlog_set_ident(lp, vlog_ident(orig));
   vlog_set_loc(lp, vlog_loc(orig));
   if (vlog_has_type(orig))
      vlog_set_type(lp, vlog_type(orig));
   vlog_node_t num = make_gen_number(val, vlog_loc(orig));
   note_gen_orig(orig_map, lp, orig);
   note_gen_orig(orig_map, num, orig);
   vlog_set_value(lp, num);
   return lp;
}

static vlog_node_t clone_gen_local_sig(hash_t *orig_map, vlog_node_t d,
                                       ident_t gen_path)
{
   const vlog_kind_t k = vlog_kind(d);
   vlog_node_t c = vlog_new(k);
   vlog_set_ident(c, ident_sprintf("%s.%s", istr(gen_path),
                                   istr(vlog_ident(d))));
   vlog_set_loc(c, vlog_loc(d));
   if (k == V_VAR_DECL)
      vlog_set_flags(c, vlog_flags(d));
   else if (k == V_NET_DECL)
      vlog_set_subkind(c, vlog_subkind(d));
   if (vlog_has_type(d))
      vlog_set_type(c, vlog_type(d));
   const int nr = vlog_ranges(d);
   for (int i = 0; i < nr; i++)
      vlog_add_range(c, vlog_range(d, i));
   note_gen_orig(orig_map, c, d);
   return c;
}

static bool add_gen_local_sig(analyze_ctx_t *ctx, vlog_node_t orig,
                              ident_t gen_path, vlog_node_t *clone_out)
{
   if (sig_type_is_nettype(orig))
      return false;
   if (vlog_kind(orig) == V_NET_DECL && vlog_has_value(orig))
      return false;   // Inline net assignment inside gen block
   if (vlog_kind(orig) == V_VAR_DECL && vlog_has_value(orig))
      return false;   // Var initializer inside gen block
   if (vlog_kind(orig) == V_NET_DECL && vlog_has_delay(orig))
      return false;

   uint32_t w = 0, n = 0;
   bool two_state = false;
   island_sig_eject_reason_t r = ISIG_EJ_NONE;
   if (!check_sig_type_eligible(orig, &w, &n, &two_state, &r))
      return false;

   vlog_node_t d_copy = clone_gen_local_sig(ctx->gen_orig_map, orig, gen_path);

   uint32_t idx = ctx->nsigs++;
   if (idx >= ctx->cap_sigs) {
      ctx->cap_sigs *= 2;
      ctx->sigs = xrealloc_array(ctx->sigs, ctx->cap_sigs, sizeof(sig_meta_t));
   }

   sig_meta_t *s = &(ctx->sigs[idx]);
   memset(s, 0, sizeof(*s));
   s->decl = d_copy;
   s->orig_decl = orig;
   s->name = vlog_ident(d_copy);
   s->gen_path = gen_path;
   s->orig_name = vlog_ident(orig);
   s->width = w;
   s->nelems = n;
   s->two_state = two_state;
   s->eligible = true;
   s->is_gen_local = true;

   hash_put(ctx->decl_map, d_copy, (void *)(uintptr_t)(idx + 1));
   *clone_out = d_copy;
   return true;
}

static bool expand_gen_node(analyze_ctx_t *ctx, vlog_node_t node,
                            gen_env_t *env, hash_t *subst,
                            ident_t path_prefix, bool in_for_iter,
                            bool has_subst);

static bool expand_gen_block(analyze_ctx_t *ctx, vlog_node_t blk,
                             gen_env_t *env, hash_t *subst,
                             ident_t blk_path, bool in_for_iter,
                             bool has_subst)
{
   const unsigned saved_env = env->count;
   A(vlog_node_t) added_keys = AINIT;
   A(vlog_node_t) saved_vals = AINIT;

   const int ndecls = vlog_decls(blk);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(blk, i);
      const vlog_kind_t dk = vlog_kind(d);
      if (dk == V_LOCALPARAM) {
         if (vlog_ranges(d) > 0 || !vlog_has_value(d))
            goto fail;
         int64_t val;
         if (!gen_eval_const(vlog_value(d), env, &val))
            goto fail;
         vlog_node_t lp = make_gen_localparam(ctx->gen_orig_map, d, val);
         gen_env_entry_t e = { .decl = d, .val = val, .lp = lp };
         APUSH(*env, e);
         APUSH(added_keys, d);
         APUSH(saved_vals, hash_get(subst, d));
         hash_put(subst, d, lp);
         has_subst = true;
      }
      else if (dk == V_VAR_DECL || dk == V_NET_DECL) {
         // Compiler-synthetic SVA helper variables ($tickN, $disableN,
         // $sampled.*) inside a non-loop if-generate block are only touched
         // by SVA helpers/assertions and never by RTL island processes.
         if (!in_for_iter && dk == V_VAR_DECL && vlog_has_ident(d)) {
            const char *dn = istr(vlog_ident(d));
            if (strncmp(dn, "$tick", 5) == 0
                || strncmp(dn, "$disable", 8) == 0
                || strncmp(dn, "$sampled.", 9) == 0)
               continue;
         }
         vlog_node_t d_copy = NULL;
         if (!add_gen_local_sig(ctx, d, blk_path, &d_copy))
            goto fail;
         APUSH(added_keys, d);
         APUSH(saved_vals, hash_get(subst, d));
         hash_put(subst, d, d_copy);
         has_subst = true;
      }
      else if (dk == V_GENVAR_DECL || dk == V_TYPE_DECL || dk == V_ENUM_DECL
               || dk == V_IMPORT_DECL || dk == V_SVA_DECL) {
         continue;
      }
      else
         goto fail;
   }

   const int nstmts = vlog_stmts(blk);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(blk, i);
      if (!expand_gen_node(ctx, s, env, subst, blk_path, in_for_iter, has_subst))
         goto fail;
   }

   for (int i = (int)added_keys.count - 1; i >= 0; i--)
      hash_put(subst, added_keys.items[i], saved_vals.items[i]);
   ACLEAR(added_keys);
   ACLEAR(saved_vals);
   env->count = saved_env;
   return true;

fail:
   for (int i = (int)added_keys.count - 1; i >= 0; i--)
      hash_put(subst, added_keys.items[i], saved_vals.items[i]);
   ACLEAR(added_keys);
   ACLEAR(saved_vals);
   env->count = saved_env;
   return false;
}

static bool eval_gen_for_step(vlog_node_t step_node, vlog_node_t gv,
                              const gen_env_t *env, int64_t cur_val,
                              int64_t *next_out)
{
   if (step_node == NULL || vlog_kind(step_node) != V_FOR_STEP
       || vlog_stmts(step_node) != 1)
      return false;

   vlog_node_t st = vlog_stmt(step_node, 0);
   switch (vlog_kind(st)) {
   case V_PREFIX:
   case V_POSTFIX:
      if (!vlog_has_target(st) || vlog_kind(vlog_target(st)) != V_REF
          || !vlog_has_ref(vlog_target(st))
          || vlog_ref(vlog_target(st)) != gv)
         return false;
      if (vlog_subkind(st) == V_INCDEC_PLUS) {
         *next_out = cur_val + 1;
         return true;
      }
      if (vlog_subkind(st) == V_INCDEC_MINUS) {
         *next_out = cur_val - 1;
         return true;
      }
      return false;

   case V_OP_ASSIGN:
      if (!vlog_has_target(st) || vlog_kind(vlog_target(st)) != V_REF
          || !vlog_has_ref(vlog_target(st))
          || vlog_ref(vlog_target(st)) != gv)
         return false;
      {
         int64_t rhs;
         if (!gen_eval_const(vlog_value(st), env, &rhs))
            return false;
         switch (vlog_subkind(st)) {
         case V_ASSIGN_PLUS:  *next_out = cur_val + rhs; return true;
         case V_ASSIGN_MINUS: *next_out = cur_val - rhs; return true;
         case V_ASSIGN_TIMES: *next_out = cur_val * rhs; return true;
         default:             return false;
         }
      }

   case V_BASSIGN:
      if (!vlog_has_target(st) || vlog_kind(vlog_target(st)) != V_REF
          || !vlog_has_ref(vlog_target(st))
          || vlog_ref(vlog_target(st)) != gv)
         return false;
      return gen_eval_const(vlog_value(st), env, next_out);

   default:
      return false;
   }
}

static bool expand_gen_node(analyze_ctx_t *ctx, vlog_node_t node,
                            gen_env_t *env, hash_t *subst,
                            ident_t path_prefix, bool in_for_iter,
                            bool has_subst)
{
   (void)in_for_iter;
   const vlog_kind_t k = vlog_kind(node);
   switch (k) {
   case V_ASSIGN:
   case V_ALWAYS:
      if (ctx->gen_procs.count >= NVC_ISLAND_MAX_GEN_PROCS)
         return false;
      {
         vlog_node_t spec = specialize_gen_stmt(ctx, node, env, subst,
                                                has_subst);
         gen_proc_item_t item = { .stmt = spec, .orig_stmt = node };
         APUSH(ctx->gen_procs, item);
      }
      return true;

   case V_GEN_BLOCK:
      {
         ident_t bname = vlog_ident(node);
         ident_t bpath = path_prefix != NULL
            ? ident_sprintf("%s%%%s", istr(path_prefix), istr(bname))
            : ident_sprintf("%%%s", istr(bname));
         return expand_gen_block(ctx, node, env, subst, bpath, in_for_iter,
                                 has_subst);
      }

   case V_IF_GENERATE:
      {
         const int nconds = vlog_conds(node);
         for (int c = 0; c < nconds; c++) {
            vlog_node_t cond = vlog_cond(node, c);
            if (vlog_has_value(cond)) {
               int64_t val = 0;
               if (!gen_eval_const(vlog_value(cond), env, &val))
                  return false;
               if (val == 0)
                  continue;
            }
            const int ns = vlog_stmts(cond);
            for (int j = 0; j < ns; j++) {
               if (!expand_gen_node(ctx, vlog_stmt(cond, j), env, subst,
                                    path_prefix, in_for_iter, has_subst))
                  return false;
            }
            return true;
         }
         return true;
      }

   case V_FOR_GENERATE:
      {
         if (!vlog_has_left(node) || !vlog_has_value(node)
             || !vlog_has_right(node) || vlog_stmts(node) != 1)
            return false;

         vlog_node_t init = vlog_left(node);
         if (vlog_kind(init) != V_FOR_INIT || vlog_stmts(init) != 1)
            return false;

         vlog_node_t is0 = vlog_stmt(init, 0);
         if (vlog_kind(is0) != V_BASSIGN || vlog_kind(vlog_target(is0)) != V_REF
             || !vlog_has_ref(vlog_target(is0)))
            return false;

         vlog_node_t gv = vlog_ref(vlog_target(is0));
         if (vlog_kind(gv) != V_GENVAR_DECL)
            return false;

         vlog_node_t blk = vlog_stmt(node, 0);
         if (vlog_kind(blk) != V_GEN_BLOCK)
            return false;

         int64_t cur_val = 0;
         if (!gen_eval_const(vlog_value(is0), env, &cur_val))
            return false;

         vlog_node_t saved_sub = hash_get(subst, gv);
         const unsigned saved_env = env->count;
         gen_env_entry_t ge = { .decl = gv, .val = cur_val, .lp = NULL };
         APUSH(*env, ge);

         bool ok = true;
         unsigned iters = 0;
         while (true) {
            env->items[saved_env].val = cur_val;
            int64_t cond_val = 0;
            if (!gen_eval_const(vlog_value(node), env, &cond_val)) {
               ok = false;
               break;
            }
            if (cond_val == 0)
               break;
            if (++iters > NVC_ISLAND_MAX_GEN_ITERS) {
               ok = false;
               break;
            }

            vlog_node_t lp = make_gen_localparam(ctx->gen_orig_map, gv, cur_val);
            env->items[saved_env].lp = lp;
            hash_put(subst, gv, lp);

            ident_t bname = vlog_ident(blk);
            ident_t ipath = path_prefix != NULL
               ? ident_sprintf("%s%%%s[%" PRIi64 "]", istr(path_prefix),
                               istr(bname), cur_val)
               : ident_sprintf("%%%s[%" PRIi64 "]", istr(bname), cur_val);

            if (!expand_gen_block(ctx, blk, env, subst, ipath, true, true)) {
               ok = false;
               break;
            }

            int64_t next_val = 0;
            if (!eval_gen_for_step(vlog_right(node), gv, env, cur_val,
                                   &next_val)) {
               ok = false;
               break;
            }
            cur_val = next_val;
         }

         hash_put(subst, gv, saved_sub);
         env->count = saved_env;
         return ok;
      }

   case V_INST_LIST:
   case V_INITIAL:
   case V_FINAL:
   case V_GATE_INST:
   case V_UDP_TABLE:
   case V_SPECIFY:
      APUSH(ctx->gen_ext_stmts,
            specialize_gen_stmt(ctx, node, env, subst, has_subst));
      return true;

   case V_DEFPARAM:
      return true;

   default:
      return false;
   }
}

static void expand_module_generates(analyze_ctx_t *ctx)
{
   if (vlog_flags(ctx->body) & VLOG_F_GEN_BODY)
      return;

   const int nstmts = vlog_stmts(ctx->body);
   bool has_gen = false;
   for (int i = 0; i < nstmts; i++) {
      const vlog_kind_t k = vlog_kind(vlog_stmt(ctx->body, i));
      if (k == V_GEN_BLOCK || k == V_IF_GENERATE || k == V_FOR_GENERATE) {
         has_gen = true;
         break;
      }
   }
   if (!has_gen)
      return;

   ctx->expanded_gens = hset_new(16);
   ctx->gen_orig_map = hash_new(64);
   gen_env_t env = AINIT;
   hash_t *subst = hash_new(32);

   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(ctx->body, i);
      const vlog_kind_t k = vlog_kind(s);
      if (k != V_GEN_BLOCK && k != V_IF_GENERATE && k != V_FOR_GENERATE)
         continue;

      const unsigned saved_procs = ctx->gen_procs.count;
      const unsigned saved_ext = ctx->gen_ext_stmts.count;
      const uint32_t saved_sigs = ctx->nsigs;

      if (expand_gen_node(ctx, s, &env, subst, NULL, false, false))
         hset_insert(ctx->expanded_gens, s);
      else {
         // Roll back partial expansion and fall back to conservative prescan
         for (uint32_t j = saved_sigs; j < ctx->nsigs; j++)
            hash_put(ctx->decl_map, ctx->sigs[j].decl, NULL);
         ctx->nsigs = saved_sigs;
         ctx->gen_procs.count = saved_procs;
         ctx->gen_ext_stmts.count = saved_ext;
      }
   }

   hash_free(subst);
   ACLEAR(env);
}

static void mark_force_cb(vlog_node_t v, void *arg)
{
   analyze_ctx_t *ctx = arg;
   if (vlog_has_target(v)) {
      ref_scan_t rs = {
         .ctx              = ctx,
         .mark_ext_read    = true,
         .mark_ext_written = true,
         .force_reason     = ISIG_EJ_FORCE_TARGET,
      };
      vlog_visit(vlog_target(v), scan_refs_cb, &rs);
   }
}

// The flat analysis (svsim) lets the non-blocking assignments of
// flip-flop processes write a variable of the body that the kernel forces
// or holds with a procedural assign (which the parser makes a force): the
// runtime blocks the stores while it is forced (svsim_set_forced)
static void mark_force_held_cb(vlog_node_t v, void *arg)
{
   analyze_ctx_t *ctx = arg;
   if (!vlog_has_target(v))
      return;

   vlog_node_t t = vlog_target(v);
   if (vlog_kind(t) == V_REF && vlog_has_ref(t)
       && vlog_kind(vlog_ref(t)) == V_VAR_DECL) {
      const int idx = find_sig_idx(ctx, vlog_ref(t));
      if (idx >= 0 && ctx->sigs[idx].nelems == 1
          && !ctx->sigs[idx].is_gen_local) {
         sig_meta_t *s = &(ctx->sigs[idx]);
         if (s->eject_reason == ISIG_EJ_NONE
             || s->eject_reason == ISIG_EJ_FORCE_HELD) {
            mark_sig_external(s, ISIG_EJ_FORCE_HELD);
            s->ext_read = true;
            return;
         }
      }
   }

   mark_force_cb(v, arg);
}

static void prescan_forces(analyze_ctx_t *ctx)
{
   if (ctx->flat) {
      vlog_visit_only(ctx->body, mark_force_held_cb, ctx, V_FORCE);
      vlog_visit_only(ctx->body, mark_force_held_cb, ctx, V_RELEASE);

      // A variable also forced through a part of it or from another
      // module is an ordinary force target
      for (uint32_t i = 0; i < ctx->nsigs; i++) {
         sig_meta_t *s = &(ctx->sigs[i]);
         if (s->eject_reason == ISIG_EJ_FORCE_HELD && s->ext_written)
            s->eject_reason = ISIG_EJ_FORCE_TARGET;
      }
      return;
   }

   vlog_visit_only(ctx->body, mark_force_cb, ctx, V_FORCE);
   vlog_visit_only(ctx->body, mark_force_cb, ctx, V_RELEASE);
}

typedef struct {
   analyze_ctx_t              *ctx;
   proc_meta_t                *proc;
   hset_t                     *locals;
   hset_t                     *read_set;
   hset_t                     *write_set;
   A(vlog_node_t)              active_funcs;
   bool                        allow_nbassign;
   bool                        comb_nba_mode;
   bool                        allow_mod_bassign;
   bool                        allow_report;
   bool                        saw_report;
   bool                        in_func;
   island_proc_eject_reason_t  reject;
} check_ctx_t;

static void add_u32_unique(uint32_t **arr, uint32_t *count, hset_t *seen,
                           uint32_t val)
{
   void *key = (void *)(uintptr_t)(val + 1);
   if (hset_contains(seen, key))
      return;
   hset_insert(seen, key);

   *arr = xrealloc_array(*arr, *count + 1, sizeof(uint32_t));
   (*arr)[(*count)++] = val;
}

static bool delay_expr_const(vlog_node_t v);

// The signal a non-blocking assignment with a constant intra-assignment
// delay updates, if svsim can make the update when the delay has passed
// (island_proc_t dly_writes): the whole of a variable of at most 64 bits,
// one bit of a vector variable or a constant part of one of at most 64
// bits.  Else -1.
static int delayed_nba_target(const analyze_ctx_t *ctx, vlog_node_t v)
{
   vlog_node_t delay = vlog_delay(v);
   if (vlog_kind(delay) != V_DELAY_CONTROL || vlog_params(delay) > 0
       || !delay_expr_const(vlog_value(delay)))
      return -1;

   vlog_node_t tgt = vlog_target(v), ref = tgt;
   bool narrow = false;   // At most 64 bits whatever the variable's width
   switch (vlog_kind(tgt)) {
   case V_REF:
      break;
   case V_BIT_SELECT:
      if (vlog_params(tgt) != 1)
         return -1;
      ref = vlog_value(tgt);
      narrow = true;
      break;
   case V_PART_SELECT:
      if (vlog_subkind(tgt) != V_RANGE_CONST)
         return -1;
      ref = vlog_value(tgt);
      break;
   default:
      return -1;
   }

   if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
      return -1;

   const int idx = find_sig_idx(ctx, vlog_ref(ref));
   if (idx < 0)
      return -1;

   const sig_meta_t *sm = &(ctx->sigs[idx]);
   if (!sm->eligible || sm->nelems != 1 || (!narrow && sm->width > 64))
      return -1;

   return idx;
}

static void fail_proc(check_ctx_t *cc, island_proc_eject_reason_t r)
{
   if (cc->reject == IPROC_EJ_NONE)
      cc->reject = r;
}

static bool is_pure_systf(vlog_node_t v)
{
   switch (vlog_subkind(v)) {
   case V_SYSTF_SIGNED:
   case V_SYSTF_UNSIGNED:
   case V_SYSTF_BITS:
      return true;
   // Non-constant $clog2 lowers to a VPI syscall (clog2_tf) which cannot run
   // inside an island function (constant $clog2 is already folded to V_NUMBER).
   default:
      {
         static const char *const pure_names[] = {
            "$isunknown",
            "$left", "$right", "$low", "$high", "$size", "$dimensions",
            "$unpacked_dimensions", "$increment",
         };
         ident_t id = vlog_ident(v);
         for (size_t i = 0; i < ARRAY_LEN(pure_names); i++) {
            if (id == ident_new(pure_names[i]))
               return true;
         }
         return false;
      }
   }
}

static bool check_expr(check_ctx_t *cc, vlog_node_t v);
static bool check_stmt(check_ctx_t *cc, vlog_node_t v);

static bool is_report_systf(vlog_node_t v)
{
   static const char *const names[] = {
      "$display",  "$displayb",  "$displayo",  "$displayh",
      "$write",    "$writeb",    "$writeo",    "$writeh",
      "$strobe",   "$strobeb",   "$strobeo",   "$strobeh",
      "$fdisplay", "$fdisplayb", "$fdisplayo", "$fdisplayh",
      "$fwrite",   "$fwriteb",   "$fwriteo",   "$fwriteh",
      "$fstrobe",  "$fstrobeb",  "$fstrobeo",  "$fstrobeh",
      "$info",     "$warning",   "$error",     "$fatal",
      "$finish",   "$stop",
   };
   ident_t id = vlog_ident(v);
   for (size_t i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]))
         return true;
   }
   return false;
}

static bool is_report_arg_systf(vlog_node_t v)
{
   if (is_pure_systf(v))
      return true;

   static const char *const names[] = {
      "$time", "$stime", "$realtime", "$simtime",
      "$sformatf", "$psprintf", "$typename",
      "$itor", "$rtoi", "$bitstoreal", "$realtobits",
      "$shortrealtobits", "$bitstoshortreal",
      "$countones", "$onehot", "$onehot0", "$countbits",
      "$clog2", "$test$plusargs",
   };
   ident_t id = vlog_ident(v);
   for (size_t i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]))
         return true;
   }
   return false;
}

typedef struct {
   check_ctx_t *cc;
   bool         ok;
} report_arg_scan_t;

static void check_report_arg_cb(vlog_node_t n, void *arg)
{
   report_arg_scan_t *rs = arg;
   if (!rs->ok)
      return;

   switch (vlog_kind(n)) {
   case V_HIER_REF:
      fail_proc(rs->cc, IPROC_EJ_HIER_REF);
      rs->ok = false;
      break;
   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
   case V_USER_TCALL:
   case V_METHOD_CALL:
   case V_STD_RANDOMIZE:
   case V_CLASS_NEW:
   case V_DYNAMIC_NEW:
      fail_proc(rs->cc, IPROC_EJ_SYSCALL);
      rs->ok = false;
      break;
   case V_SYS_FCALL:
      if (!is_report_arg_systf(n)) {
         fail_proc(rs->cc, IPROC_EJ_SYSCALL);
         rs->ok = false;
      }
      break;
   case V_USER_FCALL:
      {
         const bool saved_rep = rs->cc->allow_report;
         rs->cc->allow_report = false;
         if (!check_expr(rs->cc, n))
            rs->ok = false;
         rs->cc->allow_report = saved_rep;
      }
      break;
   case V_REF:
      if (vlog_has_ref(n)) {
         vlog_node_t d = vlog_ref(n);
         if ((vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_NET_DECL
              || vlog_kind(d) == V_PORT_DECL)
             && !hset_contains(rs->cc->locals, d)) {
            const int idx = find_sig_idx(rs->cc->ctx, d);
            if (idx >= 0 && rs->cc->ctx->sigs[idx].eligible) {
               add_u32_unique(&rs->cc->proc->reads.items,
                              &rs->cc->proc->reads.count,
                              rs->cc->read_set, (uint32_t)idx);
            }
         }
      }
      break;
   default:
      break;
   }
}

static bool check_report_call_args(check_ctx_t *cc, vlog_node_t call)
{
   report_arg_scan_t rs = { .cc = cc, .ok = true };
   const unsigned np = vlog_params(call);
   for (unsigned i = 0; i < np && rs.ok; i++)
      vlog_visit(vlog_param(call, i), check_report_arg_cb, &rs);
   return rs.ok;
}

static bool expr_const_truth(vlog_node_t expr, bool *is_true)
{
   if (expr == NULL)
      return false;

   if (vlog_eval_const_truth(expr, is_true))
      return true;

   int64_t val = 0;
   if (gen_eval_const(expr, NULL, &val)) {
      *is_true = (val != 0);
      return true;
   }

   if (vlog_kind(expr) == V_BINARY) {
      const vlog_binary_t op = vlog_subkind(expr);
      if (op == V_BINARY_LOG_AND || op == V_BINARY_AND) {
         bool lt = false, rt = false;
         if ((expr_const_truth(vlog_left(expr), &lt) && !lt)
             || (expr_const_truth(vlog_right(expr), &rt) && !rt)) {
            *is_true = false;
            return true;
         }
      }
      else if (op == V_BINARY_LOG_OR) {
         bool lt = false, rt = false;
         if ((expr_const_truth(vlog_left(expr), &lt) && lt)
             || (expr_const_truth(vlog_right(expr), &rt) && rt)) {
            *is_true = true;
            return true;
         }
      }
   }
   else if (vlog_kind(expr) == V_UNARY && vlog_subkind(expr) == V_UNARY_NOT) {
      bool t = false;
      if (expr_const_truth(vlog_value(expr), &t)) {
         *is_true = !t;
         return true;
      }
   }

   return false;
}

static bool report_stmt_is_dead(vlog_node_t v);

static bool report_block_is_dead(vlog_node_t parent)
{
   const unsigned ns = vlog_stmts(parent);
   for (unsigned i = 0; i < ns; i++) {
      if (!report_stmt_is_dead(vlog_stmt(parent, i)))
         return false;
   }
   return true;
}

static bool report_stmt_is_dead(vlog_node_t v)
{
   if (v == NULL)
      return true;

   switch (vlog_kind(v)) {
   case V_EMPTY:
      return true;
   case V_SEQ_BLOCK:
      return report_block_is_dead(v);
   case V_IF:
      if (vlog_flags(v) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))
         return false;
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         if (vlog_has_value(c)) {
            bool ct = false;
            if (expr_const_truth(vlog_value(c), &ct)) {
               if (!ct)
                  continue;
               return report_block_is_dead(c);
            }
            if (!report_block_is_dead(c))
               return false;
         }
         else
            return report_block_is_dead(c);
      }
      return true;
   case V_ASSERT:
   case V_ASSUME:
      {
         bool ct = false;
         if (expr_const_truth(vlog_value(v), &ct) && ct) {
            if (vlog_conds(v) == 0)
               return true;
            return report_block_is_dead(vlog_cond(v, 0));
         }
         return false;
      }
   case V_SYS_TCALL:
      return false;
   default:
      return false;
   }
}

static vlog_node_t unwrap_typedef(vlog_node_t t)
{
   while (t != NULL && vlog_kind(t) == V_TYPE_DECL && vlog_has_type(t))
      t = vlog_type(t);
   return t;
}

// A constant select index.  For --sv-engine=fast also an expression
// the front end left unfolded, such as a sum of macro values
static bool sv_select_const(const analyze_ctx_t *ctx, vlog_node_t v,
                            int64_t *out)
{
   return vlog_get_const(v, out)
      || (ctx->flat && gen_eval_const(v, NULL, out));
}

static bool sv_expr_bit_range(const analyze_ctx_t *ctx, vlog_node_t expr,
                              uint32_t *sig_idx_out, uint64_t *bit_lo_out,
                              uint64_t *bit_hi_out, hset_t *locals,
                              bool *exact_out)
{
   vlog_node_t steps[16];
   int nsteps = 0;
   vlog_node_t cur = expr;
   while (cur != NULL && vlog_kind(cur) != V_REF) {
      const vlog_kind_t k = vlog_kind(cur);
      if (k != V_MEMBER_REF && k != V_BIT_SELECT && k != V_PART_SELECT)
         return false;
      if (nsteps >= 16)
         return false;
      steps[nsteps++] = cur;
      cur = vlog_value(cur);
   }

   if (cur == NULL || vlog_kind(cur) != V_REF || !vlog_has_ref(cur))
      return false;
   vlog_node_t d = vlog_ref(cur);
   if (locals != NULL && hset_contains(locals, d))
      return false;

   const int idx = find_sig_idx(ctx, d);
   if (idx < 0)
      return false;

   *sig_idx_out = (uint32_t)idx;

   const sig_meta_t *s = &(ctx->sigs[idx]);
   const uint64_t total_bits = (uint64_t)s->width * s->nelems;
   uint64_t elem_lo = 0, elem_hi = s->nelems > 0 ? s->nelems - 1 : 0;
   uint64_t bit_off = 0, bit_w = s->width;
   vlog_node_t cur_type = vlog_has_type(s->decl) ? vlog_type(s->decl) : NULL;
   const int n_unpacked = vlog_ranges(s->decl);
   int unpacked_dim = 0, packed_dim = 0;
   bool exact = (total_bits > 0 && cur_type != NULL);

   for (int si = nsteps - 1; si >= 0 && exact; si--) {
      vlog_node_t step = steps[si];
      const vlog_kind_t sk = vlog_kind(step);
      cur_type = unwrap_typedef(cur_type);
      if (cur_type == NULL) {
         exact = false;
         break;
      }

      if (sk == V_MEMBER_REF) {
         if (unpacked_dim != n_unpacked
             || vlog_kind(cur_type) != V_STRUCT_DECL
             || !(vlog_flags(cur_type) & VLOG_F_PACKED)) {
            exact = false;
            break;
         }
         vlog_node_t mdecl = NULL;
         if (vlog_has_ref(step))
            mdecl = vlog_ref(step);
         else if (vlog_has_ident(step)) {
            ident_t mid = vlog_ident(step);
            const int nd = vlog_decls(cur_type);
            for (int k = 0; k < nd; k++) {
               vlog_node_t fd = vlog_decl(cur_type, k);
               if (vlog_ident(fd) == mid) {
                  mdecl = fd;
                  break;
               }
            }
         }
         if (mdecl == NULL || !vlog_has_type(mdecl)) {
            exact = false;
            break;
         }
         const unsigned moff = vlog_packed_offset(cur_type, mdecl);
         const unsigned mw = vlog_size(vlog_type(mdecl));
         if (mw == 0 || moff + mw > bit_w) {
            exact = false;
            break;
         }
         bit_off += moff;
         bit_w = mw;
         cur_type = vlog_type(mdecl);
         packed_dim = 0;
      }
      else if (sk == V_BIT_SELECT) {
         const unsigned np = vlog_params(step);
         for (unsigned p = 0; p < np && exact; p++) {
            int64_t iv;
            if (!sv_select_const(ctx, vlog_param(step, p), &iv)) {
               exact = false;
               break;
            }
            if (unpacked_dim < n_unpacked) {
               vlog_node_t r = vlog_range(s->decl, unpacked_dim);
               int64_t l, rr;
               const unsigned dsz = vlog_size(r);
               if (dsz == 0 || !vlog_bounds(r, &l, &rr)) {
                  exact = false;
                  break;
               }
               const int64_t pos = (l <= rr) ? (iv - l) : (l - iv);
               if (pos < 0 || (uint64_t)pos >= dsz) {
                  exact = false;
                  break;
               }
               const uint64_t stride = (elem_hi - elem_lo + 1) / dsz;
               elem_lo += (uint64_t)pos * stride;
               elem_hi = elem_lo + stride - 1;
               unpacked_dim++;
            }
            else {
               cur_type = unwrap_typedef(cur_type);
               int64_t l = 0, rr = 0;
               uint64_t dsz = 0;
               if (cur_type != NULL && vlog_kind(cur_type) == V_DATA_TYPE
                   && packed_dim < vlog_ranges(cur_type)) {
                  vlog_node_t r = vlog_range(cur_type, packed_dim);
                  dsz = vlog_size(r);
                  if (dsz == 0 || !vlog_bounds(r, &l, &rr)) {
                     exact = false;
                     break;
                  }
                  packed_dim++;
               }
               else if (packed_dim == 0 && bit_w > 0) {
                  l = (int64_t)bit_w - 1;
                  rr = 0;
                  dsz = bit_w;
                  packed_dim++;
               }
               else {
                  exact = false;
                  break;
               }
               const int64_t pos = (l >= rr) ? (l - iv) : (iv - l);
               if (pos < 0 || (uint64_t)pos >= dsz || bit_w < dsz) {
                  exact = false;
                  break;
               }
               const uint64_t ew = bit_w / dsz;
               bit_off += (uint64_t)pos * ew;
               bit_w = ew;
            }
         }
      }
      else if (sk == V_PART_SELECT) {
         if (unpacked_dim != n_unpacked) {
            exact = false;
            break;
         }
         int64_t dl = 0, dr = 0;
         uint64_t dsz = 0;
         if (vlog_kind(cur_type) == V_DATA_TYPE
             && packed_dim < vlog_ranges(cur_type)) {
            vlog_node_t r = vlog_range(cur_type, packed_dim);
            dsz = vlog_size(r);
            if (dsz == 0 || !vlog_bounds(r, &dl, &dr)) {
               exact = false;
               break;
            }
         }
         else if (packed_dim == 0 && bit_w > 0) {
            dl = (int64_t)bit_w - 1;
            dr = 0;
            dsz = bit_w;
         }
         else {
            exact = false;
            break;
         }

         int64_t sl = 0, sr = 0;
         const unsigned rk = vlog_subkind(step);
         if (rk == V_RANGE_CONST) {
            if (!sv_select_const(ctx, vlog_left(step), &sl)
                || !sv_select_const(ctx, vlog_right(step), &sr)) {
               exact = false;
               break;
            }
         }
         else if (rk == V_RANGE_POS || rk == V_RANGE_NEG) {
            int64_t base, sw;
            if (!sv_select_const(ctx, vlog_left(step), &base)
                || !sv_select_const(ctx, vlog_right(step), &sw) || sw <= 0) {
               exact = false;
               break;
            }
            if (rk == V_RANGE_POS) {
               sl = base;
               sr = base + sw - 1;
            }
            else {
               sl = base - sw + 1;
               sr = base;
            }
         }
         else {
            exact = false;
            break;
         }

         const int64_t p0 = (dl >= dr) ? (dl - sl) : (sl - dl);
         const int64_t p1 = (dl >= dr) ? (dl - sr) : (sr - dl);
         const int64_t plo = MIN(p0, p1), phi = MAX(p0, p1);
         if (plo < 0 || (uint64_t)phi >= dsz || bit_w < dsz) {
            exact = false;
            break;
         }
         const uint64_t ew = bit_w / dsz;
         bit_off += (uint64_t)plo * ew;
         bit_w = (uint64_t)(phi - plo + 1) * ew;
         packed_dim++;
      }
   }

   if (exact) {
      *bit_lo_out = elem_lo * s->width + bit_off;
      *bit_hi_out = (elem_lo == elem_hi)
         ? (*bit_lo_out + bit_w - 1)
         : ((elem_hi + 1) * s->width - 1);
   }
   else {
      *bit_lo_out = 0;
      *bit_hi_out = total_bits > 0 ? total_bits - 1 : 0;
   }
   if (exact_out != NULL)
      *exact_out = exact;
   return true;
}

static bool sv_expr_exact_bit_range(const analyze_ctx_t *ctx, vlog_node_t expr,
                                    uint32_t *sig_idx_out, uint64_t *bit_lo_out,
                                    uint64_t *bit_hi_out, hset_t *locals)
{
   // The whole signal when the range is not known
   return sv_expr_bit_range(ctx, expr, sig_idx_out, bit_lo_out, bit_hi_out,
                            locals, NULL);
}

static void record_lvalue_write_ranges(check_ctx_t *cc, vlog_node_t lhs)
{
   if (lhs == NULL || cc->in_func)
      return;

   if (vlog_kind(lhs) == V_CONCAT) {
      for (unsigned i = 0; i < vlog_params(lhs); i++)
         record_lvalue_write_ranges(cc, vlog_param(lhs, i));
      return;
   }

   sv_write_range_t wr;
   if (sv_expr_exact_bit_range(cc->ctx, lhs, &wr.sig_idx, &wr.bit_lo,
                               &wr.bit_hi, cc->locals))
      APUSH(cc->proc->write_ranges, wr);
}

static bool check_lvalue(check_ctx_t *cc, vlog_node_t lhs, bool is_nba,
                         bool is_read_modify_write)
{
   if (lhs == NULL) {
      fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
      return false;
   }

   cc->proc->node_count++;

   switch (vlog_kind(lhs)) {
   case V_REF:
      {
         if (!vlog_has_ref(lhs)) {
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         }

         vlog_node_t d = vlog_ref(lhs);
         if (hset_contains(cc->locals, d)) {
            if (is_nba) {
               fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
               return false;
            }
            return true;
         }

         if (cc->in_func) {
            // User function writing to module-scope variable has side effects
            fail_proc(cc, IPROC_EJ_SYSCALL);
            return false;
         }

         const int idx = find_sig_idx(cc->ctx, d);
         if (idx < 0) {
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         }

         const sig_meta_t *s = &(cc->ctx->sigs[idx]);
         if (!s->eligible) {
            fail_proc(cc, s->eject_reason == ISIG_EJ_DYNAMIC_TYPE
                      ? IPROC_EJ_DYNAMIC_OP : IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         }

         if (s->ext_written
             || s->is_input_port
             || (s->eject_reason == ISIG_EJ_FORCE_HELD && !is_nba)) {
            fail_proc(cc, IPROC_EJ_MULTI_DRIVER_TARGET);
            return false;
         }

         if (s->eject_reason == ISIG_EJ_INOUT_PORT
             || s->eject_reason == ISIG_EJ_NETTYPE
             || s->eject_reason == ISIG_EJ_ALIAS) {
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         }

         if (!is_nba && !cc->allow_mod_bassign) {
            fail_proc(cc, IPROC_EJ_MIXED_ASSIGN_IN_FF);
            return false;
         }

         add_u32_unique(&cc->proc->writes.items, &cc->proc->writes.count,
                        cc->write_set, (uint32_t)idx);
         if (is_read_modify_write)
            add_u32_unique(&cc->proc->reads.items, &cc->proc->reads.count,
                           cc->read_set, (uint32_t)idx);
         return true;
      }

   case V_HIER_REF:
      fail_proc(cc, IPROC_EJ_HIER_REF);
      return false;

   case V_BIT_SELECT:
      if (!check_lvalue(cc, vlog_value(lhs), is_nba, is_read_modify_write))
         return false;
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         if (!check_expr(cc, vlog_param(lhs, i)))
            return false;
      }
      return true;

   case V_PART_SELECT:
      if (!check_lvalue(cc, vlog_value(lhs), is_nba, is_read_modify_write))
         return false;
      if (!check_expr(cc, vlog_left(lhs)))
         return false;
      if (vlog_has_right(lhs) && !check_expr(cc, vlog_right(lhs)))
         return false;
      return true;

   case V_MEMBER_REF:
      {
         vlog_node_t base_t = vlog_get_type(vlog_value(lhs));
         if (vlog_virtual_pending(lhs) || base_t == NULL
             || vlog_is_dynamic_type(base_t)
             || (vlog_kind(base_t) == V_UNION_DECL
                 && (vlog_flags(base_t) & VLOG_F_TAGGED))) {
            fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
            return false;
         }
         return check_lvalue(cc, vlog_value(lhs), is_nba, is_read_modify_write);
      }

   case V_CONCAT:
      if (vlog_has_value(lhs)) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
         return false;
      }
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         if (!check_lvalue(cc, vlog_param(lhs, i), is_nba,
                           is_read_modify_write))
            return false;
      }
      return true;

   default:
      fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
      return false;
   }
}

static bool check_func_body(check_ctx_t *cc, vlog_node_t fn)
{
   if (vlog_flags(fn) & (VLOG_F_DPI | VLOG_F_EXTERN | VLOG_F_VIRTUAL)) {
      fail_proc(cc, IPROC_EJ_SYSCALL);
      return false;
   }

   for (unsigned i = 0; i < cc->active_funcs.count; i++) {
      if (cc->active_funcs.items[i] == fn) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);  // Recursion not allowed
         return false;
      }
   }

   APUSH(cc->active_funcs, fn);

   const unsigned np = vlog_ports(fn);
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t p = vlog_port(fn, i);
      if (vlog_kind(p) == V_TF_PORT_DECL) {
         if (vlog_has_type(p) && (vlog_is_dynamic_type(vlog_type(p))
                                  || vlog_is_real(p))) {
            APOP(cc->active_funcs);
            fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
            return false;
         }
         hset_insert(cc->locals, p);
      }
   }

   // The implicit variable that holds the result is named by the function
   // declaration itself (svsim; the RTL islands keep such a process in the
   // kernel)
   if (cc->ctx->flat)
      hset_insert(cc->locals, fn);

   const unsigned nd = vlog_decls(fn);
   for (unsigned i = 0; i < nd; i++) {
      vlog_node_t d = vlog_decl(fn, i);
      const vlog_kind_t dk = vlog_kind(d);
      if (dk == V_LOCAL_DECL || dk == V_VAR_DECL || dk == V_TF_PORT_DECL) {
         if (vlog_has_type(d) && (vlog_is_dynamic_type(vlog_type(d))
                                  || vlog_is_real(d))) {
            APOP(cc->active_funcs);
            fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
            return false;
         }
         hset_insert(cc->locals, d);
         if (vlog_has_value(d) && !check_expr(cc, vlog_value(d))) {
            APOP(cc->active_funcs);
            return false;
         }
      }
   }

   bool saved_in_func = cc->in_func;
   bool saved_nba = cc->allow_nbassign;
   bool saved_mod_b = cc->allow_mod_bassign;
   bool saved_rep = cc->allow_report;
   cc->in_func = true;
   cc->allow_nbassign = false;
   cc->allow_mod_bassign = false;
   cc->allow_report = false;

   bool ok = true;
   const unsigned ns = vlog_stmts(fn);
   for (unsigned i = 0; i < ns && ok; i++)
      ok = check_stmt(cc, vlog_stmt(fn, i));

   cc->in_func = saved_in_func;
   cc->allow_nbassign = saved_nba;
   cc->allow_mod_bassign = saved_mod_b;
   cc->allow_report = saved_rep;
   APOP(cc->active_funcs);
   return ok;
}

static bool check_expr(check_ctx_t *cc, vlog_node_t v)
{
   if (v == NULL)
      return true;

   cc->proc->node_count++;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return true;

   case V_STRING:
      return true;

   case V_REAL:
      fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
      return false;

   case V_REF:
      {
         if (!vlog_has_ref(v)) {
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         }
         vlog_node_t d = vlog_ref(v);
         switch (vlog_kind(d)) {
         case V_PARAM_DECL:
         case V_LOCALPARAM:
         case V_ENUM_NAME:
         case V_GENVAR_DECL:
            return true;
         case V_LOCAL_DECL:
         case V_TF_PORT_DECL:
         case V_FUNC_DECL:
            if (hset_contains(cc->locals, d))
               return true;
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         case V_VAR_DECL:
         case V_NET_DECL:
         case V_PORT_DECL:
            if (hset_contains(cc->locals, d))
               return true;
            else if (cc->ctx->flat && vlog_lower_is_const_var(d))
               return true;   // Read as its constant initial value
            {
               const int idx = find_sig_idx(cc->ctx, d);
               if (idx < 0) {
                  fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
                  return false;
               }
               const sig_meta_t *s = &(cc->ctx->sigs[idx]);
               if (!s->eligible) {
                  fail_proc(cc, s->eject_reason == ISIG_EJ_DYNAMIC_TYPE
                            ? IPROC_EJ_DYNAMIC_OP : IPROC_EJ_UNSUPPORTED_EXPR);
                  return false;
               }
               add_u32_unique(&cc->proc->reads.items, &cc->proc->reads.count,
                              cc->read_set, (uint32_t)idx);
               return true;
            }
         default:
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
            return false;
         }
      }

   case V_HIER_REF:
      fail_proc(cc, IPROC_EJ_HIER_REF);
      return false;

   case V_BIT_SELECT:
      {
         vlog_node_t base = vlog_value(v);
         vlog_node_t bt = vlog_get_type(base);
         if (bt != NULL && vlog_kind(bt) == V_DATA_TYPE
             && (vlog_subkind(bt) == DT_STRING
                 || vlog_subkind(bt) == DT_DYNARRAY
                 || vlog_subkind(bt) == DT_QUEUE
                 || vlog_subkind(bt) == DT_ASSOC)) {
            fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
            return false;
         }
         if (!check_expr(cc, base))
            return false;
         for (unsigned i = 0; i < vlog_params(v); i++) {
            if (!check_expr(cc, vlog_param(v, i)))
               return false;
         }
         return true;
      }

   case V_PART_SELECT:
      if (!check_expr(cc, vlog_value(v)) || !check_expr(cc, vlog_left(v)))
         return false;
      if (vlog_has_right(v) && !check_expr(cc, vlog_right(v)))
         return false;
      return true;

   case V_MEMBER_REF:
      {
         vlog_node_t base_t = vlog_get_type(vlog_value(v));
         if (vlog_virtual_pending(v) || base_t == NULL
             || vlog_is_dynamic_type(base_t)
             || (vlog_kind(base_t) == V_UNION_DECL
                 && (vlog_flags(base_t) & VLOG_F_TAGGED))) {
            fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
            return false;
         }
         return check_expr(cc, vlog_value(v));
      }

   case V_CONCAT:
      if (vlog_has_value(v) && !check_expr(cc, vlog_value(v)))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!check_expr(cc, vlog_param(v, i)))
            return false;
      }
      return true;

   case V_UNARY:
   case V_MIN_TYP_MAX:
      if (vlog_is_real(v)) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
         return false;
      }
      return check_expr(cc, vlog_kind(v) == V_MIN_TYP_MAX
                        ? vlog_mtm_select(v) : vlog_value(v));

   case V_BINARY:
      if (vlog_is_real(v)) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
         return false;
      }
      return check_expr(cc, vlog_left(v)) && check_expr(cc, vlog_right(v));

   case V_COND_EXPR:
      if (vlog_is_real(v)) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
         return false;
      }
      return check_expr(cc, vlog_value(v))
          && check_expr(cc, vlog_left(v))
          && check_expr(cc, vlog_right(v));

   case V_CAST:
      if (vlog_subkind(v) == V_CAST_STRING
          || vlog_subkind(v) == V_CAST_TYPEREF) {
         fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
         return false;
      }
      if (vlog_subkind(v) == V_CAST_TYPE && vlog_has_type(v)) {
         vlog_node_t ct = vlog_get_type(vlog_type(v));
         if (ct == NULL || vlog_is_dynamic_type(ct)) {
            fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
            return false;
         }
      }
      if (vlog_subkind(v) == V_CAST_WIDTH && vlog_has_left(v)
          && !check_expr(cc, vlog_left(v)))
         return false;
      return check_expr(cc, vlog_value(v));

   case V_INSIDE:
      if (!check_expr(cc, vlog_value(v)))
         return false;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!check_expr(cc, vlog_param(v, i)))
            return false;
      }
      return true;

   case V_INSIDE_RANGE:
      return check_expr(cc, vlog_left(v)) && check_expr(cc, vlog_right(v));

   case V_PATTERN_EXPR:
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!check_expr(cc, vlog_param(v, i)))
            return false;
      }
      return true;

   case V_PATTERN_ITEM:
      return !vlog_has_right(v) || check_expr(cc, vlog_right(v));

   case V_USER_FCALL:
      if (!vlog_has_ref(v) || vlog_kind(vlog_ref(v)) != V_FUNC_DECL) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
         return false;
      }
      {
         vlog_node_t fn = vlog_ref(v);
         const unsigned nports = vlog_ports(fn);
         for (unsigned i = 0; i < vlog_params(v); i++) {
            vlog_node_t a = vlog_param(v, i);
            vlog_node_t port = i < nports ? vlog_port(fn, i) : NULL;
            const bool writes = port != NULL
               && vlog_kind(port) == V_TF_PORT_DECL
               && vlog_kind(a) != V_EMPTY
               && vlog_subkind(port) != V_PORT_INPUT
               && !(vlog_subkind(port) == V_PORT_REF
                    && (vlog_flags(port) & VLOG_F_CONST));
            if (writes) {
               // An output, inout or ref argument is a write of the
               // actual by the calling process (inout and ref also read
               // it)
               const bool rmw = vlog_subkind(port) != V_PORT_OUTPUT;
               if (!check_lvalue(cc, a, false, rmw))
                  return false;
               record_lvalue_write_ranges(cc, a);
            }
            else if (!check_expr(cc, a))
               return false;
         }
         return check_func_body(cc, fn);
      }

   case V_SYS_FCALL:
      if (!is_pure_systf(v)) {
         fail_proc(cc, IPROC_EJ_SYSCALL);
         return false;
      }
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!check_expr(cc, vlog_param(v, i)))
            return false;
      }
      return true;

   case V_PREFIX:
   case V_POSTFIX:
      if (!check_lvalue(cc, vlog_target(v), false, true))
         return false;
      record_lvalue_write_ranges(cc, vlog_target(v));
      return true;

   case V_METHOD_CALL:
   case V_CLASS_NEW:
   case V_DYNAMIC_NEW:
   case V_THIS:
   case V_NULL:
   case V_STD_RANDOMIZE:
   case V_STREAM:
      fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
      return false;

   default:
      fail_proc(cc, IPROC_EJ_UNSUPPORTED_EXPR);
      return false;
   }
}

static bool comb_nba_lvalue_ok(const analyze_ctx_t *ctx, vlog_node_t tgt)
{
   switch (vlog_kind(tgt)) {
   case V_CONCAT:
      for (int i = 0; i < vlog_params(tgt); i++) {
         if (!comb_nba_lvalue_ok(ctx, vlog_param(tgt, i)))
            return false;
      }
      return vlog_params(tgt) > 0;
   case V_BIT_SELECT:
      return comb_nba_lvalue_ok(ctx, vlog_value(tgt));
   case V_PART_SELECT:
      if (vlog_subkind(tgt) != V_RANGE_CONST)
         return false;
      return comb_nba_lvalue_ok(ctx, vlog_value(tgt));
   case V_REF:
      {
         if (!vlog_has_ref(tgt))
            return false;
         const int idx = find_sig_idx(ctx, vlog_ref(tgt));
         return idx >= 0 && ctx->sigs[idx].eligible
            && ctx->sigs[idx].nelems == 1
            && ctx->sigs[idx].width >= 1 && ctx->sigs[idx].width <= 64;
      }
   default:
      return false;
   }
}

static bool check_stmt(check_ctx_t *cc, vlog_node_t v)
{
   if (v == NULL)
      return true;

   cc->proc->node_count++;

   switch (vlog_kind(v)) {
   case V_EMPTY:
      return true;

   case V_ALWAYS:
   case V_INITIAL:
   case V_FINAL:
   case V_SEQ_BLOCK:
      {
         if (vlog_flags(v) & VLOG_F_NAMED_DISABLE) {
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
            return false;
         }

         const unsigned nd = vlog_decls(v);
         for (unsigned i = 0; i < nd; i++) {
            vlog_node_t d = vlog_decl(v, i);
            const vlog_kind_t dk = vlog_kind(d);
            if (dk == V_LOCAL_DECL || dk == V_VAR_DECL) {
               if (cc->allow_report && dk == V_VAR_DECL
                   && (vlog_flags(d) & VLOG_F_STATIC)) {
                  fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
                  return false;
               }
               if (vlog_has_type(d) && (vlog_is_dynamic_type(vlog_type(d))
                                        || vlog_is_real(d))) {
                  fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
                  return false;
               }
               hset_insert(cc->locals, d);
               if (vlog_has_value(d) && !check_expr(cc, vlog_value(d)))
                  return false;
            }
            else if (dk != V_LOCALPARAM && dk != V_TYPE_DECL) {
               fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
               return false;
            }
         }

         const unsigned ns = vlog_stmts(v);
         for (unsigned i = 0; i < ns; i++) {
            if (!check_stmt(cc, vlog_stmt(v, i)))
               return false;
         }
         return true;
      }

   case V_BASSIGN:
      if (vlog_has_delay(v)) {
         fail_proc(cc, IPROC_EJ_DELAY);
         return false;
      }
      if (!check_lvalue(cc, vlog_target(v), false, false))
         return false;
      record_lvalue_write_ranges(cc, vlog_target(v));
      return check_expr(cc, vlog_value(v));

   case V_OP_ASSIGN:
      if (!check_lvalue(cc, vlog_target(v), false, true))
         return false;
      record_lvalue_write_ranges(cc, vlog_target(v));
      return check_expr(cc, vlog_value(v));

   case V_PREFIX:
   case V_POSTFIX:
      if (!check_lvalue(cc, vlog_target(v), false, true))
         return false;
      record_lvalue_write_ranges(cc, vlog_target(v));
      return true;

   case V_ASSIGN:
   case V_NBASSIGN:
      {
         if (!cc->allow_nbassign) {
            fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
            return false;
         }
         int dly_sig = -1;
         if (cc->comb_nba_mode) {
            if (vlog_kind(v) != V_NBASSIGN || cc->in_func
                || !comb_nba_lvalue_ok(cc->ctx, vlog_target(v))) {
               fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
               return false;
            }
            if (vlog_has_delay(v)) {
               fail_proc(cc, IPROC_EJ_DELAY);
               return false;
            }
            cc->proc->has_nba = true;
         }
         else if (vlog_has_delay(v)
                  && (vlog_kind(v) != V_NBASSIGN || !cc->ctx->flat
                      || cc->in_func
                      || (dly_sig = delayed_nba_target(cc->ctx, v)) < 0)) {
            fail_proc(cc, IPROC_EJ_DELAY);
            return false;
         }
         if (!check_lvalue(cc, vlog_target(v), true, false))
            return false;
         if (dly_sig >= 0) {
            bool dup = false;
            for (unsigned i = 0; i < cc->proc->dly_writes.count && !dup; i++)
               dup = cc->proc->dly_writes.items[i] == (uint32_t)dly_sig;
            if (!dup)
               APUSH(cc->proc->dly_writes, (uint32_t)dly_sig);
         }
         record_lvalue_write_ranges(cc, vlog_target(v));
         return check_expr(cc, vlog_value(v));
      }

   case V_IF:
      for (unsigned i = 0; i < vlog_conds(v); i++) {
         vlog_node_t c = vlog_cond(v, i);
         if (vlog_has_value(c) && !check_expr(cc, vlog_value(c)))
            return false;
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            if (!check_stmt(cc, vlog_stmt(c, j)))
               return false;
         }
      }
      return true;

   case V_CASE:
      if (!check_expr(cc, vlog_value(v)))
         return false;
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         vlog_node_t item = vlog_stmt(v, i);
         for (unsigned p = 0; p < vlog_params(item); p++) {
            if (!check_expr(cc, vlog_param(item, p)))
               return false;
         }
         for (unsigned j = 0; j < vlog_stmts(item); j++) {
            if (!check_stmt(cc, vlog_stmt(item, j)))
               return false;
         }
      }
      return true;

   case V_FOR_LOOP:
      {
         vlog_node_t init = vlog_left(v);
         const unsigned nd = vlog_decls(init);
         for (unsigned i = 0; i < nd; i++) {
            vlog_node_t d = vlog_decl(init, i);
            if (vlog_has_type(d) && (vlog_is_dynamic_type(vlog_type(d))
                                     || vlog_is_real(d))) {
               fail_proc(cc, IPROC_EJ_DYNAMIC_OP);
               return false;
            }
            hset_insert(cc->locals, d);
            if (vlog_has_value(d) && !check_expr(cc, vlog_value(d)))
               return false;
         }
         for (unsigned i = 0; i < vlog_stmts(init); i++) {
            if (!check_stmt(cc, vlog_stmt(init, i)))
               return false;
         }
         if (vlog_has_value(v) && !check_expr(cc, vlog_value(v)))
            return false;

         vlog_node_t step = vlog_right(v);
         for (unsigned i = 0; i < vlog_stmts(step); i++) {
            if (!check_stmt(cc, vlog_stmt(step, i)))
               return false;
         }
         for (unsigned i = 0; i < vlog_stmts(v); i++) {
            if (!check_stmt(cc, vlog_stmt(v, i)))
               return false;
         }
         return true;
      }

   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
      if (!check_expr(cc, vlog_value(v)))
         return false;
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         if (!check_stmt(cc, vlog_stmt(v, i)))
            return false;
      }
      return true;

   case V_LOOP_JUMP:
      return true;

   case V_FOREACH:
      {
         const unsigned nd = vlog_decls(v);
         for (unsigned i = 0; i < nd; i++)
            hset_insert(cc->locals, vlog_decl(v, i));
         if (!check_expr(cc, vlog_value(v)))
            return false;
         for (unsigned i = 0; i < vlog_stmts(v); i++) {
            if (!check_stmt(cc, vlog_stmt(v, i)))
               return false;
         }
         return true;
      }

   case V_RETURN:
      if (!cc->in_func) {
         fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
         return false;
      }
      return !vlog_has_value(v) || check_expr(cc, vlog_value(v));

   case V_DELAY_CONTROL:
      fail_proc(cc, IPROC_EJ_DELAY);
      return false;

   case V_TIMING:
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_DELAY_CONTROL)
         fail_proc(cc, IPROC_EJ_DELAY);
      else
         fail_proc(cc, IPROC_EJ_EVENT_OR_WAIT);
      return false;

   case V_WAIT:
   case V_EVENT_TRIGGER:
   case V_FOREVER:
      fail_proc(cc, IPROC_EJ_EVENT_OR_WAIT);
      return false;

   case V_FORK:
   case V_FORK_CTRL:
      fail_proc(cc, IPROC_EJ_FORK_JOIN);
      return false;

   case V_FORCE:
   case V_RELEASE:
   case V_DEASSIGN:
      fail_proc(cc, IPROC_EJ_FORCE_RELEASE);
      return false;

   case V_ASSERT:
   case V_ASSUME:
      if (cc->allow_report && !cc->ctx->no_assert_report
          && vlog_subkind(v) == V_ASSERT_SIMPLE
          && vlog_kind(vlog_value(v)) != V_PROP_SPEC) {
         if (!check_expr(cc, vlog_value(v)))
            return false;
         const unsigned nc = vlog_conds(v);
         for (unsigned i = 0; i < nc; i++) {
            vlog_node_t c = vlog_cond(v, i);
            for (unsigned j = 0; j < vlog_stmts(c); j++) {
               if (!check_stmt(cc, vlog_stmt(c, j)))
                  return false;
            }
         }
         cc->saw_report = true;
         return true;
      }
      fail_proc(cc, IPROC_EJ_SVA_KERNEL);
      return false;

   case V_COVER:
   case V_EXPECT:
   case V_SVA_OP:
   case V_PROP_SPEC:
      fail_proc(cc, IPROC_EJ_SVA_KERNEL);
      return false;

   case V_SYS_TCALL:
      if (cc->allow_report && is_report_systf(v)) {
         if (!check_report_call_args(cc, v))
            return false;
         cc->saw_report = true;
         return true;
      }
      fail_proc(cc, IPROC_EJ_SYSCALL);
      return false;

   case V_VOID_CALL:
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_USER_FCALL)
         return check_expr(cc, vlog_value(v));
      fail_proc(cc, IPROC_EJ_SYSCALL);
      return false;

   default:
      fail_proc(cc, IPROC_EJ_UNSUPPORTED_STMT);
      return false;
   }
}

static bool expr_tests_sig_bit(const analyze_ctx_t *ctx, vlog_node_t expr,
                               int sig_idx, uint32_t bit_idx)
{
   if (expr == NULL)
      return false;

   switch (vlog_kind(expr)) {
   case V_REF:
      return vlog_has_ref(expr)
         && find_sig_idx(ctx, vlog_ref(expr)) == sig_idx
         && ctx->sigs[sig_idx].width == 1 && bit_idx == 0;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      {
         uint32_t s = 0;
         uint64_t lo = 0, hi = 0;
         bool exact = false;
         if (!sv_expr_bit_range(ctx, expr, &s, &lo, &hi, NULL, &exact))
            return false;
         if ((int)s != sig_idx)
            return false;
         return exact ? (lo <= bit_idx && bit_idx <= hi) : true;
      }
   case V_UNARY:
      return expr_tests_sig_bit(ctx, vlog_value(expr), sig_idx, bit_idx);
   case V_BINARY:
      return expr_tests_sig_bit(ctx, vlog_left(expr), sig_idx, bit_idx)
          || expr_tests_sig_bit(ctx, vlog_right(expr), sig_idx, bit_idx);
   case V_COND_EXPR:
      return expr_tests_sig_bit(ctx, vlog_value(expr), sig_idx, bit_idx);
   default:
      return false;
   }
}

static vlog_node_t first_exec_stmt(vlog_node_t s)
{
   while (s != NULL && vlog_kind(s) == V_SEQ_BLOCK) {
      if (vlog_stmts(s) == 0)
         return NULL;
      s = vlog_stmt(s, 0);
   }
   return s;
}

static bool delay_expr_const(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_REAL:
      return true;
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      switch (vlog_kind(vlog_ref(v))) {
      case V_PARAM_DECL:
      case V_LOCALPARAM:
         return vlog_ranges(vlog_ref(v)) == 0;
      default:
         return false;
      }
   case V_UNARY:
      return delay_expr_const(vlog_value(v));
   case V_BINARY:
      return delay_expr_const(vlog_left(v))
         && delay_expr_const(vlog_right(v));
   default:
      return false;
   }
}

// A continuous assignment with a constant delay that svsim can run
// (island_proc_t delayed): its target is a whole one-bit net with no
// other kind of resolution than a single driver gives
static bool delayed_assign_ok(analyze_ctx_t *ctx, vlog_node_t s)
{
   if (vlog_params(s) > 0)
      return false;   // Strength

   // A delayed timing check signal passes pulses shorter than the delay
   // but the update here is cancelled by a later one
   if (vlog_kind(s) == V_ASSIGN && (vlog_flags(s) & VLOG_F_TCHECK_DELAY))
      return false;

   vlog_node_t delay = vlog_delay(s);
   if (vlog_kind(delay) != V_DELAY_CONTROL
       || !delay_expr_const(vlog_value(delay)))
      return false;
   for (unsigned i = 0; i < vlog_params(delay); i++) {
      if (!delay_expr_const(vlog_param(delay, i)))
         return false;
   }

   vlog_node_t tgt = vlog_target(s);
   if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
      return false;

   vlog_node_t decl = vlog_ref(tgt);
   if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
      decl = vlog_ref(decl);
   if (vlog_kind(decl) != V_NET_DECL || vlog_has_delay(decl)
       || vlog_subkind(decl) != V_NET_WIRE)
      return false;

   const int idx = find_sig_idx(ctx, decl);
   if (idx < 0)
      return false;

   const sig_meta_t *sm = &(ctx->sigs[idx]);
   return sm->eligible && sm->width == 1 && sm->nelems == 1
      && !sm->two_state;
}

// A gate primitive svsim runs as a continuous assignment of the value
// the kernel process computes (vlog_lower_gate_value): a logic gate or
// three-state buffer with no delay or strength and one output, which is
// a wire with no delay
static bool gate_flat_ok(analyze_ctx_t *ctx, vlog_node_t s)
{
   // Enable gates carry their drive strength as the first parameter: the
   // kernel drives the value with strong strength whatever it is, but
   // only the default is taken here
   int nparams = vlog_params(s);
   for (int i = 0; i < vlog_params(s); i++) {
      vlog_node_t p = vlog_param(s, i);
      if (vlog_kind(p) != V_STRENGTH)
         continue;
      else if (vlog_subkind(p) != ST_STRONG)
         return false;
      nparams--;
   }

   switch (vlog_subkind(s)) {
   case V_GATE_AND:
   case V_GATE_NAND:
   case V_GATE_OR:
   case V_GATE_NOR:
   case V_GATE_XOR:
   case V_GATE_XNOR:
      if (nparams < 1)
         return false;
      break;
   case V_GATE_BUF:
   case V_GATE_NOT:
      if (nparams != 1)
         return false;   // Several outputs
      break;
   case V_GATE_BUFIF0:
   case V_GATE_BUFIF1:
   case V_GATE_NOTIF0:
   case V_GATE_NOTIF1:
      if (nparams != 2)
         return false;
      break;
   default:
      return false;
   }

   if (vlog_has_delay(s) || !vlog_has_target(s))
      return false;

   vlog_node_t tgt = vlog_target(s);
   while (vlog_kind(tgt) == V_BIT_SELECT || vlog_kind(tgt) == V_PART_SELECT)
      tgt = vlog_value(tgt);
   if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
      return false;

   vlog_node_t decl = vlog_ref(tgt);
   if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
      decl = vlog_ref(decl);
   if (vlog_kind(decl) != V_NET_DECL || vlog_has_delay(decl)
       || vlog_subkind(decl) != V_NET_WIRE)
      return false;

   const int idx = find_sig_idx(ctx, decl);
   return idx >= 0 && ctx->sigs[idx].eligible;
}

// A pullup/pulldown gate targeting a tri1/tri0 net with pullup strength and
// no delay (synthesized by simp_net_decl): absorbed either as a constant
// driver when floating, or elided into a sole strong continuous assignment
static bool pull_gate_flat_ok(analyze_ctx_t *ctx, vlog_node_t s)
{
   const vlog_gate_kind_t gk = vlog_subkind(s);
   if (gk != V_GATE_PULLUP && gk != V_GATE_PULLDOWN)
      return false;
   if (vlog_has_delay(s) || !vlog_has_target(s) || vlog_params(s) != 1)
      return false;

   vlog_node_t p = vlog_param(s, 0);
   if (vlog_kind(p) != V_STRENGTH || vlog_subkind(p) != ST_PULLUP)
      return false;

   vlog_node_t tgt = vlog_target(s);
   if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
      return false;

   vlog_node_t decl = unwrap_decl(vlog_ref(tgt));
   if (vlog_kind(decl) != V_NET_DECL || vlog_has_delay(decl))
      return false;

   const vlog_net_kind_t nk = vlog_subkind(decl);
   if (!((nk == V_NET_TRI0 && gk == V_GATE_PULLDOWN)
         || (nk == V_NET_TRI1 && gk == V_GATE_PULLUP)))
      return false;

   const int idx = find_sig_idx(ctx, decl);
   return idx >= 0 && ctx->sigs[idx].eligible && !ctx->sigs[idx].is_input_port
      && !ctx->sigs[idx].is_output_port && !ctx->sigs[idx].is_inout
      && ctx->sigs[idx].nelems == 1;
}

static void check_gate_proc(analyze_ctx_t *ctx, proc_meta_t *pm,
                            vlog_node_t s)
{
   check_ctx_t cc = {
      .ctx               = ctx,
      .proc              = pm,
      .locals            = hset_new(8),
      .read_set          = hset_new(16),
      .write_set         = hset_new(8),
      .allow_nbassign    = false,
      .allow_mod_bassign = true,
   };

   vlog_node_t tgt = vlog_target(s);
   bool ok = check_lvalue(&cc, tgt, false, false);
   const int nparams = vlog_params(s);
   for (int i = 0; ok && i < nparams; i++) {
      vlog_node_t p = vlog_param(s, i);
      if (vlog_kind(p) != V_STRENGTH)
         ok = check_expr(&cc, p);
   }

   if (ok) {
      record_lvalue_write_ranges(&cc, tgt);
      pm->eligible = true;
      pm->kind = IPROC_ASSIGN;
   }
   else
      pm->eject_reason = cc.reject ?: IPROC_EJ_GATE_OR_UDP;

   hset_free(cc.locals);
   hset_free(cc.read_set);
   hset_free(cc.write_set);
   ACLEAR(cc.active_funcs);
}

// A combinational or sequential table svsim runs (vlog_udp_svsim_ok):
// reads its inputs, writes its output
static void check_udp_proc(analyze_ctx_t *ctx, proc_meta_t *pm)
{
   hset_t *seen = hset_new(8);
   const int nports = vlog_ports(ctx->body);
   for (int i = 0; i < nports; i++) {
      const int idx = find_sig_idx(ctx, vlog_ref(vlog_port(ctx->body, i)));
      if (idx < 0 || !ctx->sigs[idx].eligible
          || ctx->sigs[idx].width != 1 || ctx->sigs[idx].nelems != 1) {
         pm->eject_reason = IPROC_EJ_GATE_OR_UDP;
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         hset_free(seen);
         return;
      }
      if (i == 0) {
         add_u32_unique(&pm->writes.items, &pm->writes.count, seen,
                        (uint32_t)idx);
         sv_write_range_t wr = { (uint32_t)idx, 0, 0 };
         APUSH(pm->write_ranges, wr);
      }
      else
         add_u32_unique(&pm->reads.items, &pm->reads.count, seen,
                        (uint32_t)idx);
   }
   hset_free(seen);

   pm->eligible = true;
   if (vlog_udp_is_seq(ctx->body)) {
      pm->kind = IPROC_FF;
      pm->clk_sig_idx = (int)pm->reads.items[0];
      pm->clk_posedge = true;
      pm->rst_sig_idx = -1;
   }
   else
      pm->kind = IPROC_ASSIGN;
}

static ident_t island_tcheck_dly_key(vlog_node_t v)
{
   if (v == NULL)
      return NULL;

   vlog_node_t root = v;
   int64_t bit = -1;
   if (vlog_kind(v) == V_BIT_SELECT) {
      root = vlog_value(v);
      if (vlog_params(v) != 1 || !vlog_get_const(vlog_param(v, 0), &bit))
         return NULL;
   }
   else if (vlog_kind(v) != V_REF)
      return NULL;

   if (vlog_kind(root) != V_REF)
      return NULL;
   else if (bit < 0)
      return vlog_ident(root);
   else
      return ident_sprintf("%s[%"PRIi64"]", istr(vlog_ident(root)), bit);
}

static bool island_is_sdf_tcheck_delay_assign(vlog_node_t body, vlog_node_t s)
{
   ident_t tk = island_tcheck_dly_key(vlog_target(s));
   ident_t vk = island_tcheck_dly_key(vlog_value(s));
   if (tk == NULL || vk == NULL || tk == vk)
      return false;

   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t st = vlog_stmt(body, i);
      if (vlog_kind(st) != V_SPECIFY)
         continue;

      const int nspec = vlog_stmts(st);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t tc = vlog_stmt(st, j);
         if (vlog_kind(tc) != V_TCHECK)
            continue;
         const vlog_tcheck_kind_t k = vlog_subkind(tc);
         if ((k != V_TCHECK_SETUPHOLD && k != V_TCHECK_RECREM)
             || vlog_params(tc) < 6)
            continue;

         for (int side = 0; side < 2; side++) {
            vlog_node_t ev = vlog_param(tc, side);
            vlog_node_t term = vlog_param(ev, 0);
            if (vlog_kind(term) == V_EVENT)
               term = vlog_value(term);
            if (island_tcheck_dly_key(term) == vk
                && island_tcheck_dly_key(vlog_param(tc, 4 + side)) == tk)
               return true;
         }
      }
   }

   return false;
}

static void check_assign_proc(analyze_ctx_t *ctx, proc_meta_t *pm,
                              vlog_node_t s)
{
   // Continuous assignments in a mixed VHDL-SV boundary module run as
   // stateless processes during model_reset and signal-update (reschedq)
   // so VHDL sees zero extra delta cycles across the language boundary.
   if (ctx->is_mixed) {
      pm->eject_reason = IPROC_EJ_UNSUPPORTED_STMT;
      return;
   }

   vlog_node_t tgt = vlog_target(s);
   if ((vlog_flags(s) & VLOG_F_TCHECK_DELAY)
       || ((vlog_flags(ctx->body) & VLOG_F_SDF_TCHECK)
           && island_is_sdf_tcheck_delay_assign(ctx->body, s))) {
      pm->eject_reason = IPROC_EJ_DELAY;
      return;
   }
   if (vlog_has_delay(s)) {
      if (!ctx->flat || !delayed_assign_ok(ctx, s)) {
         pm->eject_reason = IPROC_EJ_DELAY;
         return;
      }
      pm->delayed = true;
   }

   for (unsigned i = 0; i < vlog_params(s); i++) {
      vlog_node_t p = vlog_param(s, i);
      if (vlog_kind(p) == V_STRENGTH && vlog_subkind(p) != ST_STRONG) {
         pm->eject_reason = IPROC_EJ_UNSUPPORTED_STMT;
         return;
      }
   }

   // Check net declaration delay if target is a net
   if (vlog_kind(tgt) == V_REF && vlog_has_ref(tgt)
       && vlog_kind(vlog_ref(tgt)) == V_NET_DECL
       && vlog_has_delay(vlog_ref(tgt))) {
      pm->eject_reason = IPROC_EJ_DELAY;
      return;
   }

   check_ctx_t cc = {
      .ctx               = ctx,
      .proc              = pm,
      .locals            = hset_new(8),
      .read_set          = hset_new(16),
      .write_set         = hset_new(8),
      .allow_nbassign    = false,
      .allow_mod_bassign = true,
   };

   if (check_lvalue(&cc, tgt, false, false)
       && check_expr(&cc, vlog_value(s))) {
      record_lvalue_write_ranges(&cc, tgt);
      pm->eligible = true;
      pm->kind = IPROC_ASSIGN;
   }
   else
      pm->eject_reason = cc.reject ?: IPROC_EJ_UNSUPPORTED_EXPR;

   hset_free(cc.locals);
   hset_free(cc.read_set);
   hset_free(cc.write_set);
   ACLEAR(cc.active_funcs);
}

static void check_net_decl_proc(analyze_ctx_t *ctx, proc_meta_t *pm,
                                vlog_node_t d, uint32_t sig_idx)
{
   if (ctx->is_mixed) {
      pm->eject_reason = IPROC_EJ_UNSUPPORTED_STMT;
      return;
   }

   if (vlog_has_delay(d) || vlog_params(d) > 0) {
      pm->eject_reason = IPROC_EJ_DELAY;
      return;
   }

   const sig_meta_t *sm = &(ctx->sigs[sig_idx]);
   if (!sm->eligible || sig_type_is_nettype(d)) {
      pm->eject_reason = IPROC_EJ_UNSUPPORTED_EXPR;
      return;
   }

   check_ctx_t cc = {
      .ctx               = ctx,
      .proc              = pm,
      .locals            = hset_new(8),
      .read_set          = hset_new(16),
      .write_set         = hset_new(8),
      .allow_nbassign    = false,
      .allow_mod_bassign = true,
   };

   if (check_expr(&cc, vlog_value(d))) {
      APUSH(pm->writes, sig_idx);
      pm->eligible = true;
      pm->kind = IPROC_ASSIGN;
   }
   else
      pm->eject_reason = cc.reject ?: IPROC_EJ_UNSUPPORTED_EXPR;

   hset_free(cc.locals);
   hset_free(cc.read_set);
   hset_free(cc.write_set);
   ACLEAR(cc.active_funcs);
}

static bool event_to_sig(analyze_ctx_t *ctx, vlog_node_t ev, int *sig_idx,
                         uint32_t *bit_idx, bool *is_posedge)
{
   if (vlog_kind(ev) != V_EVENT || vlog_has_left(ev))
      return false;

   const v_event_kind_t ek = vlog_subkind(ev);
   if (ek != V_EVENT_POSEDGE && ek != V_EVENT_NEGEDGE)
      return false;

   vlog_node_t val = vlog_value(ev);
   const vlog_kind_t vk = vlog_kind(val);
   if (vk == V_REF) {
      if (!vlog_has_ref(val))
         return false;

      const int idx = find_sig_idx(ctx, vlog_ref(val));
      if (idx < 0 || !ctx->sigs[idx].eligible || ctx->sigs[idx].width != 1
          || ctx->sigs[idx].nelems != 1)
         return false;

      *sig_idx = idx;
      *bit_idx = 0;
      *is_posedge = (ek == V_EVENT_POSEDGE);
      return true;
   }

   if (vk == V_BIT_SELECT || vk == V_PART_SELECT || vk == V_MEMBER_REF) {
      uint32_t sidx = 0;
      uint64_t lo = 0, hi = 0;
      bool exact = false;
      if (!sv_expr_bit_range(ctx, val, &sidx, &lo, &hi, NULL, &exact)
          || !exact || lo != hi)
         return false;
      const sig_meta_t *sm = &(ctx->sigs[sidx]);
      if (!sm->eligible || sm->nelems != 1 || lo >= sm->width)
         return false;

      *sig_idx = (int)sidx;
      *bit_idx = (uint32_t)lo;
      *is_posedge = (ek == V_EVENT_POSEDGE);
      return true;
   }

   return false;
}

// A variable read as its constant initial value is no read of a signal
// (check_expr), but one the event control names has an event when the
// simulation starts, which wakes the block
static void add_const_event_reads(check_ctx_t *cc, vlog_node_t ctrl)
{
   const unsigned n = vlog_params(ctrl);
   for (unsigned i = 0; i < n; i++) {
      vlog_node_t ev = vlog_param(ctrl, i);
      if (vlog_kind(ev) != V_EVENT || !vlog_has_value(ev))
         continue;
      vlog_node_t val = vlog_value(ev);
      while (vlog_kind(val) == V_BIT_SELECT || vlog_kind(val) == V_PART_SELECT
             || vlog_kind(val) == V_MEMBER_REF)
         val = vlog_value(val);
      if (vlog_kind(val) != V_REF || !vlog_has_ref(val))
         continue;
      vlog_node_t d = vlog_ref(val);
      if (vlog_kind(d) != V_VAR_DECL || !vlog_lower_is_const_var(d))
         continue;
      const int idx = find_sig_idx(cc->ctx, d);
      if (idx >= 0 && cc->ctx->sigs[idx].eligible)
         add_u32_unique(&cc->proc->reads.items, &cc->proc->reads.count,
                        cc->read_set, (uint32_t)idx);
   }
}

static bool sensitivity_covers_reads(analyze_ctx_t *ctx, vlog_node_t ctrl,
                                     const proc_meta_t *pm)
{
   hset_t *sens = hset_new(16);
   const unsigned n = vlog_params(ctrl);
   for (unsigned i = 0; i < n; i++) {
      vlog_node_t ev = vlog_param(ctrl, i);
      if (vlog_kind(ev) != V_EVENT || vlog_has_left(ev)
          || vlog_subkind(ev) != V_EVENT_LEVEL) {
         hset_free(sens);
         return false;
      }
      vlog_node_t val = vlog_value(ev);
      while (vlog_kind(val) == V_BIT_SELECT || vlog_kind(val) == V_PART_SELECT
             || vlog_kind(val) == V_MEMBER_REF)
         val = vlog_value(val);

      if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
         const int idx = find_sig_idx(ctx, vlog_ref(val));
         if (idx >= 0)
            hset_insert(sens, (void *)(uintptr_t)(idx + 1));
      }
   }

   bool ok = true;
   for (uint32_t i = 0; i < pm->reads.count && ok; i++) {
      const uint32_t ri = pm->reads.items[i];
      if (!hset_contains(sens, (void *)(uintptr_t)(ri + 1))) {
         const sig_meta_t *sm = &(ctx->sigs[ri]);
         if (!(ctx->flat && sm->init_write_count == 1 && sm->driver_count == 0
               && !sm->ext_written && !sm->is_input_port))
            ok = false;
      }
   }

   hset_free(sens);
   return ok;
}

vlog_node_t vlog_island_event_ctrl(vlog_node_t s)
{
   // The event control of an always @(...) block fused as IPROC_COMB
   assert(vlog_kind(s) == V_ALWAYS);
   if (vlog_subkind(s) != V_ALWAYS_PLAIN || vlog_stmts(s) == 0)
      return NULL;

   vlog_node_t timing = vlog_stmt(s, 0);
   if (vlog_stmts(s) == 1 && vlog_kind(timing) == V_SEQ_BLOCK
       && vlog_stmts(timing) > 0)
      timing = vlog_stmt(timing, 0);

   if (vlog_kind(timing) != V_TIMING)
      return NULL;

   vlog_node_t ctrl = vlog_value(timing);
   return vlog_kind(ctrl) == V_EVENT_CONTROL ? ctrl : NULL;
}

static int island_event_base(analyze_ctx_t *ctx, vlog_node_t ev)
{
   // The signal a level event of an always @(...) block selects from
   if (vlog_kind(ev) != V_EVENT || vlog_has_left(ev)
       || vlog_subkind(ev) != V_EVENT_LEVEL)
      return -1;

   vlog_node_t val = vlog_value(ev);
   while (vlog_kind(val) == V_BIT_SELECT || vlog_kind(val) == V_PART_SELECT
          || vlog_kind(val) == V_MEMBER_REF)
      val = vlog_value(val);

   if (vlog_kind(val) == V_REF && vlog_has_ref(val))
      return find_sig_idx(ctx, vlog_ref(val));
   else
      return -1;
}

static bool island_proc_always_comb(const island_proc_t *ip)
{
   if (ip->kind != IPROC_COMB || vlog_kind(ip->stmt) != V_ALWAYS)
      return false;

   switch (vlog_subkind(ip->stmt)) {
   case V_ALWAYS_COMB:
   case V_ALWAYS_COMB_DONE:
   case V_ALWAYS_LATCH:
   case V_ALWAYS_LATCH_DONE:
      return true;
   default:
      return false;
   }
}

static bool island_sig_init_event(analyze_ctx_t *ctx, const vlog_island_t *isl,
                                  int gs, uint32_t lidx)
{
   // A net, an input port and a variable written by a continuous
   // assignment get their first value from a driver when the simulation
   // starts (SIG_F_INIT_EVENT); so does a variable an always_comb or
   // always_latch block writes, as the block runs once at time zero after
   // the other processes have started (IEEE 1800-2017 9.2.2.2)
   const island_sig_t *s = &(isl->sigs[lidx]);
   if (vlog_kind(s->decl) == V_NET_DECL || ctx->sigs[gs].is_input_port)
      return true;

   for (uint32_t i = 0; i < isl->nprocs; i++) {
      const island_proc_t *ip = &(isl->procs[i]);
      if (ip->kind != IPROC_ASSIGN && !island_proc_always_comb(ip))
         continue;
      for (uint32_t j = 0; j < ip->nwrites; j++) {
         if (ip->writes[j] == lidx)
            return true;
      }
   }

   return false;
}

static bool island_proc_writes(const island_proc_t *ip, uint32_t sig)
{
   for (uint32_t w = 0; w < ip->nwrites; w++) {
      if (ip->writes[w] == sig)
         return true;
   }
   return false;
}

// A term of an implicit sensitivity list selecting bits of an island signal
typedef struct {
   uint32_t gs;
   uint64_t lo, hi;
} island_term_key_t;

static vlog_node_t island_comb_ctrl(vlog_node_t s)
{
   // The implicit sensitivity list of an always_comb block (simp_always)
   if (vlog_stmts(s) != 1)
      return NULL;

   vlog_node_t b = vlog_stmt(s, 0);
   if (vlog_kind(b) != V_SEQ_BLOCK || vlog_stmts(b) != 2)
      return NULL;

   vlog_node_t timing = vlog_stmt(b, 1);
   if (vlog_kind(timing) != V_TIMING)
      return NULL;

   vlog_node_t ctrl = vlog_value(timing);
   return vlog_kind(ctrl) == V_EVENT_CONTROL ? ctrl : NULL;
}

static bool island_expr_in_elem(analyze_ctx_t *ctx, const vlog_island_t *isl,
                                uint32_t lidx, vlog_node_t expr)
{
   // True if the value of an expression selecting from island signal LIDX
   // is a vector: not a whole unpacked array or a part of one with more
   // than one element
   const island_sig_t *sig = &(isl->sigs[lidx]);
   if (sig->nelems == 1)
      return true;

   uint32_t gs;
   uint64_t lo, hi;
   if (!sv_expr_exact_bit_range(ctx, expr, &gs, &lo, &hi, NULL))
      return false;

   return hi - lo < sig->width && lo / sig->width == hi / sig->width;
}

static bool sv_expr_const_bit_range(const analyze_ctx_t *ctx,
                                    vlog_node_t expr, uint32_t *sig_idx_out,
                                    uint64_t *bit_lo_out,
                                    uint64_t *bit_hi_out)
{
   // The bits a select with constant indices picks out of a signal (the
   // numbering of island_bit_range_t), false when not known exactly: also
   // when the range is not as wide as the expression
   bool exact;
   if (!sv_expr_bit_range(ctx, expr, sig_idx_out, bit_lo_out, bit_hi_out,
                          NULL, &exact) || !exact)
      return false;

   return *bit_hi_out >= *bit_lo_out
      && *bit_hi_out - *bit_lo_out + 1 == vlog_width(expr);
}

static void island_rep_terms(analyze_ctx_t *ctx, const vlog_island_t *isl,
                              const int *g_to_l, island_proc_t *ip,
                              vlog_node_t comb_ctrl)
{
   // The terms of the implicit sensitivity list of a reporting always_comb
   // block as bit ranges (island_proc_t rep_*), for an engine that wakes
   // the block on an event of one of them
   ip->rep_comb = true;
   ip->rep_ok = false;

   const uint32_t nterms = vlog_params(comb_ctrl);
   ip->rep_sig = xmalloc_array(MAX(nterms, 1u), sizeof(uint32_t));
   ip->rep_lo = xmalloc_array(MAX(nterms, 1u), sizeof(uint64_t));
   ip->rep_hi = xmalloc_array(MAX(nterms, 1u), sizeof(uint64_t));
   ip->n_rep = 0;

   for (uint32_t r = 0; r < nterms; r++) {
      vlog_node_t ev = vlog_param(comb_ctrl, r);
      const int gs = island_event_base(ctx, ev);
      if (gs < 0 || g_to_l[gs] < 0)
         return;

      const uint32_t lidx = g_to_l[gs];
      vlog_node_t expr = vlog_value(ev);
      if (!island_expr_in_elem(ctx, isl, lidx, expr))
         return;
      else if (island_proc_writes(ip, lidx))
         continue;   // Not waited on: the block writes it

      const island_sig_t *sig = &(isl->sigs[lidx]);
      const uint64_t bits = (uint64_t)sig->width * sig->nelems;
      uint64_t lo = 0, hi = bits > 0 ? bits - 1 : 0;
      if (vlog_kind(expr) != V_REF) {
         uint32_t tgs;
         if (!sv_expr_const_bit_range(ctx, expr, &tgs, &lo, &hi)
             || tgs != (uint32_t)gs)
            return;   // The bits are not known (a non-constant index)
      }

      bool dup = false;
      for (uint32_t q = 0; q < ip->n_rep && !dup; q++)
         dup = ip->rep_sig[q] == lidx && ip->rep_lo[q] == lo
            && ip->rep_hi[q] == hi;
      if (!dup) {
         ip->rep_sig[ip->n_rep] = lidx;
         ip->rep_lo[ip->n_rep] = lo;
         ip->rep_hi[ip->n_rep] = hi;
         ip->n_rep++;
      }
   }

   ip->rep_ok = true;
}

static uint64_t island_range_mask(const island_sig_t *sig, uint64_t lo,
                                  uint64_t hi)
{
   // Bits [lo, hi] of an island signal of at most 64 bits, counting from
   // the least significant, or zero for a wider signal
   if (sig->nelems != 1 || sig->width > 64 || hi >= sig->width)
      return 0;

   // The offsets count from the most significant bit
   const uint64_t width = hi - lo + 1;
   const uint64_t lsb = sig->width - 1 - hi;
   return (width == 64 ? ~UINT64_C(0) : ((UINT64_C(1) << width) - 1)) << lsb;
}

static uint64_t island_select_mask(analyze_ctx_t *ctx, const island_sig_t *sig,
                                   vlog_node_t expr)
{
   // The bits of an island signal of at most 64 bits a constant select
   // selects, counting from the least significant, or zero
   if (vlog_kind(expr) == V_REF)
      return 0;

   uint32_t gs;
   uint64_t lo, hi;
   bool exact;
   if (!sv_expr_bit_range(ctx, expr, &gs, &lo, &hi, NULL, &exact) || !exact)
      return 0;

   return island_range_mask(sig, lo, hi);
}

static bool island_event_in_elem(analyze_ctx_t *ctx, vlog_node_t ev)
{
   // False if the expression of an event selects more than one element of
   // an unpacked array signal
   uint32_t gs;
   uint64_t lo, hi;
   if (vlog_kind(ev) != V_EVENT
       || !sv_expr_exact_bit_range(ctx, vlog_value(ev), &gs, &lo, &hi, NULL))
      return true;

   const sig_meta_t *s = &(ctx->sigs[gs]);
   if (s->nelems <= 1)
      return true;

   return hi - lo < s->width && lo / s->width == hi / s->width;
}

static bool range_covered(const island_bit_range_t *r, uint32_t n,
                          uint32_t sig, uint64_t lo, uint64_t hi)
{
   // Whether the union of the ranges of sig in r[0..n) covers [lo, hi]
   for (uint64_t pos = lo; pos <= hi; ) {
      bool found = false;
      for (uint32_t i = 0; i < n; i++) {
         if (r[i].sig == sig && r[i].lo <= pos && pos <= r[i].hi) {
            if (r[i].hi == UINT64_MAX)
               return true;
            pos = r[i].hi + 1;
            found = true;
            break;
         }
      }
      if (!found)
         return false;
   }
   return true;
}

static void island_scan_ranges(const analyze_ctx_t *ctx, vlog_node_t stmt,
                               const int *g_to_l, island_bit_range_t **ranges,
                               uint32_t *nranges, bool *whole);

static void island_arm_ranges(analyze_ctx_t *ctx, const vlog_island_t *isl,
                              const int *g_to_l, island_proc_t *ip,
                              vlog_node_t ctrl, const int *gidx)
{
   // The bits each event expression selects, and whether the block reads
   // only those bits (then running it again without an event changes
   // nothing, IEEE 1800-2017 9.4.2: an event is a change of the value of
   // the expression, so a block waiting on a[1] does not see a[0] change).
   // The same ranges give arm_mask: an update that changes a bit of the
   // range of an expression which is a part of its signal is an event of
   // the block even when a later update of the time step restores it
   // (vlog_island_arm_after_store)
   const unsigned np = ip->n_arm;
   ip->arm_lo = xmalloc_array(np, sizeof(uint64_t));
   ip->arm_hi = xmalloc_array(np, sizeof(uint64_t));
   ip->arm_mask = xcalloc_array(np, sizeof(uint64_t));

   island_bit_range_t *ev LOCAL =
      xmalloc_array(MAX(np, 1u), sizeof(island_bit_range_t));
   for (unsigned k = 0; k < np; k++) {
      const sig_meta_t *s = &(ctx->sigs[gidx[k]]);
      const uint64_t bits = (uint64_t)s->width * s->nelems;
      ip->arm_lo[k] = 0;
      ip->arm_hi[k] = bits > 0 ? bits - 1 : 0;

      vlog_node_t val = vlog_value(vlog_param(ctrl, k));
      if (vlog_kind(val) != V_REF) {
         // A select whose bits are not known exactly (a non-constant
         // index, for example) may select any bit of the signal
         uint32_t sig;
         uint64_t lo, hi;
         if (sv_expr_const_bit_range(ctx, val, &sig, &lo, &hi)
             && sig == (uint32_t)gidx[k]) {
            ip->arm_lo[k] = lo;
            ip->arm_hi[k] = hi;
            ip->arm_mask[k] =
               island_range_mask(&(isl->sigs[ip->arm_sig[k]]), lo, hi);
         }
         else
            ip->arm_dyn = true;
      }

      ev[k] = (island_bit_range_t){
         .sig = ip->arm_sig[k], .lo = ip->arm_lo[k], .hi = ip->arm_hi[k]
      };
   }

   if (ip->arm_dyn) {
      ip->arm_recheck = true;
      return;
   }

   island_bit_range_t *reads = NULL;
   uint32_t nreads = 0;
   bool whole = false;
   island_scan_ranges(ctx, ip->stmt, g_to_l, &reads, &nreads, &whole);
   if (whole)
      ip->arm_recheck = true;
   for (uint32_t i = 0; i < nreads && !ip->arm_recheck; i++) {
      bool is_read = false;
      for (uint32_t r = 0; r < ip->nreads && !is_read; r++)
         is_read = ip->reads[r] == reads[i].sig;
      // A signal the block only writes (the left-hand sides are scanned
      // too) is not an input
      if (is_read && !range_covered(ev, np, reads[i].sig, reads[i].lo,
                                    reads[i].hi))
         ip->arm_recheck = true;
   }
   free(reads);
}

static void island_layout_arm(analyze_ctx_t *ctx, vlog_island_t *isl,
                              const int *g_to_l)
{
   // Without islands an always @(...) block waits for an event on its
   // event control before it first runs, so its outputs keep their initial
   // values until then.  The island comb function runs every fused block
   // whenever the island is evaluated: give each such block a state word
   // and a copy of the value of each event expression when the simulation
   // started, and let it run only once one of them changed (after that,
   // running it again with unchanged inputs changes nothing)
   uint32_t offset = ALIGN_UP(isl->state_bytes, 8u), tmp_bytes = 0;
   for (uint32_t i = 0; i < isl->nprocs; i++) {
      island_proc_t *ip = &(isl->procs[i]);
      const bool is_comb_rep = ip->kind == IPROC_REPORT && ip->report_comb
         && !ip->report_dead;
      if (ip->kind != IPROC_COMB && !is_comb_rep)
         continue;

      vlog_node_t ctrl = vlog_island_event_ctrl(ip->stmt);
      if (ctrl == NULL)
         continue;

      const unsigned np = vlog_params(ctrl);
      int *lidx LOCAL = xmalloc_array(MAX(np, 1u), sizeof(int));
      int *gidx LOCAL = xmalloc_array(MAX(np, 1u), sizeof(int));
      bool ok = np > 0;
      for (unsigned k = 0; k < np && ok; k++) {
         const int gs = island_event_base(ctx, vlog_param(ctrl, k));
         gidx[k] = gs;
         lidx[k] = gs >= 0 ? g_to_l[gs] : -1;
         ok = lidx[k] >= 0 && isl->sigs[lidx[k]].arm_evt;
      }

      if (!ok)
         continue;   // Runs whenever the island is evaluated

      ip->arm_off = offset;
      offset += 8u;
      ip->n_arm = np;
      ip->arm_snap = xmalloc_array(np, sizeof(uint32_t));
      ip->arm_plane = xmalloc_array(np, sizeof(uint32_t));
      ip->arm_sig = xmalloc_array(np, sizeof(uint32_t));
      ip->arm_init = xmalloc_array(np, sizeof(bool));
      for (unsigned k = 0; k < np; k++) {
         const island_sig_t *sig = &(isl->sigs[lidx[k]]);
         const uint32_t plane = sig->nwords * sig->nelems * 8u;
         ip->arm_snap[k] = offset;
         ip->arm_plane[k] = plane;
         ip->arm_sig[k] = lidx[k];
         ip->arm_init[k] = island_sig_init_event(ctx, isl, gidx[k], lidx[k]);
         offset += 2u * plane;
         tmp_bytes = MAX(tmp_bytes, 2u * plane);
      }

      island_arm_ranges(ctx, isl, g_to_l, ip, ctrl, gidx);
   }

   // Run guards (island_proc_t guard_off): the block is fused, so its
   // sensitivity is the signals it reads, all of them island signals,
   // except those it writes itself.  An always_comb block compares the
   // values of the expressions of its implicit sensitivity list instead,
   // which is when it runs without islands: a block which reports unique
   // or priority violations runs again only when one of them changed.
   int *l_to_g LOCAL = xmalloc_array(MAX(1u, isl->nsigs), sizeof(int));
   for (uint32_t gs = 0; gs < ctx->nsigs; gs++) {
      if (g_to_l[gs] >= 0)
         l_to_g[g_to_l[gs]] = gs;
   }
   for (uint32_t i = 0; i < isl->nprocs; i++) {
      island_proc_t *ip = &(isl->procs[i]);
      const bool is_comb_rep = ip->kind == IPROC_REPORT && ip->report_comb
         && !ip->report_dead;
      if (ip->kind != IPROC_COMB && !is_comb_rep)
         continue;

      const bool reports = is_comb_rep || vlog_stmt_unique_kind(ip->stmt) != 0;
      ip->reports = reports;

      if (ip->arm_off != 0) {
         // The event expressions are compared by value, but a whole
         // unpacked array does not fit the copy (vlog_island_arm_fits)
         vlog_node_t ctrl = vlog_island_event_ctrl(ip->stmt);
         for (unsigned k = 0; reports && k < ip->n_arm; k++) {
            if (!island_expr_in_elem(ctx, isl, ip->arm_sig[k],
                                     vlog_value(vlog_param(ctrl, k))))
               ip->no_fuse = true;
         }
         continue;
      }

      const vlog_always_kind_t ak = vlog_subkind(ip->stmt);
      bool star = false;
      vlog_node_t comb_ctrl = NULL;
      if (ak == V_ALWAYS_PLAIN) {
         vlog_node_t ctrl = vlog_island_event_ctrl(ip->stmt);
         if (ctrl == NULL || vlog_params(ctrl) > 0) {
            ip->no_fuse = reports;
            continue;   // An event list not on island signals
         }
         star = true;
      }
      else if (ak == V_ALWAYS_COMB_DONE) {
         if ((comb_ctrl = island_comb_ctrl(ip->stmt)) == NULL) {
            ip->no_fuse = reports;
            ip->rep_comb = reports;
            continue;
         }
         else if (reports)
            island_rep_terms(ctx, isl, g_to_l, ip, comb_ctrl);
      }
      else {
         ip->no_fuse = reports;
         continue;
      }

      const uint32_t nterms =
         comb_ctrl != NULL ? vlog_params(comb_ctrl) : ip->nreads;
      int *term_sig LOCAL = xmalloc_array(MAX(nterms, 1u), sizeof(int));
      island_term_key_t *keys LOCAL =
         xmalloc_array(MAX(nterms, 1u), sizeof(island_term_key_t));
      uint32_t nkeys = 0;
      uint32_t n = 0, bytes = 0;
      bool ok = true;
      for (uint32_t r = 0; r < nterms && ok; r++) {
         int lidx;
         if (comb_ctrl != NULL) {
            vlog_node_t ev = vlog_param(comb_ctrl, r);
            const int gs = island_event_base(ctx, ev);
            if (gs < 0 || (lidx = g_to_l[gs]) < 0) {
               ok = false;
               break;
            }
            else if (!island_expr_in_elem(ctx, isl, lidx, vlog_value(ev))) {
               ok = false;
               break;
            }
         }
         else
            lidx = ip->reads[r];

         term_sig[r] = -1;
         if (island_proc_writes(ip, lidx))
            continue;
         if (comb_ctrl != NULL) {
            // The implicit sensitivity list has a term for every read of
            // a signal: terms selecting the same bits have the same value
            vlog_node_t expr = vlog_value(vlog_param(comb_ctrl, r));
            uint32_t tgs;
            uint64_t tlo, thi;
            if (sv_expr_exact_bit_range(ctx, expr, &tgs, &tlo, &thi, NULL)) {
               bool dup = false;
               for (uint32_t q = 0; q < nkeys && !dup; q++)
                  dup = keys[q].gs == tgs && keys[q].lo == tlo
                     && keys[q].hi == thi;
               if (dup)
                  continue;
               keys[nkeys++] = (island_term_key_t){ tgs, tlo, thi };
            }
         }
         const island_sig_t *sig = &(isl->sigs[lidx]);
         if (comb_ctrl != NULL) {
            ok = sig->nwords <= ISLAND_GUARD_MAX_WORDS;
            bytes += 2u * sig->nwords * 8u;
         }
         else {
            const uint32_t plane = sig->nwords * sig->nelems * 8u;
            ok = sig->nelems == 1 && sig->nwords <= ISLAND_GUARD_MAX_WORDS;
            bytes += sig->two_state ? plane : 2u * plane;
         }
         term_sig[r] = lidx;
         n++;
      }
      if (!ok || bytes > ISLAND_GUARD_MAX_BYTES) {
         ip->no_fuse = reports;
         continue;
      }

      ip->guard_off = offset;
      offset += 8u;
      ip->guard_star = star;
      ip->n_guard = n;
      ip->guard_sig = xmalloc_array(MAX(n, 1u), sizeof(uint32_t));
      ip->guard_snap = xmalloc_array(MAX(n, 1u), sizeof(uint32_t));
      ip->guard_plane = xmalloc_array(MAX(n, 1u), sizeof(uint32_t));
      ip->guard_init = xmalloc_array(MAX(n, 1u), sizeof(bool));
      if (comb_ctrl != NULL) {
         ip->guard_expr = xmalloc_array(MAX(n, 1u), sizeof(vlog_node_t));
         ip->guard_mask = xcalloc_array(MAX(n, 1u), sizeof(uint64_t));
      }
      uint32_t k = 0;
      for (uint32_t r = 0; r < nterms; r++) {
         if (term_sig[r] < 0)
            continue;
         const uint32_t lidx = term_sig[r];
         const island_sig_t *sig = &(isl->sigs[lidx]);
         ip->guard_sig[k] = lidx;
         ip->guard_snap[k] = offset;
         ip->guard_init[k] = island_sig_init_event(ctx, isl, l_to_g[lidx],
                                                   lidx);
         if (comb_ctrl != NULL) {
            ip->guard_expr[k] = vlog_value(vlog_param(comb_ctrl, r));
            if (!reports || !sig->arm_evt)
               ;
            else if (vlog_kind(ip->guard_expr[k]) != V_REF)
               ip->guard_mask[k] =
                  island_select_mask(ctx, sig, ip->guard_expr[k]);
            else if (sig->nelems == 1 && sig->width <= 64)
               ip->guard_mask[k] = ~UINT64_C(0) >> (64 - sig->width);
            ip->guard_plane[k] = sig->nwords * 8u;
            offset += 2u * ip->guard_plane[k];
         }
         else {
            ip->guard_plane[k] = sig->nwords * sig->nelems * 8u;
            offset += sig->two_state ? ip->guard_plane[k]
               : 2u * ip->guard_plane[k];
         }
         k++;
      }
   }

   for (uint32_t i = 0; i < isl->nprocs; i++)
      isl->procs[i].arm_tmp = offset;

   isl->state_bytes = offset + tmp_bytes;
}

static bool report_stmt_is_uncond(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_SYS_TCALL:
      return true;
   case V_ALWAYS:
   case V_TIMING:
   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_stmts(v); i++) {
         if (report_stmt_is_uncond(vlog_stmt(v, i)))
            return true;
      }
      return false;
   default:
      return false;
   }
}

static bool check_init_stmt(check_ctx_t *cc, proc_meta_t *pm, vlog_node_t stmt)
{
   switch (vlog_kind(stmt)) {
   case V_EMPTY:
      return true;
   case V_SEQ_BLOCK:
      for (int i = 0; i < vlog_stmts(stmt); i++) {
         if (!check_init_stmt(cc, pm, vlog_stmt(stmt, i)))
            return false;
      }
      return true;
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         if (vlog_has_value(c)) {
            bool ct = false;
            if (!vlog_eval_const_truth(vlog_value(c), &ct))
               return false;
            if (!ct)
               continue;
         }
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            if (!check_init_stmt(cc, pm, vlog_stmt(c, j)))
               return false;
         }
         return true;
      }
      return true;
   case V_FOR_LOOP:
      {
         vlog_node_t lvar = NULL;
         int64_t iters = 0;
         if (!init_for_loop_bounds(stmt, &lvar, &iters))
            return false;
         hset_t *saved_locals = cc->locals;
         hset_t *inner = hset_new(8);
         const void *k;
         hash_iter_t it = HASH_BEGIN;
         while (hset_iter(saved_locals, &it, &k))
            hset_insert(inner, k);
         hset_insert(inner, lvar);
         cc->locals = inner;
         bool ok = true;
         for (int i = 0; i < vlog_stmts(stmt) && ok; i++)
            ok = check_init_stmt(cc, pm, vlog_stmt(stmt, i));
         cc->locals = saved_locals;
         hset_free(inner);
         return ok;
      }
   case V_BASSIGN:
      pm->node_count++;
      if (!check_lvalue(cc, vlog_target(stmt), false, false))
         return false;
      record_lvalue_write_ranges(cc, vlog_target(stmt));
      return true;
   default:
      return false;
   }
}

static void check_init_proc(analyze_ctx_t *ctx, proc_meta_t *pm,
                            vlog_node_t s)
{
   // An initial block of init_block_ok
   check_ctx_t cc = {
      .ctx               = ctx,
      .proc              = pm,
      .locals            = hset_new(4),
      .read_set          = hset_new(4),
      .write_set         = hset_new(16),
      .allow_mod_bassign = true,
   };

   const bool ok = check_init_stmt(&cc, pm, vlog_stmt(s, 0));

   if (ok) {
      pm->eligible = true;
      pm->kind = IPROC_ASSIGN;
      pm->init = true;
   }
   else
      pm->eject_reason = IPROC_EJ_INITIAL;

   hset_free(cc.locals);
   hset_free(cc.read_set);
   hset_free(cc.write_set);
   ACLEAR(cc.active_funcs);
}

static void check_always_proc(analyze_ctx_t *ctx, proc_meta_t *pm,
                              vlog_node_t s)
{
   if (vlog_has_ident(s)) {
      const char *pname = istr(vlog_ident(s));
      if (pname[0] == '$') {
         if (strncmp(pname, "$postponed_s", 12) == 0)
            pm->eject_reason = IPROC_EJ_SYSCALL;
         else if (strncmp(pname, "$postponed_a", 12) == 0
                  || strncmp(pname, "$disable_watch", 14) == 0
                  || strncmp(pname, "$tick_sync", 10) == 0)
            pm->eject_reason = IPROC_EJ_SVA_HELPER;
         else
            pm->eject_reason = IPROC_EJ_SVA_KERNEL;
         return;
      }
   }

   const vlog_always_kind_t ak = vlog_subkind(s);

   if (ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE) {
      pm->eject_reason = IPROC_EJ_LATCH;
      return;
   }

   if (vlog_stmts(s) == 0) {
      pm->eject_reason = IPROC_EJ_UNSUPPORTED_STMT;
      return;
   }

   if (ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE) {
      check_ctx_t cc = {
         .ctx               = ctx,
         .proc              = pm,
         .locals            = hset_new(16),
         .read_set          = hset_new(16),
         .write_set         = hset_new(16),
         .allow_nbassign    = ctx->flat,
         .comb_nba_mode     = ctx->flat,
         .allow_mod_bassign = true,
      };

      bool ok = true;
      vlog_node_t top = vlog_stmt(s, 0);
      if (vlog_kind(top) == V_SEQ_BLOCK && vlog_stmts(top) > 0) {
         const unsigned nd = vlog_decls(top);
         for (unsigned i = 0; i < nd && ok; i++) {
            vlog_node_t d = vlog_decl(top, i);
            if (vlog_kind(d) == V_LOCAL_DECL || vlog_kind(d) == V_VAR_DECL) {
               if (vlog_has_type(d) && (vlog_is_dynamic_type(vlog_type(d))
                                        || vlog_is_real(d))) {
                  fail_proc(&cc, IPROC_EJ_DYNAMIC_OP);
                  ok = false;
                  break;
               }
               hset_insert(cc.locals, d);
               if (vlog_has_value(d))
                  ok = check_expr(&cc, vlog_value(d));
            }
         }

         const unsigned ns = vlog_stmts(top);
         for (unsigned i = 0; i < ns && ok; i++) {
            vlog_node_t st = vlog_stmt(top, i);
            if (i == ns - 1 && vlog_kind(st) == V_TIMING
                && vlog_stmts(st) == 0)
               break;  // Trailing wait synthesized by vlog_simp
            ok = check_stmt(&cc, st);
         }
      }
      else {
         for (unsigned i = 0; i < vlog_stmts(s) && ok; i++)
            ok = check_stmt(&cc, vlog_stmt(s, i));
      }

      // Under --sv-std<=2017, always_comb may omit unpacked-array/memory
      // sensitivity on non-constant selects; keep in the kernel if any read
      // signal is outside its synthesized sensitivity list.
      vlog_node_t comb_ctrl = island_comb_ctrl(s);
      if (ok && comb_ctrl != NULL && vlog_sv_std(ctx->body) < SV_STD_23
          && !sensitivity_covers_reads(ctx, comb_ctrl, pm)) {
         fail_proc(&cc, IPROC_EJ_NON_RTL_SENSITIVITY);
         ok = false;
      }

      // A block which reports unique or priority violations must run
      // again only after an event on its sensitivity list, which a run
      // guard cannot tell for more than one element of an unpacked array
      // (island_layout_arm)
      if (ok && vlog_stmt_unique_kind(s) != 0 && comb_ctrl != NULL) {
         for (unsigned i = 0; i < vlog_params(comb_ctrl) && ok; i++) {
            if (!island_event_in_elem(ctx, vlog_param(comb_ctrl, i))) {
               fail_proc(&cc, IPROC_EJ_NON_RTL_SENSITIVITY);
               ok = false;
            }
         }
      }

      if (ok) {
         pm->eligible = true;
         pm->kind = IPROC_COMB;
      }
      else {
         const island_proc_eject_reason_t orig_reject =
            cc.reject ?: IPROC_EJ_UNSUPPORTED_STMT;

         // Combinational report / immediate-assert process (comb R-cone)
         if (!ctx->flat
             && (orig_reject == IPROC_EJ_SYSCALL
                 || orig_reject == IPROC_EJ_SVA_KERNEL)) {
            ACLEAR(pm->reads);
            ACLEAR(pm->writes);
            ACLEAR(pm->write_ranges);
            ACLEAR(pm->dly_writes);
            pm->node_count = 0;

            check_ctx_t rc = {
               .ctx               = ctx,
               .proc              = pm,
               .locals            = hset_new(16),
               .read_set          = hset_new(16),
               .write_set         = hset_new(16),
               .allow_nbassign    = false,
               .allow_mod_bassign = false,
               .allow_report      = true,
            };

            bool rok = true;
            if (vlog_kind(top) == V_SEQ_BLOCK && vlog_stmts(top) > 0) {
               const unsigned nd = vlog_decls(top);
               for (unsigned i = 0; i < nd && rok; i++) {
                  vlog_node_t d = vlog_decl(top, i);
                  if (vlog_kind(d) == V_LOCAL_DECL
                      || vlog_kind(d) == V_VAR_DECL) {
                     if (vlog_has_type(d)
                         && (vlog_is_dynamic_type(vlog_type(d))
                             || vlog_is_real(d))) {
                        rok = false;
                        break;
                     }
                     hset_insert(rc.locals, d);
                     if (vlog_has_value(d))
                        rok = check_expr(&rc, vlog_value(d));
                  }
               }
               const unsigned ns = vlog_stmts(top);
               for (unsigned i = 0; i < ns && rok; i++) {
                  vlog_node_t st = vlog_stmt(top, i);
                  if (i == ns - 1 && vlog_kind(st) == V_TIMING
                      && vlog_stmts(st) == 0)
                     break;
                  rok = check_stmt(&rc, st);
               }
            }
            else {
               for (unsigned i = 0; i < vlog_stmts(s) && rok; i++)
                  rok = check_stmt(&rc, vlog_stmt(s, i));
            }

            if (rok && rc.saw_report && pm->writes.count == 0
                && !report_stmt_is_uncond(s)) {
               vlog_node_t cctrl = island_comb_ctrl(s);
               bool sens_ok = true;
               for (unsigned i = 0; cctrl != NULL && i < vlog_params(cctrl)
                                    && sens_ok; i++)
                  sens_ok = island_event_in_elem(ctx, vlog_param(cctrl, i));
               if (sens_ok) {
                  pm->eligible = true;
                  pm->kind = IPROC_REPORT;
                  pm->report_comb = true;
                  bool dead = true;
                  if (vlog_kind(top) == V_SEQ_BLOCK && vlog_stmts(top) > 0) {
                     const unsigned ns = vlog_stmts(top);
                     for (unsigned i = 0; i < ns && dead; i++) {
                        vlog_node_t st = vlog_stmt(top, i);
                        if (i == ns - 1 && vlog_kind(st) == V_TIMING
                            && vlog_stmts(st) == 0)
                           break;
                        dead = report_stmt_is_dead(st);
                     }
                  }
                  else {
                     for (unsigned i = 0; i < vlog_stmts(s) && dead; i++)
                        dead = report_stmt_is_dead(vlog_stmt(s, i));
                  }
                  pm->report_dead = dead;
               }
               else
                  pm->eject_reason = orig_reject;
            }
            else
               pm->eject_reason = orig_reject;

            hset_free(rc.locals);
            hset_free(rc.read_set);
            hset_free(rc.write_set);
            ACLEAR(rc.active_funcs);
         }
         else
            pm->eject_reason = orig_reject;
      }

      hset_free(cc.locals);
      hset_free(cc.read_set);
      hset_free(cc.write_set);
      ACLEAR(cc.active_funcs);
      return;
   }

   // V_ALWAYS_PLAIN or V_ALWAYS_FF: locate leading V_TIMING
   vlog_node_t top = vlog_stmt(s, 0), timing = top, blk = NULL;
   if (vlog_stmts(s) == 1 && vlog_kind(top) == V_SEQ_BLOCK
       && vlog_stmts(top) > 0) {
      blk = top;
      timing = vlog_stmt(blk, 0);
   }

   if (vlog_kind(timing) != V_TIMING) {
      pm->eject_reason = IPROC_EJ_EVENT_OR_WAIT;
      return;
   }

   vlog_node_t ctrl = vlog_value(timing);
   if (vlog_kind(ctrl) == V_DELAY_CONTROL) {
      pm->eject_reason = IPROC_EJ_DELAY;
      return;
   }
   else if (vlog_kind(ctrl) != V_EVENT_CONTROL) {
      pm->eject_reason = IPROC_EJ_EVENT_OR_WAIT;
      return;
   }

   A(vlog_node_t) body_stmts = AINIT;
   for (unsigned i = 0; i < vlog_stmts(timing); i++)
      APUSH(body_stmts, vlog_stmt(timing, i));
   if (blk != NULL) {
      for (unsigned i = 1; i < vlog_stmts(blk); i++)
         APUSH(body_stmts, vlog_stmt(blk, i));
   }

   const unsigned np = vlog_params(ctrl);
   if (np == 0) {
      pm->eject_reason = IPROC_EJ_NON_RTL_SENSITIVITY;
      ACLEAR(body_stmts);
      return;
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

   if (all_level && ak == V_ALWAYS_PLAIN) {
      check_ctx_t cc = {
         .ctx               = ctx,
         .proc              = pm,
         .locals            = hset_new(16),
         .read_set          = hset_new(16),
         .write_set         = hset_new(16),
         .allow_nbassign    = ctx->flat,
         .comb_nba_mode     = ctx->flat,
         .allow_mod_bassign = true,
      };

      bool ok = true;
      for (unsigned i = 0; i < body_stmts.count && ok; i++)
         ok = check_stmt(&cc, body_stmts.items[i]);

      if (ok && ctx->flat)
         add_const_event_reads(&cc, ctrl);

      if (ok && !sensitivity_covers_reads(ctx, ctrl, pm)) {
         ok = false;
         cc.reject = IPROC_EJ_NON_RTL_SENSITIVITY;
      }

      if (ok) {
         pm->eligible = true;
         pm->kind = IPROC_COMB;
      }
      else {
         const island_proc_eject_reason_t orig_reject =
            cc.reject ?: IPROC_EJ_UNSUPPORTED_STMT;

         // Level-sensitive combinational report / immediate-assert process
         // (unconditional monitors like always @(sig) $display(...) are
         // rejected below via report_stmt_is_uncond so they keep kernel
         // sensitivity and boundary visibility)
         if (!ctx->flat
             && (orig_reject == IPROC_EJ_SYSCALL
                 || orig_reject == IPROC_EJ_SVA_KERNEL)) {
            ACLEAR(pm->reads);
            ACLEAR(pm->writes);
            ACLEAR(pm->write_ranges);
            ACLEAR(pm->dly_writes);
            pm->node_count = 0;

            check_ctx_t rc = {
               .ctx               = ctx,
               .proc              = pm,
               .locals            = hset_new(16),
               .read_set          = hset_new(16),
               .write_set         = hset_new(16),
               .allow_nbassign    = false,
               .allow_mod_bassign = false,
               .allow_report      = true,
            };

            bool rok = true;
            for (unsigned i = 0; i < body_stmts.count && rok; i++)
               rok = check_stmt(&rc, body_stmts.items[i]);

            if (rok && rc.saw_report && pm->writes.count == 0
                && !report_stmt_is_uncond(s)
                && sensitivity_covers_reads(ctx, ctrl, pm)) {
               pm->eligible = true;
               pm->kind = IPROC_REPORT;
               pm->report_comb = true;
               bool dead = true;
               for (unsigned i = 0; i < body_stmts.count && dead; i++)
                  dead = report_stmt_is_dead(body_stmts.items[i]);
               pm->report_dead = dead;
            }
            else
               pm->eject_reason = orig_reject;

            hset_free(rc.locals);
            hset_free(rc.read_set);
            hset_free(rc.write_set);
            ACLEAR(rc.active_funcs);
         }
         else
            pm->eject_reason = orig_reject;
      }

      hset_free(cc.locals);
      hset_free(cc.read_set);
      hset_free(cc.write_set);
      ACLEAR(cc.active_funcs);
      ACLEAR(body_stmts);
      return;
   }

   if (!all_edge) {
      pm->eject_reason = IPROC_EJ_NON_RTL_SENSITIVITY;
      ACLEAR(body_stmts);
      return;
   }

   if (np > 2) {
      pm->eject_reason = IPROC_EJ_MULTI_CLOCK;
      ACLEAR(body_stmts);
      return;
   }

   int sig0 = -1, sig1 = -1;
   uint32_t bit0 = 0, bit1 = 0;
   bool pos0 = false, pos1 = false;
   if (!event_to_sig(ctx, vlog_param(ctrl, 0), &sig0, &bit0, &pos0)
       || (np == 2 && !event_to_sig(ctx, vlog_param(ctrl, 1), &sig1, &bit1,
                                    &pos1))) {
      pm->eject_reason = IPROC_EJ_NON_RTL_SENSITIVITY;
      ACLEAR(body_stmts);
      return;
   }

   if (np == 1) {
      pm->clk_sig_idx = sig0;
      pm->clk_bit = bit0;
      pm->clk_posedge = pos0;
      pm->rst_sig_idx = -1;
      pm->rst_bit = 0;
      pm->rst_posedge = false;
   }
   else {
      if (sig0 == sig1 && bit0 == bit1) {
         pm->eject_reason = IPROC_EJ_MULTI_CLOCK;
         ACLEAR(body_stmts);
         return;
      }

      vlog_node_t first = body_stmts.count > 0
         ? first_exec_stmt(body_stmts.items[0]) : NULL;
      if (first == NULL || vlog_kind(first) != V_IF || vlog_conds(first) == 0
          || !vlog_has_value(vlog_cond(first, 0))) {
         pm->eject_reason = IPROC_EJ_MULTI_CLOCK;
         ACLEAR(body_stmts);
         return;
      }

      vlog_node_t cond0 = vlog_value(vlog_cond(first, 0));
      const bool tests0 = expr_tests_sig_bit(ctx, cond0, sig0, bit0);
      const bool tests1 = expr_tests_sig_bit(ctx, cond0, sig1, bit1);
      if (tests0 == tests1) {
         pm->eject_reason = IPROC_EJ_MULTI_CLOCK;
         ACLEAR(body_stmts);
         return;
      }

      if (tests1) {
         pm->clk_sig_idx = sig0;
         pm->clk_bit = bit0;
         pm->clk_posedge = pos0;
         pm->rst_sig_idx = sig1;
         pm->rst_bit = bit1;
         pm->rst_posedge = pos1;
      }
      else {
         pm->clk_sig_idx = sig1;
         pm->clk_bit = bit1;
         pm->clk_posedge = pos1;
         pm->rst_sig_idx = sig0;
         pm->rst_bit = bit0;
         pm->rst_posedge = pos0;
      }
   }

   check_ctx_t cc = {
      .ctx               = ctx,
      .proc              = pm,
      .locals            = hset_new(16),
      .read_set          = hset_new(16),
      .write_set         = hset_new(16),
      .allow_nbassign    = true,
      .allow_mod_bassign = false,
   };

   bool ok = true;
   for (unsigned i = 0; i < body_stmts.count && ok; i++)
      ok = check_stmt(&cc, body_stmts.items[i]);

   if (ok) {
      pm->eligible = true;
      pm->kind = IPROC_FF;
   }
   else {
      const island_proc_eject_reason_t orig_reject =
         cc.reject ?: IPROC_EJ_UNSUPPORTED_STMT;

      // Clocked report / immediate-assert process (R-cone): zero writes to
      // module state, only report/severity tasks and simple immediate
      // assertions behind RTL conditions.
      if (orig_reject == IPROC_EJ_SYSCALL
          || orig_reject == IPROC_EJ_SVA_KERNEL) {
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
         ACLEAR(pm->dly_writes);
         pm->node_count = 0;

         check_ctx_t rc = {
            .ctx               = ctx,
            .proc              = pm,
            .locals            = hset_new(16),
            .read_set          = hset_new(16),
            .write_set         = hset_new(16),
            .allow_nbassign    = false,
            .allow_mod_bassign = false,
            .allow_report      = true,
         };

         bool rok = true;
         for (unsigned i = 0; i < body_stmts.count && rok; i++)
            rok = check_stmt(&rc, body_stmts.items[i]);

         if (rok && rc.saw_report && pm->writes.count == 0) {
            pm->eligible = true;
            pm->kind = IPROC_REPORT;
            bool dead = true;
            for (unsigned i = 0; i < body_stmts.count && dead; i++)
               dead = report_stmt_is_dead(body_stmts.items[i]);
            pm->report_dead = dead;
         }
         else
            pm->eject_reason = orig_reject;

         hset_free(rc.locals);
         hset_free(rc.read_set);
         hset_free(rc.write_set);
         ACLEAR(rc.active_funcs);
      }
      else
         pm->eject_reason = orig_reject;
   }

   hset_free(cc.locals);
   hset_free(cc.read_set);
   hset_free(cc.write_set);
   ACLEAR(cc.active_funcs);
   ACLEAR(body_stmts);
}

static void mark_ejected_level_watches(analyze_ctx_t *ctx, vlog_node_t s)
{
   if (vlog_kind(s) != V_ALWAYS || vlog_stmts(s) == 0)
      return;
   const vlog_always_kind_t ak = vlog_subkind(s);
   if (ak == V_ALWAYS_COMB || ak == V_ALWAYS_COMB_DONE
       || ak == V_ALWAYS_LATCH || ak == V_ALWAYS_LATCH_DONE)
      return;

   vlog_node_t top = vlog_stmt(s, 0);
   vlog_node_t timing = top;
   if (vlog_stmts(s) == 1 && vlog_kind(top) == V_SEQ_BLOCK
       && vlog_stmts(top) > 0)
      timing = vlog_stmt(top, 0);
   if (vlog_kind(timing) != V_TIMING || !vlog_has_value(timing))
      return;

   vlog_node_t ctrl = vlog_value(timing);
   if (vlog_kind(ctrl) != V_EVENT_CONTROL)
      return;

   const unsigned np = vlog_params(ctrl);
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t ev = vlog_param(ctrl, i);
      if (vlog_kind(ev) != V_EVENT || vlog_subkind(ev) != V_EVENT_LEVEL)
         continue;
      vlog_node_t val = vlog_value(ev);
      while (vlog_kind(val) == V_BIT_SELECT || vlog_kind(val) == V_PART_SELECT
             || vlog_kind(val) == V_MEMBER_REF)
         val = vlog_value(val);
      if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
         const int idx = find_sig_idx(ctx, vlog_ref(val));
         if (idx >= 0)
            ctx->sigs[idx].level_watched = true;
      }
   }
}

static void mark_ejected_proc_refs(analyze_ctx_t *ctx, vlog_node_t s)
{
   if (vlog_kind(s) == V_NET_DECL) {
      const int idx = find_sig_idx(ctx, s);
      if (idx >= 0)
         ctx->sigs[idx].ext_written = true;
      if (vlog_has_value(s)) {
         ref_scan_t rs = {
            .ctx           = ctx,
            .mark_ext_read = true,
         };
         vlog_visit(vlog_value(s), scan_refs_cb, &rs);
      }
      return;
   }

   if (vlog_kind(s) == V_UDP_TABLE) {
      // The ports of a table the kernel runs (check_udp_proc)
      const int nports = vlog_ports(ctx->body);
      for (int i = 0; i < nports; i++) {
         const int idx = find_sig_idx(ctx, vlog_ref(vlog_port(ctx->body, i)));
         if (idx < 0)
            continue;
         else if (i == 0)
            ctx->sigs[idx].ext_written = true;
         else
            ctx->sigs[idx].ext_read = true;
      }
      return;
   }

   collect_stmt_writes_ext(ctx, s);
   mark_ejected_level_watches(ctx, s);

   ref_scan_t rs = {
      .ctx           = ctx,
      .mark_ext_read = true,
   };
   vlog_visit(s, scan_refs_cb, &rs);
}

typedef struct {
   analyze_ctx_t *ctx;
   bool          *roots;
   bool           mark_ext_read;
} path_root_cb_t;

static void mark_path_sig_root(analyze_ctx_t *ctx, bool *roots,
                               vlog_node_t v, bool mark_ext_read)
{
   while (v != NULL
          && (vlog_kind(v) == V_BIT_SELECT || vlog_kind(v) == V_PART_SELECT
              || vlog_kind(v) == V_MEMBER_REF))
      v = vlog_value(v);

   if (v == NULL || vlog_kind(v) != V_REF)
      return;

   int si = vlog_has_ref(v) ? find_sig_idx(ctx, vlog_ref(v)) : -1;
   if (si < 0 && vlog_has_ident(v)) {
      ident_t id = vlog_ident(v);
      for (uint32_t i = 0; i < ctx->nsigs; i++) {
         if (!ctx->sigs[i].is_gen_local && ctx->sigs[i].name == id) {
            si = (int)i;
            break;
         }
      }
   }
   if (si >= 0) {
      if (roots != NULL)
         roots[si] = true;
      if (mark_ext_read)
         ctx->sigs[si].ext_read = true;
   }
}

static void mark_path_cond_ref_cb(vlog_node_t v, void *arg)
{
   path_root_cb_t *cb = arg;
   if (vlog_kind(v) == V_REF)
      mark_path_sig_root(cb->ctx, cb->roots, v, cb->mark_ext_read);
}

static bool path_cond_is_simple_d0(const analyze_ctx_t *ctx, vlog_node_t v,
                                   const bool *is_d0_sig)
{
   if (v == NULL)
      return true;
   switch (vlog_kind(v)) {
   case V_REF:
      if (!vlog_has_ref(v))
         return false;
      else {
         const int si = find_sig_idx(ctx, unwrap_decl(vlog_ref(v)));
         return si >= 0 && is_d0_sig[si] && ctx->sigs[si].width == 1
            && ctx->sigs[si].nelems == 1;
      }
   case V_UNARY:
      {
         const vlog_unary_t op = vlog_subkind(v);
         return (op == V_UNARY_NOT || op == V_UNARY_NEG)
            && path_cond_is_simple_d0(ctx, vlog_value(v), is_d0_sig);
      }
   case V_BINARY:
      {
         const vlog_binary_t op = vlog_subkind(v);
         return (op == V_BINARY_LOG_AND || op == V_BINARY_AND)
            && path_cond_is_simple_d0(ctx, vlog_left(v), is_d0_sig)
            && path_cond_is_simple_d0(ctx, vlog_right(v), is_d0_sig);
      }
   default:
      return false;
   }
}

void vlog_island_set_d0_mask(vlog_node_t body, uint64_t mask)
{
   if (mask == 0 || body == NULL || vlog_kind(body) != V_INST_BODY)
      return;
   vlog_node_t a = vlog_new(V_ATTR_INST);
   vlog_set_ident(a, ident_new("$nvc_d0_mask"));
   vlog_set_ident2(a, ident_sprintf("%"PRIx64, mask));
   vlog_set_loc(a, vlog_loc(body));
   vlog_add_pragma(body, a);
}

uint64_t vlog_island_get_d0_mask(vlog_node_t body)
{
   if (body == NULL || vlog_kind(body) != V_INST_BODY)
      return 0;
   const unsigned np = vlog_pragmas(body);
   if (np == 0)
      return 0;
   ident_t key = ident_new("$nvc_d0_mask");
   for (unsigned i = 0; i < np; i++) {
      vlog_node_t p = vlog_pragma(body, i);
      if (vlog_kind(p) == V_ATTR_INST && vlog_ident(p) == key)
         return (uint64_t)strtoull(istr(vlog_ident2(p)), NULL, 16);
   }
   return 0;
}

static bool body_all_inputs_d0(vlog_node_t body)
{
   const uint64_t mask = vlog_island_get_d0_mask(body);
   if (mask == 0)
      return false;
   const int nports = vlog_ports(body);
   if (nports <= 0 || nports > 64)
      return false;
   bool any_in = false;
   for (int p = 0; p < nports; p++) {
      vlog_node_t pr = vlog_port(body, p);
      if (!vlog_has_ref(pr))
         continue;
      vlog_node_t pd = vlog_ref(pr);
      if (vlog_kind(pd) == V_PORT_DECL
          && (vlog_subkind(pd) == V_PORT_INPUT
              || (vlog_subkind(pd) == V_PORT_INOUT
                  && svsim_plan_current() != NULL
                  && svsim_plan_inout_mode(svsim_plan_current(), body, pd)
                     == SVSIM_INOUT_READ_ONLY))) {
         any_in = true;
         if (!(mask & (UINT64_C(1) << p)))
            return false;
      }
   }
   return any_in;
}

typedef struct {
   const analyze_ctx_t *ctx;
   bool                *kproc_read;
} kproc_read_cb_t;

static void mark_kproc_read_cb(vlog_node_t v, void *arg)
{
   kproc_read_cb_t *cb = arg;
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      const int si = find_sig_idx(cb->ctx, unwrap_decl(vlog_ref(v)));
      if (si >= 0)
         cb->kproc_read[si] = true;
   }
}

static void eject_path_comb_cones(analyze_ctx_t *ctx, int path_mask)
{
   if (path_mask == 0 || ctx->nsigs == 0 || ctx->nprocs == 0)
      return;

   bool *is_d0_sig = xcalloc_array(ctx->nsigs, sizeof(bool));
   int *sig_to_d0 = xmalloc_array(ctx->nsigs, sizeof(int));
   uint32_t d0_sigs[64];
   uint32_t nd0 = 0;

   const uint64_t d0_mask = vlog_island_get_d0_mask(ctx->body);
   if (d0_mask != 0) {
      const int nports = vlog_ports(ctx->body);
      for (int p = 0; p < nports && p < 64; p++) {
         if (!(d0_mask & (UINT64_C(1) << p)))
            continue;
         vlog_node_t pr = vlog_port(ctx->body, p);
         if (!vlog_has_ref(pr))
            continue;
         const int si = find_sig_idx(ctx, unwrap_decl(vlog_ref(pr)));
         if (si >= 0 && ctx->sigs[si].is_input_port && !is_d0_sig[si]
             && nd0 < 64) {
            is_d0_sig[si] = true;
            sig_to_d0[si] = (int)nd0;
            d0_sigs[nd0++] = (uint32_t)si;
         }
      }
   }
   for (uint32_t si = 0; si < ctx->nsigs; si++) {
      if (!is_d0_sig[si])
         sig_to_d0[si] = -1;
   }

   // Identify signals read by any already-ejected non-specify kernel process
   // (unlike V_SPECIFY, which sets ext_read on pathed outputs in prescan).
   bool *was_ext_read = xcalloc_array(ctx->nsigs, sizeof(bool));
   {
      kproc_read_cb_t kcb = { .ctx = ctx, .kproc_read = was_ext_read };
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         const proc_meta_t *pm = &(ctx->procs[i]);
         if (!pm->eligible && vlog_kind(pm->stmt) != V_SPECIFY)
            vlog_visit_only(pm->stmt, mark_kproc_read_cb, &kcb, V_REF);
      }
   }

   bool *glitch_src = xcalloc_array(ctx->nsigs, sizeof(bool));
   bool *path_root = xcalloc_array(ctx->nsigs, sizeof(bool));
   bool *cond_root = xcalloc_array(ctx->nsigs, sizeof(bool));
   bool *disq_root = xcalloc_array(ctx->nsigs, sizeof(bool));

   // Forward reachability of signals that can carry a within-step
   // zero-delay glitch through combinational cones (D0 input ports are NOT
   // seeded; IPROC_FF commits once per step in NBA and does not glitch).
   // Note: V_TCHECK prescan conservatively marks timing-check input ports
   // ext_written; an eligible D0 input port with no internal drivers is
   // read-only inside the cell and cannot glitch.
   for (uint32_t si = 0; si < ctx->nsigs; si++) {
      if (is_d0_sig[si] && !ctx->sigs[si].is_inout
          && ctx->sigs[si].driver_count == 0 && ctx->sigs[si].eligible)
         continue;
      if (ctx->sigs[si].is_input_port || ctx->sigs[si].is_inout
          || ctx->sigs[si].ext_written)
         glitch_src[si] = true;
   }

   bool changed = true;
   while (changed) {
      changed = false;
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         const proc_meta_t *pm = &(ctx->procs[i]);
         if (!pm->eligible
             || (pm->kind != IPROC_ASSIGN && pm->kind != IPROC_COMB))
            continue;

         bool has_src = false;
         for (unsigned r = 0; r < pm->reads.count; r++) {
            if (glitch_src[pm->reads.items[r]]) {
               has_src = true;
               break;
            }
         }
         if (!has_src)
            continue;

         for (unsigned w = 0; w < pm->writes.count; w++) {
            const uint32_t si = pm->writes.items[w];
            if (!glitch_src[si]) {
               glitch_src[si] = true;
               changed = true;
            }
         }
      }
   }

   // Compute per-D0-input min/max kernel process depths for every signal.
   uint8_t *min_d = NULL;
   uint8_t *max_d = NULL;
   if (nd0 > 0) {
      const size_t ncells = (size_t)ctx->nsigs * nd0;
      min_d = xmalloc(ncells);
      max_d = xcalloc(ncells);
      memset(min_d, 0xFF, ncells);
      for (uint32_t d = 0; d < nd0; d++) {
         min_d[(size_t)d0_sigs[d] * nd0 + d] = 0;
         max_d[(size_t)d0_sigs[d] * nd0 + d] = 0;
      }

      changed = true;
      uint32_t guard = 0;
      const uint32_t max_iter = MIN(ctx->nprocs + 2, 34u);
      while (changed && guard++ < max_iter) {
         changed = false;
         for (uint32_t i = 0; i < ctx->nprocs; i++) {
            const proc_meta_t *pm = &(ctx->procs[i]);
            if (!pm->eligible
                || (pm->kind != IPROC_ASSIGN && pm->kind != IPROC_COMB))
               continue;
            for (unsigned w = 0; w < pm->writes.count; w++) {
               const uint32_t wsi = pm->writes.items[w];
               uint8_t *wmin = min_d + (size_t)wsi * nd0;
               uint8_t *wmax = max_d + (size_t)wsi * nd0;
               for (unsigned r = 0; r < pm->reads.count; r++) {
                  const uint32_t rsi = pm->reads.items[r];
                  const uint8_t *rmin = min_d + (size_t)rsi * nd0;
                  const uint8_t *rmax = max_d + (size_t)rsi * nd0;
                  for (uint32_t d = 0; d < nd0; d++) {
                     if (rmin[d] == 0xFF)
                        continue;
                     const uint8_t nmin = rmin[d] < 33 ? (uint8_t)(rmin[d] + 1) : 33;
                     const uint8_t nmax = rmax[d] < 33 ? (uint8_t)(rmax[d] + 1) : 33;
                     if (nmin < wmin[d]) {
                        wmin[d] = nmin;
                        changed = true;
                     }
                     if (nmax > wmax[d]) {
                        wmax[d] = nmax;
                        changed = true;
                     }
                  }
               }
            }
         }
      }
   }

   // Seed path-sensitive root signals:
   // - VLOG_F_PATH_COMB (bit 0): any output/inout port or signal read
   //   externally (including child-instance inputs)
   // - VLOG_F_PATH_ALL  (bit 1): any pathed output port or local-net
   //   path condition of this body's active V_PATH declarations
   if (path_mask & 1) {
      for (uint32_t si = 0; si < ctx->nsigs; si++) {
         if (ctx->sigs[si].is_output_port || ctx->sigs[si].is_inout
             || ctx->sigs[si].ext_read)
            path_root[si] = true;
      }
   }

   bool body_pulse_err_ne_rej = false;
   if (path_mask & 2) {
      const bool sdf_paths = !!(vlog_flags(ctx->body) & VLOG_F_SDF_PATH);
      path_root_cb_t cb = {
         .ctx           = ctx,
         .roots         = cond_root,
         .mark_ext_read = true,
      };
      const int nstmts = vlog_stmts(ctx->body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(ctx->body, i);
         if (vlog_kind(s) != V_SPECIFY)
            continue;

         const int nspec = vlog_stmts(s);
         for (int j = 0; j < nspec; j++) {
            vlog_node_t p = vlog_stmt(s, j);
            if (vlog_kind(p) != V_PATH)
               continue;
            if (vlog_subkind(p) & V_PATH_PULSE) {
               if (vlog_stmts(p) >= 2)
                  body_pulse_err_ne_rej = true;
               continue;
            }
            if (!sdf_paths && vlog_path_inert(p))
               continue;

            const bool bad_cond = vlog_has_value(p)
               && !(vlog_subkind(p) & V_PATH_IFNONE)
               && !path_cond_is_simple_d0(ctx, vlog_value(p), is_d0_sig);

            const int nout = vlog_decls(p);
            for (int k = 0; k < nout; k++) {
               mark_path_sig_root(ctx, path_root, vlog_decl(p, k), true);
               if (bad_cond)
                  mark_path_sig_root(ctx, disq_root, vlog_decl(p, k), false);
            }

            const int nin = vlog_params(p);
            for (int k = 0; k < nin; k++)
               mark_path_sig_root(ctx, NULL, vlog_param(p, k), true);

            if (vlog_has_value(p))
               vlog_visit_only(vlog_value(p), mark_path_cond_ref_cb,
                               &cb, V_REF);
         }
      }
      for (uint32_t si = 0; si < ctx->nsigs; si++) {
         if (cond_root[si]) {
            path_root[si] = true;
            // Condition nets must be D0 inputs directly (depth 0)
            if (!is_d0_sig[si])
               disq_root[si] = true;
         }
      }
   }

   // Classify each path_root: replayable cones stay in svsim; non-replayable
   // cones (non-D0 inputs, reconvergent unequal depth, > 6 inputs with
   // multiple depths, error != reject, condition thunks, kernel readers,
   // multi-driver, inout) are ejected to the kernel.
   bool *eject_root = xcalloc_array(ctx->nsigs, sizeof(bool));
   for (uint32_t si = 0; si < ctx->nsigs; si++) {
      if (!path_root[si])
         continue;

      bool replayable = (nd0 > 0) && !glitch_src[si] && !disq_root[si]
         && !body_pulse_err_ne_rej && !was_ext_read[si]
         && !ctx->sigs[si].is_inout && ctx->sigs[si].driver_count <= 1
         && ctx->sigs[si].nelems == 1;

      uint32_t reach_sigs[6];
      uint8_t  reach_depths[6];
      uint32_t nreach = 0;
      bool uniform = true;
      uint8_t first_d = 0xFF;
      bool multi_depth = false;

      if (replayable) {
         const uint8_t *smin = min_d + (size_t)si * nd0;
         const uint8_t *smax = max_d + (size_t)si * nd0;
         for (uint32_t d = 0; d < nd0; d++) {
            if (smin[d] == 0xFF)
               continue;
            if (smin[d] != smax[d] || smax[d] > 32) {
               uniform = false;
               break;
            }
            if (first_d == 0xFF)
               first_d = smin[d];
            else if (smin[d] != first_d)
               multi_depth = true;
            if (nreach < 6) {
               reach_sigs[nreach] = d0_sigs[d];
               reach_depths[nreach] = smin[d];
            }
            nreach++;
         }

         if (!uniform)
            replayable = false;
         else if (multi_depth) {
            if (nreach > 6 || ctx->sigs[si].width != 1)
               replayable = false;
            else {
               for (uint32_t k = 0; k < nreach; k++) {
                  if (ctx->sigs[reach_sigs[k]].width != 1
                      || ctx->sigs[reach_sigs[k]].nelems != 1) {
                     replayable = false;
                     break;
                  }
               }
            }
         }
      }

      if (!replayable) {
         // If glitch_src is false and nd0 == 0 (no D0 inputs at all), fall
         // back to the legacy glitch_src rule so non-glitching FF outputs
         // stay in svsim.  If any D0 input reaches si non-uniformly (e.g.
         // reconvergent cone), eject_root forces ejection!
         bool any_d0_reach = false;
         if (nd0 > 0) {
            const uint8_t *smin = min_d + (size_t)si * nd0;
            for (uint32_t d = 0; d < nd0; d++) {
               if (smin[d] != 0xFF) {
                  any_d0_reach = true;
                  break;
               }
            }
         }
         if (glitch_src[si] || any_d0_reach)
            eject_root[si] = true;
      }
      else if (multi_depth && nreach >= 2 && (path_mask & 2)) {
         // Build sorted depth ranks (0..ndepths-1) for this replayable P net
         uint8_t uniq[6];
         uint8_t nuniq = 0;
         for (uint32_t k = 0; k < nreach; k++) {
            const uint8_t dep = reach_depths[k];
            bool seen = false;
            for (uint8_t u = 0; u < nuniq; u++) {
               if (uniq[u] == dep) {
                  seen = true;
                  break;
               }
            }
            if (!seen)
               uniq[nuniq++] = dep;
         }
         // Insertion sort uniq[0..nuniq-1] ascending
         for (uint8_t a = 1; a < nuniq; a++) {
            const uint8_t key = uniq[a];
            int b = (int)a - 1;
            while (b >= 0 && uniq[b] > key) {
               uniq[b + 1] = uniq[b];
               b--;
            }
            uniq[b + 1] = key;
         }

         island_replay_t rep = {
            .out_sig = si,
            .nin     = (uint8_t)nreach,
            .ndepths = nuniq,
         };
         for (uint32_t k = 0; k < nreach; k++) {
            rep.in_sig[k] = reach_sigs[k];
            for (uint8_t u = 0; u < nuniq; u++) {
               if (uniq[u] == reach_depths[k]) {
                  rep.in_rank[k] = u;
                  break;
               }
            }
         }
         APUSH(ctx->replays, rep);
      }
   }

   // Check cones feeding clocks / async resets of FFs inside the cell, and
   // record staged FF reads where data-cone depth > clock depth.
   for (uint32_t i = 0; nd0 > 0 && i < ctx->nprocs; i++) {
      const proc_meta_t *pm = &(ctx->procs[i]);
      if (!pm->eligible || pm->kind != IPROC_FF)
         continue;

      const int csi = pm->clk_sig_idx;
      if (csi < 0)
         continue;

      // Clock cone: allowed in svsim only if depth <= 1 from <= 1 D0 input
      int c_depth = -1;
      if (!glitch_src[csi]) {
         const uint8_t *cmin = min_d + (size_t)csi * nd0;
         const uint8_t *cmax = max_d + (size_t)csi * nd0;
         uint32_t c_nreach = 0;
         bool c_ok = true;
         for (uint32_t d = 0; d < nd0; d++) {
            if (cmin[d] == 0xFF)
               continue;
            c_nreach++;
            if (cmin[d] != cmax[d] || cmax[d] > 1)
               c_ok = false;
            else
               c_depth = cmin[d];
         }
         if (!c_ok || c_nreach > 1) {
            eject_root[csi] = true;
            c_depth = -1;
         }
         else if (c_nreach == 0)
            c_depth = 0;
      }

      if (pm->rst_sig_idx >= 0 && !glitch_src[pm->rst_sig_idx]) {
         const uint32_t rsi = (uint32_t)pm->rst_sig_idx;
         const uint8_t *rmin = min_d + (size_t)rsi * nd0;
         const uint8_t *rmax = max_d + (size_t)rsi * nd0;
         uint32_t r_nreach = 0;
         bool r_ok = true;
         for (uint32_t d = 0; d < nd0; d++) {
            if (rmin[d] == 0xFF)
               continue;
            r_nreach++;
            if (rmin[d] != rmax[d] || rmax[d] > 1)
               r_ok = false;
         }
         if (!r_ok || r_nreach > 1)
            eject_root[rsi] = true;
      }

      if (c_depth < 0)
         continue;

      for (unsigned r = 0; r < pm->reads.count; r++) {
         const uint32_t rsi = pm->reads.items[r];
         if (rsi == (uint32_t)csi || (int)rsi == pm->rst_sig_idx)
            continue;
         // Skip self-reads (the flop's own register)
         bool self_w = false;
         for (unsigned w = 0; w < pm->writes.count; w++) {
            if (pm->writes.items[w] == rsi) {
               self_w = true;
               break;
            }
         }
         if (self_w || glitch_src[rsi])
            continue;

         const uint8_t *rmin = min_d + (size_t)rsi * nd0;
         const uint8_t *rmax = max_d + (size_t)rsi * nd0;
         uint8_t lo_d = 0xFF, hi_d = 0;
         bool r_unif = true;
         uint32_t r_sigs[6];
         uint8_t  r_le = 0;
         uint32_t r_n = 0;
         for (uint32_t d = 0; d < nd0; d++) {
            if (rmin[d] == 0xFF)
               continue;
            if (rmin[d] != rmax[d] || rmax[d] > 32)
               r_unif = false;
            if (rmin[d] < lo_d) lo_d = rmin[d];
            if (rmax[d] > hi_d) hi_d = rmax[d];
            if (r_n < 6) {
               r_sigs[r_n] = d0_sigs[d];
               if (rmin[d] <= (uint8_t)c_depth)
                  r_le |= (uint8_t)(1u << r_n);
            }
            r_n++;
         }

         if (lo_d == 0xFF || hi_d <= (uint8_t)c_depth)
            continue;   // Settled at or before clock delta c_depth

         // In the kernel, continuous assignments (IPROC_ASSIGN / V_NET_DECL)
         // settle to fixed point in reschedq before edge-triggered always
         // blocks sample; only IPROC_COMB (always @*) lags by a delta.
         bool has_comb_drv = false;
         for (uint32_t pi = 0; pi < ctx->nprocs; pi++) {
            const proc_meta_t *dp = &(ctx->procs[pi]);
            if (!dp->eligible || dp->kind != IPROC_COMB)
               continue;
            for (unsigned w = 0; w < dp->writes.count; w++) {
               if (dp->writes.items[w] == rsi) {
                  has_comb_drv = true;
                  break;
               }
            }
            if (has_comb_drv)
               break;
         }
         if (!has_comb_drv)
            continue;

         if (lo_d > (uint8_t)c_depth) {
            // Every input to rsi arrives strictly after c_depth: at clock
            // delta c_depth, rsi still holds its pre-step old value.
            if (ctx->sigs[rsi].width == 1 && ctx->sigs[rsi].nelems == 1) {
               island_ff_staged_t st = {
                  .ff_proc  = i,
                  .read_sig = rsi,
                  .mode     = 0,
               };
               APUSH(ctx->ff_staged, st);
            }
            else
               eject_root[rsi] = true;
         }
         else if (r_unif && r_n <= 6 && ctx->sigs[rsi].width == 1
                  && ctx->sigs[rsi].nelems == 1) {
            bool all_1b = true;
            for (uint32_t k = 0; k < r_n; k++) {
               if (ctx->sigs[r_sigs[k]].width != 1
                   || ctx->sigs[r_sigs[k]].nelems != 1) {
                  all_1b = false;
                  break;
               }
            }
            if (all_1b) {
               island_ff_staged_t st = {
                  .ff_proc  = i,
                  .read_sig = rsi,
                  .mode     = 1,
                  .nin      = (uint8_t)r_n,
                  .le_mask  = r_le,
               };
               for (uint32_t k = 0; k < r_n; k++)
                  st.in_sig[k] = r_sigs[k];
               APUSH(ctx->ff_staged, st);
            }
            else
               eject_root[rsi] = true;
         }
         else
            eject_root[rsi] = true;
      }
   }

   // Backward reachability: eject all combinational processes that lie on a
   // driving path into any non-replayable eject_root.
   bool *eject = xcalloc_array(ctx->nprocs, sizeof(bool));
   changed = true;
   while (changed) {
      changed = false;
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         if (eject[i])
            continue;
         const proc_meta_t *pm = &(ctx->procs[i]);
         if (!pm->eligible
             || (pm->kind != IPROC_ASSIGN && pm->kind != IPROC_COMB))
            continue;

         bool hits_root = false;
         for (unsigned w = 0; w < pm->writes.count; w++) {
            if (eject_root[pm->writes.items[w]]) {
               hits_root = true;
               break;
            }
         }
         if (!hits_root)
            continue;

         bool has_src = false;
         for (unsigned r = 0; r < pm->reads.count; r++) {
            const uint32_t rsi = pm->reads.items[r];
            if (glitch_src[rsi] || is_d0_sig[rsi]) {
               has_src = true;
               break;
            }
            if (nd0 > 0) {
               const uint8_t *rmin = min_d + (size_t)rsi * nd0;
               for (uint32_t d = 0; d < nd0; d++) {
                  if (rmin[d] != 0xFF) {
                     has_src = true;
                     break;
                  }
               }
               if (has_src)
                  break;
            }
         }
         if (!has_src)
            continue;

         eject[i] = true;
         changed = true;
         for (unsigned r = 0; r < pm->reads.count; r++) {
            const uint32_t si = pm->reads.items[r];
            if (!eject_root[si])
               eject_root[si] = true;
         }
      }
   }

   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      if (!eject[i])
         continue;
      proc_meta_t *pm = &(ctx->procs[i]);
      pm->eligible = false;
      pm->eject_reason = IPROC_EJ_SVA_KERNEL;
      ACLEAR(pm->reads);
      ACLEAR(pm->writes);
      ACLEAR(pm->write_ranges);
      ACLEAR(pm->dly_writes);
      mark_ejected_proc_refs(ctx, pm->stmt);
   }

   // Drop any replay / staged-FF entry whose target/read signal was ejected
   if (ctx->replays.count > 0) {
      unsigned keep = 0;
      for (unsigned i = 0; i < ctx->replays.count; i++) {
         if (!ctx->sigs[ctx->replays.items[i].out_sig].ext_written)
            ctx->replays.items[keep++] = ctx->replays.items[i];
      }
      ATRIM(ctx->replays, keep);
   }
   if (ctx->ff_staged.count > 0) {
      unsigned keep = 0;
      for (unsigned i = 0; i < ctx->ff_staged.count; i++) {
         const island_ff_staged_t *f = &(ctx->ff_staged.items[i]);
         if (ctx->procs[f->ff_proc].eligible
             && !ctx->sigs[f->read_sig].ext_written)
            ctx->ff_staged.items[keep++] = *f;
      }
      ATRIM(ctx->ff_staged, keep);
   }

   free(eject);
   free(eject_root);
   free(disq_root);
   free(cond_root);
   free(path_root);
   free(glitch_src);
   free(was_ext_read);
   free(min_d);
   free(max_d);
   free(sig_to_d0);
   free(is_d0_sig);
}

static bool body_has_active_paths(vlog_node_t body, int path_mask)
{
   if (!(path_mask & 2))
      return false;
   if (vlog_flags(body) & VLOG_F_SDF_PATH)
      return true;
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;
      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) == V_PATH && !(vlog_subkind(p) & V_PATH_PULSE)
             && !vlog_path_inert(p))
            return true;
      }
   }
   return false;
}

static void check_all_procs(analyze_ctx_t *ctx)
{
   const int nstmts = vlog_stmts(ctx->body);
   const int path_mask = body_path_kernel(ctx->body);
   const bool body_paths = !ctx->flat && (path_mask & 2) != 0;
   const bool rtl_comb_paths = !ctx->flat && (path_mask & 1) != 0;
   ctx->cap_procs = MAX(8u, (uint32_t)nstmts + ctx->gen_procs.count);
   ctx->procs = xcalloc_array(ctx->cap_procs, sizeof(proc_meta_t));

   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(ctx->body, i);
      const vlog_kind_t k = vlog_kind(s);

      switch (k) {
      case V_INST_LIST:
      case V_GEN_BLOCK:
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_DEFPARAM:
         continue;
      case V_GATE_INST:
         // The template of an array of gate instances is not elaborated
         // (vlog_trans added one gate per element)
         if (vlog_gate_dimension(s) != NULL)
            continue;
         break;
      case V_SPECIFY:
         if (!specify_has_checks(ctx->body, s))
            continue;
         break;
      default:
         break;
      }

      uint32_t pidx = ctx->nprocs++;
      if (pidx >= ctx->cap_procs) {
         ctx->cap_procs *= 2;
         ctx->procs = xrealloc_array(ctx->procs, ctx->cap_procs,
                                     sizeof(proc_meta_t));
      }

      proc_meta_t *pm = &(ctx->procs[pidx]);
      memset(pm, 0, sizeof(*pm));
      pm->stmt = s;
      pm->orig_stmt = s;
      pm->from_gen = false;
      pm->clk_sig_idx = -1;
      pm->rst_sig_idx = -1;
      pm->island_idx = -1;

      switch (body_paths && k != V_SPECIFY ? V_SPECIFY : k) {
      case V_ASSIGN:
         check_assign_proc(ctx, pm, s);
         break;
      case V_ALWAYS:
         check_always_proc(ctx, pm, s);
         break;
      case V_INITIAL:
         if (ctx->init_stmts != NULL && hset_contains(ctx->init_stmts, s))
            check_init_proc(ctx, pm, s);
         else
            pm->eject_reason = IPROC_EJ_INITIAL;
         break;
      case V_FINAL:
         pm->eject_reason = IPROC_EJ_FINAL;
         break;
      case V_GATE_INST:
         if (ctx->flat && gate_flat_ok(ctx, s))
            check_gate_proc(ctx, pm, s);
         else if (ctx->flat && pull_gate_flat_ok(ctx, s)) {
            vlog_node_t decl = unwrap_decl(vlog_ref(vlog_target(s)));
            const int idx = find_sig_idx(ctx, decl);
            if (idx >= 0 && ctx->sigs[idx].tri_pull_stmt == s) {
               pm->is_tri_pull = true;
               check_gate_proc(ctx, pm, s);
            }
            else
               pm->eject_reason = IPROC_EJ_GATE_OR_UDP;
         }
         else
            pm->eject_reason = IPROC_EJ_GATE_OR_UDP;
         break;
      case V_UDP_TABLE:
         if (ctx->flat && vlog_udp_svsim_ok(ctx->body))
            check_udp_proc(ctx, pm);
         else
            pm->eject_reason = IPROC_EJ_GATE_OR_UDP;
         break;
      case V_SPECIFY:
         pm->eject_reason = IPROC_EJ_SVA_KERNEL;
         break;
      default:
         pm->eject_reason = IPROC_EJ_UNSUPPORTED_STMT;
         break;
      }

      if (rtl_comb_paths && pm->eligible
          && (pm->kind == IPROC_ASSIGN || pm->kind == IPROC_COMB)) {
         pm->eligible = false;
         pm->eject_reason = IPROC_EJ_SVA_KERNEL;
      }

      if (!pm->eligible) {
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
         ACLEAR(pm->dly_writes);
         if (k == V_ASSIGN || k == V_ALWAYS
             || (ctx->flat && k == V_GATE_INST
                 && (gate_flat_ok(ctx, s) || pm->is_tri_pull))
             || (ctx->flat && k == V_UDP_TABLE))
            mark_ejected_proc_refs(ctx, s);
      }
   }

   // Net declaration continuous assignments (wire x = expr;) in svsim.
   // Skip when this body has active non-zero specify/SDF paths and no D0
   // input ports: path comb ejection leaves downstream readers in the kernel,
   // so absorbing upstream V_NET_DECLs would only add svsim->kernel publishes.
   const bool active_paths = ctx->flat
      && body_has_active_paths(ctx->body, path_mask)
      && !body_all_inputs_d0(ctx->body);
   for (uint32_t i = 0; ctx->flat && i < ctx->nsigs; i++) {
      sig_meta_t *sm = &(ctx->sigs[i]);
      if (sm->is_gen_local || sm->is_input_port
          || vlog_kind(sm->decl) != V_NET_DECL || !vlog_has_value(sm->decl))
         continue;

      vlog_node_t d = sm->decl;
      uint32_t pidx = ctx->nprocs++;
      if (pidx >= ctx->cap_procs) {
         ctx->cap_procs *= 2;
         ctx->procs = xrealloc_array(ctx->procs, ctx->cap_procs,
                                     sizeof(proc_meta_t));
      }

      proc_meta_t *pm = &(ctx->procs[pidx]);
      memset(pm, 0, sizeof(*pm));
      pm->stmt = d;
      pm->orig_stmt = d;
      pm->from_gen = false;
      pm->clk_sig_idx = -1;
      pm->rst_sig_idx = -1;
      pm->island_idx = -1;

      if (body_paths || active_paths)
         pm->eject_reason = IPROC_EJ_SVA_KERNEL;
      else
         check_net_decl_proc(ctx, pm, d, i);

      if (rtl_comb_paths && pm->eligible) {
         pm->eligible = false;
         pm->eject_reason = IPROC_EJ_SVA_KERNEL;
      }

      if (!pm->eligible) {
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
         ACLEAR(pm->dly_writes);
         mark_ejected_proc_refs(ctx, d);
      }
   }

   for (unsigned i = 0; i < ctx->gen_procs.count; i++) {
      vlog_node_t s = ctx->gen_procs.items[i].stmt;
      vlog_node_t orig = ctx->gen_procs.items[i].orig_stmt;
      const vlog_kind_t k = vlog_kind(s);

      uint32_t pidx = ctx->nprocs++;
      if (pidx >= ctx->cap_procs) {
         ctx->cap_procs *= 2;
         ctx->procs = xrealloc_array(ctx->procs, ctx->cap_procs,
                                     sizeof(proc_meta_t));
      }

      proc_meta_t *pm = &(ctx->procs[pidx]);
      memset(pm, 0, sizeof(*pm));
      pm->stmt = s;
      pm->orig_stmt = orig;
      pm->from_gen = true;
      pm->clk_sig_idx = -1;
      pm->rst_sig_idx = -1;
      pm->island_idx = -1;

      if (body_paths)
         pm->eject_reason = IPROC_EJ_SVA_KERNEL;
      else if (k == V_ASSIGN)
         check_assign_proc(ctx, pm, s);
      else if (k == V_ALWAYS)
         check_always_proc(ctx, pm, s);
      else
         pm->eject_reason = IPROC_EJ_UNSUPPORTED_STMT;

      if (rtl_comb_paths && pm->eligible
          && (pm->kind == IPROC_ASSIGN || pm->kind == IPROC_COMB)) {
         pm->eligible = false;
         pm->eject_reason = IPROC_EJ_SVA_KERNEL;
      }

      if (!pm->eligible) {
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
         ACLEAR(pm->dly_writes);
         if (k == V_ASSIGN || k == V_ALWAYS)
            mark_ejected_proc_refs(ctx, s);
      }
   }

   if (ctx->flat && path_mask != 0)
      eject_path_comb_cones(ctx, path_mask);
}

static bool sv_procs_write_conflict(const proc_meta_t *a, const proc_meta_t *b,
                                    uint32_t si, bool flat)
{
   if ((a->kind == IPROC_FF) != (b->kind == IPROC_FF)) {
      // Allow disjoint comb + FF writes on the same signal when the comb
      // side is constant (e.g. tied-off generate elements alongside FFs).
      const proc_meta_t *comb = (a->kind == IPROC_FF) ? b : a;
      if (comb->reads.count > 0)
         return true;
   }
   else if (a->kind == IPROC_FF && !flat) {
      // An island evaluates one clock domain at a time; --sv-engine=fast
      // samples each flip-flop process on its own edge and commits the
      // nets it writes from the next values, whose other bits equal the
      // state outside the sample-commit window of their writers
      if (a->clk_sig_idx != b->clk_sig_idx || a->clk_bit != b->clk_bit
          || a->clk_posedge != b->clk_posedge
          || a->rst_sig_idx != b->rst_sig_idx
          || (a->rst_sig_idx >= 0
              && (a->rst_bit != b->rst_bit || a->rst_posedge != b->rst_posedge)))
         return true;
   }

   bool a_has = false, b_has = false;
   for (uint32_t i = 0; i < a->write_ranges.count; i++) {
      const sv_write_range_t ra = a->write_ranges.items[i];
      if (ra.sig_idx != si)
         continue;
      a_has = true;
      for (uint32_t j = 0; j < b->write_ranges.count; j++) {
         const sv_write_range_t rb = b->write_ranges.items[j];
         if (rb.sig_idx != si)
            continue;
         b_has = true;
         if (ra.bit_lo <= rb.bit_hi && rb.bit_lo <= ra.bit_hi)
            return true;
      }
   }
   return !a_has || !b_has;
}

static bool sv_output_port_fully_written(const analyze_ctx_t *ctx, uint32_t si)
{
   const sig_meta_t *sm = &(ctx->sigs[si]);
   const uint64_t total_bits = (uint64_t)sm->width * sm->nelems;
   if (total_bits == 0)
      return false;

   A(sv_write_range_t) ranges = AINIT;
   for (uint32_t k = 0; k < ctx->nprocs; k++) {
      const proc_meta_t *q = &(ctx->procs[k]);
      if (!q->eligible)
         continue;
      for (uint32_t r = 0; r < q->write_ranges.count; r++) {
         if (q->write_ranges.items[r].sig_idx == si)
            APUSH(ranges, q->write_ranges.items[r]);
      }
   }

   if (ranges.count == 0) {
      ACLEAR(ranges);
      return false;
   }

   for (uint32_t i = 1; i < ranges.count; i++) {
      sv_write_range_t key = ranges.items[i];
      uint32_t j = i;
      while (j > 0 && ranges.items[j - 1].bit_lo > key.bit_lo) {
         ranges.items[j] = ranges.items[j - 1];
         j--;
      }
      ranges.items[j] = key;
   }

   uint64_t covered = 0;
   for (uint32_t i = 0; i < ranges.count; i++) {
      if (ranges.items[i].bit_lo > covered)
         break;
      if (ranges.items[i].bit_hi + 1u > covered)
         covered = ranges.items[i].bit_hi + 1u;
      if (covered >= total_bits)
         break;
   }

   ACLEAR(ranges);
   return covered >= total_bits;
}

typedef struct {
   const analyze_ctx_t *ctx;
   const proc_meta_t   *proc;
   bool                 conflict;
} dly_scan_t;

static bool lvalue_has_dly_sig(const dly_scan_t *ds, vlog_node_t t)
{
   switch (vlog_kind(t)) {
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return lvalue_has_dly_sig(ds, vlog_value(t));
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(t); i++) {
         if (lvalue_has_dly_sig(ds, vlog_param(t, i)))
            return true;
      }
      return false;
   case V_REF:
      if (vlog_has_ref(t)) {
         const int idx = find_sig_idx(ds->ctx, vlog_ref(t));
         for (unsigned i = 0; i < ds->proc->dly_writes.count; i++) {
            if (ds->proc->dly_writes.items[i] == (uint32_t)idx)
               return true;
         }
      }
      return false;
   default:
      return false;
   }
}

static void dly_scan_cb(vlog_node_t v, void *arg)
{
   dly_scan_t *ds = arg;
   switch (vlog_kind(v)) {
   case V_NBASSIGN:
      if (vlog_has_delay(v))
         return;
      // Fall-through
   case V_BASSIGN:
   case V_OP_ASSIGN:
   case V_PREFIX:
   case V_POSTFIX:
   case V_ASSIGN:
      if (vlog_has_target(v) && lvalue_has_dly_sig(ds, vlog_target(v)))
         ds->conflict = true;
      break;
   default:
      break;
   }
}

static bool init_loop_vars_clean(const analyze_ctx_t *ctx, uint32_t self_idx,
                                 vlog_node_t stmt)
{
   switch (vlog_kind(stmt)) {
   case V_SEQ_BLOCK:
      for (int i = 0; i < vlog_stmts(stmt); i++) {
         if (!init_loop_vars_clean(ctx, self_idx, vlog_stmt(stmt, i)))
            return false;
      }
      return true;
   case V_IF:
      for (unsigned i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         if (vlog_has_value(c)) {
            bool ct = false;
            if (!vlog_eval_const_truth(vlog_value(c), &ct))
               return false;
            if (!ct)
               continue;
         }
         for (unsigned j = 0; j < vlog_stmts(c); j++) {
            if (!init_loop_vars_clean(ctx, self_idx, vlog_stmt(c, j)))
               return false;
         }
         return true;
      }
      return true;
   case V_FOR_LOOP:
      {
         vlog_node_t lvar = NULL;
         if (!init_for_loop_bounds(stmt, &lvar, NULL))
            return false;
         if (vlog_kind(lvar) == V_VAR_DECL) {
            svsim_plan_t *plan = svsim_plan_current();
            if (plan == NULL
                || !svsim_plan_body_hidden(plan, ctx->body, lvar))
               return false;
            const int idx = find_sig_idx(ctx, lvar);
            if (idx >= 0) {
               if (ctx->sigs[idx].ext_read
                   || ctx->sigs[idx].ext_written
                   || ctx->sigs[idx].driver_count > 0
                   || ctx->sigs[idx].init_write_count > 0)
                  return false;
               for (uint32_t k = 0; k < ctx->nprocs; k++) {
                  if (k == self_idx)
                     continue;
                  const proc_meta_t *q = &(ctx->procs[k]);
                  for (unsigned r = 0; r < q->reads.count; r++) {
                     if (q->reads.items[r] == (uint32_t)idx)
                        return false;
                  }
                  for (unsigned w = 0; w < q->writes.count; w++) {
                     if (q->writes.items[w] == (uint32_t)idx)
                        return false;
                  }
               }
            }
         }
         for (int i = 0; i < vlog_stmts(stmt); i++) {
            if (!init_loop_vars_clean(ctx, self_idx, vlog_stmt(stmt, i)))
               return false;
         }
         return true;
      }
   default:
      return true;
   }
}

static void check_init_procs(analyze_ctx_t *ctx)
{
   // A variable an initial block sets (island_proc_t init) is written by
   // nothing else that could write it at time zero: only non-blocking
   // assignments with a delay of flip-flop processes (or clocked NBA writes
   // to unpacked memories, since svsim_eval_reset_inner runs init cones
   // before any clock edge) may write it too.
   // Otherwise the block runs in the kernel and writes from outside.
   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      proc_meta_t *p = &(ctx->procs[i]);
      if (!p->eligible || !p->init)
         continue;

      bool conflict = !init_loop_vars_clean(ctx, i, vlog_stmt(p->stmt, 0));
      for (unsigned j = 0; j < p->writes.count && !conflict; j++) {
         const uint32_t si = p->writes.items[j];
         const bool is_mem = ctx->sigs[si].nelems > 1;
         conflict = ctx->sigs[si].ext_written;
         for (uint32_t k = 0; k < ctx->nprocs && !conflict; k++) {
            const proc_meta_t *q = &(ctx->procs[k]);
            if (k == i || !q->eligible)
               continue;
            bool writes = false;
            for (unsigned w = 0; w < q->writes.count && !writes; w++)
               writes = q->writes.items[w] == si;
            if (!writes)
               continue;
            bool dly = false;
            for (unsigned w = 0; w < q->dly_writes.count && !dly; w++)
               dly = q->dly_writes.items[w] == si;
            conflict = q->kind != IPROC_FF || (!dly && !is_mem);
         }
      }

      if (conflict) {
         p->eligible = false;
         p->init = false;
         p->eject_reason = IPROC_EJ_INITIAL;
         ACLEAR(p->reads);
         ACLEAR(p->writes);
         ACLEAR(p->write_ranges);
         ACLEAR(p->dly_writes);
         collect_stmt_writes_ext(ctx, p->stmt);
      }
   }
}

static void check_delayed_nbas(analyze_ctx_t *ctx)
{
   // The signals that non-blocking assignments with an intra-assignment
   // delay write (island_proc_t dly_writes) have no next values: any other
   // write of them, also an assignment of the same process without a
   // delay, keeps the process in the kernel
   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      proc_meta_t *p = &(ctx->procs[i]);
      if (!p->eligible || p->dly_writes.count == 0)
         continue;

      bool conflict = p->kind != IPROC_FF;
      for (unsigned j = 0; j < p->dly_writes.count && !conflict; j++) {
         const uint32_t si = p->dly_writes.items[j];
         conflict = ctx->sigs[si].ext_written;
         for (uint32_t k = 0; k < ctx->nprocs && !conflict; k++) {
            const proc_meta_t *q = &(ctx->procs[k]);
            if (k == i || !q->eligible || q->init)
               continue;   // An initial block writes at time zero only
            for (unsigned w = 0; w < q->writes.count && !conflict; w++)
               conflict = q->writes.items[w] == si;
         }
      }

      if (!conflict) {
         dly_scan_t ds = { .ctx = ctx, .proc = p };
         vlog_visit(p->stmt, dly_scan_cb, &ds);
         conflict = ds.conflict;
      }

      if (conflict) {
         p->eligible = false;
         p->eject_reason = IPROC_EJ_DELAY;
         ACLEAR(p->reads);
         ACLEAR(p->writes);
         ACLEAR(p->write_ranges);
         ACLEAR(p->dly_writes);
         mark_ejected_proc_refs(ctx, p->stmt);
      }
   }
}

static void check_tri_pull_procs(analyze_ctx_t *ctx)
{
   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      proc_meta_t *pm = &(ctx->procs[i]);
      if (!pm->is_tri_pull || !pm->eligible)
         continue;

      assert(pm->writes.count == 1);
      const uint32_t si = pm->writes.items[0];
      sig_meta_t *sm = &(ctx->sigs[si]);

      if (sm->ext_written || sm->is_input_port || sm->is_output_port
          || sm->is_inout || sm->driver_count > 1) {
         pm->eligible = false;
         pm->eject_reason = IPROC_EJ_GATE_OR_UDP;
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
         sm->ext_written = true;
         continue;
      }

      if (sm->driver_count == 0) {
         // Floating tri0/tri1 net: keep the pull gate as a constant driver
         sm->driver_count = 1;
         continue;
      }

      // Single other driver: absorb the pull gate into it only if it is an
      // eligible delay-free strong whole-net continuous assignment
      proc_meta_t *pa = NULL;
      for (uint32_t j = 0; j < ctx->nprocs; j++) {
         if (j == i || !ctx->procs[j].eligible)
            continue;
         for (uint32_t w = 0; w < ctx->procs[j].writes.count; w++) {
            if (ctx->procs[j].writes.items[w] == si) {
               pa = &(ctx->procs[j]);
               break;
            }
         }
         if (pa != NULL)
            break;
      }

      const bool absorb = pa != NULL && pa->kind == IPROC_ASSIGN
         && vlog_kind(pa->stmt) == V_ASSIGN && !pa->delayed
         && vlog_params(pa->stmt) == 0 && pa->writes.count == 1
         && vlog_kind(vlog_target(pa->stmt)) == V_REF
         && vlog_has_ref(vlog_target(pa->stmt))
         && find_sig_idx(ctx, vlog_ref(vlog_target(pa->stmt))) == (int)si;

      if (absorb) {
         pa->elided_pull = pm->stmt;
         pm->eligible = false;
         pm->elided_pull_proc = true;
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
      }
      else {
         pm->eligible = false;
         pm->eject_reason = IPROC_EJ_GATE_OR_UDP;
         ACLEAR(pm->reads);
         ACLEAR(pm->writes);
         ACLEAR(pm->write_ranges);
         sm->ext_written = true;
      }
   }
}

static void resolve_multi_drivers(analyze_ctx_t *ctx)
{
   hset_t *ejected_origs = hset_new(16);
   bool changed = true;
   while (changed) {
      changed = false;

      // Record any generate template stmt that already has an ineligible iter
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         if (ctx->procs[i].from_gen && !ctx->procs[i].eligible)
            hset_insert(ejected_origs, ctx->procs[i].orig_stmt);
      }

      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         proc_meta_t *p = &(ctx->procs[i]);
         if (!p->eligible)
            continue;

         bool conflict = false;
         if (p->from_gen && hset_contains(ejected_origs, p->orig_stmt))
            conflict = true;

         // Generate-local signals must remain purely island-internal
         // (--sv-engine=fast binds their kernel signals, so they may be
         // boundary signals like any other)
         const bool gl_internal = !ctx->flat;
         for (uint32_t j = 0; j < p->reads.count && !conflict
                 && gl_internal; j++) {
            const sig_meta_t *sm = &(ctx->sigs[p->reads.items[j]]);
            if (sm->is_gen_local
                && (sm->ext_read || sm->ext_written || sm->is_external))
               conflict = true;
         }
         if (!conflict && gl_internal && p->clk_sig_idx >= 0
             && ctx->sigs[p->clk_sig_idx].is_gen_local)
            conflict = true;
         if (!conflict && gl_internal && p->rst_sig_idx >= 0
             && ctx->sigs[p->rst_sig_idx].is_gen_local)
            conflict = true;

         for (uint32_t j = 0; j < p->writes.count && !conflict; j++) {
            const uint32_t si = p->writes.items[j];
            sig_meta_t *sm = &(ctx->sigs[si]);
            if (sm->is_gen_local && gl_internal
                && (sm->ext_read || sm->ext_written || sm->is_external)) {
               conflict = true;
               break;
            }
            if (sm->ext_written) {
               conflict = true;
               break;
            }
            // A kernel always @(...) block waits on it.  With
            // --sv-engine=fast publishing the net is enough for a
            // continuous assignment or a combinational process that
            // writes the net at most once on every path (an event in
            // every time step in which it changes); a combinational
            // process that may store it more than once in one
            // activation must stay in the kernel so the block sees
            // each change (9.4.2)
            if (sm->level_watched
                && ((p->kind == IPROC_COMB
                     && (!ctx->flat
                         || comb_write_path_count(ctx, p->stmt, si) > 1))
                    || (p->kind == IPROC_ASSIGN && !ctx->flat))) {
               conflict = true;
               break;
            }
            if (sm->is_output_port && !sv_output_port_fully_written(ctx, si)) {
               sm->ext_written = true;
               conflict = true;
               break;
            }
            if (sm->driver_count > 1) {
               for (uint32_t k = 0; k < ctx->nprocs; k++) {
                  if (k == i || !ctx->procs[k].eligible)
                     continue;
                  const proc_meta_t *q = &(ctx->procs[k]);
                  bool q_writes = false;
                  for (uint32_t w = 0; w < q->writes.count; w++) {
                     if (q->writes.items[w] == si) {
                        q_writes = true;
                        break;
                     }
                  }
                  if (q_writes
                      && sv_procs_write_conflict(p, q, si, ctx->flat)) {
                     sm->ext_written = true;
                     mark_sig_external(sm, ISIG_EJ_MULTI_DRIVER);
                     conflict = true;
                     break;
                  }
               }
            }
         }

         if (conflict) {
            p->eligible = false;
            p->eject_reason = IPROC_EJ_MULTI_DRIVER_TARGET;
            if (p->elided_pull != NULL) {
               for (uint32_t k = 0; k < ctx->nprocs; k++) {
                  if (ctx->procs[k].stmt == p->elided_pull) {
                     ctx->procs[k].elided_pull_proc = false;
                     ctx->procs[k].eject_reason = IPROC_EJ_GATE_OR_UDP;
                     break;
                  }
               }
               p->elided_pull = NULL;
            }
            if (p->from_gen)
               hset_insert(ejected_origs, p->orig_stmt);
            ACLEAR(p->reads);
            ACLEAR(p->writes);
            ACLEAR(p->write_ranges);
            ACLEAR(p->dly_writes);
            mark_ejected_proc_refs(ctx, p->stmt);
            changed = true;
         }
      }
   }
   hset_free(ejected_origs);

   for (uint32_t i = 0; i < ctx->nsigs; i++) {
      if (ctx->sigs[i].driver_count > 1 && ctx->sigs[i].ext_written)
         mark_sig_external(&ctx->sigs[i], ISIG_EJ_MULTI_DRIVER);
   }
}

static uint32_t uf_find(uint32_t *parent, uint32_t x)
{
   while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
   }
   return x;
}

static void uf_union(uint32_t *parent, uint32_t a, uint32_t b)
{
   uint32_t ra = uf_find(parent, a);
   uint32_t rb = uf_find(parent, b);
   if (ra != rb)
      parent[rb] = ra;
}

static uint32_t partition_islands(analyze_ctx_t *ctx)
{
   uint32_t n_elig = 0;
   uint32_t total_nodes = 0;
   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      if (ctx->procs[i].eligible) {
         n_elig++;
         total_nodes += ctx->procs[i].node_count;
      }
   }

   if (n_elig == 0)
      return 0;

   // Fast path in module mode: all eligible processes fit in a single
   // island.  The flat analysis for --sv-engine=fast never splits: its
   // unit is the process, not the island.
   if (total_nodes <= NVC_ISLAND_MAX_NODES || ctx->flat) {
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         if (ctx->procs[i].eligible)
            ctx->procs[i].island_idx = 0;
      }
      return 1;
   }

   // Split large modules by connected components over internal signals,
   // packing components into islands up to NVC_ISLAND_MAX_NODES.
   // When a single component exceeds NVC_ISLAND_MAX_NODES, split it only
   // along atomic-group boundaries (atom[]): generate-template siblings,
   // co-writers of a multi-driver signal, and all users of a gen-local
   // signal must stay in the same island so slicing never ejects them.
   uint32_t *parent = xmalloc_array(ctx->nprocs, sizeof(uint32_t));
   uint32_t *atom = xmalloc_array(ctx->nprocs, sizeof(uint32_t));
   int *sig_owner = xmalloc_array(MAX(1u, ctx->nsigs), sizeof(int));
   int *sig_w_owner = xmalloc_array(MAX(1u, ctx->nsigs), sizeof(int));
   int *sig_gl_owner = xmalloc_array(MAX(1u, ctx->nsigs), sizeof(int));
   hash_t *orig_owner = hash_new(32);
   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      parent[i] = i;
      atom[i] = i;
   }
   for (uint32_t i = 0; i < ctx->nsigs; i++) {
      sig_owner[i] = -1;
      sig_w_owner[i] = -1;
      sig_gl_owner[i] = -1;
   }

   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      const proc_meta_t *pm = &(ctx->procs[i]);
      if (!pm->eligible)
         continue;

      if (pm->from_gen) {
         uintptr_t prev = (uintptr_t)hash_get(orig_owner, pm->orig_stmt);
         if (prev == 0)
            hash_put(orig_owner, pm->orig_stmt, (void *)(uintptr_t)(i + 1));
         else {
            uf_union(parent, (uint32_t)(prev - 1), i);
            uf_union(atom, (uint32_t)(prev - 1), i);
         }
      }

      for (uint32_t j = 0; j < pm->writes.count; j++) {
         uint32_t si = pm->writes.items[j];
         if (ctx->sigs[si].driver_count > 1 || ctx->sigs[si].is_gen_local
             || (!ctx->sigs[si].is_external && !ctx->sigs[si].is_input_port
                 && !ctx->sigs[si].is_output_port)) {
            if (sig_owner[si] < 0)
               sig_owner[si] = (int)i;
            else
               uf_union(parent, (uint32_t)sig_owner[si], i);
         }
         if (ctx->sigs[si].driver_count > 1) {
            if (sig_w_owner[si] < 0)
               sig_w_owner[si] = (int)i;
            else
               uf_union(atom, (uint32_t)sig_w_owner[si], i);
         }
         if (ctx->sigs[si].is_gen_local) {
            if (sig_gl_owner[si] < 0)
               sig_gl_owner[si] = (int)i;
            else
               uf_union(atom, (uint32_t)sig_gl_owner[si], i);
         }
      }
      for (uint32_t j = 0; j < pm->reads.count; j++) {
         uint32_t si = pm->reads.items[j];
         if (ctx->sigs[si].is_gen_local
             || (!ctx->sigs[si].is_external && !ctx->sigs[si].is_input_port
                 && !ctx->sigs[si].is_output_port)) {
            if (sig_owner[si] < 0)
               sig_owner[si] = (int)i;
            else
               uf_union(parent, (uint32_t)sig_owner[si], i);
         }
         if (ctx->sigs[si].is_gen_local) {
            if (sig_gl_owner[si] < 0)
               sig_gl_owner[si] = (int)i;
            else
               uf_union(atom, (uint32_t)sig_gl_owner[si], i);
         }
      }
   }
   hash_free(orig_owner);
   free(sig_gl_owner);
   free(sig_w_owner);

   // Assign deterministic island ids respecting NVC_ISLAND_MAX_NODES
   int *comp_island = xmalloc_array(ctx->nprocs, sizeof(int));
   int *atom_island = xmalloc_array(ctx->nprocs, sizeof(int));
   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      comp_island[i] = -1;
      atom_island[i] = -1;
   }

   uint32_t cur_island = 0;
   uint32_t cur_nodes = 0;

   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      proc_meta_t *pm = &(ctx->procs[i]);
      if (!pm->eligible || pm->island_idx >= 0)
         continue;

      uint32_t root = uf_find(parent, i);
      if (comp_island[root] >= 0) {
         // Oversized component: pack whole atomic groups so slicing never
         // splits a generate template, multi-driver net, or gen-local signal
         uint32_t aroot = uf_find(atom, i);
         if (atom_island[aroot] < 0) {
            uint32_t atom_nodes = 0;
            for (uint32_t k = i; k < ctx->nprocs; k++) {
               if (ctx->procs[k].eligible && uf_find(atom, k) == aroot)
                  atom_nodes += ctx->procs[k].node_count;
            }
            if (cur_nodes > 0 && cur_nodes + atom_nodes > NVC_ISLAND_MAX_NODES) {
               cur_island++;
               cur_nodes = 0;
            }
            atom_island[aroot] = (int)cur_island;
            for (uint32_t k = i; k < ctx->nprocs; k++) {
               if (ctx->procs[k].eligible && uf_find(atom, k) == aroot)
                  ctx->procs[k].island_idx = (int)cur_island;
            }
            cur_nodes += atom_nodes;
         }
         else
            pm->island_idx = atom_island[aroot];
      }
      else {
         // Measure component total
         uint32_t comp_nodes = 0;
         for (uint32_t k = i; k < ctx->nprocs; k++) {
            if (ctx->procs[k].eligible && uf_find(parent, k) == root)
               comp_nodes += ctx->procs[k].node_count;
         }

         if (comp_nodes <= NVC_ISLAND_MAX_NODES) {
            if (cur_nodes > 0 && cur_nodes + comp_nodes > NVC_ISLAND_MAX_NODES) {
               cur_island++;
               cur_nodes = 0;
            }
            comp_island[root] = (int)cur_island;
            for (uint32_t k = i; k < ctx->nprocs; k++) {
               if (ctx->procs[k].eligible && uf_find(parent, k) == root)
                  ctx->procs[k].island_idx = (int)cur_island;
            }
            cur_nodes += comp_nodes;
         }
         else {
            if (cur_nodes > 0) {
               cur_island++;
               cur_nodes = 0;
            }
            comp_island[root] = (int)cur_island;
            uint32_t aroot = uf_find(atom, i);
            uint32_t atom_nodes = 0;
            for (uint32_t k = i; k < ctx->nprocs; k++) {
               if (ctx->procs[k].eligible && uf_find(atom, k) == aroot)
                  atom_nodes += ctx->procs[k].node_count;
            }
            atom_island[aroot] = (int)cur_island;
            for (uint32_t k = i; k < ctx->nprocs; k++) {
               if (ctx->procs[k].eligible && uf_find(atom, k) == aroot)
                  ctx->procs[k].island_idx = (int)cur_island;
            }
            cur_nodes = atom_nodes;
         }
      }
   }

   const uint32_t nislands = cur_island + 1;

   // Any signal used across >1 island must be marked externally shared.
   // If a multi-driver signal had its writers split across >1 island (due to
   // budget slicing), eject its writers safely.
   if (nislands > 1) {
      int *sig_island = xmalloc_array(MAX(1u, ctx->nsigs), sizeof(int));
      int *sig_w_island = xmalloc_array(MAX(1u, ctx->nsigs), sizeof(int));
      for (uint32_t i = 0; i < ctx->nsigs; i++) {
         sig_island[i] = -1;
         sig_w_island[i] = -1;
      }

      bool split_multi = false;
      hash_t *orig_island = hash_new(32);
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         proc_meta_t *pm = &(ctx->procs[i]);
         if (!pm->eligible)
            continue;
         if (pm->from_gen) {
            uintptr_t prev = (uintptr_t)hash_get(orig_island, pm->orig_stmt);
            if (prev == 0)
               hash_put(orig_island, pm->orig_stmt,
                        (void *)(uintptr_t)(pm->island_idx + 1));
            else if ((int)(prev - 1) != pm->island_idx) {
               pm->eligible = false;
               pm->eject_reason = IPROC_EJ_TOO_LARGE;
               ACLEAR(pm->reads);
               ACLEAR(pm->writes);
               ACLEAR(pm->write_ranges);
               ACLEAR(pm->dly_writes);
               mark_ejected_proc_refs(ctx, pm->stmt);
               split_multi = true;
               continue;
            }
         }
         for (uint32_t j = 0; j < pm->writes.count; j++) {
            uint32_t si = pm->writes.items[j];
            if (sig_w_island[si] < 0)
               sig_w_island[si] = pm->island_idx;
            else if (sig_w_island[si] != pm->island_idx) {
               ctx->sigs[si].ext_written = true;
               mark_sig_external(&ctx->sigs[si], ISIG_EJ_MULTI_DRIVER);
               split_multi = true;
            }
         }
      }
      hash_free(orig_island);
      free(sig_w_island);
      if (split_multi)
         resolve_multi_drivers(ctx);

      bool split_gen_local = false;
      for (uint32_t i = 0; i < ctx->nprocs; i++) {
         const proc_meta_t *pm = &(ctx->procs[i]);
         if (!pm->eligible)
            continue;
         for (uint32_t j = 0; j < pm->reads.count; j++) {
            uint32_t si = pm->reads.items[j];
            if (sig_island[si] < 0)
               sig_island[si] = pm->island_idx;
            else if (sig_island[si] != pm->island_idx) {
               ctx->sigs[si].ext_read = true;
               if (ctx->sigs[si].is_gen_local)
                  split_gen_local = true;
            }
         }
         for (uint32_t j = 0; j < pm->writes.count; j++) {
            uint32_t si = pm->writes.items[j];
            if (sig_island[si] < 0)
               sig_island[si] = pm->island_idx;
            else if (sig_island[si] != pm->island_idx) {
               ctx->sigs[si].ext_written = true;
               if (ctx->sigs[si].is_gen_local)
                  split_gen_local = true;
            }
         }
         if (pm->clk_sig_idx >= 0) {
            uint32_t si = (uint32_t)pm->clk_sig_idx;
            if (sig_island[si] < 0)
               sig_island[si] = pm->island_idx;
            else if (sig_island[si] != pm->island_idx)
               ctx->sigs[si].ext_read = true;
         }
         if (pm->rst_sig_idx >= 0) {
            uint32_t si = (uint32_t)pm->rst_sig_idx;
            if (sig_island[si] < 0)
               sig_island[si] = pm->island_idx;
            else if (sig_island[si] != pm->island_idx)
               ctx->sigs[si].ext_read = true;
         }
      }
      if (split_gen_local)
         resolve_multi_drivers(ctx);
      free(sig_island);
   }

   free(atom_island);
   free(comp_island);
   free(sig_owner);
   free(atom);
   free(parent);
   return nislands;
}

static bool sv_expr_reads_overlap_sig(const analyze_ctx_t *ctx, vlog_node_t v,
                                      uint32_t gsig, const proc_meta_t *pm)
{
   if (v == NULL)
      return false;

   const vlog_kind_t k = vlog_kind(v);
   if (k == V_REF || k == V_BIT_SELECT || k == V_PART_SELECT
       || k == V_MEMBER_REF) {
      uint32_t rsig = 0;
      uint64_t rlo = 0, rhi = 0;
      if (sv_expr_exact_bit_range(ctx, v, &rsig, &rlo, &rhi, NULL)) {
         if (rsig == gsig) {
            for (uint32_t i = 0; i < pm->write_ranges.count; i++) {
               const sv_write_range_t wr = pm->write_ranges.items[i];
               if (wr.sig_idx == gsig && rlo <= wr.bit_hi && wr.bit_lo <= rhi)
                  return true;
            }
         }
         // Still check any dynamic index expressions inside selects
         vlog_node_t cur = v;
         while (cur != NULL && vlog_kind(cur) != V_REF) {
            const vlog_kind_t ck = vlog_kind(cur);
            if (ck == V_BIT_SELECT) {
               for (unsigned i = 0; i < vlog_params(cur); i++) {
                  if (sv_expr_reads_overlap_sig(ctx, vlog_param(cur, i),
                                                gsig, pm))
                     return true;
               }
            }
            else if (ck == V_PART_SELECT) {
               if (sv_expr_reads_overlap_sig(ctx, vlog_left(cur), gsig, pm)
                   || (vlog_has_right(cur)
                       && sv_expr_reads_overlap_sig(ctx, vlog_right(cur),
                                                    gsig, pm)))
                  return true;
            }
            cur = vlog_value(cur);
         }
         return false;
      }
   }

   switch (k) {
   case V_NUMBER:
   case V_STRING:
   case V_REAL:
      return false;
   case V_UNARY:
   case V_CAST:
   case V_MIN_TYP_MAX:
      return sv_expr_reads_overlap_sig(ctx, vlog_kind(v) == V_MIN_TYP_MAX
                                       ? vlog_mtm_select(v) : vlog_value(v),
                                       gsig, pm);
   case V_BINARY:
   case V_INSIDE_RANGE:
      return sv_expr_reads_overlap_sig(ctx, vlog_left(v), gsig, pm)
          || sv_expr_reads_overlap_sig(ctx, vlog_right(v), gsig, pm);
   case V_COND_EXPR:
      return sv_expr_reads_overlap_sig(ctx, vlog_value(v), gsig, pm)
          || sv_expr_reads_overlap_sig(ctx, vlog_left(v), gsig, pm)
          || sv_expr_reads_overlap_sig(ctx, vlog_right(v), gsig, pm);
   case V_CONCAT:
      if (vlog_has_value(v)
          && sv_expr_reads_overlap_sig(ctx, vlog_value(v), gsig, pm))
         return true;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (sv_expr_reads_overlap_sig(ctx, vlog_param(v, i), gsig, pm))
            return true;
      }
      return false;
   case V_INSIDE:
      if (sv_expr_reads_overlap_sig(ctx, vlog_value(v), gsig, pm))
         return true;
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (sv_expr_reads_overlap_sig(ctx, vlog_param(v, i), gsig, pm))
            return true;
      }
      return false;
   case V_PATTERN_EXPR:
   case V_SYS_FCALL:
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (sv_expr_reads_overlap_sig(ctx, vlog_param(v, i), gsig, pm))
            return true;
      }
      return false;
   case V_PATTERN_ITEM:
      return vlog_has_right(v)
          && sv_expr_reads_overlap_sig(ctx, vlog_right(v), gsig, pm);
   default:
      return true;   // Conservative for complex expressions (e.g. user fcall)
   }
}

static bool sv_assign_lvalue_idx_overlaps(const analyze_ctx_t *ctx,
                                          vlog_node_t lhs, uint32_t gsig,
                                          const proc_meta_t *pm)
{
   if (lhs == NULL)
      return false;
   switch (vlog_kind(lhs)) {
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         if (sv_assign_lvalue_idx_overlaps(ctx, vlog_param(lhs, i), gsig, pm))
            return true;
      }
      return false;
   case V_BIT_SELECT:
      for (unsigned i = 0; i < vlog_params(lhs); i++) {
         if (sv_expr_reads_overlap_sig(ctx, vlog_param(lhs, i), gsig, pm))
            return true;
      }
      return sv_assign_lvalue_idx_overlaps(ctx, vlog_value(lhs), gsig, pm);
   case V_PART_SELECT:
      if (sv_expr_reads_overlap_sig(ctx, vlog_left(lhs), gsig, pm)
          || (vlog_has_right(lhs)
              && sv_expr_reads_overlap_sig(ctx, vlog_right(lhs), gsig, pm)))
         return true;
      return sv_assign_lvalue_idx_overlaps(ctx, vlog_value(lhs), gsig, pm);
   case V_MEMBER_REF:
      return sv_assign_lvalue_idx_overlaps(ctx, vlog_value(lhs), gsig, pm);
   default:
      return false;
   }
}

////////////////////////////////////////////////////////////////////////////
// Bit-level dependencies of continuous assignments on a cycle
//
// For each bit of the value of an expression (bit 0 is the least
// significant) the bits of signals it may depend on, as keys sig << 32 |
// bit, where bit 0 is the least significant bit of the signal (vector
// signals only).  An over-approximation: an operation whose result bits
// depend on many operand bits makes them depend on all bits of all
// signals the operands read.

#define BITDEP_MAX_WIDTH 256

typedef A(uint64_t) bitdep_t;

typedef struct {
   const analyze_ctx_t *ctx;
   bool                 ok;
} bitdep_ctx_t;

static void bitdep_add(bitdep_t *d, uint64_t key)
{
   for (unsigned i = 0; i < d->count; i++) {
      if (d->items[i] == key)
         return;
   }
   APUSH(*d, key);
}

static void bitdep_merge(bitdep_t *d, const bitdep_t *from)
{
   for (unsigned i = 0; i < from->count; i++)
      bitdep_add(d, from->items[i]);
}

static void bitdep_free(bitdep_t *deps, unsigned width)
{
   for (unsigned i = 0; i < width; i++)
      ACLEAR(deps[i]);
   free(deps);
}

static void bitdep_all_cb(vlog_node_t v, void *arg)
{
   // Every bit of every vector signal V names
   void **args = arg;
   bitdep_ctx_t *bc = args[0];
   bitdep_t *d = args[1];
   if (vlog_kind(v) == V_HIER_REF) {
      bc->ok = false;
      return;
   }
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;
   const int idx = find_sig_idx(bc->ctx, vlog_ref(v));
   if (idx < 0)
      return;
   const sig_meta_t *s = &(bc->ctx->sigs[idx]);
   if (s->nelems != 1 || s->width > BITDEP_MAX_WIDTH) {
      bc->ok = false;
      return;
   }
   for (uint32_t b = 0; b < s->width; b++)
      bitdep_add(d, ((uint64_t)idx << 32) | b);
}

static void bitdep_all(bitdep_ctx_t *bc, vlog_node_t v, bitdep_t *d)
{
   void *args[] = { bc, d };
   vlog_visit(v, bitdep_all_cb, args);
}

static bitdep_t *bitdep_expr(bitdep_ctx_t *bc, vlog_node_t v, unsigned width);

static void bitdep_fill_all(bitdep_ctx_t *bc, vlog_node_t v, bitdep_t *deps,
                            unsigned width)
{
   bitdep_t all = AINIT;
   bitdep_all(bc, v, &all);
   for (unsigned i = 0; i < width; i++)
      bitdep_merge(&(deps[i]), &all);
   ACLEAR(all);
}

static bitdep_t *bitdep_expr(bitdep_ctx_t *bc, vlog_node_t v, unsigned width)
{
   bitdep_t *deps = xcalloc_array(MAX(width, 1), sizeof(bitdep_t));
   if (!bc->ok)
      return deps;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return deps;

   case V_REF:
   case V_BIT_SELECT:
   case V_PART_SELECT:
      {
         if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
            vlog_node_t d = vlog_ref(v);
            switch (vlog_kind(d)) {
            case V_PARAM_DECL:
            case V_LOCALPARAM:
               return deps;
            case V_VAR_DECL:
               if (vlog_lower_is_const_var(d))
                  return deps;
               break;
            default:
               break;
            }
         }

         uint32_t sig;
         uint64_t lo, hi;
         bool exact = false;
         if (!sv_expr_bit_range(bc->ctx, v, &sig, &lo, &hi, NULL, &exact)
             || !exact) {
            bitdep_fill_all(bc, v, deps, width);
            return deps;
         }

         const sig_meta_t *s = &(bc->ctx->sigs[sig]);
         if (s->nelems != 1 || s->width > BITDEP_MAX_WIDTH) {
            bc->ok = false;
            return deps;
         }

         // The range counts from the most significant bit
         const unsigned rw = hi - lo + 1;
         for (unsigned i = 0; i < width && i < rw; i++)
            bitdep_add(&(deps[i]),
                       ((uint64_t)sig << 32) | (s->width - 1 - (hi - i)));
         if (width > rw && vlog_is_signed(v)) {
            for (unsigned i = rw; i < width; i++)
               bitdep_add(&(deps[i]),
                          ((uint64_t)sig << 32) | (s->width - 1 - lo));
         }
         return deps;
      }

   case V_CONCAT:
      {
         if (vlog_has_value(v)) {
            bitdep_fill_all(bc, v, deps, width);   // Replication
            return deps;
         }
         unsigned pos = 0;
         for (int i = vlog_params(v) - 1; i >= 0 && pos < width; i--) {
            vlog_node_t p = vlog_param(v, i);
            const unsigned pw = vlog_width(p);
            if (pw == 0 || pw > BITDEP_MAX_WIDTH) {
               bc->ok = false;
               return deps;
            }
            bitdep_t *pd = bitdep_expr(bc, p, pw);
            for (unsigned j = 0; j < pw && pos + j < width; j++)
               bitdep_merge(&(deps[pos + j]), &(pd[j]));
            bitdep_free(pd, pw);
            pos += pw;
         }
         return deps;
      }

   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_BITNEG:
      case V_UNARY_IDENTITY:
         {
            bitdep_t *od = bitdep_expr(bc, vlog_value(v), width);
            for (unsigned i = 0; i < width; i++)
               bitdep_merge(&(deps[i]), &(od[i]));
            bitdep_free(od, width);
            return deps;
         }
      case V_UNARY_NOT:
      case V_UNARY_AND:
      case V_UNARY_OR:
      case V_UNARY_XOR:
      case V_UNARY_NAND:
      case V_UNARY_NOR:
      case V_UNARY_XNOR:
         // One bit, then zero extension
         bitdep_fill_all(bc, vlog_value(v), deps, MIN(width, 1));
         return deps;
      default:
         bitdep_fill_all(bc, v, deps, width);
         return deps;
      }

   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_OR:
      case V_BINARY_AND:
      case V_BINARY_XOR:
      case V_BINARY_XNOR:
         {
            bitdep_t *ld = bitdep_expr(bc, vlog_left(v), width);
            bitdep_t *rd = bitdep_expr(bc, vlog_right(v), width);
            for (unsigned i = 0; i < width; i++) {
               bitdep_merge(&(deps[i]), &(ld[i]));
               bitdep_merge(&(deps[i]), &(rd[i]));
            }
            bitdep_free(ld, width);
            bitdep_free(rd, width);
            return deps;
         }
      case V_BINARY_PLUS:
      case V_BINARY_MINUS:
         {
            // Bit i depends on bits 0..i of both operands
            bitdep_t *ld = bitdep_expr(bc, vlog_left(v), width);
            bitdep_t *rd = bitdep_expr(bc, vlog_right(v), width);
            bitdep_t acc = AINIT;
            for (unsigned i = 0; i < width; i++) {
               bitdep_merge(&acc, &(ld[i]));
               bitdep_merge(&acc, &(rd[i]));
               bitdep_merge(&(deps[i]), &acc);
            }
            ACLEAR(acc);
            bitdep_free(ld, width);
            bitdep_free(rd, width);
            return deps;
         }
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
      case V_BINARY_LOG_OR:
      case V_BINARY_LOG_AND:
      case V_BINARY_LT:
      case V_BINARY_GT:
      case V_BINARY_LEQ:
      case V_BINARY_GEQ:
         bitdep_fill_all(bc, v, deps, MIN(width, 1));
         return deps;
      default:
         bitdep_fill_all(bc, v, deps, width);
         return deps;
      }

   case V_COND_EXPR:
      {
         bitdep_t cd = AINIT;
         bitdep_all(bc, vlog_value(v), &cd);
         bitdep_t *ld = bitdep_expr(bc, vlog_left(v), width);
         bitdep_t *rd = bitdep_expr(bc, vlog_right(v), width);
         for (unsigned i = 0; i < width; i++) {
            bitdep_merge(&(deps[i]), &cd);
            bitdep_merge(&(deps[i]), &(ld[i]));
            bitdep_merge(&(deps[i]), &(rd[i]));
         }
         ACLEAR(cd);
         bitdep_free(ld, width);
         bitdep_free(rd, width);
         return deps;
      }

   default:
      bitdep_fill_all(bc, v, deps, width);
      return deps;
   }
}

// Whether the continuous assignments NODES (indices of comb_idx) of a
// combinational cycle are free of cycles at bit level
static bool cycle_bit_acyclic(const analyze_ctx_t *ctx,
                              const vlog_island_t *isl,
                              const uint32_t *comb_idx,
                              const uint32_t *p_indices,
                              const uint32_t *nodes, uint32_t count)
{
   bitdep_ctx_t bc = { .ctx = ctx, .ok = true };

   // Bits written by the cycle: graph node index + 1
   hash_t *node_of = hash_new(64);
   A(uint64_t) keys = AINIT;
   typedef struct { uint32_t from, to; } edge_t;
   A(edge_t) edges = AINIT;
   A(uint64_t) srcs = AINIT;   // Pending (src key, dst node)

   for (uint32_t k = 0; k < count && bc.ok; k++) {
      const island_proc_t *ip = &(isl->procs[comb_idx[nodes[k]]]);
      if (ip->kind != IPROC_ASSIGN || ip->delayed || ip->from_gen
          || vlog_kind(ip->stmt) != V_ASSIGN) {
         bc.ok = false;
         break;
      }

      const proc_meta_t *pm = &(ctx->procs[p_indices[comb_idx[nodes[k]]]]);
      vlog_node_t tgt = vlog_target(pm->stmt);
      uint32_t sig;
      uint64_t lo, hi;
      bool exact = false;
      if (vlog_kind(tgt) == V_CONCAT
          || !sv_expr_bit_range(ctx, tgt, &sig, &lo, &hi, NULL, &exact)
          || !exact) {
         bc.ok = false;
         break;
      }

      const sig_meta_t *s = &(ctx->sigs[sig]);
      const unsigned w = hi - lo + 1;
      if (s->nelems != 1 || s->width > BITDEP_MAX_WIDTH) {
         bc.ok = false;
         break;
      }

      bitdep_t *deps = bitdep_expr(&bc, vlog_value(pm->stmt), w);
      for (unsigned i = 0; i < w && bc.ok; i++) {
         const uint64_t dst = ((uint64_t)sig << 32) | (s->width - 1 - (hi - i));
         if (hash_get(node_of, (void *)(uintptr_t)(dst + 1)) == NULL) {
            APUSH(keys, dst);
            hash_put(node_of, (void *)(uintptr_t)(dst + 1),
                     (void *)(uintptr_t)keys.count);
         }
         const uint32_t dn =
            (uintptr_t)hash_get(node_of, (void *)(uintptr_t)(dst + 1)) - 1;
         for (unsigned j = 0; j < deps[i].count; j++) {
            APUSH(srcs, deps[i].items[j]);
            APUSH(srcs, dn);
         }
      }
      bitdep_free(deps, w);
   }

   // Edges between bits the cycle writes (other bits are its inputs)
   for (unsigned i = 0; bc.ok && i < srcs.count; i += 2) {
      void *n = hash_get(node_of, (void *)(uintptr_t)(srcs.items[i] + 1));
      if (n != NULL) {
         edge_t e = { (uintptr_t)n - 1, srcs.items[i + 1] };
         APUSH(edges, e);
      }
   }

   // Kahn's algorithm over the bits
   bool acyclic = false;
   if (bc.ok) {
      const unsigned nn = keys.count;
      unsigned *indeg = xcalloc_array(MAX(nn, 1), sizeof(unsigned));
      unsigned *first = xcalloc_array(nn + 1, sizeof(unsigned));
      unsigned *succ = xmalloc_array(MAX(edges.count, 1), sizeof(unsigned));
      for (unsigned i = 0; i < edges.count; i++) {
         indeg[edges.items[i].to]++;
         first[edges.items[i].from + 1]++;
      }
      for (unsigned i = 0; i < nn; i++)
         first[i + 1] += first[i];
      unsigned *fill = xmalloc_array(MAX(nn, 1), sizeof(unsigned));
      memcpy(fill, first, MAX(nn, 1) * sizeof(unsigned));
      for (unsigned i = 0; i < edges.count; i++)
         succ[fill[edges.items[i].from]++] = edges.items[i].to;

      unsigned *queue = xmalloc_array(MAX(nn, 1), sizeof(unsigned));
      unsigned qh = 0, qt = 0;
      for (unsigned i = 0; i < nn; i++) {
         if (indeg[i] == 0)
            queue[qt++] = i;
      }
      while (qh < qt) {
         const unsigned u = queue[qh++];
         for (unsigned j = first[u]; j < first[u + 1]; j++) {
            if (--indeg[succ[j]] == 0)
               queue[qt++] = succ[j];
         }
      }
      acyclic = qt == nn;

      free(queue);
      free(fill);
      free(succ);
      free(first);
      free(indeg);
   }

   hash_free(node_of);
   ACLEAR(keys);
   ACLEAR(edges);
   ACLEAR(srcs);
   return acyclic;
}

static void run_comb_tarjan_topo(const analyze_ctx_t *ctx, vlog_island_t *isl,
                                 const uint32_t *l_sigs,
                                 const uint32_t *p_indices)
{
   // Collect combinational processes (IPROC_ASSIGN and IPROC_COMB)
   A(uint32_t) comb_idx = AINIT;
   int *proc_to_c = xmalloc_array(MAX(1u, isl->nprocs), sizeof(int));
   for (uint32_t i = 0; i < isl->nprocs; i++) {
      if (isl->procs[i].kind == IPROC_ASSIGN || isl->procs[i].kind == IPROC_COMB) {
         proc_to_c[i] = (int)comb_idx.count;
         APUSH(comb_idx, i);
      }
      else
         proc_to_c[i] = -1;
   }

   const uint32_t n = comb_idx.count;
   if (n == 0) {
      free(proc_to_c);
      ACLEAR(comb_idx);
      return;
   }

   // Build adjacency list: edge u -> v when u writes a signal that v reads
   A(uint32_t) *adj = xcalloc_array(n, sizeof(*adj));
   bool *self_loop = xcalloc_array(n, sizeof(bool));

   // Map each signal to combinational writers
   A(uint32_t) *sig_writers = xcalloc_array(MAX(1u, isl->nsigs),
                                            sizeof(*sig_writers));
   for (uint32_t u = 0; u < n; u++) {
      const island_proc_t *p = &(isl->procs[comb_idx.items[u]]);
      for (uint32_t j = 0; j < p->nwrites; j++)
         APUSH(sig_writers[p->writes[j]], u);
   }

   hset_t *edge_seen = hset_new(MAX(16, n * 2));
   for (uint32_t v = 0; v < n; v++) {
      const island_proc_t *pv = &(isl->procs[comb_idx.items[v]]);
      for (uint32_t j = 0; j < pv->nreads; j++) {
         uint32_t s = pv->reads[j];
         for (uint32_t k = 0; k < sig_writers[s].count; k++) {
            uint32_t u = sig_writers[s].items[k];
            if (u == v) {
               // Only continuous assign reading bits overlapping its own
               // written slice is a self-loop cycle (e.g. short_op_a[16] =
               // ... & short_op_a[15] is acyclic).
               if (pv->kind == IPROC_ASSIGN
                   && vlog_kind(pv->stmt) != V_ASSIGN)
                  self_loop[u] = true;   // Gate or table reading its output
               else if (pv->kind == IPROC_ASSIGN) {
                  const proc_meta_t *pm =
                     &(ctx->procs[p_indices[comb_idx.items[v]]]);
                  const uint32_t gsig = l_sigs[s];
                  if (pm->write_ranges.count == 0
                      || sv_expr_reads_overlap_sig(ctx, vlog_value(pv->stmt),
                                                   gsig, pm)
                      || sv_assign_lvalue_idx_overlaps(ctx,
                                                       vlog_target(pv->stmt),
                                                       gsig, pm))
                     self_loop[u] = true;
               }
               continue;
            }
            uint64_t key = ((uint64_t)u << 32) | v;
            if (!hset_contains(edge_seen, (void *)(uintptr_t)key)) {
               hset_insert(edge_seen, (void *)(uintptr_t)key);
               APUSH(adj[u], v);
            }
         }
      }
   }
   hset_free(edge_seen);

   for (uint32_t i = 0; i < isl->nsigs; i++)
      ACLEAR(sig_writers[i]);
   free(sig_writers);

   // Iterative/recursive Tarjan SCC
   int *dfn = xmalloc_array(n, sizeof(int));
   int *low = xmalloc_array(n, sizeof(int));
   int *scc_of = xmalloc_array(n, sizeof(int));
   bool *on_stack = xcalloc_array(n, sizeof(bool));
   uint32_t *stack = xmalloc_array(n, sizeof(uint32_t));
   uint32_t *call_u = xmalloc_array(n, sizeof(uint32_t));
   uint32_t *call_ei = xmalloc_array(n, sizeof(uint32_t));
   for (uint32_t i = 0; i < n; i++)
      dfn[i] = low[i] = scc_of[i] = -1;

   typedef struct {
      uint32_t *nodes;
      uint32_t  count;
      bool      is_cycle;
   } scc_group_t;

   scc_group_t *sccs = xcalloc_array(n, sizeof(scc_group_t));
   uint32_t nsccs = 0;
   uint32_t sp = 0;
   int timer = 0;

   for (uint32_t root = 0; root < n; root++) {
      if (dfn[root] >= 0)
         continue;

      int csp = 0;
      call_u[0] = root;
      call_ei[0] = 0;
      dfn[root] = low[root] = timer++;
      stack[sp++] = root;
      on_stack[root] = true;

      while (csp >= 0) {
         uint32_t u = call_u[csp];
         uint32_t ei = call_ei[csp];

         if (ei < adj[u].count) {
            call_ei[csp]++;
            uint32_t w = adj[u].items[ei];
            if (dfn[w] < 0) {
               dfn[w] = low[w] = timer++;
               stack[sp++] = w;
               on_stack[w] = true;
               csp++;
               call_u[csp] = w;
               call_ei[csp] = 0;
            }
            else if (on_stack[w]) {
               if (dfn[w] < low[u])
                  low[u] = dfn[w];
            }
         }
         else {
            if (low[u] == dfn[u]) {
               scc_group_t *g = &(sccs[nsccs]);
               A(uint32_t) members = AINIT;
               for (;;) {
                  uint32_t w = stack[--sp];
                  on_stack[w] = false;
                  scc_of[w] = (int)nsccs;
                  APUSH(members, w);
                  if (w == u)
                     break;
               }
               // Reverse pop order for deterministic ordering
               for (uint32_t a = 0, b = members.count - 1; a < b; a++, b--) {
                  uint32_t tmp = members.items[a];
                  members.items[a] = members.items[b];
                  members.items[b] = tmp;
               }
               g->nodes = members.items;
               g->count = members.count;
               g->is_cycle = (g->count > 1) || self_loop[g->nodes[0]];
               if (g->is_cycle)
                  isl->comb_sccs++;
               nsccs++;
            }

            csp--;
            if (csp >= 0) {
               uint32_t parent_u = call_u[csp];
               if (low[u] < low[parent_u])
                  low[parent_u] = low[u];
            }
         }
      }
   }

   // Tarjan emits SCCs in reverse topological order: reverse into topological order
   isl->topo_order = xmalloc_array(n, sizeof(uint32_t));
   isl->ntopo = n;

   uint32_t pos = 0;
   for (int si = (int)nsccs - 1; si >= 0; si--) {
      const int topo_scc_id = (int)nsccs - 1 - si;
      const scc_group_t *g = &(sccs[si]);
      for (uint32_t k = 0; k < g->count; k++) {
         uint32_t u = g->nodes[k];
         uint32_t pidx = comb_idx.items[u];
         isl->topo_order[pos] = pidx;
         isl->procs[pidx].topo_order = (int)pos;
         isl->procs[pidx].scc_id = topo_scc_id;
         isl->procs[pidx].in_cycle = g->is_cycle;
         isl->procs[pidx].self_loop = (g->count == 1 && self_loop[u]);
         isl->procs[pidx].topo_level = 0;
         pos++;
      }
   }

   // Compute longest combinational path depth in topological order
   int max_level = 0;
   for (uint32_t i = 0; i < n; i++) {
      uint32_t pidx = isl->topo_order[i];
      uint32_t u = (uint32_t)proc_to_c[pidx];
      int lvl = isl->procs[pidx].topo_level;
      if (lvl > max_level)
         max_level = lvl;

      for (uint32_t ei = 0; ei < adj[u].count; ei++) {
         uint32_t v = adj[u].items[ei];
         uint32_t vpidx = comb_idx.items[v];
         if (isl->procs[vpidx].scc_id != isl->procs[pidx].scc_id) {
            if (lvl + 1 > isl->procs[vpidx].topo_level)
               isl->procs[vpidx].topo_level = lvl + 1;
         }
         else {
            if (lvl > isl->procs[vpidx].topo_level)
               isl->procs[vpidx].topo_level = lvl;
         }
      }
   }
   isl->comb_levels = (uint32_t)(max_level + 1);

   if (ctx->flat) {
      for (uint32_t i = 0; i < nsccs; i++) {
         const scc_group_t *g = &(sccs[i]);
         if (!g->is_cycle || g->count > NVC_ISLAND_MAX_BIT_SCC
             || !cycle_bit_acyclic(ctx, isl, comb_idx.items, p_indices,
                                   g->nodes, g->count))
            continue;
         for (uint32_t k = 0; k < g->count; k++) {
            island_proc_t *ip = &(isl->procs[comb_idx.items[g->nodes[k]]]);
            ip->bit_acyclic = true;
            ip->self_loop = false;
         }
      }
   }

   for (uint32_t i = 0; i < nsccs; i++)
      free(sccs[i].nodes);
   free(sccs);
   free(call_ei);
   free(call_u);
   free(stack);
   free(on_stack);
   free(scc_of);
   free(low);
   free(dfn);
   for (uint32_t i = 0; i < n; i++)
      ACLEAR(adj[i]);
   free(adj);
   free(self_loop);
   free(proc_to_c);
   ACLEAR(comb_idx);
}

static int copy_ref_sig(const analyze_ctx_t *ctx, vlog_node_t v)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return -1;
   return find_sig_idx(ctx, vlog_ref(v));
}

// Continuous assignments that copy one whole signal into another (the
// pass-through clock of a clock gating cell model, assign clk_out = clk_in)
static void find_island_copies(const analyze_ctx_t *ctx, vlog_island_t *isl,
                               const uint32_t *l_sigs,
                               const uint32_t *p_indices)
{
   A(island_copy_t) copies = AINIT;
   for (uint32_t i = 0; i < isl->nprocs; i++) {
      const island_proc_t *ip = &(isl->procs[i]);
      if (ip->kind != IPROC_ASSIGN || ip->from_gen
          || ip->nreads != 1 || ip->nwrites != 1
          || ip->reads[0] == ip->writes[0])
         continue;

      vlog_node_t stmt = ctx->procs[p_indices[i]].stmt;
      int gd;
      if (vlog_kind(stmt) == V_ASSIGN)
         gd = copy_ref_sig(ctx, vlog_target(stmt));
      else if (vlog_kind(stmt) == V_NET_DECL)
         gd = find_sig_idx(ctx, stmt);
      else
         continue;
      const int gs = copy_ref_sig(ctx, vlog_value(stmt));
      const uint32_t dst = ip->writes[0], src = ip->reads[0];
      if (gd < 0 || gs < 0 || (uint32_t)gd != l_sigs[dst]
          || (uint32_t)gs != l_sigs[src])
         continue;

      const sig_meta_t *dm = &(ctx->sigs[gd]);
      const island_sig_t *ds = &(isl->sigs[dst]);
      const island_sig_t *ss = &(isl->sigs[src]);
      if (dm->driver_count != 1 || dm->is_inout || ds->gen_path != NULL
          || ss->gen_path != NULL || ds->width != ss->width
          || ds->nelems != 1 || ss->nelems != 1
          || ds->two_state != ss->two_state)
         continue;

      bool exclusive = true;
      for (uint32_t j = 0; j < isl->nprocs && exclusive; j++) {
         if (j == i)
            continue;
         const island_proc_t *op = &(isl->procs[j]);
         for (uint32_t k = 0; k < op->nreads; k++) {
            if (op->reads[k] == src || op->reads[k] == dst) {
               exclusive = false;
               break;
            }
         }
         for (uint32_t k = 0; k < op->nwrites; k++) {
            if (op->writes[k] == src || op->writes[k] == dst) {
               exclusive = false;
               break;
            }
         }
      }

      APUSH(copies, ((island_copy_t){
               .dst = dst, .src = src, .exclusive = exclusive }));
   }
   isl->copies = copies.items;
   isl->ncopies = copies.count;
}

typedef struct {
   const analyze_ctx_t      *ctx;
   const int                *g_to_l;
   A(island_bit_range_t)     ranges;
   vlog_node_t               owner;      // Outermost select being read
   vlog_node_t               owner_ref;  // Its base reference
   bool                      whole;
} range_scan_t;

static void range_scan_push(range_scan_t *rs, int gsig, uint64_t lo,
                            uint64_t hi)
{
   if (gsig < 0 || rs->g_to_l[gsig] < 0)
      return;
   island_bit_range_t r = { .sig = rs->g_to_l[gsig], .lo = lo, .hi = hi };
   APUSH(rs->ranges, r);
}

static void range_scan_pre(vlog_node_t v, void *arg)
{
   range_scan_t *rs = arg;
   const vlog_kind_t k = vlog_kind(v);

   if (k == V_USER_FCALL || k == V_USER_TCALL) {
      rs->whole = true;   // Reads inside the function body
      return;
   }

   if (k != V_REF && k != V_BIT_SELECT && k != V_PART_SELECT
       && k != V_MEMBER_REF)
      return;

   if (rs->owner == NULL) {
      uint32_t sig;
      uint64_t lo, hi;
      if (sv_expr_exact_bit_range(rs->ctx, v, &sig, &lo, &hi, NULL)) {
         range_scan_push(rs, sig, lo, hi);
         rs->owner = v;
         vlog_node_t base = v;
         while (vlog_kind(base) != V_REF)
            base = vlog_value(base);
         rs->owner_ref = base;
      }
   }
   else if (k == V_REF && v != rs->owner_ref && vlog_has_ref(v)) {
      // A reference in the index of a select: the whole signal
      const int gsig = find_sig_idx(rs->ctx, vlog_ref(v));
      if (gsig >= 0) {
         const sig_meta_t *s = &(rs->ctx->sigs[gsig]);
         const uint64_t bits = (uint64_t)s->width * s->nelems;
         range_scan_push(rs, gsig, 0, bits > 0 ? bits - 1 : 0);
      }
   }
}

static void range_scan_post(vlog_node_t v, void *arg)
{
   range_scan_t *rs = arg;
   if (v == rs->owner)
      rs->owner = rs->owner_ref = NULL;
}

// Bit ranges written and read by a process, for the flat analysis of
// --sv-engine=fast: two processes that write and read different bits of
// one vector (a carry chain split over several assignments) are not a
// combinational cycle.  Reads are collected over the whole statement,
// left-hand sides included, which only adds reads of bits the process
// itself writes.
static void collect_proc_ranges(const analyze_ctx_t *ctx,
                                const proc_meta_t *pm, island_proc_t *ip,
                                const int *g_to_l)
{
   A(island_bit_range_t) w = AINIT;
   for (uint32_t i = 0; i < pm->write_ranges.count; i++) {
      const sv_write_range_t *wr = &(pm->write_ranges.items[i]);
      if (g_to_l[wr->sig_idx] < 0)
         continue;
      island_bit_range_t r = {
         .sig = g_to_l[wr->sig_idx], .lo = wr->bit_lo, .hi = wr->bit_hi
      };
      APUSH(w, r);
   }
   ip->wranges = w.items;
   ip->nwranges = w.count;

   island_scan_ranges(ctx, pm->stmt, g_to_l, &(ip->rranges),
                      &(ip->nrranges), &(ip->ranges_whole));
}

static void island_scan_ranges(const analyze_ctx_t *ctx, vlog_node_t stmt,
                               const int *g_to_l, island_bit_range_t **ranges,
                               uint32_t *nranges, bool *whole)
{
   range_scan_t rs = { .ctx = ctx, .g_to_l = g_to_l };
   vlog_visit_prepost(stmt, range_scan_pre, range_scan_post, &rs);
   *ranges = rs.ranges.items;
   *nranges = rs.ranges.count;
   *whole = rs.whole;
}

static vlog_island_t *build_island(analyze_ctx_t *ctx, uint32_t island_id)
{
   vlog_island_t *isl = xcalloc(sizeof(vlog_island_t));
   isl->mod_name = vlog_has_ident2(ctx->body)
      ? vlog_ident2(ctx->body) : vlog_ident(ctx->body);
   isl->body_name = vlog_ident(ctx->body);
   isl->island_id = island_id;
   isl->gen_orig_map = ctx->gen_orig_map;

   // Map global sig idx -> island sig idx (-1 if not in this island)
   int *g_to_l = xmalloc_array(MAX(1u, ctx->nsigs), sizeof(int));
   bool *sig_read = xcalloc_array(MAX(1u, ctx->nsigs), sizeof(bool));
   bool *sig_write = xcalloc_array(MAX(1u, ctx->nsigs), sizeof(bool));
   bool *sig_clk = xcalloc_array(MAX(1u, ctx->nsigs), sizeof(bool));
   bool *sig_rst = xcalloc_array(MAX(1u, ctx->nsigs), sizeof(bool));
   uint8_t *nba_sites LOCAL = xcalloc_array(MAX(1u, ctx->nsigs),
                                            sizeof(uint8_t));
   for (uint32_t i = 0; i < ctx->nsigs; i++)
      g_to_l[i] = -1;

   A(uint32_t) l_sigs = AINIT;
   A(uint32_t) p_indices = AINIT;

   for (uint32_t i = 0; i < ctx->nprocs; i++) {
      const proc_meta_t *pm = &(ctx->procs[i]);
      if (!pm->eligible || pm->island_idx != (int)island_id)
         continue;

      APUSH(p_indices, i);
      isl->total_nodes += pm->node_count;

      for (uint32_t j = 0; j < pm->reads.count; j++) {
         uint32_t gs = pm->reads.items[j];
         sig_read[gs] = true;
         if (g_to_l[gs] < 0) {
            g_to_l[gs] = (int)l_sigs.count;
            APUSH(l_sigs, gs);
         }
      }
      for (uint32_t j = 0; j < pm->writes.count; j++) {
         uint32_t gs = pm->writes.items[j];
         sig_write[gs] = true;
         if (g_to_l[gs] < 0) {
            g_to_l[gs] = (int)l_sigs.count;
            APUSH(l_sigs, gs);
         }
      }
      if (pm->clk_sig_idx >= 0) {
         uint32_t gs = (uint32_t)pm->clk_sig_idx;
         sig_clk[gs] = true;
         if (g_to_l[gs] < 0) {
            g_to_l[gs] = (int)l_sigs.count;
            APUSH(l_sigs, gs);
         }
      }
      if (pm->rst_sig_idx >= 0) {
         uint32_t gs = (uint32_t)pm->rst_sig_idx;
         sig_rst[gs] = true;
         if (g_to_l[gs] < 0) {
            g_to_l[gs] = (int)l_sigs.count;
            APUSH(l_sigs, gs);
         }
      }
      if (pm->kind == IPROC_FF)
         count_nba_sites(ctx, pm->stmt, nba_sites);
   }

   isl->nsigs = l_sigs.count;
   isl->sigs = xcalloc_array(MAX(1u, isl->nsigs), sizeof(island_sig_t));

   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const uint32_t gs = l_sigs.items[i];
      sig_meta_t *sm = &(ctx->sigs[gs]);
      island_sig_t *dst = &(isl->sigs[i]);

      dst->decl = sm->decl;
      dst->port = sm->port;
      dst->name = sm->name;
      dst->gen_path = sm->gen_path;
      dst->orig_name = sm->orig_name;
      dst->width = sm->width;
      dst->nelems = sm->nelems;
      dst->two_state = sm->two_state
         || (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS);
      dst->decl_two_state = sm->two_state;
      dst->is_external = sm->is_external;
      dst->eject_reason = sm->eject_reason;
      dst->nwords = (sm->width + 63u) / 64u;
      // A variable several processes of the island write (different
      // bits, or different clocks) is written only by them too
      dst->rtl_only = sig_write[gs] && !sm->ext_written && !sm->is_input_port
         && !sm->is_inout;

      if (sm->is_inout)
         dst->kind = ISIG_BOUNDARY_INOUT;
      else if (sig_clk[gs] && !sig_write[gs])
         dst->kind = ISIG_CLOCK;
      else if (sig_rst[gs] && !sig_write[gs])
         dst->kind = ISIG_RESET;
      else if (sig_write[gs] && (sm->is_output_port || sm->ext_read
                                 || sm->is_external || sig_clk[gs]
                                 || sig_rst[gs]))
         dst->kind = ISIG_BOUNDARY_OUT;
      else if (sig_read[gs] && (sm->is_input_port || sm->ext_written
                                || sm->is_external))
         dst->kind = ISIG_BOUNDARY_IN;
      else if (sig_write[gs] && (sm->is_input_port || sm->ext_written))
         dst->kind = ISIG_BOUNDARY_INOUT;
      else if (sig_clk[gs])
         dst->kind = ISIG_CLOCK;
      else if (sig_rst[gs])
         dst->kind = ISIG_RESET;
      else
         dst->kind = ISIG_INTERNAL;

      if ((sm->ext_read || sm->ext_written) && !sm->is_input_port
          && !sm->is_output_port && dst->eject_reason == ISIG_EJ_NONE) {
         dst->is_external = true;
         dst->eject_reason = ISIG_EJ_SHARED_EJECTED;
         sm->is_external = true;
         sm->eject_reason = ISIG_EJ_SHARED_EJECTED;
      }

      switch (dst->kind) {
      case ISIG_INTERNAL:       isl->n_internal_sigs++; break;
      case ISIG_BOUNDARY_IN:    isl->n_boundary_in++; break;
      case ISIG_BOUNDARY_OUT:   isl->n_boundary_out++; break;
      case ISIG_BOUNDARY_INOUT: isl->n_boundary_inout++; break;
      case ISIG_CLOCK:          isl->n_clock_sigs++; break;
      case ISIG_RESET:          isl->n_reset_sigs++; break;
      }
   }

   // Signals an always @(...) block of the island waits for get a word
   // before their value which the runtime sets when an input has an event
   // (see island_layout_arm)
   for (uint32_t i = 0; i < p_indices.count; i++) {
      const proc_meta_t *pm = &(ctx->procs[p_indices.items[i]]);
      vlog_node_t ctrl = NULL;
      const bool is_comb_rep = pm->kind == IPROC_REPORT && pm->report_comb
         && !pm->report_dead;
      if ((pm->kind == IPROC_COMB || is_comb_rep)
          && vlog_kind(pm->stmt) == V_ALWAYS) {
         ctrl = vlog_island_event_ctrl(pm->stmt);
         // Also an always_comb block which reports unique/priority violations
         // or combinational assertions (island_proc_t guard_mask)
         if (ctrl == NULL && vlog_subkind(pm->stmt) == V_ALWAYS_COMB_DONE
             && (is_comb_rep || vlog_stmt_unique_kind(pm->stmt) != 0))
            ctrl = island_comb_ctrl(pm->stmt);
      }
      for (unsigned k = 0; ctrl != NULL && k < vlog_params(ctrl); k++) {
         const int gs = island_event_base(ctx, vlog_param(ctrl, k));
         if (gs >= 0 && g_to_l[gs] >= 0)
            isl->sigs[g_to_l[gs]].arm_evt = true;
      }
   }

   // Compute flat island_state_t layout offsets (dirty_out_mask header + a/b planes)
   const uint32_t dirty_words = MAX(1u, (isl->n_boundary_out + 63u) / 64u);
   isl->header_bytes = dirty_words * 8u;
   uint32_t offset = isl->header_bytes;

   for (uint32_t i = 0; i < isl->nsigs; i++) {
      island_sig_t *dst = &(isl->sigs[i]);
      const uint32_t plane_bytes = dst->nwords * dst->nelems * 8u;
      if (dst->arm_evt)
         offset += 8u;
      dst->a_off = offset;
      offset += plane_bytes;
      if (!dst->two_state) {
         dst->b_off = offset;
         offset += plane_bytes;
      }
      else
         dst->b_off = UINT32_MAX;

      // A memory written by the island gets an element write log so a
      // flip-flop commit costs the elements written, not the memory size
      dst->touch_off = 0;
      if (dst->nelems >= RT_ISLAND_TOUCH_MIN_ELEMS
          && (dst->kind == ISIG_INTERNAL || dst->kind == ISIG_BOUNDARY_OUT)) {
         dst->touch_off = offset;
         offset += RT_ISLAND_TOUCH_BYTES;
      }

      // A register the flip-flop processes may assign more than once in
      // a time step gets an overwritten value log, if something outside
      // the island or a domain clocked by it can wait for its changes
      // (the island logic only reads its final value)
      dst->glitch_off = 0;
      dst->multi_nba = nba_sites[l_sigs.items[i]] > 1
         && sig_write[l_sigs.items[i]];
      if (dst->nelems == 1 && dst->nwords <= RT_ISLAND_GLITCH_MAX_WORDS
          && dst->multi_nba
          && (dst->kind == ISIG_BOUNDARY_OUT || dst->kind == ISIG_CLOCK
              || dst->kind == ISIG_RESET || (!ctx->flat && dst->arm_evt))) {
         dst->glitch_off = offset;
         offset += RT_ISLAND_GLITCH_BYTES(dst->nwords, dst->two_state);
      }
   }
   isl->state_bytes = offset;

   // Populate processes and clock domains
   isl->nprocs = p_indices.count;
   isl->procs = xcalloc_array(MAX(1u, isl->nprocs), sizeof(island_proc_t));
   A(island_domain_t) doms = AINIT;

   for (uint32_t i = 0; i < isl->nprocs; i++) {
      const proc_meta_t *pm = &(ctx->procs[p_indices.items[i]]);
      island_proc_t *ip = &(isl->procs[i]);

      ip->stmt = pm->stmt;
      ip->orig_stmt = pm->orig_stmt;
      ip->kind = pm->kind;
      ip->from_gen = pm->from_gen;
      ip->node_count = pm->node_count;
      ip->report_dead = pm->report_dead;
      ip->report_comb = pm->report_comb;
      ip->delayed = pm->delayed;
      ip->init = pm->init;
      ip->has_nba = pm->has_nba;
      ip->elided_pull = pm->elided_pull;
      ip->topo_order = -1;
      ip->topo_level = -1;
      ip->scc_id = -1;
      ip->domain_id = -1;

      ip->nreads = pm->reads.count;
      if (ip->nreads > 0) {
         ip->reads = xmalloc_array(ip->nreads, sizeof(uint32_t));
         for (uint32_t j = 0; j < ip->nreads; j++)
            ip->reads[j] = (uint32_t)g_to_l[pm->reads.items[j]];
      }

      ip->nwrites = pm->writes.count;
      if (ip->nwrites > 0) {
         ip->writes = xmalloc_array(ip->nwrites, sizeof(uint32_t));
         for (uint32_t j = 0; j < ip->nwrites; j++)
            ip->writes[j] = (uint32_t)g_to_l[pm->writes.items[j]];
      }

      ip->ndly_writes = pm->dly_writes.count;
      if (ip->ndly_writes > 0) {
         ip->dly_writes = xmalloc_array(ip->ndly_writes, sizeof(uint32_t));
         for (uint32_t j = 0; j < ip->ndly_writes; j++)
            ip->dly_writes[j] = (uint32_t)g_to_l[pm->dly_writes.items[j]];
      }

      switch (ip->kind) {
      case IPROC_ASSIGN: isl->n_assign++; break;
      case IPROC_COMB:   isl->n_comb++; break;
      case IPROC_FF:
      case IPROC_REPORT:
         if (ip->kind == IPROC_FF)
            isl->n_ff++;
         else {
            isl->n_report++;
            if (ip->report_dead)
               isl->n_report_dead++;
            if (ip->report_comb) {
               isl->n_comb_report++;
               ip->domain_id = -1;
               break;
            }
         }
         {
            const int lclk = g_to_l[pm->clk_sig_idx];
            const int lrst = pm->rst_sig_idx >= 0 ? g_to_l[pm->rst_sig_idx] : -1;
            int found = -1;
            for (uint32_t d = 0; d < doms.count; d++) {
               if (doms.items[d].clk_sig == lclk
                   && doms.items[d].clk_bit == pm->clk_bit
                   && doms.items[d].clk_posedge == pm->clk_posedge
                   && doms.items[d].rst_sig == lrst
                   && (lrst < 0 || (doms.items[d].rst_bit == pm->rst_bit
                                    && doms.items[d].rst_posedge == pm->rst_posedge))) {
                  found = (int)d;
                  break;
               }
            }
            if (found < 0) {
               found = (int)doms.count;
               island_domain_t nd = {
                  .clk_sig     = lclk,
                  .clk_bit     = pm->clk_bit,
                  .clk_posedge = pm->clk_posedge,
                  .rst_sig     = lrst,
                  .rst_bit     = pm->rst_bit,
                  .rst_posedge = pm->rst_posedge,
               };
               APUSH(doms, nd);
            }
            ip->domain_id = found;
            island_domain_t *dom = &(doms.items[found]);
            if (ip->kind == IPROC_FF) {
               dom->ff_procs = xrealloc_array(dom->ff_procs, dom->nff_procs + 1,
                                              sizeof(uint32_t));
               dom->ff_procs[dom->nff_procs++] = i;
            }
            else {
               dom->report_procs = xrealloc_array(dom->report_procs,
                                                  dom->nreport_procs + 1,
                                                  sizeof(uint32_t));
               dom->report_procs[dom->nreport_procs++] = i;
            }
         }
         break;
      }
   }

   isl->ndomains = doms.count;
   isl->domains = doms.items;

   island_layout_arm(ctx, isl, g_to_l);

   uint32_t hit_off = isl->state_bytes;
   for (uint32_t d = 0; d < isl->ndomains; d++) {
      island_domain_t *dom = &(isl->domains[d]);
      uint32_t n_live = 0;
      for (uint32_t r = 0; r < dom->nreport_procs; r++) {
         if (!isl->procs[dom->report_procs[r]].report_dead)
            n_live++;
      }
      if (n_live > 0) {
         hit_off = ALIGN_UP(hit_off, 8u);
         dom->report_hit_off = hit_off;
         dom->n_report_hit_words = (n_live + 63u) / 64u;
         hit_off += dom->n_report_hit_words * 8u;
      }
   }
   uint32_t n_live_comb_rep = 0;
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      if (isl->procs[p].kind == IPROC_REPORT && isl->procs[p].report_comb
          && !isl->procs[p].report_dead)
         n_live_comb_rep++;
   }
   if (n_live_comb_rep > 0) {
      hit_off = ALIGN_UP(hit_off, 8u);
      isl->comb_report_hit_off = hit_off;
      isl->n_comb_report_hit_words = (n_live_comb_rep + 63u) / 64u;
      hit_off += isl->n_comb_report_hit_words * 8u;
      isl->comb_report_ran_off = hit_off;
      hit_off += isl->n_comb_report_hit_words * 8u;
   }
   isl->state_bytes = hit_off;

   if (ctx->flat) {
      for (uint32_t i = 0; i < isl->nprocs; i++)
         collect_proc_ranges(ctx, &(ctx->procs[p_indices.items[i]]),
                             &(isl->procs[i]), g_to_l);
   }

   find_island_copies(ctx, isl, l_sigs.items, p_indices.items);

   run_comb_tarjan_topo(ctx, isl, l_sigs.items, p_indices.items);

   if (ctx->flat && ctx->replays.count > 0) {
      A(island_replay_t) reps = AINIT;
      for (unsigned i = 0; i < ctx->replays.count; i++) {
         const island_replay_t *r = &(ctx->replays.items[i]);
         const int os = g_to_l[r->out_sig];
         if (os < 0)
            continue;
         island_replay_t lr = *r;
         lr.out_sig = (uint32_t)os;
         bool ok = true;
         for (uint8_t k = 0; k < lr.nin; k++) {
            const int is = g_to_l[lr.in_sig[k]];
            if (is < 0) {
               ok = false;
               break;
            }
            lr.in_sig[k] = (uint32_t)is;
         }
         if (ok)
            APUSH(reps, lr);
      }
      isl->replays = reps.items;
      isl->nreplays = reps.count;
   }

   if (ctx->flat && ctx->ff_staged.count > 0) {
      int *p_to_l = xmalloc_array(ctx->nprocs, sizeof(int));
      for (uint32_t i = 0; i < ctx->nprocs; i++)
         p_to_l[i] = -1;
      for (uint32_t i = 0; i < isl->nprocs; i++)
         p_to_l[p_indices.items[i]] = (int)i;

      A(island_ff_staged_t) ffs = AINIT;
      for (unsigned i = 0; i < ctx->ff_staged.count; i++) {
         const island_ff_staged_t *f = &(ctx->ff_staged.items[i]);
         const int lp = p_to_l[f->ff_proc];
         const int lr = g_to_l[f->read_sig];
         if (lp < 0 || lr < 0)
            continue;
         island_ff_staged_t lf = *f;
         lf.ff_proc = (uint32_t)lp;
         lf.read_sig = (uint32_t)lr;
         bool ok = true;
         if (lf.mode == 1) {
            for (uint8_t k = 0; k < lf.nin; k++) {
               const int is = g_to_l[lf.in_sig[k]];
               if (is < 0) {
                  ok = false;
                  break;
               }
               lf.in_sig[k] = (uint32_t)is;
            }
         }
         if (ok)
            APUSH(ffs, lf);
      }
      free(p_to_l);
      isl->ff_staged = ffs.items;
      isl->nff_staged = ffs.count;
   }

   free(g_to_l);
   free(sig_read);
   free(sig_write);
   free(sig_clk);
   free(sig_rst);
   ACLEAR(l_sigs);
   ACLEAR(p_indices);
   return isl;
}

// ---------------------------------------------------------------------------
// C-cone (concurrent SVA assertion) classification & helper matching (M4)
// ---------------------------------------------------------------------------

typedef struct {
   const analyze_ctx_t     *ctx;
   hash_t                  *sampled_to_src;   // $sampled.x decl -> orig decl
   vlog_node_t              clock_decl;
   bool                     clk_posedge;
   A(vlog_node_t)           read_decls;
   A(vlog_node_t)           sampled_var_decls;
   A(uint32_t)              read_gsigs;
   hset_t                  *read_seen;
   A(island_ccone_hist_t)   hists;
   hset_t                  *hist_seen;
   bool                     in_disable;       // Live reads (not sampled shadows)
   bool                     ok;
} ccone_expr_ctx_t;

static bool ccone_sampled_func(vlog_node_t v, ccone_hist_kind_t *kind_out,
                               bool *is_sampled_only)
{
   ident_t id = vlog_ident(v);
   *is_sampled_only = false;
   if (id == ident_new("$sampled")) {
      *is_sampled_only = true;
      return true;
   }
   else if (id == ident_new("$past")) {
      *kind_out = CCONE_HIST_PAST;
      return true;
   }
   else if (id == ident_new("$rose")) {
      *kind_out = CCONE_HIST_ROSE;
      return true;
   }
   else if (id == ident_new("$fell")) {
      *kind_out = CCONE_HIST_FELL;
      return true;
   }
   else if (id == ident_new("$stable")) {
      *kind_out = CCONE_HIST_STABLE;
      return true;
   }
   else if (id == ident_new("$changed")) {
      *kind_out = CCONE_HIST_CHANGED;
      return true;
   }
   return false;
}

static bool ccone_same_clock_event(const analyze_ctx_t *ctx, vlog_node_t ev_ctrl,
                                   vlog_node_t clock_decl, bool clk_posedge)
{
   if (ev_ctrl == NULL || vlog_kind(ev_ctrl) != V_EVENT_CONTROL
       || vlog_params(ev_ctrl) != 1)
      return false;

   vlog_node_t ev = vlog_param(ev_ctrl, 0);
   if (vlog_kind(ev) != V_EVENT || vlog_has_left(ev))
      return false;

   const v_event_kind_t ek = vlog_subkind(ev);
   if ((clk_posedge && ek != V_EVENT_POSEDGE)
       || (!clk_posedge && ek != V_EVENT_NEGEDGE))
      return false;

   vlog_node_t val = vlog_value(ev);
   if (vlog_kind(val) != V_REF || !vlog_has_ref(val))
      return false;

   vlog_node_t d = unwrap_decl(vlog_ref(val));
   if (d == clock_decl)
      return true;

   // $sampled.clk_i vs clk_i
   const char *nm = istr(vlog_ident(val));
   if (strncmp(nm, "$sampled.", 9) == 0 && clock_decl != NULL
       && strcmp(nm + 9, istr(vlog_ident(clock_decl))) == 0)
      return true;

   (void)ctx;
   return false;
}

static bool ccone_check_expr(ccone_expr_ctx_t *ec, vlog_node_t v);

static bool ccone_is_const_index(vlog_node_t idx)
{
   int64_t val = 0;
   return idx != NULL && vlog_get_const(idx, &val);
}

static bool ccone_expr_base_is_mem(const ccone_expr_ctx_t *ec, vlog_node_t v)
{
   while (v != NULL && (vlog_kind(v) == V_BIT_SELECT
                        || vlog_kind(v) == V_PART_SELECT
                        || vlog_kind(v) == V_MEMBER_REF))
      v = vlog_value(v);

   if (v == NULL || vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;

   vlog_node_t d = unwrap_decl(vlog_ref(v));
   vlog_node_t orig = ec->sampled_to_src != NULL
      ? hash_get(ec->sampled_to_src, d) : NULL;
   if (orig != NULL)
      d = orig;

   const int idx = find_sig_idx(ec->ctx, d);
   return idx >= 0 && ec->ctx->sigs[idx].nelems > 1;
}

static bool ccone_check_expr(ccone_expr_ctx_t *ec, vlog_node_t v)
{
   if (v == NULL || !ec->ok)
      return ec->ok;

   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_STRING:
   case V_EMPTY:
      return true;

   case V_REF:
      {
         if (!vlog_has_ref(v)) {
            ec->ok = false;
            return false;
         }
         vlog_node_t raw = vlog_ref(v);
         switch (vlog_kind(raw)) {
         case V_PARAM_DECL:
         case V_LOCALPARAM:
         case V_ENUM_NAME:
            return true;
         case V_PORT_DECL:
         case V_NET_DECL:
         case V_VAR_DECL:
            break;
         default:
            ec->ok = false;
            return false;
         }

         if ((vlog_kind(raw) == V_VAR_DECL || vlog_kind(raw) == V_LOCAL_DECL)
             && (vlog_flags(raw) & VLOG_F_SVA_LOCAL)) {
            ec->ok = false;
            return false;
         }

         vlog_node_t d = unwrap_decl(raw);
         vlog_node_t sampled_var = NULL;
         if (!ec->in_disable && ec->sampled_to_src != NULL) {
            vlog_node_t orig = hash_get(ec->sampled_to_src, d);
            if (orig != NULL) {
               sampled_var = d;
               d = orig;
            }
            else if (ident_starts_with(vlog_ident(d), ident_new("$sampled."))) {
               if (ec->ctx->gen_ccone) {
                  // Parent-scope $sampled.* is kept current by parent helper
                  sampled_var = d;
               }
               else {
                  // $sampled.* backed by a non-module / hier-ref source
                  ec->ok = false;
                  return false;
               }
            }
         }

         const int gsig = find_sig_idx(ec->ctx, d);
         if (gsig < 0 || !ec->ctx->sigs[gsig].eligible) {
            ec->ok = false;
            return false;
         }

         if (!hset_contains(ec->read_seen, d)) {
            hset_insert(ec->read_seen, d);
            APUSH(ec->read_decls, d);
            APUSH(ec->sampled_var_decls, sampled_var);
            APUSH(ec->read_gsigs, (uint32_t)gsig);
         }
         return true;
      }

   case V_UNARY:
   case V_CAST:
   case V_MIN_TYP_MAX:
      return ccone_check_expr(ec, vlog_kind(v) == V_MIN_TYP_MAX
                              ? vlog_mtm_select(v) : vlog_value(v));

   case V_BINARY:
      return ccone_check_expr(ec, vlog_left(v))
         && ccone_check_expr(ec, vlog_right(v));

   case V_COND_EXPR:
      return ccone_check_expr(ec, vlog_value(v))
         && ccone_check_expr(ec, vlog_left(v))
         && ccone_check_expr(ec, vlog_right(v));

   case V_CONCAT:
      {
         const unsigned np = vlog_params(v);
         for (unsigned i = 0; i < np; i++) {
            if (!ccone_check_expr(ec, vlog_param(v, i)))
               return false;
         }
         return true;
      }

   case V_BIT_SELECT:
      {
         const bool is_mem = ccone_expr_base_is_mem(ec, vlog_value(v));
         if (!ccone_check_expr(ec, vlog_value(v)))
            return false;
         const unsigned np = vlog_params(v);
         for (unsigned i = 0; i < np; i++) {
            vlog_node_t idx = vlog_param(v, i);
            if (is_mem && !ccone_is_const_index(idx)) {
               ec->ok = false;
               return false;
            }
            if (!ccone_check_expr(ec, idx))
               return false;
         }
         return true;
      }

   case V_PART_SELECT:
      {
         if (ccone_expr_base_is_mem(ec, vlog_value(v))) {
            ec->ok = false;
            return false;
         }
         if (!ccone_check_expr(ec, vlog_value(v))
             || !ccone_check_expr(ec, vlog_left(v)))
            return false;
         if (vlog_has_right(v) && !ccone_check_expr(ec, vlog_right(v)))
            return false;
         return true;
      }

   case V_MEMBER_REF:
      return ccone_check_expr(ec, vlog_value(v));

   case V_SYS_FCALL:
      {
         ccone_hist_kind_t hkind = CCONE_HIST_PAST;
         bool is_sampled_only = false;
         if (ccone_sampled_func(v, &hkind, &is_sampled_only)) {
            if (ec->in_disable || vlog_params(v) < 1) {
               ec->ok = false;
               return false;
            }

            if (is_sampled_only)
               return ccone_check_expr(ec, vlog_param(v, 0));

            // Check optional trailing clocking event matches assertion clock
            const int np = vlog_params(v);
            vlog_node_t last = vlog_param(v, np - 1);
            if (vlog_kind(last) == V_EVENT_CONTROL
                && !ccone_same_clock_event(ec->ctx, last, ec->clock_decl,
                                           ec->clk_posedge)) {
               ec->ok = false;
               return false;
            }

            int64_t depth = 1;
            vlog_node_t gate = NULL;
            if (hkind == CCONE_HIST_PAST) {
               if (np > 1) {
                  vlog_node_t p1 = vlog_param(v, 1);
                  if (vlog_kind(p1) != V_EMPTY
                      && vlog_kind(p1) != V_EVENT_CONTROL) {
                     if (!vlog_get_const(p1, &depth) || depth < 1 || depth > 64) {
                        ec->ok = false;
                        return false;
                     }
                  }
               }
               if (np > 2) {
                  vlog_node_t p2 = vlog_param(v, 2);
                  if (vlog_kind(p2) != V_EMPTY
                      && vlog_kind(p2) != V_EVENT_CONTROL) {
                     gate = p2;
                     if (!ccone_check_expr(ec, gate))
                        return false;
                  }
               }
            }

            vlog_node_t arg = vlog_param(v, 0);
            if (!ccone_check_expr(ec, arg))
               return false;

            if (!hset_contains(ec->hist_seen, v)) {
               hset_insert(ec->hist_seen, v);
               island_ccone_hist_t h = {
                  .call  = v,
                  .arg   = arg,
                  .gate  = gate,
                  .kind  = hkind,
                  .depth = (uint8_t)depth,
                  .width = vlog_width(arg),
               };
               APUSH(ec->hists, h);
            }
            return true;
         }

         if (!is_pure_systf(v)) {
            ec->ok = false;
            return false;
         }

         const unsigned np = vlog_params(v);
         for (unsigned i = 0; i < np; i++) {
            if (!ccone_check_expr(ec, vlog_param(v, i)))
               return false;
         }
         return true;
      }

   case V_HIER_REF:
   case V_USER_FCALL:
   case V_METHOD_CALL:
   case V_CLASS_NEW:
   case V_DYNAMIC_NEW:
   case V_THIS:
   case V_NULL:
   case V_STD_RANDOMIZE:
   case V_STREAM:
   case V_PREFIX:
   case V_POSTFIX:
   default:
      ec->ok = false;
      return false;
   }
}

typedef A(vlog_node_t) ccone_node_list_t;

static bool ccone_collect_leaves(vlog_node_t v, ccone_node_list_t *leaves)
{
   // Traverse in the exact order of vlog_sva_tree in vlog-lower.c so leaf
   // bit positions match sva_t leaf indices 1-for-1.
   if (vlog_kind(v) != V_SVA_OP) {
      if (leaves->count >= SVA_MAX_LEAVES)
         return false;
      APUSH(*leaves, v);
      return true;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int nparams = vlog_params(v);

   switch (op) {
   case V_SVA_DELAY:
      if (nparams == 2 && !ccone_collect_leaves(vlog_param(v, 0), leaves))
         return false;
      return ccone_collect_leaves(vlog_param(v, nparams - 1), leaves);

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
      return nparams >= 1 && ccone_collect_leaves(vlog_param(v, 0), leaves);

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
         && ccone_collect_leaves(vlog_param(v, 0), leaves)
         && ccone_collect_leaves(vlog_param(v, 1), leaves);

   case V_SVA_IF:
      if (leaves->count >= SVA_MAX_LEAVES)
         return false;
      APUSH(*leaves, vlog_value(v));
      if (nparams < 1 || !ccone_collect_leaves(vlog_param(v, 0), leaves))
         return false;
      if (nparams > 1 && !ccone_collect_leaves(vlog_param(v, 1), leaves))
         return false;
      return true;

   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      if (leaves->count >= SVA_MAX_LEAVES)
         return false;
      APUSH(*leaves, vlog_value(v));
      return nparams >= 1 && ccone_collect_leaves(vlog_param(v, 0), leaves);

   case V_SVA_MATCH:
   case V_SVA_CLOCKED:
   default:
      return false;
   }
}

static void ccone_scan_local_cb(vlog_node_t v, void *ctx)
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

static void ccone_scan_action_sampled_cb(vlog_node_t v, void *ctx)
{
   bool *has_sampled = ctx;
   if (*has_sampled)
      return;

   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      vlog_node_t d = unwrap_decl(vlog_ref(v));
      if (ident_starts_with(vlog_ident(d), ident_new("$sampled.")))
         *has_sampled = true;
   }
   else if (vlog_kind(v) == V_SYS_FCALL) {
      ccone_hist_kind_t hk;
      bool so = false;
      if (ccone_sampled_func(v, &hk, &so))
         *has_sampled = true;
   }
}

typedef struct {
   hset_t *used_sampled;
   hset_t *used_ticks;
   hset_t *used_disables;
} ccone_kernel_use_t;

static void ccone_scan_kernel_use_cb(vlog_node_t v, void *ctx)
{
   ccone_kernel_use_t *ku = ctx;
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   vlog_node_t d = unwrap_decl(vlog_ref(v));
   if (d == NULL || (vlog_kind(d) != V_VAR_DECL && vlog_kind(d) != V_NET_DECL)
       || !vlog_has_ident(d))
      return;
   const char *nm = istr(vlog_ident(d));
   if (strncmp(nm, "$sampled.", 9) == 0)
      hset_insert(ku->used_sampled, d);
   else if (strncmp(nm, "$tick", 5) == 0)
      hset_insert(ku->used_ticks, d);
   else if (strncmp(nm, "$disable", 8) == 0)
      hset_insert(ku->used_disables, d);
}

typedef struct {
   vlog_node_t target_decl;
   bool        found;
} ccone_ej_wcheck_t;

static void ccone_ej_ref_cb(vlog_node_t v, void *ctx)
{
   ccone_ej_wcheck_t *wc = ctx;
   if (wc->found || vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;
   if (unwrap_decl(vlog_ref(v)) == wc->target_decl)
      wc->found = true;
}

static void ccone_ej_assign_cb(vlog_node_t v, void *ctx)
{
   ccone_ej_wcheck_t *wc = ctx;
   if (wc->found)
      return;
   const vlog_kind_t k = vlog_kind(v);
   if (k == V_ASSIGN || k == V_BASSIGN || k == V_NBASSIGN)
      vlog_visit(vlog_target(v), ccone_ej_ref_cb, wc);
}

static bool ccone_sig_has_ejected_comb_writer(const analyze_ctx_t *ctx,
                                              uint32_t gsig)
{
   ccone_ej_wcheck_t wc = { .target_decl = ctx->sigs[gsig].decl, .found = false };
   for (uint32_t p = 0; p < ctx->nprocs && !wc.found; p++) {
      const proc_meta_t *pm = &(ctx->procs[p]);
      if (pm->eligible)
         continue;
      const vlog_kind_t k = vlog_kind(pm->stmt);
      if (k != V_ASSIGN && k != V_ALWAYS)
         continue;
      if (k == V_ALWAYS && (vlog_subkind(pm->stmt) == V_ALWAYS_FF
                            || pm->eject_reason == IPROC_EJ_SVA_KERNEL
                            || pm->eject_reason == IPROC_EJ_SVA_HELPER))
         continue;
      vlog_visit(pm->stmt, ccone_ej_assign_cb, &wc);
   }
   return wc.found;
}

static bool ccone_sig_has_reconvergent_comb(const analyze_ctx_t *ctx,
                                            uint32_t gsig, int depth)
{
   if (depth > 4)
      return true;

   const sig_meta_t *sm = &(ctx->sigs[gsig]);
   if (sm->is_input_port && sm->driver_count == 0)
      return false;

   uint32_t nwriters = 0;
   const proc_meta_t *comb_writer = NULL;
   for (uint32_t p = 0; p < ctx->nprocs; p++) {
      const proc_meta_t *pm = &(ctx->procs[p]);
      if (!pm->eligible)
         continue;
      bool writes = false;
      for (uint32_t j = 0; j < pm->writes.count; j++) {
         if (pm->writes.items[j] == gsig) {
            writes = true;
            break;
         }
      }
      if (!writes)
         continue;
      nwriters++;
      if (pm->kind != IPROC_FF) {
         if (comb_writer != NULL)
            return true;   // Multiple comb writers
         comb_writer = pm;
      }
   }

   if (sm->ext_written)
      return nwriters != 0 || ccone_sig_has_ejected_comb_writer(ctx, gsig);

   if (nwriters == 0)
      return false;

   if (comb_writer == NULL)
      return false;   // Driven only by FF(s): no comb fan-in

   if (nwriters > 1)
      return true;

   if (comb_writer->reads.count == 0)
      return false;   // Constant tie-off
   if (comb_writer->reads.count > 1)
      return true;    // Multi-input comb cone

   const uint32_t next_sig = comb_writer->reads.items[0];
   if (next_sig == gsig)
      return true;

   return ccone_sig_has_reconvergent_comb(ctx, next_sig, depth + 1);
}

// Compute combinational fan-in depth of gsig within this module/island:
//   0: input port, purely external driver (submodule/initial/ejected), FF-only,
//      constant tie-off, or any signal in a gen_ccone checker-only island.
//   1: one or more eligible comb-only writers (e.g. disjoint struct-field
//      continuous assigns), all checked below to have depth-0 inputs only.
//  -1: unsafe (mixed FF+comb, or mixed ext+internal).
static int ccone_sig_comb_depth(const analyze_ctx_t *ctx, uint32_t gsig)
{
   if (ctx->gen_ccone)
      return 0;

   const sig_meta_t *sm = &(ctx->sigs[gsig]);
   if (sm->is_input_port && sm->driver_count == 0)
      return 0;

   uint32_t nwriters = 0, ncomb = 0, ncomb_with_reads = 0;
   for (uint32_t p = 0; p < ctx->nprocs; p++) {
      const proc_meta_t *pm = &(ctx->procs[p]);
      if (!pm->eligible)
         continue;
      bool writes = false;
      for (uint32_t j = 0; j < pm->writes.count; j++) {
         if (pm->writes.items[j] == gsig) {
            writes = true;
            break;
         }
      }
      if (!writes)
         continue;
      nwriters++;
      if (pm->kind != IPROC_FF) {
         ncomb++;
         if (pm->reads.count > 0)
            ncomb_with_reads++;
      }
   }

   if (sm->ext_written)
      return (nwriters == 0 && !ccone_sig_has_ejected_comb_writer(ctx, gsig))
         ? 0 : -1;

   if (nwriters == 0 || ncomb == 0)
      return 0;   // Unwritten or driven only by FF(s)

   if (ncomb != nwriters)
      return -1;  // Mixed FF + comb writers

   if (ncomb_with_reads == 0)
      return 0;   // Constant tie-off(s) (e.g. assign en = 1'b1)

   return 1;
}

static bool ccone_disable_is_pure_engine(const analyze_ctx_t *ctx,
                                         const uint32_t *gsigs, uint32_t n)
{
   if (n == 0)
      return true;    // Constant disable (e.g. 1'b0)

   if (n == 1 && !ccone_sig_has_reconvergent_comb(ctx, gsigs[0], 0))
      return true;

   for (uint32_t i = 0; i < n; i++) {
      const int d = ccone_sig_comb_depth(ctx, gsigs[i]);
      if (d < 0)
         return false;
      if (d == 1) {
         // Every input of every comb writer of gsigs[i] must itself be depth 0
         // and must not also appear directly in gsigs (avoid 0-vs-1 skew).
         for (uint32_t p = 0; p < ctx->nprocs; p++) {
            const proc_meta_t *pm = &(ctx->procs[p]);
            if (!pm->eligible || pm->kind == IPROC_FF)
               continue;
            bool writes = false;
            for (uint32_t j = 0; j < pm->writes.count; j++) {
               if (pm->writes.items[j] == gsigs[i]) {
                  writes = true;
                  break;
               }
            }
            if (!writes)
               continue;
            for (uint32_t r = 0; r < pm->reads.count; r++) {
               const uint32_t rsig = pm->reads.items[r];
               if (rsig == gsigs[i])
                  return false;
               if (ccone_sig_comb_depth(ctx, rsig) != 0)
                  return false;
               for (uint32_t j = 0; j < n; j++) {
                  if (gsigs[j] == rsig)
                     return false;
               }
            }
         }
      }
   }
   return true;
}

static int32_t ccone_find_island_sig(const vlog_island_t *isl, vlog_node_t decl)
{
   if (isl == NULL || decl == NULL)
      return -1;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      if (isl->sigs[i].decl == decl)
         return (int32_t)i;
   }
   return -1;
}

static void ccone_free_fields(island_ccone_t *c)
{
   free(c->leaves);
   free(c->read_decls);
   free(c->sampled_var_decls);
   free(c->read_sigs);
   free(c->disable_decls);
   free(c->disable_sigs);
   free(c->hists);
}

static int32_t ccone_ensure_island_sig(const analyze_ctx_t *ctx,
                                       const vlog_island_plan_t *plan,
                                       uint32_t isl_idx, vlog_node_t decl,
                                       bool is_clk)
{
   vlog_island_t *isl = plan->islands[isl_idx];
   const int32_t existing = ccone_find_island_sig(isl, decl);
   if (existing >= 0)
      return existing;

   if (decl == NULL)
      return -1;

   // Never import a signal owned exclusively as an unpublished internal of
   // another island in the same module.
   for (uint32_t j = 0; j < plan->nislands; j++) {
      if (j == isl_idx)
         continue;
      const int32_t oi = ccone_find_island_sig(plan->islands[j], decl);
      if (oi >= 0 && plan->islands[j]->sigs[oi].kind == ISIG_INTERNAL)
         return -1;
   }

   const int gs = find_sig_idx(ctx, decl);
   if (gs < 0)
      return -1;
   const sig_meta_t *sm = &(ctx->sigs[gs]);
   if (sm->width == 0 || sm->nelems == 0
       || sm->eject_reason == ISIG_EJ_NETTYPE
       || sm->eject_reason == ISIG_EJ_UNSUPPORTED_TYPE)
      return -1;

   const uint32_t idx = isl->nsigs++;
   isl->sigs = xrealloc_array(isl->sigs, isl->nsigs, sizeof(island_sig_t));
   island_sig_t *dst = &(isl->sigs[idx]);
   memset(dst, 0, sizeof(*dst));

   dst->decl = sm->decl;
   dst->port = sm->port;
   dst->name = sm->name;
   dst->gen_path = sm->gen_path;
   dst->orig_name = sm->orig_name;
   dst->width = sm->width;
   dst->nelems = sm->nelems;
   dst->two_state = sm->two_state
      || (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS);
   dst->decl_two_state = sm->two_state;
   dst->is_external = sm->is_external;
   dst->eject_reason = sm->eject_reason;
   dst->nwords = (sm->width + 63u) / 64u;
   dst->rtl_only = false;

   if (sm->is_inout) {
      dst->kind = ISIG_BOUNDARY_INOUT;
      isl->n_boundary_inout++;
   }
   else if (is_clk) {
      dst->kind = ISIG_CLOCK;
      isl->n_clock_sigs++;
   }
   else {
      dst->kind = ISIG_BOUNDARY_IN;
      isl->n_boundary_in++;
   }

   uint32_t offset = ALIGN_UP(isl->state_bytes, 8u);
   const uint32_t plane_bytes = dst->nwords * dst->nelems * 8u;
   dst->a_off = offset;
   offset += plane_bytes;
   if (!dst->two_state) {
      dst->b_off = offset;
      offset += plane_bytes;
   }
   else
      dst->b_off = UINT32_MAX;
   isl->state_bytes = offset;

   return (int32_t)idx;
}

static island_ccone_t ccone_clone_for_island(const island_ccone_t *src,
                                             const vlog_island_t *isl)
{
   island_ccone_t dst = *src;
   dst.clk_sig = ccone_find_island_sig(isl, src->clock_decl);

   if (src->nleaves > 0) {
      dst.leaves = xmalloc_array(src->nleaves, sizeof(vlog_node_t));
      memcpy(dst.leaves, src->leaves, src->nleaves * sizeof(vlog_node_t));
   }
   else
      dst.leaves = NULL;

   if (src->nread_decls > 0) {
      dst.read_decls = xmalloc_array(src->nread_decls, sizeof(vlog_node_t));
      dst.sampled_var_decls = xmalloc_array(src->nread_decls,
                                            sizeof(vlog_node_t));
      dst.read_sigs = xmalloc_array(src->nread_decls, sizeof(int32_t));
      memcpy(dst.read_decls, src->read_decls,
             src->nread_decls * sizeof(vlog_node_t));
      memcpy(dst.sampled_var_decls, src->sampled_var_decls,
             src->nread_decls * sizeof(vlog_node_t));
      for (uint32_t i = 0; i < src->nread_decls; i++)
         dst.read_sigs[i] = ccone_find_island_sig(isl, src->read_decls[i]);
   }
   else {
      dst.read_decls = NULL;
      dst.sampled_var_decls = NULL;
      dst.read_sigs = NULL;
   }

   if (src->ndisable_decls > 0) {
      dst.disable_decls = xmalloc_array(src->ndisable_decls,
                                        sizeof(vlog_node_t));
      dst.disable_sigs = xmalloc_array(src->ndisable_decls, sizeof(int32_t));
      memcpy(dst.disable_decls, src->disable_decls,
             src->ndisable_decls * sizeof(vlog_node_t));
      for (uint32_t i = 0; i < src->ndisable_decls; i++)
         dst.disable_sigs[i] = ccone_find_island_sig(isl, src->disable_decls[i]);
   }
   else {
      dst.disable_decls = NULL;
      dst.disable_sigs = NULL;
   }

   if (src->nhists > 0) {
      dst.hists = xmalloc_array(src->nhists, sizeof(island_ccone_hist_t));
      memcpy(dst.hists, src->hists, src->nhists * sizeof(island_ccone_hist_t));
   }
   else
      dst.hists = NULL;

   return dst;
}

static void analyze_ccones(const analyze_ctx_t *ctx, vlog_island_plan_t *plan)
{
   if (vlog_flags(ctx->body) & (VLOG_F_INTERFACE | VLOG_F_CHECKER))
      return;

   // Quick exit when there are no SVA kernel processes at all
   bool any_sva = false;
   for (uint32_t p = 0; p < ctx->nprocs; p++) {
      if (!ctx->procs[p].eligible
          && (ctx->procs[p].eject_reason == IPROC_EJ_SVA_KERNEL
              || ctx->procs[p].eject_reason == IPROC_EJ_SVA_HELPER)) {
         any_sva = true;
         break;
      }
   }
   if (!any_sva)
      return;

   // Count orig_stmt and ident occurrences so for-generate duplicates or
   // sibling generate blocks sharing a label are not aliased
   hash_t *orig_counts = hash_new(32);
   hash_t *ident_counts = hash_new(32);
   for (uint32_t p = 0; p < ctx->nprocs; p++) {
      vlog_node_t orig = ctx->procs[p].orig_stmt;
      if (orig != NULL) {
         uintptr_t cnt = (uintptr_t)hash_get(orig_counts, orig);
         hash_put(orig_counts, orig, (void *)(cnt + 1));
      }
      vlog_node_t reg = orig != NULL ? orig : ctx->procs[p].stmt;
      if (reg != NULL && vlog_kind(reg) == V_ALWAYS && vlog_has_ident(reg)) {
         ident_t id = vlog_ident(reg);
         uintptr_t icnt = (uintptr_t)hash_get(ident_counts, id);
         hash_put(ident_counts, id, (void *)(icnt + 1));
      }
   }

   // Step 1: Index SVA helper processes ($postponed_a*, $tick_sync*, $disable_watch*)
   hash_t *sampled_to_src = hash_new(32);
   hash_t *sampled_to_helper = hash_new(32);
   hash_t *tick_to_helper = hash_new(16);
   hash_t *disable_to_helper = hash_new(32);

   A(island_ccone_helper_t) helpers = AINIT;
   hset_t *helper_stmts = hset_new(32);

   for (uint32_t p = 0; p < ctx->nprocs; p++) {
      const proc_meta_t *pm = &(ctx->procs[p]);
      if (pm->eligible || pm->eject_reason != IPROC_EJ_SVA_HELPER)
         continue;

      vlog_node_t s = pm->stmt;
      if (vlog_kind(s) != V_ALWAYS || !vlog_has_ident(s) || vlog_stmts(s) < 1)
         continue;

      const char *pname = istr(vlog_ident(s));
      if (strncmp(pname, "$postponed_a", 12) == 0) {
         vlog_node_t st = vlog_stmt(s, 0);
         if (vlog_kind(st) == V_SEQ_BLOCK && vlog_stmts(st) >= 1)
            st = vlog_stmt(st, 0);
         if (vlog_kind(st) != V_BASSIGN)
            continue;
         vlog_node_t tgt = vlog_target(st), val = vlog_value(st);
         if (vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
            continue;

         vlog_node_t dst_decl = unwrap_decl(vlog_ref(tgt));
         if (dst_decl == NULL || !vlog_has_ident(dst_decl)
             || strncmp(istr(vlog_ident(dst_decl)), "$sampled.", 9) != 0)
            continue;
         vlog_node_t src_decl = NULL;
         if (vlog_kind(val) == V_REF && vlog_has_ref(val))
            src_decl = unwrap_decl(vlog_ref(val));

         if (src_decl != NULL)
            hash_put(sampled_to_src, dst_decl, src_decl);

         const uint32_t hidx = helpers.count;
         island_ccone_helper_t h = {
            .stmt        = s,
            .orig_stmt   = pm->orig_stmt,
            .kind        = CCONE_HELPER_POSTPONED_SAMPLE,
            .target_decl = dst_decl,
            .source_decl = src_decl,
         };
         APUSH(helpers, h);
         hash_put(sampled_to_helper, dst_decl, (void *)(uintptr_t)(hidx + 1));
         hset_insert(helper_stmts, s);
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

         vlog_node_t tick_decl = unwrap_decl(vlog_ref(tgt));
         if (tick_decl == NULL || !vlog_has_ident(tick_decl)
             || strncmp(istr(vlog_ident(tick_decl)), "$tick", 5) != 0)
            continue;
         vlog_node_t clk_decl = NULL;
         vlog_node_t ctrl = vlog_value(timing);
         if (vlog_kind(ctrl) == V_EVENT_CONTROL && vlog_params(ctrl) == 1) {
            vlog_node_t ev = vlog_param(ctrl, 0);
            if (vlog_kind(ev) == V_EVENT && vlog_kind(vlog_value(ev)) == V_REF
                && vlog_has_ref(vlog_value(ev)))
               clk_decl = unwrap_decl(vlog_ref(vlog_value(ev)));
         }

         const uint32_t hidx = helpers.count;
         island_ccone_helper_t h = {
            .stmt        = s,
            .orig_stmt   = pm->orig_stmt,
            .kind        = CCONE_HELPER_TICK_SYNC,
            .target_decl = tick_decl,
            .source_decl = clk_decl,
         };
         APUSH(helpers, h);
         hash_put(tick_to_helper, tick_decl, (void *)(uintptr_t)(hidx + 1));
         hset_insert(helper_stmts, s);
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

         vlog_node_t dis_decl = unwrap_decl(vlog_ref(tgt));
         if (dis_decl == NULL || !vlog_has_ident(dis_decl)
             || strncmp(istr(vlog_ident(dis_decl)), "$disable", 8) != 0)
            continue;
         const uint32_t hidx = helpers.count;
         island_ccone_helper_t h = {
            .stmt        = s,
            .orig_stmt   = pm->orig_stmt,
            .kind        = CCONE_HELPER_DISABLE_WATCH,
            .target_decl = dis_decl,
         };
         APUSH(helpers, h);
         hash_put(disable_to_helper, dis_decl, (void *)(uintptr_t)(hidx + 1));
         hset_insert(helper_stmts, s);
      }
   }

   // Step 2: Classify eligible module-level concurrent assertions
   A(island_ccone_t) ccones = AINIT;
   hset_t *ccone_stmts = hset_new(32);
   hset_t *ccone_used_sampled = hset_new(32);
   hset_t *ccone_used_ticks = hset_new(16);
   hset_t *ccone_used_disables = hset_new(32);
   hset_t *ccone_engine_disables = hset_new(32);
   hset_t *sampled_decl_seen = hset_new(32);
   A(vlog_node_t) sampled_decls = AINIT;

   for (uint32_t p = 0; p < ctx->nprocs; p++) {
      const proc_meta_t *pm = &(ctx->procs[p]);
      if (pm->eligible || pm->eject_reason != IPROC_EJ_SVA_KERNEL)
         continue;

      vlog_node_t s = pm->stmt;
      if (vlog_kind(s) != V_ALWAYS || vlog_subkind(s) != V_ALWAYS_PLAIN
          || vlog_stmts(s) != 1)
         continue;

      // Skip for-generate duplicates or colliding sibling-generate labels
      if (pm->orig_stmt != NULL
          && (uintptr_t)hash_get(orig_counts, pm->orig_stmt) > 1)
         continue;
      {
         vlog_node_t reg = pm->orig_stmt != NULL ? pm->orig_stmt : pm->stmt;
         if (reg != NULL && vlog_kind(reg) == V_ALWAYS && vlog_has_ident(reg)
             && (uintptr_t)hash_get(ident_counts, vlog_ident(reg)) > 1)
            continue;
      }

      vlog_node_t timing = vlog_stmt(s, 0);
      if (vlog_kind(timing) != V_TIMING || vlog_stmts(timing) < 1)
         continue;

      // Any trailing statements in timing must only clear $disable* flags
      bool trailing_ok = true;
      for (int i = 1; i < vlog_stmts(timing); i++) {
         vlog_node_t ts = vlog_stmt(timing, i);
         if (vlog_kind(ts) != V_BASSIGN || vlog_kind(vlog_value(ts)) != V_NUMBER) {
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
      if (vlog_subkind(astmt) == V_ASSERT_EXPECT
          || vlog_subkind(astmt) == V_ASSERT_PROCEDURAL
          || vlog_subkind(astmt) == V_ASSERT_PROCEDURAL_HOISTED)
         continue;

      vlog_node_t spec = vlog_value(astmt);
      if (vlog_kind(spec) != V_PROP_SPEC || !vlog_has_target(spec))
         continue;

      // Single clock edge on an eligible 1-bit module signal
      vlog_node_t clk_ctrl = vlog_target(spec);
      if (vlog_kind(clk_ctrl) != V_EVENT_CONTROL || vlog_params(clk_ctrl) != 1)
         continue;

      int clk_gsig = -1;
      uint32_t clk_bit = 0;
      bool clk_posedge = false;
      if (!event_to_sig((analyze_ctx_t *)ctx, vlog_param(clk_ctrl, 0),
                        &clk_gsig, &clk_bit, &clk_posedge)
          || clk_bit != 0 || ctx->sigs[clk_gsig].width != 1)
         continue;

      vlog_node_t clock_decl = ctx->sigs[clk_gsig].decl;

      // Identify $tickN waited on by timing (if any)
      vlog_node_t tick_decl = NULL;
      vlog_node_t tctrl = vlog_value(timing);
      if (vlog_kind(tctrl) == V_EVENT_CONTROL && vlog_params(tctrl) == 1) {
         vlog_node_t tev = vlog_param(tctrl, 0);
         if (vlog_kind(tev) == V_EVENT && vlog_subkind(tev) == V_EVENT_LEVEL
             && vlog_kind(vlog_value(tev)) == V_REF
             && vlog_has_ref(vlog_value(tev))) {
            vlog_node_t td = unwrap_decl(vlog_ref(vlog_value(tev)));
            if (ident_starts_with(vlog_ident(td), ident_new("$tick")))
               tick_decl = td;
         }
      }

      // Action blocks must not use $sampled / sampled-value functions
      bool action_has_sampled = false;
      const int nconds = vlog_conds(astmt);
      for (int c = 0; c < nconds && !action_has_sampled; c++)
         vlog_visit(vlog_cond(astmt, c), ccone_scan_action_sampled_cb,
                    &action_has_sampled);
      if (action_has_sampled)
         continue;

      // Property body: unwrap V_SVA_DISABLE, forbid local vars / match items
      vlog_node_t pbody = vlog_value(spec);
      if (vlog_kind(pbody) == V_SVA_OP && vlog_subkind(pbody) == V_SVA_DISABLE)
         pbody = vlog_param(pbody, 0);

      bool has_local = false;
      vlog_visit(pbody, ccone_scan_local_cb, &has_local);
      if (has_local)
         continue;

      ccone_node_list_t leaves = AINIT;
      if (!ccone_collect_leaves(pbody, &leaves)) {
         ACLEAR(leaves);
         continue;
      }

      ccone_expr_ctx_t ec = {
         .ctx            = ctx,
         .sampled_to_src = sampled_to_src,
         .clock_decl     = clock_decl,
         .clk_posedge    = clk_posedge,
         .read_seen      = hset_new(16),
         .hist_seen      = hset_new(8),
         .in_disable     = false,
         .ok             = true,
      };
      for (unsigned i = 0; i < leaves.count && ec.ok; i++)
         ccone_check_expr(&ec, leaves.items[i]);

      if (!ec.ok) {
         ACLEAR(leaves);
         ACLEAR(ec.read_decls);
         ACLEAR(ec.sampled_var_decls);
         ACLEAR(ec.read_gsigs);
         ACLEAR(ec.hists);
         hset_free(ec.read_seen);
         hset_free(ec.hist_seen);
         continue;
      }

      // Check disable iff (if present)
      bool has_disable = vlog_has_left(spec);
      bool disable_in_engine = true;
      vlog_node_t disable_expr = NULL;
      vlog_node_t disable_flag_decl = NULL;
      ccone_expr_ctx_t dc = {
         .ctx            = ctx,
         .sampled_to_src = NULL,
         .clock_decl     = clock_decl,
         .clk_posedge    = clk_posedge,
         .read_seen      = hset_new(8),
         .hist_seen      = hset_new(4),
         .in_disable     = true,
         .ok             = true,
      };

      if (has_disable) {
         vlog_node_t cond = vlog_left(spec);
         if (vlog_kind(cond) == V_BINARY && vlog_subkind(cond) == V_BINARY_LOG_OR
             && vlog_kind(vlog_right(cond)) == V_REF
             && vlog_has_ref(vlog_right(cond))
             && ident_starts_with(vlog_ident(vlog_ref(vlog_right(cond))),
                                  ident_new("$disable"))) {
            disable_flag_decl = unwrap_decl(vlog_ref(vlog_right(cond)));
            cond = vlog_left(cond);
         }
         disable_expr = cond;
         ccone_check_expr(&dc, disable_expr);
         if (dc.ok)
            disable_in_engine = ccone_disable_is_pure_engine(
               ctx, dc.read_gsigs.items, dc.read_gsigs.count);
      }

      if (has_disable && !dc.ok) {
         ACLEAR(leaves);
         ACLEAR(ec.read_decls);
         ACLEAR(ec.sampled_var_decls);
         ACLEAR(ec.read_gsigs);
         ACLEAR(ec.hists);
         hset_free(ec.read_seen);
         hset_free(ec.hist_seen);
         ACLEAR(dc.read_decls);
         ACLEAR(dc.sampled_var_decls);
         ACLEAR(dc.read_gsigs);
         ACLEAR(dc.hists);
         hset_free(dc.read_seen);
         hset_free(dc.hist_seen);
         continue;
      }

      // Match owning island (for plan->islands[])
      int32_t island_idx = -1;
      if (plan->nislands == 1) {
         island_idx = 0;
      }
      else if (plan->nislands > 1) {
         int32_t candidate = -1;
         bool conflict = false;
         for (uint32_t k = 0; k < plan->nislands; k++) {
            if (ccone_find_island_sig(plan->islands[k], clock_decl) >= 0) {
               candidate = (int32_t)k;
               break;
            }
         }
         for (uint32_t r = 0; r < ec.read_decls.count && !conflict; r++) {
            for (uint32_t k = 0; k < plan->nislands; k++) {
               if (ccone_find_island_sig(plan->islands[k],
                                         ec.read_decls.items[r]) >= 0) {
                  if (candidate < 0)
                     candidate = (int32_t)k;
                  else if (candidate != (int32_t)k)
                     conflict = true;
               }
            }
         }
         if (!conflict)
            island_idx = candidate >= 0 ? candidate : 0;
      }

      vlog_node_t tick_sync_stmt = NULL;
      if (tick_decl != NULL) {
         uintptr_t hidx = (uintptr_t)hash_get(tick_to_helper, tick_decl);
         if (hidx > 0)
            tick_sync_stmt = helpers.items[hidx - 1].stmt;
         hset_insert(ccone_used_ticks, tick_decl);
      }

      vlog_node_t disable_watch_stmt = NULL;
      if (disable_flag_decl != NULL) {
         uintptr_t hidx = (uintptr_t)hash_get(disable_to_helper,
                                              disable_flag_decl);
         if (hidx > 0)
            disable_watch_stmt = helpers.items[hidx - 1].stmt;
         hset_insert(ccone_used_disables, disable_flag_decl);
         if (disable_in_engine)
            hset_insert(ccone_engine_disables, disable_flag_decl);
      }

      for (uint32_t r = 0; r < ec.read_decls.count; r++) {
         vlog_node_t rd = ec.read_decls.items[r];
         vlog_node_t sv = ec.sampled_var_decls.items[r];
         if (sv != NULL)
            hset_insert(ccone_used_sampled, sv);
         if (!hset_contains(sampled_decl_seen, rd)) {
            hset_insert(sampled_decl_seen, rd);
            APUSH(sampled_decls, rd);
         }
      }

      const uint32_t cidx = ccones.count;
      int32_t *read_sigs = ec.read_decls.count > 0
         ? xmalloc_array(ec.read_decls.count, sizeof(int32_t)) : NULL;
      for (uint32_t r = 0; r < ec.read_decls.count; r++)
         read_sigs[r] = -1;
      int32_t *disable_sigs = dc.read_decls.count > 0
         ? xmalloc_array(dc.read_decls.count, sizeof(int32_t)) : NULL;
      for (uint32_t r = 0; r < dc.read_decls.count; r++)
         disable_sigs[r] = -1;

      const bool has_pass =
         (nconds > 0 && vlog_stmts(vlog_cond(astmt, 0)) > 0);

      island_ccone_t cc = {
         .stmt               = s,
         .orig_stmt          = pm->orig_stmt,
         .assert_stmt        = astmt,
         .proc_idx           = p,
         .proc_id            = ENGINE_PROC_CCONE_BASE + cidx + 1,
         .clock_decl         = clock_decl,
         .clk_sig            = -1,
         .clk_posedge        = clk_posedge,
         .leaves             = leaves.items,
         .nleaves            = leaves.count,
         .read_decls         = ec.read_decls.items,
         .sampled_var_decls  = ec.sampled_var_decls.items,
         .read_sigs          = read_sigs,
         .nread_decls        = ec.read_decls.count,
         .has_disable        = has_disable,
         .disable_in_engine  = disable_in_engine,
         .disable_expr       = disable_expr,
         .disable_flag_decl  = disable_flag_decl,
         .disable_decls      = dc.read_decls.items,
         .disable_sigs       = disable_sigs,
         .ndisable_decls     = dc.read_decls.count,
         .hists              = ec.hists.items,
         .nhists             = ec.hists.count,
         .has_history        = ec.hists.count > 0,
         .is_cover           = (ak == V_COVER),
         .is_assume          = (ak == V_ASSUME),
         .has_pass_action    = has_pass,
         .tick_sync_stmt     = tick_sync_stmt,
         .disable_watch_stmt = disable_watch_stmt,
         .island_idx         = island_idx,
      };
      APUSH(ccones, cc);
      hset_insert(ccone_stmts, s);

      ACLEAR(ec.read_gsigs);
      hset_free(ec.read_seen);
      hset_free(ec.hist_seen);
      ACLEAR(dc.sampled_var_decls);
      ACLEAR(dc.read_gsigs);
      ACLEAR(dc.hists);
      hset_free(dc.read_seen);
      hset_free(dc.hist_seen);
   }

   // Step 3: Check which helpers are ONLY needed by eligible C-cones
   // (or are dead orphans from untaken if-generate branches).
   if (ccones.count > 0 || helpers.count > 0) {
      ccone_kernel_use_t ku = {
         .used_sampled  = hset_new(32),
         .used_ticks    = hset_new(16),
         .used_disables = hset_new(32),
      };

      for (uint32_t p = 0; p < ctx->nprocs; p++) {
         vlog_node_t s = ctx->procs[p].stmt;
         if (hset_contains(helper_stmts, s))
            continue;
         if (hset_contains(ccone_stmts, s)) {
            // Still scan action blocks of C-cones (defensive; already checked)
            vlog_node_t timing = vlog_stmt(s, 0);
            vlog_node_t astmt = vlog_stmt(timing, 0);
            for (int c = 0; c < vlog_conds(astmt); c++)
               vlog_visit(vlog_cond(astmt, c), ccone_scan_kernel_use_cb, &ku);
            continue;
         }
         vlog_visit(s, ccone_scan_kernel_use_cb, &ku);
      }

      // Also scan any non-expanded generate blocks, external statements,
      // submodule connections, and decl initializers/functions.
      for (uint32_t i = 0; i < ctx->gen_ext_stmts.count; i++)
         vlog_visit(ctx->gen_ext_stmts.items[i], ccone_scan_kernel_use_cb, &ku);

      const int nbody_stmts = vlog_stmts(ctx->body);
      for (int i = 0; i < nbody_stmts; i++) {
         vlog_node_t s = vlog_stmt(ctx->body, i);
         const vlog_kind_t k = vlog_kind(s);
         if (k == V_INST_LIST)
            vlog_visit(s, ccone_scan_kernel_use_cb, &ku);
         else if ((k == V_GEN_BLOCK || k == V_IF_GENERATE || k == V_FOR_GENERATE)
                  && (ctx->expanded_gens == NULL
                      || !hset_contains(ctx->expanded_gens, s)))
            vlog_visit(s, ccone_scan_kernel_use_cb, &ku);
      }

      const int nbody_decls = vlog_decls(ctx->body);
      for (int i = 0; i < nbody_decls; i++) {
         vlog_node_t d = vlog_decl(ctx->body, i);
         const vlog_kind_t dk = vlog_kind(d);
         if ((dk == V_NET_DECL || dk == V_VAR_DECL) && vlog_has_value(d))
            vlog_visit(vlog_value(d), ccone_scan_kernel_use_cb, &ku);
         else if (dk == V_FUNC_DECL || dk == V_TASK_DECL
                  || dk == V_CLASS_DECL)
            vlog_visit(d, ccone_scan_kernel_use_cb, &ku);
      }

      uint32_t rep_id = 0;
      for (uint32_t i = 0; i < helpers.count; i++) {
         island_ccone_helper_t *h = &(helpers.items[i]);
         if (h->orig_stmt != NULL
             && (uintptr_t)hash_get(orig_counts, h->orig_stmt) > 1)
            continue;
         vlog_node_t hreg = h->orig_stmt != NULL ? h->orig_stmt : h->stmt;
         if (hreg != NULL && vlog_has_ident(hreg)
             && (uintptr_t)hash_get(ident_counts, vlog_ident(hreg)) > 1)
            continue;

         bool repl = false;
         bool orphan = false;
         switch (h->kind) {
         case CCONE_HELPER_POSTPONED_SAMPLE:
            if (!hset_contains(ku.used_sampled, h->target_decl)) {
               if (h->source_decl != NULL
                   && hset_contains(ccone_used_sampled, h->target_decl))
                  repl = true;
               else if (!hset_contains(ccone_used_sampled, h->target_decl)) {
                  repl = true;
                  orphan = true;
               }
            }
            break;
         case CCONE_HELPER_TICK_SYNC:
            if (!hset_contains(ku.used_ticks, h->target_decl)) {
               if (hset_contains(ccone_used_ticks, h->target_decl))
                  repl = true;
               else {
                  repl = true;
                  orphan = true;
               }
            }
            break;
         case CCONE_HELPER_DISABLE_WATCH:
            if (!hset_contains(ku.used_disables, h->target_decl)) {
               if (hset_contains(ccone_engine_disables, h->target_decl))
                  repl = true;
               else if (!hset_contains(ccone_used_disables, h->target_decl)) {
                  repl = true;
                  orphan = true;
               }
            }
            break;
         }
         h->replaceable = repl;
         h->dead_orphan = orphan;
         if (repl)
            h->proc_id = ENGINE_PROC_HELPER_BASE + (++rep_id);
      }

      hset_free(ku.used_sampled);
      hset_free(ku.used_ticks);
      hset_free(ku.used_disables);
   }

   // If a module has eligible C-cones but zero RTL islands (e.g. wrapper
   // modules with ASSERT_KNOWN on ports/submodules), create a checker-only
   // island so the island runtime can evaluate its C-cones and retire helpers.
   if (plan->nislands == 0 && ccones.count > 0) {
      vlog_island_t *isl = xcalloc(sizeof(vlog_island_t));
      isl->mod_name = vlog_has_ident2(ctx->body)
         ? vlog_ident2(ctx->body) : vlog_ident(ctx->body);
      isl->body_name = vlog_ident(ctx->body);
      isl->island_id = 0;
      isl->gen_orig_map = ctx->gen_orig_map;
      isl->header_bytes = 8u;
      isl->state_bytes = 8u;

      plan->islands = xcalloc_array(1, sizeof(vlog_island_t *));
      plan->islands[0] = isl;
      plan->nislands = 1;

      for (uint32_t i = 0; i < ccones.count; i++)
         ccones.items[i].island_idx = 0;
   }

   plan->ccones = ccones.items;
   plan->nccones = ccones.count;
   plan->ccone_helpers = helpers.items;
   plan->nccone_helpers = helpers.count;
   plan->sampled_decls = sampled_decls.items;
   plan->nsampled_decls = sampled_decls.count;

   // Step 4: Populate per-island C-cones, helpers, and sampled flags
   for (uint32_t k = 0; k < plan->nislands; k++) {
      vlog_island_t *isl = plan->islands[k];
      A(island_ccone_t) ic = AINIT;
      A(vlog_node_t) isamp = AINIT;
      hset_t *isamp_seen = hset_new(16);
      hset_t *ihelper_stmts = hset_new(16);

      for (uint32_t i = 0; i < plan->nccones; i++) {
         const island_ccone_t *c = &(plan->ccones[i]);
         if (c->island_idx != (int32_t)k)
            continue;

         // Ensure C-cone clock, sampled reads, and disable signals exist in
         // the owning island as read-only inputs if not already present.
         (void)ccone_ensure_island_sig(ctx, plan, k, c->clock_decl, true);
         for (uint32_t r = 0; r < c->nread_decls; r++)
            (void)ccone_ensure_island_sig(ctx, plan, k, c->read_decls[r], false);
         for (uint32_t r = 0; r < c->ndisable_decls; r++)
            (void)ccone_ensure_island_sig(ctx, plan, k, c->disable_decls[r],
                                          false);

         island_ccone_t cloned = ccone_clone_for_island(c, isl);
         APUSH(ic, cloned);

         for (uint32_t r = 0; r < cloned.nread_decls; r++) {
            if (cloned.read_sigs[r] >= 0)
               isl->sigs[cloned.read_sigs[r]].sampled = true;
            if (!hset_contains(isamp_seen, cloned.read_decls[r])) {
               hset_insert(isamp_seen, cloned.read_decls[r]);
               APUSH(isamp, cloned.read_decls[r]);
            }
         }
         if (c->tick_sync_stmt != NULL)
            hset_insert(ihelper_stmts, c->tick_sync_stmt);
         if (c->disable_watch_stmt != NULL && c->disable_in_engine)
            hset_insert(ihelper_stmts, c->disable_watch_stmt);
      }

      A(island_ccone_helper_t) ih = AINIT;
      for (uint32_t i = 0; i < plan->nccone_helpers; i++) {
         const island_ccone_helper_t *h = &(plan->ccone_helpers[i]);
         bool match = hset_contains(ihelper_stmts, h->stmt);
         if (!match && h->kind == CCONE_HELPER_POSTPONED_SAMPLE
             && h->source_decl != NULL
             && hset_contains(isamp_seen, h->source_decl))
            match = true;
         if (match)
            APUSH(ih, *h);
      }

      isl->ccones = ic.items;
      isl->nccones = ic.count;
      isl->ccone_helpers = ih.items;
      isl->nccone_helpers = ih.count;
      isl->sampled_decls = isamp.items;
      isl->nsampled_decls = isamp.count;

      hset_free(isamp_seen);
      hset_free(ihelper_stmts);
   }

   hash_free(orig_counts);
   hash_free(ident_counts);
   hash_free(sampled_to_src);
   hash_free(sampled_to_helper);
   hash_free(tick_to_helper);
   hash_free(disable_to_helper);
   hset_free(helper_stmts);
   hset_free(ccone_stmts);
   hset_free(ccone_used_sampled);
   hset_free(ccone_used_ticks);
   hset_free(ccone_used_disables);
   hset_free(ccone_engine_disables);
   hset_free(sampled_decl_seen);
}

static vlog_island_plan_t *island_analyze(vlog_node_t body, bool is_mixed,
                                          bool flat, bool no_assert_report)
{
   assert(vlog_kind(body) == V_INST_BODY);

   if (body != last_analyzed_body) {
      last_analyzed_body = body;
      last_analyzed_is_mixed = is_mixed;
   }

   if (vlog_flags(body) & VLOG_F_INTERFACE) {
      vlog_island_plan_t *plan = xcalloc(sizeof(vlog_island_plan_t));
      plan->mod_name = vlog_has_ident2(body) ? vlog_ident2(body) : vlog_ident(body);
      plan->body_name = vlog_ident(body);
      plan->has_mixed_ports = is_mixed;
      return plan;
   }

   analyze_ctx_t ctx = {
      .body             = body,
      .is_mixed         = is_mixed,
      .flat             = flat,
      .no_assert_report = no_assert_report,
   };

   collect_module_sigs(&ctx);
   expand_module_generates(&ctx);
   prescan_external_and_drivers(&ctx);
   prescan_forces(&ctx);
   check_all_procs(&ctx);
   if (flat) {
      check_init_procs(&ctx);
      check_delayed_nbas(&ctx);
      check_tri_pull_procs(&ctx);
   }
   resolve_multi_drivers(&ctx);

   const uint32_t nislands = partition_islands(&ctx);

   vlog_island_plan_t *plan = xcalloc(sizeof(vlog_island_plan_t));
   plan->mod_name = vlog_has_ident2(body) ? vlog_ident2(body) : vlog_ident(body);
   plan->body_name = vlog_ident(body);
   plan->has_mixed_ports = is_mixed;
   plan->nislands = nislands;
   plan->n_total_procs = ctx.nprocs;
   plan->gen_orig_map = ctx.gen_orig_map;

   if (nislands > 0) {
      plan->islands = xcalloc_array(nislands, sizeof(vlog_island_t *));
      for (uint32_t i = 0; i < nislands; i++)
         plan->islands[i] = build_island(&ctx, i);
   }

   analyze_ccones(&ctx, plan);

   A(island_ejected_proc_t) ej = AINIT;
   for (uint32_t i = 0; i < ctx.nprocs; i++) {
      if (ctx.procs[i].eligible) {
         plan->n_fused_procs++;
         if (ctx.procs[i].kind == IPROC_REPORT)
            plan->n_report_procs++;
      }
      else if (!ctx.procs[i].elided_pull_proc) {
         island_ejected_proc_t ep = {
            .stmt   = ctx.procs[i].stmt,
            .reason = ctx.procs[i].eject_reason,
         };
         APUSH(ej, ep);
         plan->proc_eject_counts[ep.reason]++;
      }
   }
   plan->ejected_procs = ej.items;
   plan->nejected_procs = ej.count;

   for (uint32_t i = 0; i < ctx.nsigs; i++) {
      if (ctx.sigs[i].is_external && ctx.sigs[i].eject_reason != ISIG_EJ_NONE) {
         plan->n_ejected_sigs++;
         plan->sig_eject_counts[ctx.sigs[i].eject_reason]++;
      }
   }

   if (flat) {
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts && ctx.expanded_gens != NULL; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (!hset_contains(ctx.expanded_gens, s))
            continue;
         plan->expanded_gens = xrealloc_array(plan->expanded_gens,
                                              plan->nexpanded_gens + 1,
                                              sizeof(vlog_node_t));
         plan->expanded_gens[plan->nexpanded_gens++] = s;
      }
      plan->ngen_ext_stmts = ctx.gen_ext_stmts.count;
      plan->gen_ext_stmts = ctx.gen_ext_stmts.items;
      ctx.gen_ext_stmts.items = NULL;
      ctx.gen_ext_stmts.count = 0;
   }

   for (uint32_t i = 0; i < ctx.nprocs; i++) {
      ACLEAR(ctx.procs[i].reads);
      ACLEAR(ctx.procs[i].writes);
      ACLEAR(ctx.procs[i].write_ranges);
      ACLEAR(ctx.procs[i].dly_writes);
   }
   ACLEAR(ctx.gen_procs);
   ACLEAR(ctx.gen_ext_stmts);
   ACLEAR(ctx.replays);
   ACLEAR(ctx.ff_staged);
   if (ctx.expanded_gens != NULL)
      hset_free(ctx.expanded_gens);
   if (ctx.init_stmts != NULL)
      hset_free(ctx.init_stmts);
   free(ctx.procs);
   free(ctx.sigs);
   hash_free(ctx.decl_map);

   return plan;
}

vlog_island_plan_t *vlog_island_analyze_ex(vlog_node_t body, bool is_mixed,
                                           bool flat, bool no_assert_report)
{
   return island_analyze(body, is_mixed, flat, no_assert_report);
}

vlog_island_plan_t *vlog_island_analyze(vlog_node_t body, bool is_mixed)
{
   return island_analyze(body, is_mixed, false, false);
}

// Analysis for --sv-engine=fast: all eligible processes in one island
// whatever its size, with the bit ranges each process writes and reads
vlog_island_plan_t *vlog_island_analyze_flat(vlog_node_t body, bool is_mixed)
{
   return island_analyze(body, is_mixed, true, false);
}

static void imm_assert_scan_cb(vlog_node_t v, void *ctx)
{
   bool *found = ctx;
   if (*found)
      return;
   const vlog_kind_t k = vlog_kind(v);
   if ((k == V_ASSERT || k == V_ASSUME || k == V_COVER)
       && vlog_subkind(v) == V_ASSERT_SIMPLE
       && (!vlog_has_value(v) || vlog_kind(vlog_value(v)) != V_PROP_SPEC))
      *found = true;
}

bool vlog_island_stmt_has_imm_assert(vlog_node_t s)
{
   bool found = false;
   if (s != NULL)
      vlog_visit(s, imm_assert_scan_cb, &found);
   return found;
}

static void gen_ccone_collect_ext_sig_cb(vlog_node_t v, void *user)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   analyze_ctx_t *ctx = user;
   vlog_node_t d = unwrap_decl(vlog_ref(v));
   if (d == NULL)
      return;
   const vlog_kind_t k = vlog_kind(d);
   if (k != V_NET_DECL && k != V_VAR_DECL)
      return;
   if (find_sig_idx(ctx, d) >= 0)
      return;

   uint32_t idx = ctx->nsigs++;
   if (idx >= ctx->cap_sigs) {
      ctx->cap_sigs = MAX(16u, ctx->cap_sigs * 2u);
      ctx->sigs = xrealloc_array(ctx->sigs, ctx->cap_sigs, sizeof(sig_meta_t));
   }

   sig_meta_t *s = &(ctx->sigs[idx]);
   memset(s, 0, sizeof(*s));
   s->decl = d;
   s->name = vlog_ident(d);
   s->is_external = true;
   hash_put(ctx->decl_map, d, (void *)(uintptr_t)(idx + 1));

   if (sig_type_is_nettype(d)) {
      s->eligible = false;
      mark_sig_external(s, ISIG_EJ_NETTYPE);
   }
   else {
      island_sig_eject_reason_t r = ISIG_EJ_NONE;
      if (check_sig_type_eligible(d, &s->width, &s->nelems, &s->two_state, &r))
         s->eligible = true;
      else {
         s->eligible = false;
         mark_sig_external(s, r);
      }
   }
}

// C-cone-only analysis for an unexpanded generate body (VLOG_F_GEN_BODY):
// collects local and parent-scope signals referenced by SVA assertions and
// their helpers, classifies C-cones, and builds a single checker-only island.
vlog_island_plan_t *vlog_island_analyze_gen_ccones(vlog_node_t body)
{
   if (body == NULL || (vlog_flags(body) & (VLOG_F_INTERFACE | VLOG_F_CHECKER)))
      return NULL;

   analyze_ctx_t ctx = {
      .body      = body,
      .gen_ccone = true,
   };

   collect_module_sigs(&ctx);

   const int nstmts = vlog_stmts(body);
   A(proc_meta_t) procs = AINIT;
   bool any_sva = false;

   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      const vlog_kind_t sk = vlog_kind(s);
      if (sk != V_ALWAYS && sk != V_ASSIGN && sk != V_INITIAL && sk != V_FINAL)
         continue;

      island_proc_eject_reason_t reason = IPROC_EJ_UNSUPPORTED_STMT;
      if (sk == V_ALWAYS) {
         if (vlog_has_ident(s)) {
            const char *pname = istr(vlog_ident(s));
            if (strncmp(pname, "$postponed_a", 12) == 0
                || strncmp(pname, "$tick_sync", 10) == 0
                || strncmp(pname, "$disable_watch", 14) == 0)
               reason = IPROC_EJ_SVA_HELPER;
         }
         if (reason == IPROC_EJ_UNSUPPORTED_STMT
             && vlog_subkind(s) == V_ALWAYS_PLAIN && vlog_stmts(s) == 1) {
            vlog_node_t t = vlog_stmt(s, 0);
            if (vlog_kind(t) == V_TIMING && vlog_stmts(t) >= 1) {
               const vlog_kind_t ak = vlog_kind(vlog_stmt(t, 0));
               if (ak == V_ASSERT || ak == V_ASSUME || ak == V_COVER) {
                  reason = IPROC_EJ_SVA_KERNEL;
                  any_sva = true;
               }
            }
         }
         if (reason == IPROC_EJ_SVA_HELPER || reason == IPROC_EJ_SVA_KERNEL)
            vlog_visit(s, gen_ccone_collect_ext_sig_cb, &ctx);
      }

      proc_meta_t pm = {
         .stmt         = s,
         .orig_stmt    = s,
         .eligible     = false,
         .eject_reason = reason,
         .island_idx   = -1,
         .clk_sig_idx  = -1,
         .rst_sig_idx  = -1,
      };
      APUSH(procs, pm);
   }

   ctx.procs = procs.items;
   ctx.nprocs = procs.count;

   vlog_island_plan_t *plan = NULL;
   if (any_sva) {
      plan = xcalloc(sizeof(vlog_island_plan_t));
      plan->mod_name = vlog_has_ident2(body) ? vlog_ident2(body)
                                             : vlog_ident(body);
      plan->body_name = vlog_ident(body);
      plan->n_total_procs = ctx.nprocs;
      analyze_ccones(&ctx, plan);
      if (plan->nccones == 0 || plan->nislands == 0) {
         vlog_island_plan_free(plan);
         plan = NULL;
      }
   }

   free(ctx.procs);
   free(ctx.sigs);
   hash_free(ctx.decl_map);

   return plan;
}

// --2state=islands: the processes the shared (flat) analysis finds eligible.
// A statement of an ordinary body is found by its node; the processes of a
// generate block are lowered from copies of the statement the analysis
// expanded, so they are found by name within the module that owns the block
static hset_t    *kernel_stmts;
static hash_t    *kernel_gen;
static hset_t    *kernel_rtl_only;
static hset_t    *kernel_comb0;
static nvc_lock_t kernel_lock = 0;

static void note_two_state_proc(ident_t root, const island_proc_t *ip)
{
   SCOPED_LOCK(kernel_lock);

   if (kernel_stmts == NULL)
      kernel_stmts = hset_new(64);

   hset_insert(kernel_stmts, ip->stmt);
   if (ip->orig_stmt != NULL)
      hset_insert(kernel_stmts, ip->orig_stmt);

   if (ip->from_gen && ip->orig_stmt != NULL && vlog_has_ident(ip->orig_stmt)) {
      if (kernel_gen == NULL)
         kernel_gen = hash_new(16);
      hset_t *set = hash_get(kernel_gen, root);
      if (set == NULL) {
         set = hset_new(16);
         hash_put(kernel_gen, root, set);
      }
      hset_insert(set, vlog_ident(ip->orig_stmt));
   }
}

bool vlog_island_kernel_two_state(vlog_node_t stmt, ident_t root)
{
   SCOPED_LOCK(kernel_lock);

   if (kernel_stmts != NULL && hset_contains(kernel_stmts, stmt))
      return true;

   if (kernel_gen == NULL || root == NULL || !vlog_has_ident(stmt))
      return false;

   hset_t *set = hash_get(kernel_gen, root);
   return set != NULL && hset_contains(set, vlog_ident(stmt));
}

bool vlog_island_comb0_var(vlog_node_t decl)
{
   SCOPED_LOCK(kernel_lock);
   return kernel_comb0 != NULL && hset_contains(kernel_comb0, decl);
}

bool vlog_island_rtl_only_var(vlog_node_t decl)
{
   SCOPED_LOCK(kernel_lock);
   return kernel_rtl_only != NULL && hset_contains(kernel_rtl_only, decl);
}

hset_t *vlog_island_rtl_only_decls(vlog_node_t body, bool is_mixed)
{
   vlog_island_plan_t *plan = vlog_island_analyze_flat(body, is_mixed);
   hset_t *set = hset_new(64);

   for (uint32_t i = 0; i < plan->nislands; i++) {
      const vlog_island_t *isl = plan->islands[i];

      // Every process the shared analysis finds eligible, whichever engine
      // ends up running it (an engine leaves some to the kernel)
      for (uint32_t j = 0; j < isl->nprocs; j++) {
         if (isl->procs[j].kind != IPROC_REPORT)
            note_two_state_proc(vlog_ident(body), &(isl->procs[j]));
      }

      // A variable a continuous assignment drives takes its value from
      // the driver, which has an event when the simulation starts like
      // that of a net: only the start value of a variable has none
      bool *assigned LOCAL = xcalloc_array(isl->nsigs, sizeof(bool));
      for (uint32_t j = 0; j < isl->nprocs; j++) {
         const island_proc_t *ip = &(isl->procs[j]);
         if (ip->kind == IPROC_ASSIGN) {
            for (uint32_t k = 0; k < ip->nwrites; k++) {
               if (ip->writes[k] < isl->nsigs)
                  assigned[ip->writes[k]] = true;
            }
         }
      }

      // The variables an always_comb block writes: the first value the
      // block gives them is an event even though they start at zero
      bool *comb0 LOCAL = xcalloc_array(isl->nsigs, sizeof(bool));
      for (uint32_t j = 0; j < isl->nprocs; j++) {
         const island_proc_t *ip = &(isl->procs[j]);
         if (island_proc_always_comb(ip)) {
            for (uint32_t k = 0; k < ip->nwrites; k++) {
               if (ip->writes[k] < isl->nsigs)
                  comb0[ip->writes[k]] = true;
            }
         }
      }

      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const island_sig_t *s = &(isl->sigs[j]);
         if (s->rtl_only && !assigned[j] && s->gen_path == NULL
             && s->decl != NULL && vlog_kind(s->decl) == V_VAR_DECL) {
            hset_insert(set, s->decl);

            SCOPED_LOCK(kernel_lock);
            if (kernel_rtl_only == NULL)
               kernel_rtl_only = hset_new(64);
            hset_insert(kernel_rtl_only, s->decl);

            if (comb0[j]) {
               if (kernel_comb0 == NULL)
                  kernel_comb0 = hset_new(64);
               hset_insert(kernel_comb0, s->decl);
            }
         }
      }
   }

   vlog_island_plan_free(plan);
   return set;
}

void vlog_island_plan_free(vlog_island_plan_t *plan)
{
   if (plan == NULL)
      return;

   for (uint32_t i = 0; i < plan->nislands; i++) {
      vlog_island_t *isl = plan->islands[i];
      for (uint32_t j = 0; j < isl->nprocs; j++) {
         free(isl->procs[j].reads);
         free(isl->procs[j].writes);
         free(isl->procs[j].dly_writes);
         free(isl->procs[j].arm_snap);
         free(isl->procs[j].arm_plane);
         free(isl->procs[j].arm_sig);
         free(isl->procs[j].arm_init);
         free(isl->procs[j].arm_lo);
         free(isl->procs[j].arm_hi);
         free(isl->procs[j].wranges);
         free(isl->procs[j].rranges);
         free(isl->procs[j].arm_mask);
         free(isl->procs[j].guard_sig);
         free(isl->procs[j].guard_snap);
         free(isl->procs[j].guard_plane);
         free(isl->procs[j].guard_expr);
         free(isl->procs[j].guard_mask);
         free(isl->procs[j].guard_init);
         free(isl->procs[j].rep_sig);
         free(isl->procs[j].rep_lo);
         free(isl->procs[j].rep_hi);
      }
      for (uint32_t j = 0; j < isl->ndomains; j++) {
         free(isl->domains[j].ff_procs);
         free(isl->domains[j].report_procs);
      }
      for (uint32_t j = 0; j < isl->nccones; j++)
         ccone_free_fields(&(isl->ccones[j]));
      free(isl->ccones);
      free(isl->ccone_helpers);
      free(isl->sampled_decls);
      free(isl->sigs);
      free(isl->procs);
      free(isl->domains);
      free(isl->topo_order);
      free(isl->copies);
      free(isl->replays);
      free(isl->ff_staged);
      free(isl);
   }

   for (uint32_t i = 0; i < plan->nccones; i++)
      ccone_free_fields(&(plan->ccones[i]));
   free(plan->ccones);
   free(plan->ccone_helpers);
   free(plan->sampled_decls);
   free(plan->islands);
   free(plan->ejected_procs);
   free(plan->expanded_gens);
   free(plan->gen_ext_stmts);
   hash_free(plan->gen_orig_map);
   free(plan);
}

vlog_node_t vlog_island_orig_node(const vlog_island_t *isl, vlog_node_t v)
{
   if (isl == NULL || isl->gen_orig_map == NULL || v == NULL)
      return NULL;
   return hash_get((hash_t *)isl->gen_orig_map, v);
}

void vlog_island_dump(const vlog_island_plan_t *plan)
{
   printf("ISLAND_MODULE %s (%s): islands=%u procs=%u/%u ejected_procs=%u "
          "ejected_sigs=%u",
          istr(plan->mod_name), istr(plan->body_name), plan->nislands,
          plan->n_fused_procs, plan->n_total_procs, plan->nejected_procs,
          plan->n_ejected_sigs);
   if (plan->nccones > 0 || plan->nccone_helpers > 0) {
      uint32_t n_rep_helpers = 0;
      for (uint32_t i = 0; i < plan->nccone_helpers; i++) {
         if (plan->ccone_helpers[i].replaceable)
            n_rep_helpers++;
      }
      printf(" ccone=%u ccone_helpers=%u sampled=%u",
             plan->nccones, n_rep_helpers, plan->nsampled_decls);
   }
   printf("\n");

   for (uint32_t i = 0; i < plan->nislands; i++) {
      const vlog_island_t *isl = plan->islands[i];
      uint32_t n_two_state = 0, n_nba_logs = 0;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         if (isl->sigs[j].two_state)
            n_two_state++;
         if (isl->sigs[j].glitch_off != 0)
            n_nba_logs++;
      }
      printf("  ISLAND %u: assign=%u comb=%u ff=%u domains=%u topo_levels=%u "
             "comb_sccs=%u sigs(int=%u in=%u out=%u inout=%u clk=%u rst=%u) "
             "state_bytes=%u two_state=%u/%u nba_logs=%u",
             isl->island_id, isl->n_assign, isl->n_comb, isl->n_ff,
             isl->ndomains, isl->comb_levels, isl->comb_sccs,
             isl->n_internal_sigs, isl->n_boundary_in, isl->n_boundary_out,
             isl->n_boundary_inout, isl->n_clock_sigs, isl->n_reset_sigs,
             isl->state_bytes, n_two_state, isl->nsigs, n_nba_logs);
      if (isl->n_report > 0)
         printf(" report=%u", isl->n_report);
      if (isl->n_report_dead > 0)
         printf(" report_dead=%u", isl->n_report_dead);
      if (isl->nccones > 0) {
         uint32_t n_rep_helpers = 0;
         for (uint32_t h = 0; h < isl->nccone_helpers; h++) {
            if (isl->ccone_helpers[h].replaceable)
               n_rep_helpers++;
         }
         printf(" ccone=%u ccone_helpers=%u sampled=%u",
                isl->nccones, n_rep_helpers, isl->nsampled_decls);
      }
      printf("\n");

      for (uint32_t d = 0; d < isl->ndomains; d++) {
         const island_domain_t *dom = &(isl->domains[d]);
         const char *clk_name = istr(isl->sigs[dom->clk_sig].name);
         const char *clk_edge = dom->clk_posedge ? "posedge" : "negedge";
         if (dom->rst_sig >= 0) {
            const char *rst_name = istr(isl->sigs[dom->rst_sig].name);
            const char *rst_edge = dom->rst_posedge ? "posedge" : "negedge";
            printf("    DOMAIN %u: clk=%s", d, clk_name);
            if (dom->clk_bit != 0 || isl->sigs[dom->clk_sig].width > 1)
               printf("[%u]", dom->clk_bit);
            printf("(%s) rst=%s", clk_edge, rst_name);
            if (dom->rst_bit != 0 || isl->sigs[dom->rst_sig].width > 1)
               printf("[%u]", dom->rst_bit);
            printf("(%s) ff=%u", rst_edge, dom->nff_procs);
         }
         else {
            printf("    DOMAIN %u: clk=%s", d, clk_name);
            if (dom->clk_bit != 0 || isl->sigs[dom->clk_sig].width > 1)
               printf("[%u]", dom->clk_bit);
            printf("(%s) rst=none ff=%u", clk_edge, dom->nff_procs);
         }
         if (dom->nreport_procs > 0)
            printf(" report=%u", dom->nreport_procs);
         printf("\n");
      }
   }

   if (plan->nejected_procs > 0) {
      printf("  EJECTED_PROCS:");
      for (int r = 1; r < IPROC_EJ_MAX; r++) {
         if (plan->proc_eject_counts[r] > 0)
            printf(" %s=%u", vlog_island_proc_eject_str(r),
                   plan->proc_eject_counts[r]);
      }
      printf("\n");
   }

   if (plan->n_ejected_sigs > 0) {
      printf("  EJECTED_SIGS:");
      for (int r = 1; r < ISIG_EJ_MAX; r++) {
         if (plan->sig_eject_counts[r] > 0)
            printf(" %s=%u", vlog_island_sig_eject_str(r),
                   plan->sig_eject_counts[r]);
      }
      printf("\n");
   }
}
