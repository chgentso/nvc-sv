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

#include "formal/sva-nfa.h"

#include "diag.h"
#include "formal/buchi.h"
#include "formal/sva-lvar.h"
#include "formal/temp-nfa.h"
#include "ident.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LEAVES 8
#define MAX_NFA_STATES 64
#define MAX_DFA_STATES 1024
#define MAX_PA_STATES 1024

#define MAX_CLOCKS 8

typedef struct {
   vlog_node_t *leaves;
   int         *leaf_edge_clk;  // >= 0 for clock-edge leaves
   int          nleaves;
   int          nvals;

   vlog_node_t  clks[MAX_CLOCKS];
   int          nclks;
   int          root_clk;
   int          edge_leaf[MAX_CLOCKS];
   bool         multiclock;
   bool         cover_seq;

   struct {
      vlog_node_t node;
      int         clk;
   } *node_clks;
   int nnode_clks;

   vlog_node_t  clock_expr;
   vlog_node_t  clock_enable;

   vlog_node_t *sampled_decl;
   vlog_node_t *sampled_expr;
   int          nsampled;

   struct {
      vlog_node_t expr;
      vlog_node_t gate;
      int         ticks;
      int         clk;
      rtlil_sig_t sig;
   } *past;
   int npast, cap_past;

   rtlil_sig_t mc_edge_sig[MAX_CLOCKS];
   bool        mc_clk_ready[MAX_CLOCKS];
   rtlil_sig_t mc_any_edge;
   bool        mc_any_edge_ready;

   rtlil_sig_t clk_sig;
   bool        clk_ready;
   bool        clk_rising;

   rtlil_mod_t *mod;
   vlog_node_t  vmod;
   synth_ctx_t *ctx;
} sva_builder_t;

static bool parse_event_control(vlog_node_t evc, vlog_node_t *clk_expr,
                                bool *rising, vlog_node_t *clk_enable);

static void __attribute__((noreturn)) fatal_sva(vlog_node_t v, const char *msg)
{
   fatal_at(vlog_loc(v), "sorry, %s is not synthesizable for formal yet", msg);
}

// ---------------------------------------------------------------------------
// Leaves

static int get_leaf(sva_builder_t *b, vlog_node_t v)
{
   for (int i = 0; i < b->nleaves; i++) {
      if (b->leaves[i] == v)
         return i;
   }
   if (b->nleaves >= MAX_LEAVES)
      fatal_sva(v, "too many distinct Boolean leaves in one SVA property");
   b->leaves = xrealloc_array(b->leaves, b->nleaves + 1,
                              sizeof(vlog_node_t));
   b->leaf_edge_clk = xrealloc_array(b->leaf_edge_clk, b->nleaves + 1,
                                     sizeof(int));
   b->leaves[b->nleaves] = v;
   b->leaf_edge_clk[b->nleaves] = -1;
   return b->nleaves++;
}

static int get_edge_leaf(sva_builder_t *b, int clk)
{
   if (b->edge_leaf[clk] >= 0)
      return b->edge_leaf[clk];
   if (b->nleaves >= MAX_LEAVES)
      fatal_at(b->node_clks != NULL ? vlog_loc(b->node_clks[0].node) : NULL,
               "sorry, too many Boolean leaves and clock edges in one SVA "
               "property for formal synthesis");
   int id = b->nleaves++;
   b->leaves = xrealloc_array(b->leaves, b->nleaves, sizeof(vlog_node_t));
   b->leaf_edge_clk = xrealloc_array(b->leaf_edge_clk, b->nleaves,
                                     sizeof(int));
   b->leaves[id] = NULL;
   b->leaf_edge_clk[id] = clk;
   b->edge_leaf[clk] = id;
   return id;
}

static bool val_edge(sva_builder_t *b, int val, int clk)
{
   if (!b->multiclock)
      return true;
   return ((val >> b->edge_leaf[clk]) & 1) != 0;
}

static int node_clk(sva_builder_t *b, vlog_node_t v)
{
   for (int i = 0; i < b->nnode_clks; i++)
      if (b->node_clks[i].node == v)
         return b->node_clks[i].clk;
   if (vlog_kind(v) == V_SVA_OP && vlog_subkind(v) == V_SVA_CLOCKED
       && vlog_params(v) > 0)
      return node_clk(b, vlog_param(v, 0));
   return b->root_clk;
}

static void map_clocks(sva_builder_t *b, vlog_node_t v, int clk)
{
   if (v == NULL)
      return;
   if (vlog_kind(v) != V_SVA_OP) {
      if (b->nnode_clks == 0 || b->node_clks[b->nnode_clks - 1].node != v) {
         b->node_clks = xrealloc_array(b->node_clks, b->nnode_clks + 1,
                                       sizeof(*b->node_clks));
         b->node_clks[b->nnode_clks].node = v;
         b->node_clks[b->nnode_clks].clk = clk;
         b->nnode_clks++;
      }
      return;
   }
   if (vlog_subkind(v) == V_SVA_CLOCKED) {
      int idx = vlog_sva_find_clock(vlog_value(v), b->clks, b->nclks);
      if (idx >= 0)
         clk = idx;
      if (vlog_params(v) > 0)
         map_clocks(b, vlog_param(v, 0), clk);
      return;
   }
   b->node_clks = xrealloc_array(b->node_clks, b->nnode_clks + 1,
                                 sizeof(*b->node_clks));
   b->node_clks[b->nnode_clks].node = v;
   b->node_clks[b->nnode_clks].clk = clk;
   b->nnode_clks++;
   if (vlog_has_value(v) && vlog_kind(v) == V_SVA_OP)
      map_clocks(b, vlog_value(v), clk);
   for (int i = 0; i < vlog_params(v); i++)
      map_clocks(b, vlog_param(v, i), clk);
}

static void collect_leaves(sva_builder_t *b, vlog_node_t v)
{
   if (v == NULL)
      return;

   if (vlog_kind(v) != V_SVA_OP) {
      (void)get_leaf(b, v);
      return;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_DELAY:
      for (int i = 0; i < np; i++)
         collect_leaves(b, vlog_param(v, i));
      break;
   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_IF:
      get_leaf(b, vlog_value(v));
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      if (np > 1)
         collect_leaves(b, vlog_param(v, 1));
      break;
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
   case V_SVA_DISABLE:
      get_leaf(b, vlog_value(v));
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_CLOCKED:
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_MATCH:
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_THROUGHOUT:
      get_leaf(b, vlog_param(v, 0));
      collect_leaves(b, vlog_param(v, 1));
      break;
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
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      if (np > 1)
         collect_leaves(b, vlog_param(v, 1));
      break;
   case V_SVA_NOT:
   case V_SVA_STRONG:
   case V_SVA_WEAK:
   case V_SVA_FIRST_MATCH:
   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
   case V_SVA_EVENTUALLY:
   case V_SVA_S_EVENTUALLY:
   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
      if (np > 0)
         collect_leaves(b, vlog_param(v, 0));
      break;
   default:
      for (int i = 0; i < np; i++)
         collect_leaves(b, vlog_param(v, i));
      break;
   }
}

// ---------------------------------------------------------------------------
// Sampled value support

static rtlil_sig_t sva_dff_init(rtlil_mod_t *m, rtlil_sig_t clk,
                                rtlil_sig_t d, bool rising, uint64_t init)
{
   rtlil_wire_t *w = rtlil_add_wire(m, NULL, d.width, RTLIL_PORT_NONE);
   rtlil_wire_set_init(w, rtlil_sig_const(m, d.width, init));
   rtlil_sig_t q = rtlil_sig_from_wire(m, w);
   rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
   rtlil_cell_param_int(c, "WIDTH", d.width);
   rtlil_cell_param_bits(c, "CLK_POLARITY", 1, rising ? 1 : 0);
   rtlil_cell_connect(c, "CLK", clk);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

static rtlil_sig_t sva_clock_sig(sva_builder_t *b)
{
   if (!b->clk_ready) {
      b->clk_sig = synth_vlog_expr(b->mod, b->clock_expr, b->ctx);
      if (b->clk_sig.width != 1)
         fatal_at(vlog_loc(b->clock_expr), "sorry, SVA clock must be one bit");
      b->clk_ready = true;
   }
   return b->clk_sig;
}

static rtlil_sig_t sva_clock_enable_sig(sva_builder_t *b)
{
   if (b->clock_enable == NULL)
      return rtlil_sig_one(b->mod, 1);
   rtlil_sig_t e = synth_vlog_expr(b->mod, b->clock_enable, b->ctx);
   if (e.width != 1)
      e = rtlil_sig_bool(b->mod, e);
   return e;
}

static rtlil_sig_t mc_ff(rtlil_mod_t *m, rtlil_sig_t d, bool init_one)
{
   rtlil_wire_t *w = rtlil_add_wire(m, NULL, d.width, RTLIL_PORT_NONE);
   rtlil_wire_set_init(w, init_one ? rtlil_sig_one(m, d.width)
                                   : rtlil_sig_zero(m, d.width));
   rtlil_sig_t q = rtlil_sig_from_wire(m, w);
   rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
   rtlil_cell_param_int(c, "WIDTH", d.width);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

static rtlil_sig_t sva_mc_edge_sig(sva_builder_t *b, int clk)
{
   if (clk < 0 || clk >= b->nclks)
      clk = b->root_clk;
   if (b->mc_clk_ready[clk])
      return b->mc_edge_sig[clk];

   vlog_node_t ce = NULL, c_en = NULL;
   bool cr = true;
   if (b->clks[clk] != NULL) {
      if (!parse_event_control(b->clks[clk], &ce, &cr, &c_en))
         fatal_sva(b->clks[clk], "unsupported SVA clocking event");
   }
   else {
      ce = b->clock_expr;
      cr = b->clk_rising;
      c_en = b->clock_enable;
   }

   rtlil_mod_t *m = b->mod;
   rtlil_sig_t raw = synth_vlog_expr(m, ce, b->ctx);
   if (raw.width != 1)
      fatal_sva(ce, "SVA clock must be one bit");

   rtlil_sig_t prev = mc_ff(m, raw, cr);
   rtlil_sig_t edge;
   if (cr)
      edge = rtlil_binop(m, "$logic_and", raw, rtlil_not(m, prev),
                         1, false, false);
   else
      edge = rtlil_binop(m, "$logic_and", rtlil_not(m, raw), prev,
                         1, false, false);

   if (c_en != NULL) {
      rtlil_sig_t en = synth_vlog_expr(m, c_en, b->ctx);
      if (en.width != 1)
         en = rtlil_sig_bool(m, en);
      // Sample the iff condition before the clock edge, matching clk2fflogic.
      en = mc_ff(m, en, false);
      edge = rtlil_binop(m, "$logic_and", edge, en, 1, false, false);
   }

   b->mc_edge_sig[clk] = edge;
   b->mc_clk_ready[clk] = true;
   return edge;
}

static rtlil_sig_t sva_mc_any_edge(sva_builder_t *b)
{
   if (b->mc_any_edge_ready)
      return b->mc_any_edge;

   rtlil_mod_t *m = b->mod;
   rtlil_sig_t edge = sva_mc_edge_sig(b, 0);
   for (int c = 1; c < b->nclks; c++) {
      rtlil_sig_t e = sva_mc_edge_sig(b, c);
      edge = rtlil_binop(m, "$logic_or", edge, e, 1, false, false);
   }
   b->mc_any_edge = edge;
   b->mc_any_edge_ready = true;
   return edge;
}

static rtlil_sig_t sva_mc_past_sig(sva_builder_t *b, vlog_node_t expr,
                                   int ticks, vlog_node_t gate, int clk)
{
   (void)clk;
   for (int i = 0; i < b->npast; i++) {
      if (b->past[i].expr == expr && b->past[i].gate == gate
          && b->past[i].ticks == ticks)
         return b->past[i].sig;
   }

   rtlil_mod_t *m = b->mod;
   rtlil_sig_t raw = synth_vlog_expr(m, expr, b->ctx);
   // nvc-sv's multi-clock assertion process ticks on any clock edge of the
   // property and shifts the sampled-value history at every such tick.
   rtlil_sig_t edge = sva_mc_any_edge(b);
   rtlil_sig_t sig = mc_ff(m, raw, false);

   rtlil_sig_t gate_q = { 0, NULL };
   if (gate != NULL) {
      rtlil_sig_t g = synth_vlog_expr(m, gate, b->ctx);
      if (g.width != 1)
         g = rtlil_sig_bool(m, g);
      gate_q = mc_ff(m, g, false);
   }

   rtlil_sig_t eff = sig;
   for (int i = 0; i < ticks; i++) {
      rtlil_wire_t *w = rtlil_add_wire(m, NULL, sig.width, RTLIL_PORT_NONE);
      rtlil_wire_set_init(w, rtlil_sig_zero(m, sig.width));
      rtlil_sig_t q = rtlil_sig_from_wire(m, w);
      rtlil_sig_t d = gate != NULL ? rtlil_mux(m, gate_q, sig, q) : sig;
      d = rtlil_mux(m, edge, d, q);
      rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
      rtlil_cell_param_int(c, "WIDTH", sig.width);
      rtlil_cell_connect(c, "D", d);
      rtlil_cell_connect(c, "Q", q);
      eff = d;
      sig = q;
   }

   if (b->npast == b->cap_past) {
      int cap = b->cap_past ? b->cap_past * 2 : 8;
      b->past = xrealloc_array(b->past, cap, sizeof(*b->past));
      b->cap_past = cap;
   }
   b->past[b->npast].expr = expr;
   b->past[b->npast].gate = gate;
   b->past[b->npast].ticks = ticks;
   b->past[b->npast].clk = -1;
   b->past[b->npast].sig = eff;
   b->npast++;
   return eff;
}

static rtlil_sig_t sva_past_sig(sva_builder_t *b, vlog_node_t expr,
                                int ticks, vlog_node_t gate)
{
   if (b->multiclock)
      return sva_mc_past_sig(b, expr, ticks, gate,
                             synth_ctx_vlog_clock(b->ctx));

   for (int i = 0; i < b->npast; i++) {
      if (b->past[i].expr == expr && b->past[i].gate == gate
          && b->past[i].ticks == ticks)
         return b->past[i].sig;
   }

   rtlil_mod_t *m = b->mod;
   rtlil_sig_t cur = synth_vlog_expr(m, expr, b->ctx);
   rtlil_sig_t gate_sig = { 0, NULL };
   if (gate != NULL) {
      gate_sig = synth_vlog_expr(m, gate, b->ctx);
      if (gate_sig.width != 1)
         gate_sig = rtlil_sig_bool(m, gate_sig);
   }

   rtlil_sig_t clk = sva_clock_sig(b);
   rtlil_sig_t clk_en = sva_clock_enable_sig(b);
   const bool has_en = b->clock_enable != NULL;
   rtlil_sig_t sig = cur;
   for (int i = 0; i < ticks; i++) {
      if (gate != NULL) {
         rtlil_wire_t *w = rtlil_add_wire(m, NULL, sig.width,
                                          RTLIL_PORT_NONE);
         rtlil_wire_set_init(w, rtlil_sig_zero(m, sig.width));
         rtlil_sig_t q = rtlil_sig_from_wire(m, w);
         rtlil_sig_t d = rtlil_mux(m, gate_sig, sig, q);
         if (has_en)
            d = rtlil_mux(m, clk_en, d, q);
         rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
         rtlil_cell_param_int(c, "WIDTH", d.width);
         rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                               b->clk_rising ? 1 : 0);
         rtlil_cell_connect(c, "CLK", clk);
         rtlil_cell_connect(c, "D", d);
         rtlil_cell_connect(c, "Q", q);
         sig = q;
      }
      else if (has_en) {
         rtlil_wire_t *w = rtlil_add_wire(m, NULL, sig.width,
                                          RTLIL_PORT_NONE);
         rtlil_wire_set_init(w, rtlil_sig_zero(m, sig.width));
         rtlil_sig_t q = rtlil_sig_from_wire(m, w);
         rtlil_sig_t d = rtlil_mux(m, clk_en, sig, q);
         rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
         rtlil_cell_param_int(c, "WIDTH", d.width);
         rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                               b->clk_rising ? 1 : 0);
         rtlil_cell_connect(c, "CLK", clk);
         rtlil_cell_connect(c, "D", d);
         rtlil_cell_connect(c, "Q", q);
         sig = q;
      }
      else
         sig = sva_dff_init(m, clk, sig, b->clk_rising, 0);
   }

   if (b->npast == b->cap_past) {
      int cap = b->cap_past ? b->cap_past * 2 : 8;
      b->past = xrealloc_array(b->past, cap, sizeof(*b->past));
      b->cap_past = cap;
   }
   b->past[b->npast].expr = expr;
   b->past[b->npast].gate = gate;
   b->past[b->npast].ticks = ticks;
   b->past[b->npast].clk = -1;
   b->past[b->npast].sig = sig;
   b->npast++;
   return sig;
}

static rtlil_sig_t sva_vlog_cb(synth_ctx_t *ctx, vlog_node_t v, int rw,
                               int ctx_signed)
{
   sva_builder_t *b = synth_ctx_vlog_user(ctx);
   rtlil_mod_t *m = b->mod;

   if (vlog_kind(v) == V_REF) {
      vlog_node_t decl = vlog_ref(v);
      for (int i = 0; i < b->nsampled; i++) {
         if (b->sampled_decl[i] == decl) {
            rtlil_sig_t s = synth_vlog_expr(m, b->sampled_expr[i], ctx);
            return s;
         }
      }
      if (vlog_has_ident(decl)) {
         const char *name = istr(vlog_ident(decl));
         static const char prefix[] = "$sampled.";
         if (strncmp(name, prefix, sizeof(prefix) - 1) == 0) {
            const char *base = name + sizeof(prefix) - 1;
            int width = (int)synth_vlog_width(decl);
            if (width <= 0) {
               // Resolve the original declaration
               vlog_node_t mod = b->vmod;
               for (int i = 0; i < (int)vlog_ports(mod); i++) {
                  vlog_node_t p = vlog_port(mod, i);
                  if (vlog_kind(p) == V_REF && vlog_has_ref(p))
                     p = vlog_ref(p);
                  if (vlog_has_ident(p)
                      && strcmp(istr(vlog_ident(p)), base) == 0) {
                     width = (int)synth_vlog_width(p);
                     break;
                  }
               }
               for (int i = 0; width <= 0 && i < (int)vlog_decls(mod); i++) {
                  vlog_node_t d = vlog_decl(mod, i);
                  if (vlog_has_ident(d)
                      && strcmp(istr(vlog_ident(d)), base) == 0) {
                     width = (int)synth_vlog_width(d);
                     break;
                  }
               }
            }
            if (width > 0)
               return synth_ctx_input(ctx, base, width);
         }
      }
      fatal_sva(v, "unresolved sampled value reference");
   }

   const ident_t id = vlog_ident(v);
   const int np = vlog_params(v);
   if (np < 1)
      fatal_sva(v, "sampled value function without arguments");

   vlog_node_t expr = vlog_param(v, 0);
   rtlil_sig_t cur = synth_vlog_expr(m, expr, ctx);

   if (id == ident_new("$past")) {
      int ticks = 1;
      if (np > 1 && vlog_kind(vlog_param(v, 1)) != V_EMPTY) {
         int64_t n;
         if (!vlog_get_const(vlog_param(v, 1), &n) || n < 1 || n > 64)
            fatal_sva(v, "$past with a non-constant or unsupported count");
         ticks = (int)n;
      }
      vlog_node_t gate = NULL;
      if (np > 2 && vlog_kind(vlog_param(v, 2)) != V_EMPTY)
         gate = vlog_param(v, 2);
      return sva_past_sig(b, expr, ticks, gate);
   }
   else if (id == ident_new("$stable") || id == ident_new("$changed")) {
      rtlil_sig_t prev = sva_past_sig(b, expr, 1, NULL);
      rtlil_sig_t eq = rtlil_binop(m, "$eqx", prev, cur, 1, false, false);
      if (id == ident_new("$changed"))
         return rtlil_not(m, eq);
      return eq;
   }
   else if (id == ident_new("$rose") || id == ident_new("$fell")) {
      rtlil_sig_t prev = sva_past_sig(b, expr, 1, NULL);
      rtlil_sig_t p0 = rtlil_sig_bit(m, prev, 0);
      rtlil_sig_t c0 = rtlil_sig_bit(m, cur, 0);
      rtlil_sig_t zero = rtlil_sig_zero(m, 1);
      rtlil_sig_t one = rtlil_sig_one(m, 1);
      bool rise = id == ident_new("$rose");
      rtlil_sig_t was = rtlil_binop(m, "$eq", p0,
                                    rise ? zero : one, 1, false, false);
      rtlil_sig_t now = rtlil_binop(m, "$eq", c0,
                                    rise ? one : zero, 1, false, false);
      return rtlil_binop(m, "$logic_and", was, now, 1, false, false);
   }

   fatal_sva(v, "SVA sampled value function is not supported");
}

static void collect_sampled_cb(vlog_node_t v, void *ctx)
{
   sva_builder_t *b = ctx;
   if (vlog_kind(v) != V_ASSIGN)
      return;
   vlog_node_t target = vlog_target(v);
   if (vlog_kind(target) != V_REF || !vlog_has_ref(target))
      return;
   vlog_node_t decl = vlog_ref(target);
   if (!vlog_has_ident(decl)
       || !ident_starts_with(vlog_ident(decl), ident_new("$sampled.")))
      return;

   for (int i = 0; i < b->nsampled; i++) {
      if (b->sampled_decl[i] == decl)
         return;
   }
   b->sampled_decl = xrealloc_array(b->sampled_decl, b->nsampled + 1,
                                    sizeof(vlog_node_t));
   b->sampled_expr = xrealloc_array(b->sampled_expr, b->nsampled + 1,
                                    sizeof(vlog_node_t));
   b->sampled_decl[b->nsampled] = decl;
   b->sampled_expr[b->nsampled] = vlog_value(v);
   b->nsampled++;
}

// ---------------------------------------------------------------------------
// Sequence NFA

typedef struct {
   int       src, dst;
   bool      next;
   uint8_t  *guard;   // nvals entries
} snfa_edge_t;

typedef struct {
   int          nstates;
   snfa_edge_t *edges;
   int          nedges, cap_edges;
   uint8_t     *accept;  // 0 none, 1 normal, 2 empty
   int         *domain;  // clock domain, or -1 for always enabled
} snfa_t;

typedef struct {
   int      state;
   uint8_t  kind;
} nfa_acc_t;

typedef struct {
   int        start;
   nfa_acc_t *acc;
   int        nacc, cap;
} nfa_frag_t;

typedef struct {
   int     nstates;
   int     nvals;
   uint8_t *succ;
   int     *nxt;
   int     start;
   bool    empty;  // sequence matches the empty word (end = start - 1)
} seq_dfa_t;

static uint8_t *guard_table(sva_builder_t *b, int leaf, bool neg)
{
   uint8_t *g = xcalloc_array(b->nvals, sizeof(uint8_t));
   if (leaf < 0) {
      for (int v = 0; v < b->nvals; v++)
         g[v] = 1;
   }
   else {
      for (int v = 0; v < b->nvals; v++) {
         bool bit = (v >> leaf) & 1;
         g[v] = neg ? !bit : bit;
      }
   }
   return g;
}

static int snfa_add_state(snfa_t *nfa, vlog_node_t where, int domain)
{
   if (nfa->nstates >= MAX_NFA_STATES) {
      if (where != NULL)
         fatal_at(vlog_loc(where), "sorry, SVA sequence automaton is too large "
                  "for formal synthesis");
      fatal("sorry, SVA sequence automaton is too large for formal synthesis");
   }
   int id = nfa->nstates++;
   nfa->accept = xrealloc_array(nfa->accept, nfa->nstates, sizeof(uint8_t));
   nfa->accept[id] = 0;
   nfa->domain = xrealloc_array(nfa->domain, nfa->nstates, sizeof(int));
   nfa->domain[id] = domain;
   return id;
}

static void snfa_add_edge(snfa_t *nfa, int src, int dst, bool next,
                          uint8_t *guard)
{
   if (nfa->nedges == nfa->cap_edges) {
      int cap = nfa->cap_edges ? nfa->cap_edges * 2 : 32;
      nfa->edges = xrealloc_array(nfa->edges, cap, sizeof(snfa_edge_t));
      nfa->cap_edges = cap;
   }
   snfa_edge_t *e = &nfa->edges[nfa->nedges++];
   e->src = src;
   e->dst = dst;
   e->next = next;
   e->guard = guard;
}

static void frag_add_acc(nfa_frag_t *f, int state, uint8_t kind)
{
   if (f->nacc == f->cap) {
      int cap = f->cap ? f->cap * 2 : 4;
      f->acc = xrealloc_array(f->acc, cap, sizeof(nfa_acc_t));
      f->cap = cap;
   }
   f->acc[f->nacc].state = state;
   f->acc[f->nacc].kind = kind;
   f->nacc++;
}

static void frag_free(nfa_frag_t *f)
{
   free(f->acc);
   f->acc = NULL;
   f->nacc = f->cap = 0;
}

static void snfa_free(snfa_t *nfa)
{
   for (int i = 0; i < nfa->nedges; i++)
      free(nfa->edges[i].guard);
   free(nfa->edges);
   free(nfa->accept);
   free(nfa->domain);
   memset(nfa, 0, sizeof(*nfa));
}

static int64_t sva_bound(vlog_node_t v, vlog_node_t where)
{
   if (vlog_kind(v) == V_DOLLAR)
      return -1;
   int64_t value;
   if (!vlog_get_const(v, &value) || value < 0)
      fatal_sva(where, "non-constant or negative SVA bound");
   return value;
}

static void get_delay_bounds(sva_builder_t *b, vlog_node_t v, int64_t *lo,
                             int64_t *hi)
{
   if (vlog_has_left(v)) {
      *lo = sva_bound(vlog_left(v), v);
      *hi = sva_bound(vlog_right(v), v);
   }
   else
      *lo = *hi = 0;
   if (*lo > *hi && *hi >= 0)
      fatal_sva(v, "reversed SVA delay range");
}

static void connect_delay(sva_builder_t *b, snfa_t *nfa, int src, int64_t lo,
                          int64_t hi, int dst, vlog_node_t where, int clk)
{
   if (lo == 0)
      snfa_add_edge(nfa, src, dst, false, guard_table(b, -1, false));
   if (hi == 0)
      return;
   if (lo == 0 && hi < 0) {
      snfa_add_edge(nfa, src, src, true, guard_table(b, -1, false));
      return;
   }

   int prev = src;
   int64_t start = 1;
   for (int64_t k = start; hi < 0 || k <= hi; k++) {
      int cur = snfa_add_state(nfa, where, clk);
      snfa_add_edge(nfa, prev, cur, true, guard_table(b, -1, false));
      if (k >= lo)
         snfa_add_edge(nfa, cur, dst, false, guard_table(b, -1, false));
      if (hi < 0 && k >= lo) {
         snfa_add_edge(nfa, cur, cur, true, guard_table(b, -1, false));
         break;
      }
      prev = cur;
   }
}

static nfa_frag_t build_nfa_frag(sva_builder_t *b, snfa_t *nfa, vlog_node_t v);
static seq_dfa_t *compile_seq_dfa(sva_builder_t *b, vlog_node_t v);
static seq_dfa_t *nfa_to_dfa(sva_builder_t *b, snfa_t *nfa, int start,
                             nfa_acc_t *acc, int nacc);

static nfa_frag_t add_dfa_as_nfa(sva_builder_t *b, snfa_t *nfa,
                                 seq_dfa_t *dfa, vlog_node_t where)
{
   int base = nfa->nstates;
   if (base + dfa->nstates + 1 > MAX_NFA_STATES) {
      if (where != NULL)
         fatal_at(vlog_loc(where), "sorry, SVA sequence automaton is too large "
                  "for formal synthesis");
      fatal("sorry, SVA sequence automaton is too large for formal synthesis");
   }
   int map[MAX_NFA_STATES];
   for (int i = 0; i < dfa->nstates; i++)
      map[i] = snfa_add_state(nfa, where, -1);
   int acc_state = snfa_add_state(nfa, where, -1);

   for (int s = 0; s < dfa->nstates; s++) {
      // Success transitions to a common accept state
      bool any_succ = false;
      uint8_t *smask = xcalloc_array(b->nvals, sizeof(uint8_t));
      for (int val = 0; val < b->nvals; val++) {
         if (dfa->succ[s * b->nvals + val]) {
            smask[val] = 1;
            any_succ = true;
         }
      }
      if (any_succ)
         snfa_add_edge(nfa, map[s], acc_state, false, smask);
      else
         free(smask);

      // Group next states
      for (int t = 0; t < dfa->nstates; t++) {
         bool any = false;
         uint8_t *nmask = xcalloc_array(b->nvals, sizeof(uint8_t));
         for (int val = 0; val < b->nvals; val++) {
            if (dfa->nxt[s * b->nvals + val] == t) {
               nmask[val] = 1;
               any = true;
            }
         }
         if (any)
            snfa_add_edge(nfa, map[s], map[t], true, nmask);
         else
            free(nmask);
      }
   }

   nfa->accept[acc_state] = 1;
   nfa_frag_t f = { .start = map[dfa->start] };
   frag_add_acc(&f, acc_state, 1);
   if (dfa->empty)
      frag_add_acc(&f, map[dfa->start], 2);
   return f;
}

static bool is_seq_combinator(vlog_sva_op_t op)
{
   switch (op) {
   case V_SVA_AND:
   case V_SVA_OR:
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
   case V_SVA_THROUGHOUT:
   case V_SVA_FIRST_MATCH:
      return true;
   default:
      return false;
   }
}

static nfa_frag_t build_nfa_frag(sva_builder_t *b, snfa_t *nfa, vlog_node_t v)
{
   if (vlog_kind(v) != V_SVA_OP) {
      int leaf = get_leaf(b, v);
      int clk = node_clk(b, v);
      int s = snfa_add_state(nfa, v, clk);
      int a = snfa_add_state(nfa, v, clk);
      snfa_add_edge(nfa, s, a, false, guard_table(b, leaf, false));
      nfa_frag_t f = { .start = s };
      frag_add_acc(&f, a, 1);
      return f;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   if (op == V_SVA_CLOCKED)
      return build_nfa_frag(b, nfa, vlog_param(v, 0));
   if (is_seq_combinator(op)) {
      seq_dfa_t *dfa = compile_seq_dfa(b, v);
      nfa_frag_t f = add_dfa_as_nfa(b, nfa, dfa, v);
      free(dfa->succ);
      free(dfa->nxt);
      free(dfa);
      return f;
   }

   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         get_delay_bounds(b, v, &lo, &hi);
         if (np == 2) {
            int rclk = node_clk(b, vlog_param(v, 1));
            nfa_frag_t fl = build_nfa_frag(b, nfa, vlog_param(v, 0));
            nfa_frag_t fr = build_nfa_frag(b, nfa, vlog_param(v, 1));
            bool fr_empty = false;
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind == 2)
                  fr_empty = true;
            int rempty_acc = -1;
            if (fr_empty)
               rempty_acc = snfa_add_state(nfa, v, rclk);

            bool delay_empty = false;
            if (lo >= 1) {
               for (int i = 0; i < fl.nacc; i++) {
                  int src = fl.acc[i].state;
                  if (fl.acc[i].kind == 2) {
                     // Left matches the empty word ending at start - 1.
                     int64_t dlo = lo - 1;
                     int64_t dhi = hi < 0 ? -1 : hi - 1;
                     if (dhi < 0 || dhi >= dlo)
                        connect_delay(b, nfa, src, dlo, dhi, fr.start, v, rclk);
                     if (fr_empty && rempty_acc >= 0) {
                        if (lo == 1)
                           delay_empty = true;
                        // Right empty matches with k >= 2 end at
                        // start + k - 2 and are discovered when the right
                        // operand is evaluated at start + k - 1.
                        int64_t k2lo = lo < 2 ? 2 : lo;
                        int64_t d2lo = k2lo - 1;
                        int64_t d2hi = hi < 0 ? -1 : hi - 1;
                        if (d2hi < 0 || d2hi >= d2lo)
                           connect_delay(b, nfa, src, d2lo, d2hi,
                                         rempty_acc, v, rclk);
                     }
                  }
                  else {
                     connect_delay(b, nfa, src, lo, hi, fr.start, v, rclk);
                     if (fr_empty && rempty_acc >= 0)
                        connect_delay(b, nfa, src, lo, hi, rempty_acc, v,
                                      rclk);
                  }
               }
            }
            else {
               for (int i = 0; i < fl.nacc; i++) {
                  int src = fl.acc[i].state;
                  if (fl.acc[i].kind == 2) {
                     // Empty left match ends at start - 1.  With ##[0:hi]
                     // the right operand is evaluated from start up to
                     // start + hi - 1 (empty when hi == 0).
                     if (hi != 0) {
                        int64_t dhi = hi < 0 ? -1 : hi - 1;
                        connect_delay(b, nfa, src, 0, dhi, fr.start, v, rclk);
                     }
                     if (fr_empty && rempty_acc >= 0) {
                        delay_empty = true;
                        if (hi < 0 || hi >= 2) {
                           int64_t d2hi = hi < 0 ? -1 : hi - 1;
                           connect_delay(b, nfa, src, 1, d2hi, rempty_acc, v,
                                         rclk);
                        }
                     }
                  }
                  else {
                     connect_delay(b, nfa, src, lo, hi, fr.start, v,
                                   rclk);
                     if (fr_empty && rempty_acc >= 0)
                        connect_delay(b, nfa, src, lo, hi, rempty_acc, v,
                                      rclk);
                  }
               }
            }
            nfa_frag_t out = { .start = fl.start };
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind != 2)
                  frag_add_acc(&out, fr.acc[i].state, fr.acc[i].kind);
            if (rempty_acc >= 0)
               frag_add_acc(&out, rempty_acc, 3);
            if (delay_empty)
               frag_add_acc(&out, out.start, 2);
            frag_free(&fl);
            frag_free(&fr);
            return out;
         }
         else if (np == 1) {
            int rclk = node_clk(b, vlog_param(v, 0));
            nfa_frag_t fr = build_nfa_frag(b, nfa, vlog_param(v, 0));
            bool fr_empty = false;
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind == 2)
                  fr_empty = true;
            int s = snfa_add_state(nfa, v, rclk);
            connect_delay(b, nfa, s, lo, hi, fr.start, v, rclk);
            int rempty_acc = -1;
            if (fr_empty) {
               rempty_acc = snfa_add_state(nfa, v, rclk);
               // Empty matches of the right operand are discovered at the
               // tick where the right operand is evaluated (s2 = start + k).
               // With lo == 0 the k == 0 match is the empty match of the
               // whole sequence (kind 2 at s); k >= 1 is discovered later.
               int64_t klo = lo < 1 ? 1 : lo;
               if (hi < 0 || hi >= klo)
                  connect_delay(b, nfa, s, klo, hi, rempty_acc, v, rclk);
            }
            nfa_frag_t out = { .start = s };
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind != 2)
                  frag_add_acc(&out, fr.acc[i].state, fr.acc[i].kind);
            if (rempty_acc >= 0)
               frag_add_acc(&out, rempty_acc, 3);
            if (fr_empty && lo == 0)
               frag_add_acc(&out, s, 2);
            frag_free(&fr);
            return out;
         }
         else
            fatal_sva(v, "malformed SVA delay");
      }
   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         get_delay_bounds(b, v, &lo, &hi);
         if (hi == 0) {
            int s = snfa_add_state(nfa, v, node_clk(b, v));
            nfa_frag_t out = { .start = s };
            if (lo == 0)
               frag_add_acc(&out, s, 2);
            return out;
         }

         nfa_frag_t out = { .start = -1 };
         int prev_accepts[128];
         int nprev = 0;

         if (hi < 0) {
            int64_t min = lo > 1 ? lo : 1;
            int start_state = -1;
            for (int64_t k = 1; k <= min; k++) {
               nfa_frag_t copy = build_nfa_frag(b, nfa, vlog_param(v, 0));
               if (k == 1)
                  start_state = copy.start;
               if (nprev > 0) {
                  for (int i = 0; i < nprev; i++)
                     snfa_add_edge(nfa, prev_accepts[i], copy.start, true,
                                   guard_table(b, -1, false));
               }
               if (k == min) {
                  for (int i = 0; i < copy.nacc; i++)
                     frag_add_acc(&out, copy.acc[i].state, copy.acc[i].kind);
                  for (int i = 0; i < copy.nacc; i++)
                     snfa_add_edge(nfa, copy.acc[i].state, copy.start, true,
                                   guard_table(b, -1, false));
               }
               nprev = copy.nacc;
               for (int i = 0; i < copy.nacc && i < 128; i++) {
                  prev_accepts[i] = copy.acc[i].state;
               }
               frag_free(&copy);
            }
            out.start = start_state;
            if (lo == 0)
               frag_add_acc(&out, out.start, 2);
            return out;
         }

         for (int64_t k = 1; k <= hi; k++) {
            nfa_frag_t copy = build_nfa_frag(b, nfa, vlog_param(v, 0));
            if (k == 1)
               out.start = copy.start;
            if (nprev > 0) {
               for (int i = 0; i < nprev; i++)
                  snfa_add_edge(nfa, prev_accepts[i], copy.start, true,
                                guard_table(b, -1, false));
            }
            if (k >= lo) {
               for (int i = 0; i < copy.nacc; i++)
                  frag_add_acc(&out, copy.acc[i].state, copy.acc[i].kind);
            }
            nprev = copy.nacc;
            for (int i = 0; i < copy.nacc && i < 128; i++) {
               prev_accepts[i] = copy.acc[i].state;
            }
            frag_free(&copy);
         }
         if (lo == 0)
            frag_add_acc(&out, out.start, 2);
         return out;
      }
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      {
         vlog_node_t operand = vlog_param(v, 0);
         if (vlog_kind(operand) == V_SVA_OP)
            fatal_sva(v, "non-Boolean goto/non-consecutive repetition");
         int leaf = get_leaf(b, operand);
         int64_t lo, hi;
         get_delay_bounds(b, v, &lo, &hi);
         bool noncons = op == V_SVA_NONCONS;

         if (lo < 1)
            fatal_sva(v, "goto/non-consecutive repetition with lower bound 0");

         int gclk = node_clk(b, v);
         nfa_frag_t out = { .start = -1 };
         int acc_state = snfa_add_state(nfa, v, gclk);
         nfa_frag_t tmp = { .start = -1 };
         frag_add_acc(&tmp, acc_state, 1);

         if (hi < 0) {
            int states[64];
            int nst = (int)lo + 1;
            if (nst > 64)
               fatal_sva(v, "repetition bound too large");
            for (int i = 0; i < nst; i++)
               states[i] = snfa_add_state(nfa, v, gclk);
            out.start = states[0];
            for (int k = 0; k < lo; k++) {
               if (!noncons) {
                  if (k + 1 >= lo)
                     snfa_add_edge(nfa, states[k], acc_state, false,
                                   guard_table(b, leaf, false));
                  snfa_add_edge(nfa, states[k], states[k + 1], true,
                                guard_table(b, leaf, false));
                  snfa_add_edge(nfa, states[k], states[k], true,
                                guard_table(b, leaf, true));
               }
               else {
                  if (k + 1 == lo)
                     snfa_add_edge(nfa, states[k], acc_state, false,
                                   guard_table(b, leaf, false));
                  snfa_add_edge(nfa, states[k], states[k + 1], true,
                                guard_table(b, leaf, false));
                  snfa_add_edge(nfa, states[k], states[k], true,
                                guard_table(b, leaf, true));
               }
            }
            if (!noncons) {
               snfa_add_edge(nfa, states[lo], acc_state, false,
                             guard_table(b, leaf, false));
               snfa_add_edge(nfa, states[lo], states[lo], true,
                             guard_table(b, -1, false));
            }
            else {
               snfa_add_edge(nfa, states[lo], acc_state, false,
                             guard_table(b, -1, false));
               snfa_add_edge(nfa, states[lo], states[lo], true,
                             guard_table(b, -1, false));
            }
            frag_add_acc(&out, acc_state, 1);
            frag_free(&tmp);
            return out;
         }

         int nstates = (int)hi + 1;
         if (nstates > 64)
            fatal_sva(v, "repetition bound too large");
         int states[64];
         for (int i = 0; i < nstates; i++)
            states[i] = snfa_add_state(nfa, v, gclk);
         out.start = states[0];

         if (!noncons) {
            for (int k = 0; k < hi; k++) {
               if (k + 1 >= lo)
                  snfa_add_edge(nfa, states[k], acc_state, false,
                                guard_table(b, leaf, false));
               if (k + 1 < hi)
                  snfa_add_edge(nfa, states[k], states[k + 1], true,
                                guard_table(b, leaf, false));
               snfa_add_edge(nfa, states[k], states[k], true,
                             guard_table(b, leaf, true));
            }
         }
         else {
            for (int k = 0; k <= hi; k++) {
               if (k < hi) {
                  if (k + 1 >= lo)
                     snfa_add_edge(nfa, states[k], acc_state, false,
                                   guard_table(b, leaf, false));
                  snfa_add_edge(nfa, states[k], states[k + 1], true,
                                guard_table(b, leaf, false));
               }
               if (k >= lo)
                  snfa_add_edge(nfa, states[k], acc_state, false,
                                guard_table(b, leaf, true));
               if (k <= hi)
                  snfa_add_edge(nfa, states[k], states[k], true,
                                guard_table(b, leaf, true));
            }
         }
         frag_add_acc(&out, acc_state, 1);
         frag_free(&tmp);
         return out;
      }
   default:
      fatal_sva(v, "unsupported SVA sequence operator");
   }
}

// ---------------------------------------------------------------------------
// Sequence determinization and combinators

static seq_dfa_t *seq_dfa_new(int nstates, int nvals)
{
   seq_dfa_t *d = xcalloc(sizeof(seq_dfa_t));
   d->nstates = nstates;
   d->nvals = nvals;
   d->succ = xcalloc_array((size_t)nstates * nvals, sizeof(uint8_t));
   d->nxt = xmalloc_array((size_t)nstates * nvals, sizeof(int));
   for (int i = 0; i < nstates * nvals; i++)
      d->nxt[i] = -1;
   return d;
}

static void seq_dfa_free(seq_dfa_t *d)
{
   if (d == NULL)
      return;
   free(d->succ);
   free(d->nxt);
   free(d);
}

typedef struct {
   uint64_t subset;
   bool     adv;
} dfa_key_t;

static int dfa_find_state(dfa_key_t **keys, int n, uint64_t subset, bool adv)
{
   for (int i = 0; i < n; i++) {
      if ((*keys)[i].subset == subset && (*keys)[i].adv == adv)
         return i;
   }
   return -1;
}

static seq_dfa_t *nfa_to_dfa(sva_builder_t *b, snfa_t *nfa, int start,
                             nfa_acc_t *acc, int nacc)
{
   const int nvals = b->nvals;
   if (nfa->nstates > 64)
      fatal("sorry, SVA sequence automaton is too large for formal synthesis");

   uint8_t *acc_kind = xcalloc_array(nfa->nstates, sizeof(uint8_t));
   for (int i = 0; i < nacc; i++) {
      if (acc[i].kind == 1)
         acc_kind[acc[i].state] |= 1;
      else if (acc[i].kind == 2)
         acc_kind[acc[i].state] |= 2;
      else
         acc_kind[acc[i].state] |= 4;
   }

   dfa_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *succ = NULL;
   int *nxt = NULL;

   #define ADD_DFA_STATE(SUB, ADV)                                        \
      ({                                                                  \
         int __id = dfa_find_state(&keys, nstates, (SUB), (ADV));         \
         if (__id < 0) {                                                  \
            if (nstates >= MAX_DFA_STATES)                                \
               fatal("sorry, SVA sequence DFA exceeded state limit (%d) " \
                     "for formal synthesis", MAX_DFA_STATES);             \
            if (nstates == cap) {                                         \
               cap = cap ? cap * 2 : 16;                                  \
               keys = xrealloc_array(keys, cap, sizeof(dfa_key_t));       \
            }                                                             \
            __id = nstates++;                                             \
            keys[__id].subset = (SUB);                                    \
            keys[__id].adv = (ADV);                                       \
         }                                                                \
         __id;                                                            \
      })

   int start_id = ADD_DFA_STATE(1ULL << start, false);

   // A sequence is nullable when the initial state can reach a kind-2
   // (empty match) accept through unconditional non-next edges.
   bool dfa_empty = false;
   {
      uint64_t closure = 1ULL << start;
      for (int iter = 0; iter < nfa->nstates; iter++) {
         uint64_t add = 0;
         for (int e = 0; e < nfa->nedges; e++) {
            snfa_edge_t *edge = &nfa->edges[e];
            if (edge->next || !((closure >> edge->src) & 1))
               continue;
            bool all1 = true;
            for (int val = 0; val < nvals; val++)
               if (!edge->guard[val]) { all1 = false; break; }
            if (all1)
               add |= 1ULL << edge->dst;
         }
         uint64_t ncl = closure | add;
         if (ncl == closure)
            break;
         closure = ncl;
      }
      for (int s = 0; s < nfa->nstates; s++)
         if (((closure >> s) & 1) && (acc_kind[s] & 2))
            dfa_empty = true;
   }

   int cap_states = 16;
   succ = xcalloc_array((size_t)cap_states * nvals, sizeof(uint8_t));
   nxt = xmalloc_array((size_t)cap_states * nvals, sizeof(int));
   for (int i = 0; i < cap_states * nvals; i++)
      nxt[i] = -1;

   if (b->multiclock) {
      for (int si = 0; si < nstates; si++) {
         if (si >= cap_states) {
            int old = cap_states;
            while (cap_states <= si)
               cap_states *= 2;
            succ = xrealloc_array(succ, (size_t)cap_states * nvals,
                                  sizeof(uint8_t));
            memset(succ + (size_t)old * nvals, 0,
                   (size_t)(cap_states - old) * nvals);
            nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,
                                 sizeof(int));
            for (int i = old * nvals; i < cap_states * nvals; i++)
               nxt[i] = -1;
         }
         uint64_t subset = keys[si].subset;
         for (int val = 0; val < nvals; val++) {
            uint64_t nextset = 0;
            uint64_t work = subset;
            uint64_t processed = 0;
            bool ok = false;
            while (work != 0) {
               int st = __builtin_ctzll(work);
               work &= work - 1;
               if ((processed >> st) & 1)
                  continue;
               processed |= 1ULL << st;
               int dom = nfa->domain[st];
               bool enabled = dom < 0
                  || ((val >> b->edge_leaf[dom]) & 1) != 0;
               if (!enabled) {
                  nextset |= 1ULL << st;
                  continue;
               }
               if ((acc_kind[st] & 1)
                   || (!b->cover_seq && (acc_kind[st] & 4)))
                  ok = true;
               for (int e = 0; e < nfa->nedges; e++) {
                  snfa_edge_t *edge = &nfa->edges[e];
                  if (edge->src != st || !edge->guard[val])
                     continue;
                  if (edge->next)
                     nextset |= 1ULL << edge->dst;
                  else
                     work |= 1ULL << edge->dst;
               }
            }
            succ[(size_t)si * nvals + val] = ok ? 1 : 0;
            if (nextset != 0) {
               int nid = ADD_DFA_STATE(nextset, false);
               nxt[(size_t)si * nvals + val] = nid;
            }
         }
      }
      seq_dfa_t *mdfa = seq_dfa_new(nstates, nvals);
      mdfa->start = start_id;
      mdfa->empty = dfa_empty;
      for (int s = 0; s < nstates; s++) {
         memcpy(mdfa->succ + (size_t)s * nvals,
                succ + (size_t)s * nvals, nvals);
         memcpy(mdfa->nxt + (size_t)s * nvals,
                nxt + (size_t)s * nvals, nvals * sizeof(int));
      }
      free(succ);
      free(nxt);
      free(keys);
      free(acc_kind);
      return mdfa;
   }

   for (int si = 0; si < nstates; si++) {
      if (si >= cap_states) {
         int old = cap_states;
         while (cap_states <= si)
            cap_states *= 2;
         succ = xrealloc_array(succ, (size_t)cap_states * nvals,
                               sizeof(uint8_t));
         memset(succ + (size_t)old * nvals, 0,
                (size_t)(cap_states - old) * nvals);
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,
                              sizeof(int));
         for (int i = old * nvals; i < cap_states * nvals; i++)
            nxt[i] = -1;
      }

      uint64_t subset = keys[si].subset;

      for (int val = 0; val < nvals; val++) {
         uint64_t closure = subset;
         for (int iter = 0; iter < nfa->nstates; iter++) {
            uint64_t add = 0;
            for (int e = 0; e < nfa->nedges; e++) {
               snfa_edge_t *edge = &nfa->edges[e];
               if (edge->next || !edge->guard[val])
                  continue;
               if ((closure >> edge->src) & 1)
                  add |= 1ULL << edge->dst;
            }
            uint64_t ncl = closure | add;
            if (ncl == closure)
               break;
            closure = ncl;
         }

         bool ok = false;
         for (int s = 0; s < nfa->nstates; s++) {
            if (!((closure >> s) & 1))
               continue;
            if ((acc_kind[s] & 1)
                || (!b->cover_seq && (acc_kind[s] & 4)))
               ok = true;
         }

         uint64_t nextset = 0;
         for (int e = 0; e < nfa->nedges; e++) {
            snfa_edge_t *edge = &nfa->edges[e];
            if (!edge->next || !edge->guard[val])
               continue;
            if ((closure >> edge->src) & 1)
               nextset |= 1ULL << edge->dst;
         }

         succ[(size_t)si * nvals + val] = ok ? 1 : 0;
         if (nextset != 0) {
            int nid = ADD_DFA_STATE(nextset, false);
            nxt[(size_t)si * nvals + val] = nid;
         }
      }
   }

   #undef ADD_DFA_STATE

   seq_dfa_t *dfa = seq_dfa_new(nstates, nvals);
   dfa->start = start_id;
   dfa->empty = dfa_empty;
   for (int s = 0; s < nstates; s++) {
      memcpy(dfa->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
      memcpy(dfa->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }

   free(succ);
   free(nxt);
   free(keys);
   free(acc_kind);
   return dfa;
}

typedef struct {
   int a, b, c, d;
} pair_key_t;

static int pair_find(pair_key_t **keys, int n, pair_key_t key)
{
   for (int i = 0; i < n; i++) {
      if (memcmp(&(*keys)[i], &key, sizeof(key)) == 0)
         return i;
   }
   return -1;
}

static seq_dfa_t *seq_dfa_or(sva_builder_t *b, seq_dfa_t *a, seq_dfa_t *c)
{
   const int nvals = b->nvals;
   pair_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *succ = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_OR_STATE(KEY) do {                                         \
      int __id = pair_find(&keys, nstates, (KEY));                       \
      if (__id < 0) {                                                    \
         if (nstates >= MAX_DFA_STATES)                                  \
            fatal("sorry, SVA sequence DFA exceeded state limit (%d) "   \
                  "for formal synthesis", MAX_DFA_STATES);               \
         if (nstates == cap) {                                           \
            cap = cap ? cap * 2 : 16;                                    \
            keys = xrealloc_array(keys, cap, sizeof(pair_key_t));        \
         }                                                               \
         __id = nstates++;                                               \
         keys[__id] = (KEY);                                             \
      }                                                                  \
   } while (0)

   #define ENSURE_OR_STATES() do {                                        \
      if (nstates > cap_states) {                                        \
         int old = cap_states;                                           \
         cap_states = cap_states ? cap_states * 2 : 16;                  \
         while (cap_states < nstates) cap_states *= 2;                   \
         succ = xrealloc_array(succ, (size_t)cap_states * nvals,         \
                               sizeof(uint8_t));                         \
         memset(succ + (size_t)old * nvals, 0,                           \
                (size_t)(cap_states - old) * nvals);                     \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,           \
                              sizeof(int));                              \
         for (int i = old * nvals; i < cap_states * nvals; i++)          \
            nxt[i] = -1;                                                 \
      }                                                                  \
   } while (0)

   pair_key_t k0 = { a->start, c->start, 0, 0 };
   ADD_OR_STATE(k0);
   ENSURE_OR_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_OR_STATES();
      pair_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool sa = k.a >= 0 && a->succ[(size_t)k.a * nvals + val];
         bool sc = k.b >= 0 && c->succ[(size_t)k.b * nvals + val];
         int na = k.a >= 0 ? a->nxt[(size_t)k.a * nvals + val] : -1;
         int nc = k.b >= 0 ? c->nxt[(size_t)k.b * nvals + val] : -1;
         succ[(size_t)si * nvals + val] = (sa || sc) ? 1 : 0;
         if (na >= 0 || nc >= 0) {
            pair_key_t nk = { na, nc, 0, 0 };
            ADD_OR_STATE(nk);
            nxt[(size_t)si * nvals + val] =
               pair_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_OR_STATES();

   seq_dfa_t *d = seq_dfa_new(nstates, nvals);
   d->start = 0;
   d->empty = a->empty || c->empty;
   for (int s = 0; s < nstates; s++) {
      memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
      memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_OR_STATE
   #undef ENSURE_OR_STATES
   return d;
}

static seq_dfa_t *seq_dfa_and(sva_builder_t *b, seq_dfa_t *a, seq_dfa_t *c)
{
   const int nvals = b->nvals;
   pair_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *succ = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_AND_STATE(KEY) do {                                        \
      int __id = pair_find(&keys, nstates, (KEY));                       \
      if (__id < 0) {                                                    \
         if (nstates >= MAX_DFA_STATES)                                  \
            fatal("sorry, SVA sequence DFA exceeded state limit (%d) "   \
                  "for formal synthesis", MAX_DFA_STATES);               \
         if (nstates == cap) {                                           \
            cap = cap ? cap * 2 : 16;                                    \
            keys = xrealloc_array(keys, cap, sizeof(pair_key_t));        \
         }                                                               \
         __id = nstates++;                                               \
         keys[__id] = (KEY);                                             \
      }                                                                  \
   } while (0)

   #define ENSURE_AND_STATES() do {                                       \
      if (nstates > cap_states) {                                        \
         int old = cap_states;                                           \
         cap_states = cap_states ? cap_states * 2 : 16;                  \
         while (cap_states < nstates) cap_states *= 2;                   \
         succ = xrealloc_array(succ, (size_t)cap_states * nvals,         \
                               sizeof(uint8_t));                         \
         memset(succ + (size_t)old * nvals, 0,                           \
                (size_t)(cap_states - old) * nvals);                     \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,           \
                              sizeof(int));                              \
         for (int i = old * nvals; i < cap_states * nvals; i++)          \
            nxt[i] = -1;                                                 \
      }                                                                  \
   } while (0)

   pair_key_t k0 = { a->start, a->empty ? 1 : 0,
                     c->start, c->empty ? 1 : 0 };
   ADD_AND_STATE(k0);
   ENSURE_AND_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_AND_STATES();
      pair_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool sa = k.a >= 0 && a->succ[(size_t)k.a * nvals + val];
         bool sc = k.c >= 0 && c->succ[(size_t)k.c * nvals + val];
         bool da = k.b || sa;
         bool dc = k.d || sc;
         int na = k.a >= 0 ? a->nxt[(size_t)k.a * nvals + val] : -1;
         int nc = k.c >= 0 ? c->nxt[(size_t)k.c * nvals + val] : -1;
         bool overall = da && dc && (sa || sc);
         succ[(size_t)si * nvals + val] = overall ? 1 : 0;
         bool future = (na >= 0 && (dc || nc >= 0))
            || (nc >= 0 && (da || na >= 0));
         if (future) {
            pair_key_t nk = { na, da ? 1 : 0, nc, dc ? 1 : 0 };
            ADD_AND_STATE(nk);
            nxt[(size_t)si * nvals + val] =
               pair_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_AND_STATES();

   seq_dfa_t *d = seq_dfa_new(nstates, nvals);
   d->start = 0;
   d->empty = a->empty && c->empty;
   for (int s = 0; s < nstates; s++) {
      memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
      memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_AND_STATE
   #undef ENSURE_AND_STATES
   return d;
}

static seq_dfa_t *seq_dfa_intersect(sva_builder_t *b, seq_dfa_t *a,
                                    seq_dfa_t *c)
{
   const int nvals = b->nvals;
   pair_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *succ = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_IN_STATE(KEY) do {                                         \
      int __id = pair_find(&keys, nstates, (KEY));                       \
      if (__id < 0) {                                                    \
         if (nstates >= MAX_DFA_STATES)                                  \
            fatal("sorry, SVA sequence DFA exceeded state limit (%d) "   \
                  "for formal synthesis", MAX_DFA_STATES);               \
         if (nstates == cap) {                                           \
            cap = cap ? cap * 2 : 16;                                    \
            keys = xrealloc_array(keys, cap, sizeof(pair_key_t));        \
         }                                                               \
         __id = nstates++;                                               \
         keys[__id] = (KEY);                                             \
      }                                                                  \
   } while (0)

   #define ENSURE_IN_STATES() do {                                        \
      if (nstates > cap_states) {                                        \
         int old = cap_states;                                           \
         cap_states = cap_states ? cap_states * 2 : 16;                  \
         while (cap_states < nstates) cap_states *= 2;                   \
         succ = xrealloc_array(succ, (size_t)cap_states * nvals,         \
                               sizeof(uint8_t));                         \
         memset(succ + (size_t)old * nvals, 0,                           \
                (size_t)(cap_states - old) * nvals);                     \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,           \
                              sizeof(int));                              \
         for (int i = old * nvals; i < cap_states * nvals; i++)          \
            nxt[i] = -1;                                                 \
      }                                                                  \
   } while (0)

   pair_key_t k0 = { a->start, c->start, 0, 0 };
   ADD_IN_STATE(k0);
   ENSURE_IN_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_IN_STATES();
      pair_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool sa = a->succ[(size_t)k.a * nvals + val];
         bool sc = c->succ[(size_t)k.b * nvals + val];
         int na = a->nxt[(size_t)k.a * nvals + val];
         int nc = c->nxt[(size_t)k.b * nvals + val];
         succ[(size_t)si * nvals + val] = (sa && sc) ? 1 : 0;
         if (na >= 0 && nc >= 0) {
            pair_key_t nk = { na, nc, 0, 0 };
            ADD_IN_STATE(nk);
            nxt[(size_t)si * nvals + val] =
               pair_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_IN_STATES();

   seq_dfa_t *d = seq_dfa_new(nstates, nvals);
   d->start = 0;
   d->empty = a->empty && c->empty;
   for (int s = 0; s < nstates; s++) {
      memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
      memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_IN_STATE
   #undef ENSURE_IN_STATES
   return d;
}

static seq_dfa_t *seq_dfa_throughout(sva_builder_t *b, int guard_leaf,
                                     seq_dfa_t *s)
{
   const int nvals = b->nvals;
   seq_dfa_t *d = seq_dfa_new(s->nstates, nvals);
   d->start = s->start;
   d->empty = s->empty;
   for (int st = 0; st < s->nstates; st++) {
      for (int val = 0; val < nvals; val++) {
         bool g = (val >> guard_leaf) & 1;
         if (!g) {
            d->succ[(size_t)st * nvals + val] = 0;
            d->nxt[(size_t)st * nvals + val] = -1;
         }
         else {
            d->succ[(size_t)st * nvals + val] =
               s->succ[(size_t)st * nvals + val];
            d->nxt[(size_t)st * nvals + val] =
               s->nxt[(size_t)st * nvals + val];
         }
      }
   }
   return d;
}

static seq_dfa_t *seq_dfa_first_match(sva_builder_t *b, seq_dfa_t *s)
{
   const int nvals = b->nvals;
   seq_dfa_t *d = seq_dfa_new(s->nstates, nvals);
   d->start = s->start;
   d->empty = s->empty;
   for (int st = 0; st < s->nstates; st++) {
      for (int val = 0; val < nvals; val++) {
         if (s->empty) {
            // The empty match ending at start - 1 is always the earliest.
            d->succ[(size_t)st * nvals + val] = 0;
            d->nxt[(size_t)st * nvals + val] = -1;
            continue;
         }
         bool ok = s->succ[(size_t)st * nvals + val];
         d->succ[(size_t)st * nvals + val] = ok ? 1 : 0;
         d->nxt[(size_t)st * nvals + val] =
            ok ? -1 : s->nxt[(size_t)st * nvals + val];
      }
   }
   return d;
}

typedef struct {
   int      s2;
   uint64_t active1;
   bool     found;
} within_key_t;

static int within_find(within_key_t **keys, int n, within_key_t key)
{
   for (int i = 0; i < n; i++) {
      if ((*keys)[i].s2 == key.s2 && (*keys)[i].active1 == key.active1
          && (*keys)[i].found == key.found)
         return i;
   }
   return -1;
}

static seq_dfa_t *seq_dfa_within(sva_builder_t *b, seq_dfa_t *s1,
                                 seq_dfa_t *s2)
{
   if (s1->nstates > 64)
      fatal("sorry, SVA within sequence automaton is too large for formal synthesis");
   const int nvals = b->nvals;
   within_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *succ = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_W_STATE(KEY) do {                                          \
      int __id = within_find(&keys, nstates, (KEY));                     \
      if (__id < 0) {                                                    \
         if (nstates >= MAX_DFA_STATES)                                  \
            fatal("sorry, SVA sequence DFA exceeded state limit (%d) "   \
                  "for formal synthesis", MAX_DFA_STATES);               \
         if (nstates == cap) {                                           \
            cap = cap ? cap * 2 : 16;                                    \
            keys = xrealloc_array(keys, cap, sizeof(within_key_t));      \
         }                                                               \
         __id = nstates++;                                               \
         keys[__id] = (KEY);                                             \
      }                                                                  \
   } while (0)

   #define ENSURE_W_STATES() do {                                         \
      if (nstates > cap_states) {                                        \
         int old = cap_states;                                           \
         cap_states = cap_states ? cap_states * 2 : 16;                  \
         while (cap_states < nstates) cap_states *= 2;                   \
         succ = xrealloc_array(succ, (size_t)cap_states * nvals,         \
                               sizeof(uint8_t));                         \
         memset(succ + (size_t)old * nvals, 0,                           \
                (size_t)(cap_states - old) * nvals);                     \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,           \
                              sizeof(int));                              \
         for (int i = old * nvals; i < cap_states * nvals; i++)          \
            nxt[i] = -1;                                                 \
      }                                                                  \
   } while (0)

   within_key_t k0 = { s2->start, 0, s1->empty };
   ADD_W_STATE(k0);
   ENSURE_W_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_W_STATES();
      within_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool succ2 = s2->succ[(size_t)k.s2 * nvals + val];
         int next2 = s2->nxt[(size_t)k.s2 * nvals + val];

         uint64_t S1 = k.active1 | (1ULL << s1->start);
         bool succ1 = false;
         uint64_t next1 = 0;
         for (int st = 0; st < s1->nstates; st++) {
            if (!((S1 >> st) & 1))
               continue;
            if (s1->succ[(size_t)st * nvals + val])
               succ1 = true;
            int ns = s1->nxt[(size_t)st * nvals + val];
            if (ns >= 0)
               next1 |= 1ULL << ns;
         }
         bool found = k.found || succ1;
         succ[(size_t)si * nvals + val] = (succ2 && found) ? 1 : 0;
         if (next2 >= 0) {
            within_key_t nk = { next2, next1, found };
            ADD_W_STATE(nk);
            nxt[(size_t)si * nvals + val] =
               within_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_W_STATES();

   seq_dfa_t *d = seq_dfa_new(nstates, nvals);
   d->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
      memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_W_STATE
   #undef ENSURE_W_STATES
   return d;
}

static seq_dfa_t *compile_seq_dfa(sva_builder_t *b, vlog_node_t v)
{
   if (vlog_kind(v) == V_SVA_OP) {
      vlog_sva_op_t op = vlog_subkind(v);
      if (op == V_SVA_CLOCKED)
         return compile_seq_dfa(b, vlog_param(v, 0));
      switch (op) {
      case V_SVA_AND:
         {
            seq_dfa_t *a = compile_seq_dfa(b, vlog_param(v, 0));
            seq_dfa_t *c = compile_seq_dfa(b, vlog_param(v, 1));
            seq_dfa_t *d = seq_dfa_and(b, a, c);
            seq_dfa_free(a); seq_dfa_free(c);
            return d;
         }
      case V_SVA_OR:
         {
            seq_dfa_t *a = compile_seq_dfa(b, vlog_param(v, 0));
            seq_dfa_t *c = compile_seq_dfa(b, vlog_param(v, 1));
            seq_dfa_t *d = seq_dfa_or(b, a, c);
            seq_dfa_free(a); seq_dfa_free(c);
            return d;
         }
      case V_SVA_INTERSECT:
         {
            seq_dfa_t *a = compile_seq_dfa(b, vlog_param(v, 0));
            seq_dfa_t *c = compile_seq_dfa(b, vlog_param(v, 1));
            seq_dfa_t *d = seq_dfa_intersect(b, a, c);
            seq_dfa_free(a); seq_dfa_free(c);
            return d;
         }
      case V_SVA_WITHIN:
         {
            seq_dfa_t *a = compile_seq_dfa(b, vlog_param(v, 0));
            seq_dfa_t *c = compile_seq_dfa(b, vlog_param(v, 1));
            seq_dfa_t *d = seq_dfa_within(b, a, c);
            seq_dfa_free(a); seq_dfa_free(c);
            return d;
         }
      case V_SVA_THROUGHOUT:
         {
            int leaf = get_leaf(b, vlog_param(v, 0));
            seq_dfa_t *s = compile_seq_dfa(b, vlog_param(v, 1));
            seq_dfa_t *d = seq_dfa_throughout(b, leaf, s);
            seq_dfa_free(s);
            return d;
         }
      case V_SVA_FIRST_MATCH:
         {
            seq_dfa_t *s = compile_seq_dfa(b, vlog_param(v, 0));
            seq_dfa_t *d = seq_dfa_first_match(b, s);
            seq_dfa_free(s);
            return d;
         }
      default:
         break;
      }
   }

   snfa_t nfa = {};
   nfa_frag_t f = build_nfa_frag(b, &nfa, v);
   seq_dfa_t *d = nfa_to_dfa(b, &nfa, f.start, f.acc, f.nacc);
   frag_free(&f);
   snfa_free(&nfa);
   return d;
}

// ---------------------------------------------------------------------------
// Property automaton

typedef struct {
   int      nstates;
   int      nleaves;
   int      nvals;
   uint8_t *out;
   uint8_t *nv;    // non-vacuity bit reported with out (also for FAIL/NEXT)
   int     *nxt;
   int      start;
} pa_t;

static pa_t *pa_new(int nstates, int nleaves)
{
   pa_t *p = xcalloc(sizeof(pa_t));
   p->nstates = nstates;
   p->nleaves = nleaves;
   p->nvals = 1 << nleaves;
   p->out = xcalloc_array((size_t)nstates * p->nvals, sizeof(uint8_t));
   p->nv = xcalloc_array((size_t)nstates * p->nvals, sizeof(uint8_t));
   p->nxt = xmalloc_array((size_t)nstates * p->nvals, sizeof(int));
   for (int i = 0; i < nstates * p->nvals; i++)
      p->nxt[i] = -1;
   return p;
}

static void pa_free(pa_t *p)
{
   if (p == NULL)
      return;
   free(p->out);
   free(p->nv);
   free(p->nxt);
   free(p);
}

static pa_t *pa_clone(const pa_t *src)
{
   pa_t *p = pa_new(src->nstates, src->nleaves);
   p->start = src->start;
   memcpy(p->out, src->out, (size_t)src->nstates * src->nvals);
   memcpy(p->nv, src->nv, (size_t)src->nstates * src->nvals);
   memcpy(p->nxt, src->nxt,
          (size_t)src->nstates * src->nvals * sizeof(int));
   return p;
}

static pa_t *pa_from_dfa(seq_dfa_t *d, int nleaves)
{
   pa_t *p = pa_new(d->nstates, nleaves);
   p->start = d->start;
   for (int s = 0; s < d->nstates; s++) {
      for (int val = 0; val < p->nvals; val++) {
         size_t idx = (size_t)s * p->nvals + val;
         if (d->succ[(size_t)s * d->nvals + val]) {
            p->out[idx] = TEMP_OUT_SUCC_NV;
         }
         else if (d->nxt[(size_t)s * d->nvals + val] >= 0) {
            p->out[idx] = TEMP_OUT_NEXT;
            p->nxt[idx] = d->nxt[(size_t)s * d->nvals + val];
         }
         else {
            p->out[idx] = TEMP_OUT_FAIL;
         }
         // eval_prop sets *nv = true for sequence properties regardless
         p->nv[idx] = 1;
      }
   }
   return p;
}

static pa_t *pa_force_nv(pa_t *p)
{
   for (int i = 0; i < p->nstates * p->nvals; i++) {
      if (p->out[i] == TEMP_OUT_SUCC_VAC)
         p->out[i] = TEMP_OUT_SUCC_NV;
      p->nv[i] = 1;
   }
   return p;
}

static pa_t *pa_align_start(sva_builder_t *b, pa_t *p, int clk)
{
   if (!b->multiclock)
      return p;
   const int nvals = b->nvals;
   const int nstates = 1 + p->nstates;
   if (nstates > MAX_PA_STATES)
      fatal("sorry, SVA property automaton exceeded state limit (%d) "
            "for formal synthesis", MAX_PA_STATES);
   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int val = 0; val < nvals; val++) {
      if (!val_edge(b, val, clk)) {
         r->out[val] = TEMP_OUT_NEXT;
         r->nv[val] = 1;
         r->nxt[val] = 0;
      }
      else {
         size_t src = (size_t)p->start * nvals + val;
         r->out[val] = p->out[src];
         r->nv[val] = p->nv[src];
         if (p->out[src] == TEMP_OUT_NEXT)
            r->nxt[val] = p->nxt[src] + 1;
      }
   }
   for (int s = 0; s < p->nstates; s++) {
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)s * nvals + val;
         size_t dst = (size_t)(s + 1) * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == TEMP_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + 1;
      }
   }
   pa_free(p);
   return r;
}

static pa_t *pa_not(sva_builder_t *b, const pa_t *a)
{
   pa_t *p = pa_clone(a);
   for (int i = 0; i < p->nstates * p->nvals; i++) {
      switch (p->out[i]) {
      case TEMP_OUT_SUCC_NV:
      case TEMP_OUT_SUCC_VAC:
         p->out[i] = TEMP_OUT_FAIL;
         break;
      case TEMP_OUT_FAIL:
         p->out[i] = TEMP_OUT_SUCC_NV;
         break;
      default:
         break;
      }
      p->nv[i] = 1;
   }
   return p;
}

typedef struct {
   int a, b, c, d;
} pakey_t;

static int pa_key_find(pakey_t **keys, int n, pakey_t key)
{
   for (int i = 0; i < n; i++) {
      if (memcmp(&(*keys)[i], &key, sizeof(key)) == 0)
         return i;
   }
   return -1;
}

static void pa_eval_component(const pa_t *p, int state, int nvals, int val,
                              bool *is_true, bool *is_false, bool *is_pend,
                              bool *nv, int *next_code)
{
   *is_true = *is_false = *is_pend = false;
   *nv = false;
   *next_code = -3;
   if (state >= 0) {
      size_t idx = (size_t)state * nvals + val;
      uint8_t o = p->out[idx];
      uint8_t n = p->nv[idx];
      if (o == TEMP_OUT_SUCC_NV) {
         *is_true = true; *nv = true; *next_code = -1;
      }
      else if (o == TEMP_OUT_SUCC_VAC) {
         *is_true = true; *nv = false; *next_code = -2;
      }
      else if (o == TEMP_OUT_FAIL) {
         *is_false = true; *nv = n != 0; *next_code = n ? -4 : -3;
      }
      else {
         *is_pend = true; *nv = n != 0;
         int ns = p->nxt[idx];
         *next_code = ns >= 0 ? ns : (n ? -4 : -3);
      }
   }
   else if (state == -1) {
      *is_true = true; *nv = true; *next_code = -1;
   }
   else if (state == -2) {
      *is_true = true; *nv = false; *next_code = -2;
   }
   else {
      *is_false = true; *nv = (state == -4); *next_code = state;
   }
}

static pa_t *pa_product(sva_builder_t *b, pa_t *a, pa_t *c, bool is_and)
{
   const int nvals = a->nvals;
   const int nleaves = a->nleaves;
   pakey_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *out = NULL;
   uint8_t *nvout = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_PA_STATE(KEY) do {                                         \
      int __id = pa_key_find(&keys, nstates, (KEY));                     \
      if (__id < 0) {                                                    \
         if (nstates >= MAX_PA_STATES)                                   \
            fatal("sorry, SVA property automaton exceeded state limit "  \
                  "(%d) for formal synthesis", MAX_PA_STATES);           \
         if (nstates == cap) {                                           \
            cap = cap ? cap * 2 : 16;                                    \
            keys = xrealloc_array(keys, cap, sizeof(pakey_t));           \
         }                                                               \
         __id = nstates++;                                               \
         keys[__id] = (KEY);                                             \
      }                                                                  \
   } while (0)

   #define ENSURE_PA_STATES() do {                                        \
      if (nstates > cap_states) {                                        \
         int old = cap_states;                                           \
         cap_states = cap_states ? cap_states * 2 : 16;                  \
         while (cap_states < nstates) cap_states *= 2;                   \
         out = xrealloc_array(out, (size_t)cap_states * nvals,           \
                              sizeof(uint8_t));                          \
         memset(out + (size_t)old * nvals, 0,                            \
                (size_t)(cap_states - old) * nvals);                     \
         nvout = xrealloc_array(nvout, (size_t)cap_states * nvals,       \
                                sizeof(uint8_t));                        \
         memset(nvout + (size_t)old * nvals, 0,                          \
                (size_t)(cap_states - old) * nvals);                     \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,           \
                              sizeof(int));                              \
         for (int i = old * nvals; i < cap_states * nvals; i++)          \
            nxt[i] = -1;                                                 \
      }                                                                  \
   } while (0)

   pakey_t k0 = { a->start, 0, c->start, 0 };
   ADD_PA_STATE(k0);
   ENSURE_PA_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_PA_STATES();
      pakey_t k = keys[si];

      for (int val = 0; val < nvals; val++) {
         bool at, af, ap, b_t, bf, bp;
         bool anv, bnv;
         int anext, bnext;
         pa_eval_component(a, k.a, nvals, val, &at, &af, &ap, &anv,
                           &anext);
         pa_eval_component(c, k.c, nvals, val, &b_t, &bf, &bp, &bnv,
                           &bnext);
         bool rnv = anv || bnv;
         size_t idx = (size_t)si * nvals + val;
         nvout[idx] = rnv ? 1 : 0;
         if (is_and) {
            if (af || bf) {
               out[idx] = TEMP_OUT_FAIL;
               nxt[idx] = -1;
            }
            else if (at && b_t) {
               out[idx] = rnv ? TEMP_OUT_SUCC_NV : TEMP_OUT_SUCC_VAC;
               nxt[idx] = -1;
            }
            else {
               pakey_t nk = { anext, 0, bnext, 0 };
               ADD_PA_STATE(nk);
               out[idx] = TEMP_OUT_NEXT;
               nxt[idx] = -1;
            }
         }
         else {
            if (at || b_t) {
               out[idx] = rnv ? TEMP_OUT_SUCC_NV : TEMP_OUT_SUCC_VAC;
               nxt[idx] = -1;
            }
            else if (af && bf) {
               out[idx] = TEMP_OUT_FAIL;
               nxt[idx] = -1;
            }
            else {
               pakey_t nk = { anext, 0, bnext, 0 };
               ADD_PA_STATE(nk);
               out[idx] = TEMP_OUT_NEXT;
               nxt[idx] = -1;
            }
         }
      }
   }
   ENSURE_PA_STATES();

   for (int si = 0; si < nstates; si++) {
      pakey_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)si * nvals + val;
         if (out[idx] != TEMP_OUT_NEXT)
            continue;
         bool at, af, ap, b_t, bf, bp;
         bool anv, bnv;
         int anext, bnext;
         pa_eval_component(a, k.a, nvals, val, &at, &af, &ap, &anv,
                           &anext);
         pa_eval_component(c, k.c, nvals, val, &b_t, &bf, &bp, &bnv,
                           &bnext);
         pakey_t nk = { anext, 0, bnext, 0 };
         int id = pa_key_find(&keys, nstates, nk);
         if (id < 0)
            fatal("internal SVA product state error");
         nxt[idx] = id;
      }
   }

   pa_t *p = pa_new(nstates, nleaves);
   p->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(p->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
      memcpy(p->nv + (size_t)s * nvals, nvout + (size_t)s * nvals, nvals);
      memcpy(p->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(out); free(nvout); free(nxt); free(keys);
   #undef ADD_PA_STATE
   #undef ENSURE_PA_STATES
   return p;
}

static pa_t *pa_select(sva_builder_t *b, int cond_leaf, pa_t *p, pa_t *q)
{
   const int nvals = b->nvals;
   const int off_p = 1;
   const int off_q = 1 + p->nstates;
   const int nstates = 1 + p->nstates + (q ? q->nstates : 0);
   if (nstates > MAX_PA_STATES)
      fatal("sorry, SVA property automaton exceeded state limit (%d) "
            "for formal synthesis", MAX_PA_STATES);
   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;

   for (int val = 0; val < nvals; val++) {
      bool cond = (val >> cond_leaf) & 1;
      if (cond) {
         size_t src = (size_t)p->start * nvals + val;
         uint8_t o = p->out[src];
         r->out[val] = o;
         r->nv[val] = p->nv[src];
         if (o == TEMP_OUT_NEXT)
            r->nxt[val] = p->nxt[src] + off_p;
      }
      else if (q != NULL) {
         size_t src = (size_t)q->start * nvals + val;
         uint8_t o = q->out[src];
         r->out[val] = o;
         r->nv[val] = q->nv[src];
         if (o == TEMP_OUT_NEXT)
            r->nxt[val] = q->nxt[src] + off_q;
      }
      else {
         r->out[val] = TEMP_OUT_SUCC_VAC;
         r->nv[val] = 0;
      }
   }

   for (int s = 0; s < p->nstates; s++) {
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)s * nvals + val;
         size_t dst = (size_t)(s + off_p) * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == TEMP_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + off_p;
      }
   }
   if (q != NULL) {
      for (int s = 0; s < q->nstates; s++) {
         for (int val = 0; val < nvals; val++) {
            size_t src = (size_t)s * nvals + val;
            size_t dst = (size_t)(s + off_q) * nvals + val;
            r->out[dst] = q->out[src];
            r->nv[dst] = q->nv[src];
            if (q->out[src] == TEMP_OUT_NEXT)
               r->nxt[dst] = q->nxt[src] + off_q;
         }
      }
   }
   return r;
}

static pa_t *pa_abort(sva_builder_t *b, int cond_leaf, pa_t *p, bool accept,
                      int clk, bool sync)
{
   pa_t *r = pa_clone(p);
   const int nvals = b->nvals;
   for (int s = 0; s < r->nstates; s++) {
      for (int val = 0; val < nvals; val++) {
         bool cond = ((val >> cond_leaf) & 1) != 0;
         if (cond && (!b->multiclock || !sync || val_edge(b, val, clk))) {
            size_t idx = (size_t)s * nvals + val;
            r->out[idx] = accept ? TEMP_OUT_SUCC_NV : TEMP_OUT_FAIL;
            r->nv[idx] = 1;
            r->nxt[idx] = -1;
         }
      }
   }
   return r;
}

static pa_t *pa_delay(sva_builder_t *b, pa_t *p, int ticks, int clk)
{
   if (ticks == 0)
      return pa_clone(p);

   const int nvals = b->nvals;
   if (ticks > MAX_PA_STATES || ticks + p->nstates > MAX_PA_STATES)
      fatal("sorry, SVA property delay exceeded state limit (%d) "
            "for formal synthesis", MAX_PA_STATES);
   const int nstates = ticks + p->nstates;
   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int i = 0; i < ticks; i++) {
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)i * nvals + val;
         if (b->multiclock && !val_edge(b, val, clk)) {
            r->out[idx] = TEMP_OUT_NEXT;
            r->nv[idx] = 1;
            r->nxt[idx] = i;
         }
         else {
            r->out[idx] = TEMP_OUT_NEXT;
            r->nv[idx] = 1;
            r->nxt[idx] = i + 1;
         }
      }
   }
   for (int s = 0; s < p->nstates; s++) {
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)s * nvals + val;
         size_t dst = (size_t)(s + ticks) * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == TEMP_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + ticks;
      }
   }
   return r;
}

static pa_t *pa_always_unbounded(sva_builder_t *b, pa_t *p)
{
   if (p->nstates > 64)
      fatal("sorry, SVA always property automaton is too large for formal synthesis");
   const int nvals = b->nvals;
   uint64_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *out = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_ALW_STATE(SUB) do {                                        \
      int __id = -1;                                                      \
      for (int __i = 0; __i < nstates; __i++)                             \
         if (keys[__i] == (SUB)) { __id = __i; break; }                   \
      if (__id < 0) {                                                     \
         if (nstates >= MAX_PA_STATES)                                    \
            fatal("sorry, SVA property automaton exceeded state limit "   \
                  "(%d) for formal synthesis", MAX_PA_STATES);            \
         if (nstates == cap) {                                            \
            cap = cap ? cap * 2 : 16;                                     \
            keys = xrealloc_array(keys, cap, sizeof(uint64_t));           \
         }                                                                \
         __id = nstates++;                                                \
         keys[__id] = (SUB);                                              \
      }                                                                   \
   } while (0)

   #define ENSURE_ALW_STATES() do {                                       \
      if (nstates > cap_states) {                                         \
         int old = cap_states;                                            \
         cap_states = cap_states ? cap_states * 2 : 16;                   \
         while (cap_states < nstates) cap_states *= 2;                    \
         out = xrealloc_array(out, (size_t)cap_states * nvals,            \
                              sizeof(uint8_t));                           \
         memset(out + (size_t)old * nvals, 0,                             \
                (size_t)(cap_states - old) * nvals);                      \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,            \
                              sizeof(int));                               \
         for (int i = old * nvals; i < cap_states * nvals; i++)           \
            nxt[i] = -1;                                                  \
      }                                                                   \
   } while (0)

   uint64_t start_sub = 1ULL << p->start;
   ADD_ALW_STATE(start_sub);
   ENSURE_ALW_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_ALW_STATES();
      uint64_t sub = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool fail = false;
         uint64_t nextsub = 0;
         for (int st = 0; st < p->nstates; st++) {
            if (!((sub >> st) & 1))
               continue;
            size_t idx = (size_t)st * nvals + val;
            uint8_t o = p->out[idx];
            if (o == TEMP_OUT_FAIL) {
               fail = true;
               break;
            }
            else if (o == TEMP_OUT_NEXT)
               nextsub |= 1ULL << p->nxt[idx];
         }
         size_t idx = (size_t)si * nvals + val;
         if (fail) {
            out[idx] = TEMP_OUT_FAIL;
            nxt[idx] = -1;
         }
         else {
            nextsub |= 1ULL << p->start;
            ADD_ALW_STATE(nextsub);
            out[idx] = TEMP_OUT_NEXT;
            nxt[idx] = -1; // patched below
         }
      }
   }
   ENSURE_ALW_STATES();

   // Resolve next ids now that all states exist
   for (int si = 0; si < nstates; si++) {
      uint64_t sub = keys[si];
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)si * nvals + val;
         if (out[idx] != TEMP_OUT_NEXT)
            continue;
         bool fail = false;
         uint64_t nextsub = 0;
         for (int st = 0; st < p->nstates; st++) {
            if (!((sub >> st) & 1))
               continue;
            size_t pidx = (size_t)st * nvals + val;
            if (p->out[pidx] == TEMP_OUT_FAIL) {
               fail = true;
               break;
            }
            else if (p->out[pidx] == TEMP_OUT_NEXT)
               nextsub |= 1ULL << p->nxt[pidx];
         }
         if (fail)
            out[idx] = TEMP_OUT_FAIL;
         else {
            nextsub |= 1ULL << p->start;
            int id = -1;
            for (int k = 0; k < nstates; k++)
               if (keys[k] == nextsub) { id = k; break; }
            if (id < 0)
               fatal("internal SVA always state error");
            nxt[idx] = id;
         }
      }
   }

   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
      for (int v = 0; v < nvals; v++)
         r->nv[(size_t)s * nvals + v] = 1;
      memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(out); free(nxt); free(keys);
   #undef ADD_ALW_STATE
   #undef ENSURE_ALW_STATES
   return r;
}

static pa_t *pa_implication(sva_builder_t *b, seq_dfa_t *ante, pa_t *cons,
                            bool overlap)
{
   if (cons->nstates > 64)
      fatal("sorry, SVA implication consequent automaton is too large for formal synthesis");
   const int nvals = b->nvals;
   typedef struct { int a; uint64_t cset; bool any; } imp_key_t;
   imp_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *out = NULL;
   uint8_t *nvout = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_IMP_STATE(KEY) do {                                        \
      int __id = -1;                                                      \
      for (int __i = 0; __i < nstates; __i++) {                           \
         if (keys[__i].a == (KEY).a && keys[__i].cset == (KEY).cset       \
             && keys[__i].any == (KEY).any) { __id = __i; break; }        \
      }                                                                   \
      if (__id < 0) {                                                     \
         if (nstates >= MAX_PA_STATES)                                    \
            fatal("sorry, SVA property automaton exceeded state limit "   \
                  "(%d) for formal synthesis", MAX_PA_STATES);            \
         if (nstates == cap) {                                            \
            cap = cap ? cap * 2 : 16;                                     \
            keys = xrealloc_array(keys, cap, sizeof(imp_key_t));          \
         }                                                                \
         __id = nstates++;                                                \
         keys[__id] = (KEY);                                              \
      }                                                                   \
   } while (0)

   #define ENSURE_IMP_STATES() do {                                       \
      if (nstates > cap_states) {                                         \
         int old = cap_states;                                            \
         cap_states = cap_states ? cap_states * 2 : 16;                   \
         while (cap_states < nstates) cap_states *= 2;                    \
         out = xrealloc_array(out, (size_t)cap_states * nvals,            \
                              sizeof(uint8_t));                           \
         memset(out + (size_t)old * nvals, 0,                             \
                (size_t)(cap_states - old) * nvals);                      \
         nvout = xrealloc_array(nvout, (size_t)cap_states * nvals,        \
                                sizeof(uint8_t));                         \
         memset(nvout + (size_t)old * nvals, 0,                           \
                (size_t)(cap_states - old) * nvals);                      \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,            \
                              sizeof(int));                               \
         for (int i = old * nvals; i < cap_states * nvals; i++)           \
            nxt[i] = -1;                                                  \
      }                                                                   \
   } while (0)

   imp_key_t k0 = { ante->start, 0, false };
   ADD_IMP_STATE(k0);
   ENSURE_IMP_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_IMP_STATES();
      imp_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool a_succ = k.a >= 0
            && ante->succ[(size_t)k.a * nvals + val];
         int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;

         bool fail = false;
         bool any = k.any;
         uint64_t next_cset = 0;

         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            size_t cidx = (size_t)st * nvals + val;
            uint8_t o = cons->out[cidx];
            any |= cons->nv[cidx] != 0;
            if (o == TEMP_OUT_FAIL)
               fail = true;
            else if (o == TEMP_OUT_NEXT)
               next_cset |= 1ULL << cons->nxt[cidx];
         }

         if (a_succ) {
            if (overlap) {
               size_t cidx = (size_t)cons->start * nvals + val;
               uint8_t o = cons->out[cidx];
               any |= cons->nv[cidx] != 0;
               if (o == TEMP_OUT_FAIL)
                  fail = true;
               else if (o == TEMP_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            else {
               next_cset |= 1ULL << cons->start;
               any = true;
            }
         }

         size_t idx = (size_t)si * nvals + val;
         nvout[idx] = any ? 1 : 0;
         if (fail) {
            out[idx] = TEMP_OUT_FAIL;
            nxt[idx] = -1;
            continue;
         }

         bool a_open = a_next >= 0;
         bool c_pending = next_cset != 0;
         if (a_open || c_pending) {
            imp_key_t nk = { a_next, next_cset, any };
            ADD_IMP_STATE(nk);
            out[idx] = TEMP_OUT_NEXT;
            nxt[idx] = -1;
         }
         else {
            out[idx] = any ? TEMP_OUT_SUCC_NV : TEMP_OUT_SUCC_VAC;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_IMP_STATES();

   // Resolve next ids after all states are known
   for (int si = 0; si < nstates; si++) {
      imp_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)si * nvals + val;
         if (out[idx] != TEMP_OUT_NEXT)
            continue;
         bool a_succ = k.a >= 0
            && ante->succ[(size_t)k.a * nvals + val];
         int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;
         bool fail = false;
         bool any = k.any;
         uint64_t next_cset = 0;
         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            size_t cidx = (size_t)st * nvals + val;
            uint8_t o = cons->out[cidx];
            any |= cons->nv[cidx] != 0;
            if (o == TEMP_OUT_FAIL)
               fail = true;
            else if (o == TEMP_OUT_NEXT)
               next_cset |= 1ULL << cons->nxt[cidx];
         }
         if (a_succ) {
            if (overlap) {
               size_t cidx = (size_t)cons->start * nvals + val;
               uint8_t o = cons->out[cidx];
               any |= cons->nv[cidx] != 0;
               if (o == TEMP_OUT_FAIL)
                  fail = true;
               else if (o == TEMP_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            else {
               next_cset |= 1ULL << cons->start;
               any = true;
            }
         }
         if (fail)
            fatal("internal SVA implication fail state error");
         imp_key_t nk = { a_next, next_cset, any };
         int id = -1;
         for (int q = 0; q < nstates; q++) {
            if (keys[q].a == nk.a && keys[q].cset == nk.cset
                && keys[q].any == nk.any) { id = q; break; }
         }
         if (id < 0)
            fatal("internal SVA implication state error");
         nxt[idx] = id;
      }
   }

   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
      memcpy(r->nv + (size_t)s * nvals, nvout + (size_t)s * nvals, nvals);
      memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(out); free(nvout); free(nxt); free(keys);
   #undef ADD_IMP_STATE
   #undef ENSURE_IMP_STATES
   return r;
}

static pa_t *pa_implies(sva_builder_t *b, pa_t *a, pa_t *c)
{
   const int nvals = b->nvals;
   typedef struct { int sa, sc; } imp2_key_t;
   imp2_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *out = NULL;
   uint8_t *nvout = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_IMPL_STATE(KEY) do {                                       \
      int __id = -1;                                                      \
      for (int __i = 0; __i < nstates; __i++)                             \
         if (keys[__i].sa == (KEY).sa && keys[__i].sc == (KEY).sc) {      \
            __id = __i; break; }                                          \
      if (__id < 0) {                                                     \
         if (nstates >= MAX_PA_STATES)                                    \
            fatal("sorry, SVA property automaton exceeded state limit "   \
                  "(%d) for formal synthesis", MAX_PA_STATES);            \
         if (nstates == cap) {                                            \
            cap = cap ? cap * 2 : 16;                                     \
            keys = xrealloc_array(keys, cap, sizeof(imp2_key_t));         \
         }                                                                \
         __id = nstates++;                                                \
         keys[__id] = (KEY);                                              \
      }                                                                   \
   } while (0)

   #define ENSURE_IMPL_STATES() do {                                            if (nstates > cap_states) {                                                  int old = cap_states;                                                     cap_states = cap_states ? cap_states * 2 : 16;                            while (cap_states < nstates) cap_states *= 2;                             out = xrealloc_array(out, (size_t)cap_states * nvals,                                          sizeof(uint8_t));                                    memset(out + (size_t)old * nvals, 0,                                             (size_t)(cap_states - old) * nvals);                               nvout = xrealloc_array(nvout, (size_t)cap_states * nvals,                                      sizeof(uint8_t));                                    memset(nvout + (size_t)old * nvals, 0,                                           (size_t)(cap_states - old) * nvals);                             nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,                                          sizeof(int));                                        for (int i = old * nvals; i < cap_states * nvals; i++)                       nxt[i] = -1;                                                        }                                                                      } while (0)

   imp2_key_t k0 = { a->start, c->start };
   ADD_IMPL_STATE(k0);
   ENSURE_IMPL_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_IMPL_STATES();
      imp2_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool a_true = false, a_false = false;
         int a_next = -1;
         if (k.sa == -1)
            a_true = true;
         else if (k.sa >= 0) {
            uint8_t o = a->out[(size_t)k.sa * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               a_true = true;
            else if (o == TEMP_OUT_FAIL)
               a_false = true;
            else
               a_next = a->nxt[(size_t)k.sa * nvals + val];
         }

         bool b_true = false, b_false = false;
         int b_next = -1;
         if (k.sc == -1)
            b_false = true;
         else if (k.sc >= 0) {
            uint8_t o = c->out[(size_t)k.sc * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               b_true = true;
            else if (o == TEMP_OUT_FAIL)
               b_false = true;
            else
               b_next = c->nxt[(size_t)k.sc * nvals + val];
         }

         size_t idx = (size_t)si * nvals + val;
         nvout[idx] = a_true ? 1 : 0;
         if (a_false) {
            out[idx] = TEMP_OUT_SUCC_VAC;
            nxt[idx] = -1;
         }
         else if (b_true) {
            out[idx] = a_true ? TEMP_OUT_SUCC_NV : TEMP_OUT_SUCC_VAC;
            nxt[idx] = -1;
         }
         else if (a_true && b_false) {
            out[idx] = TEMP_OUT_FAIL;
            nxt[idx] = -1;
         }
         else {
            int nsa = a_true ? -1 : a_next;
            int nsc = b_false ? -1 : b_next;
            imp2_key_t nk = { nsa, nsc };
            ADD_IMPL_STATE(nk);
            out[idx] = TEMP_OUT_NEXT;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_IMPL_STATES();

   for (int si = 0; si < nstates; si++) {
      imp2_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)si * nvals + val;
         if (out[idx] != TEMP_OUT_NEXT)
            continue;
         bool a_true = k.sa == -1;
         int a_next = -1;
         if (k.sa >= 0) {
            uint8_t o = a->out[(size_t)k.sa * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               a_true = true;
            else if (o == TEMP_OUT_NEXT)
               a_next = a->nxt[(size_t)k.sa * nvals + val];
         }
         bool b_false = k.sc == -1;
         int b_next = -1;
         if (k.sc >= 0) {
            uint8_t o = c->out[(size_t)k.sc * nvals + val];
            if (o == TEMP_OUT_FAIL)
               b_false = true;
            else if (o == TEMP_OUT_NEXT)
               b_next = c->nxt[(size_t)k.sc * nvals + val];
         }
         int nsa = a_true ? -1 : a_next;
         int nsc = b_false ? -1 : b_next;
         int id = -1;
         for (int q = 0; q < nstates; q++) {
            if (keys[q].sa == nsa && keys[q].sc == nsc) { id = q; break; }
         }
         if (id < 0)
            fatal("internal SVA implies state error");
         nxt[idx] = id;
      }
   }

   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
      memcpy(r->nv + (size_t)s * nvals, nvout + (size_t)s * nvals, nvals);
      memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(out); free(nvout); free(nxt); free(keys);
   #undef ADD_IMPL_STATE
   #undef ENSURE_IMPL_STATES
   return r;
}

static pa_t *pa_followed_by(sva_builder_t *b, seq_dfa_t *ante,
                             pa_t *cons, bool overlap)
{
   if (cons->nstates > 64)
      fatal("sorry, SVA followed-by consequent automaton is too large "
            "for formal synthesis");
   const int nvals = b->nvals;
   typedef struct { int a; uint64_t cset; } fb_key_t;
   fb_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *out = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_FB_STATE(KEY) do {                                         \
      int __id = -1;                                                      \
      for (int __i = 0; __i < nstates; __i++) {                           \
         if (keys[__i].a == (KEY).a && keys[__i].cset == (KEY).cset) {    \
            __id = __i; break; }                                          \
      }                                                                   \
      if (__id < 0) {                                                     \
         if (nstates >= MAX_PA_STATES)                                    \
            fatal("sorry, SVA property automaton exceeded state limit "   \
                  "(%d) for formal synthesis", MAX_PA_STATES);            \
         if (nstates == cap) {                                            \
            cap = cap ? cap * 2 : 16;                                     \
            keys = xrealloc_array(keys, cap, sizeof(fb_key_t));           \
         }                                                                \
         __id = nstates++;                                                \
         keys[__id] = (KEY);                                              \
      }                                                                   \
   } while (0)

   #define ENSURE_FB_STATES() do {                                        \
      if (nstates > cap_states) {                                         \
         int old = cap_states;                                            \
         cap_states = cap_states ? cap_states * 2 : 16;                   \
         while (cap_states < nstates) cap_states *= 2;                    \
         out = xrealloc_array(out, (size_t)cap_states * nvals,            \
                              sizeof(uint8_t));                           \
         memset(out + (size_t)old * nvals, 0,                             \
                (size_t)(cap_states - old) * nvals);                      \
         nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,            \
                              sizeof(int));                               \
         for (int i = old * nvals; i < cap_states * nvals; i++)           \
            nxt[i] = -1;                                                  \
      }                                                                   \
   } while (0)

   fb_key_t k0 = { ante->start, 0 };
   ADD_FB_STATE(k0);
   ENSURE_FB_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_FB_STATES();
      fb_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         bool found = false;
         uint64_t next_cset = 0;
         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            size_t cidx = (size_t)st * nvals + val;
            uint8_t o = cons->out[cidx];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               found = true;
            else if (o == TEMP_OUT_NEXT)
               next_cset |= 1ULL << cons->nxt[cidx];
         }
         bool a_succ = k.a >= 0 && ante->succ[(size_t)k.a * nvals + val];
         int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;
         if (a_succ) {
            if (overlap) {
               size_t cidx = (size_t)cons->start * nvals + val;
               uint8_t o = cons->out[cidx];
               if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
                  found = true;
               else if (o == TEMP_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            else
               next_cset |= 1ULL << cons->start;
         }

         size_t idx = (size_t)si * nvals + val;
         if (found) {
            out[idx] = TEMP_OUT_SUCC_NV;
            nxt[idx] = -1;
         }
         else if (a_next >= 0 || next_cset != 0) {
            fb_key_t nk = { a_next, next_cset };
            ADD_FB_STATE(nk);
            out[idx] = TEMP_OUT_NEXT;
            nxt[idx] = -1;
         }
         else {
            out[idx] = TEMP_OUT_FAIL;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_FB_STATES();

   for (int si = 0; si < nstates; si++) {
      fb_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)si * nvals + val;
         if (out[idx] != TEMP_OUT_NEXT)
            continue;
         uint64_t next_cset = 0;
         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            size_t cidx = (size_t)st * nvals + val;
            if (cons->out[cidx] == TEMP_OUT_NEXT)
               next_cset |= 1ULL << cons->nxt[cidx];
         }
         bool a_succ = k.a >= 0 && ante->succ[(size_t)k.a * nvals + val];
         int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;
         if (a_succ) {
            if (overlap) {
               size_t cidx = (size_t)cons->start * nvals + val;
               if (cons->out[cidx] == TEMP_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            else
               next_cset |= 1ULL << cons->start;
         }
         int id = -1;
         for (int q = 0; q < nstates; q++) {
            if (keys[q].a == a_next && keys[q].cset == next_cset) {
               id = q;
               break;
            }
         }
         if (id < 0)
            fatal("internal SVA followed-by state error");
         nxt[idx] = id;
      }
   }

   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
      for (int v = 0; v < nvals; v++)
         r->nv[(size_t)s * nvals + v] = 1;
      memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(out); free(nxt); free(keys);
   #undef ADD_FB_STATE
   #undef ENSURE_FB_STATES
   return r;
}

static pa_t *pa_iff(sva_builder_t *b, pa_t *a, pa_t *c)
{
   const int nvals = b->nvals;
   typedef struct { int sa, sc; } iff_key_t;
   iff_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *out = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_IFF_STATE(KEY) do {                                        \
      int __id = -1;                                                      \
      for (int __i = 0; __i < nstates; __i++)                             \
         if (keys[__i].sa == (KEY).sa && keys[__i].sc == (KEY).sc) {      \
            __id = __i; break; }                                          \
      if (__id < 0) {                                                     \
         if (nstates >= MAX_PA_STATES)                                    \
            fatal("sorry, SVA property automaton exceeded state limit "   \
                  "(%d) for formal synthesis", MAX_PA_STATES);            \
         if (nstates == cap) {                                            \
            cap = cap ? cap * 2 : 16;                                     \
            keys = xrealloc_array(keys, cap, sizeof(iff_key_t));          \
         }                                                                \
         __id = nstates++;                                                \
         keys[__id] = (KEY);                                              \
      }                                                                   \
   } while (0)

   #define ENSURE_IFF_STATES() do {                                             if (nstates > cap_states) {                                                  int old = cap_states;                                                     cap_states = cap_states ? cap_states * 2 : 16;                            while (cap_states < nstates) cap_states *= 2;                             out = xrealloc_array(out, (size_t)cap_states * nvals,                                          sizeof(uint8_t));                                    memset(out + (size_t)old * nvals, 0,                                             (size_t)(cap_states - old) * nvals);                               nxt = xrealloc_array(nxt, (size_t)cap_states * nvals,                                          sizeof(int));                                        for (int i = old * nvals; i < cap_states * nvals; i++)                       nxt[i] = -1;                                                        }                                                                      } while (0)

   // Component status: >=0 pending state id, -1 TRUE, -2 FALSE
   iff_key_t k0 = { a->start, c->start };
   ADD_IFF_STATE(k0);
   ENSURE_IFF_STATES();

   for (int si = 0; si < nstates; si++) {
      ENSURE_IFF_STATES();
      iff_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         int nsa, nsc;
         if (k.sa < 0)
            nsa = k.sa;
         else {
            uint8_t o = a->out[(size_t)k.sa * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               nsa = -1;
            else if (o == TEMP_OUT_FAIL)
               nsa = -2;
            else
               nsa = a->nxt[(size_t)k.sa * nvals + val];
         }
         if (k.sc < 0)
            nsc = k.sc;
         else {
            uint8_t o = c->out[(size_t)k.sc * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               nsc = -1;
            else if (o == TEMP_OUT_FAIL)
               nsc = -2;
            else
               nsc = c->nxt[(size_t)k.sc * nvals + val];
         }

         size_t idx = (size_t)si * nvals + val;
         if (nsa < 0 && nsc < 0) {
            out[idx] = (nsa == nsc) ? TEMP_OUT_SUCC_NV : TEMP_OUT_FAIL;
            nxt[idx] = -1;
         }
         else {
            iff_key_t nk = { nsa, nsc };
            ADD_IFF_STATE(nk);
            out[idx] = TEMP_OUT_NEXT;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_IFF_STATES();

   for (int si = 0; si < nstates; si++) {
      iff_key_t k = keys[si];
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)si * nvals + val;
         if (out[idx] != TEMP_OUT_NEXT)
            continue;
         int nsa, nsc;
         if (k.sa < 0)
            nsa = k.sa;
         else {
            uint8_t o = a->out[(size_t)k.sa * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               nsa = -1;
            else if (o == TEMP_OUT_FAIL)
               nsa = -2;
            else
               nsa = a->nxt[(size_t)k.sa * nvals + val];
         }
         if (k.sc < 0)
            nsc = k.sc;
         else {
            uint8_t o = c->out[(size_t)k.sc * nvals + val];
            if (o == TEMP_OUT_SUCC_NV || o == TEMP_OUT_SUCC_VAC)
               nsc = -1;
            else if (o == TEMP_OUT_FAIL)
               nsc = -2;
            else
               nsc = c->nxt[(size_t)k.sc * nvals + val];
         }
         int id = -1;
         for (int q = 0; q < nstates; q++) {
            if (keys[q].sa == nsa && keys[q].sc == nsc) { id = q; break; }
         }
         if (id < 0)
            fatal("internal SVA iff state error");
         nxt[idx] = id;
      }
   }

   pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int s = 0; s < nstates; s++) {
      memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
      for (int v = 0; v < nvals; v++)
         r->nv[(size_t)s * nvals + v] = 1;
      memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
             nvals * sizeof(int));
   }
   free(out); free(nxt); free(keys);
   #undef ADD_IFF_STATE
   #undef ENSURE_IFF_STATES
   return r;
}

static bool is_sva_seq_expr(vlog_node_t v)
{
   if (vlog_kind(v) != V_SVA_OP)
      return true;
   switch (vlog_subkind(v)) {
   case V_SVA_DELAY:
   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
   case V_SVA_THROUGHOUT:
   case V_SVA_FIRST_MATCH:
      return true;
   case V_SVA_AND:
   case V_SVA_OR:
      return vlog_params(v) == 2
         && is_sva_seq_expr(vlog_param(v, 0))
         && is_sva_seq_expr(vlog_param(v, 1));
   default:
      return false;
   }
}

static pa_t *compile_leaf_prop(sva_builder_t *b, vlog_node_t v)
{
   int leaf = get_leaf(b, v);
   pa_t *p = pa_new(1, b->nleaves);
   p->start = 0;
   for (int val = 0; val < p->nvals; val++) {
      bool bit = ((val >> leaf) & 1) != 0;
      p->out[val] = bit ? TEMP_OUT_SUCC_NV : TEMP_OUT_FAIL;
      p->nv[val] = 1;
      p->nxt[val] = -1;
   }
   return p;
}

static pa_t *compile_prop(sva_builder_t *b, vlog_node_t v, bool align)
{
   if (vlog_kind(v) != V_SVA_OP) {
      pa_t *p = compile_leaf_prop(b, v);
      if (b->multiclock && align)
         p = pa_align_start(b, p, node_clk(b, v));
      return p;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   if (op == V_SVA_CLOCKED)
      return compile_prop(b, vlog_param(v, 0), align);

   const int np = vlog_params(v);
   const int clk = node_clk(b, v);
   #define FINISH_PROP(R) do {                                            \
      if (b->multiclock && align) (R) = pa_align_start(b, (R), clk);      \
      return (R);                                                          \
   } while (0)
   #define FINISH_ALWAYS(R) do {                                          \
      if (b->multiclock) (R) = pa_align_start(b, (R), clk);               \
      return (R);                                                          \
   } while (0)

   switch (op) {
   case V_SVA_NOT:
      {
         pa_t *a = compile_prop(b, vlog_param(v, 0), true);
         pa_t *r = pa_not(b, a);
         pa_free(a);
         FINISH_PROP(r);
      }
   case V_SVA_AND:
      {
         if (is_sva_seq_expr(v)) {
            seq_dfa_t *d = compile_seq_dfa(b, v);
            pa_t *r = pa_from_dfa(d, b->nleaves);
            seq_dfa_free(d);
            FINISH_PROP(r);
         }
         pa_t *a = compile_prop(b, vlog_param(v, 0), true);
         pa_t *c = compile_prop(b, vlog_param(v, 1), true);
         pa_t *r = pa_product(b, a, c, true);
         pa_free(a); pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_OR:
      {
         if (is_sva_seq_expr(v)) {
            seq_dfa_t *d = compile_seq_dfa(b, v);
            pa_t *r = pa_from_dfa(d, b->nleaves);
            seq_dfa_free(d);
            FINISH_PROP(r);
         }
         pa_t *a = compile_prop(b, vlog_param(v, 0), true);
         pa_t *c = compile_prop(b, vlog_param(v, 1), true);
         pa_t *r = pa_product(b, a, c, false);
         pa_free(a); pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_IMPLIES:
      {
         pa_t *a = compile_prop(b, vlog_param(v, 0), true);
         pa_t *c = compile_prop(b, vlog_param(v, 1), true);
         pa_t *r = pa_implies(b, a, c);
         pa_free(a); pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_IFF:
      {
         pa_t *a = compile_prop(b, vlog_param(v, 0), true);
         pa_t *c = compile_prop(b, vlog_param(v, 1), true);
         pa_t *r = pa_iff(b, a, c);
         pa_free(a); pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_IF:
      {
         int cond_leaf = get_leaf(b, vlog_value(v));
         pa_t *p = compile_prop(b, vlog_param(v, 0), true);
         pa_t *q = np > 1 ? compile_prop(b, vlog_param(v, 1), true) : NULL;
         pa_t *r = pa_select(b, cond_leaf, p, q);
         pa_free(p); pa_free(q);
         FINISH_ALWAYS(r);
      }
   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
      {
         if (op == V_SVA_S_NEXTTIME)
            fatal_sva(v, "strong SVA nexttime (liveness)");
         int64_t lo, hi;
         if (vlog_has_left(v)) {
            lo = sva_bound(vlog_left(v), v);
            hi = sva_bound(vlog_right(v), v);
         }
         else
            lo = hi = 1;
         if (hi < 0 || lo < 0 || lo > hi)
            fatal_sva(v, "unbounded SVA nexttime range");
         if (hi > MAX_PA_STATES)
            fatal_sva(v, "SVA nexttime bound too large");
         pa_t *p = compile_prop(b, vlog_param(v, 0), true);
         if (b->multiclock)
            p = pa_align_start(b, p, clk);
         pa_t *acc = NULL;
         for (int64_t k = lo; k <= hi; k++) {
            pa_t *d = pa_delay(b, p, (int)k, clk);
            if (acc == NULL)
               acc = d;
            else {
               pa_t *n = pa_product(b, acc, d, true);
               pa_free(acc); pa_free(d);
               acc = n;
            }
         }
         pa_free(p);
         pa_t *r = pa_force_nv(acc);
         FINISH_ALWAYS(r);
      }
   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
      {
         if (op == V_SVA_S_ALWAYS)
            fatal_sva(v, "strong SVA always (liveness)");
         int64_t lo = 0, hi = -1;
         if (vlog_has_left(v)) {
            lo = sva_bound(vlog_left(v), v);
            hi = sva_bound(vlog_right(v), v);
         }
         if (lo < 0)
            fatal_sva(v, "negative SVA always bound");
         if (lo > MAX_PA_STATES || (hi >= 0 && hi > MAX_PA_STATES))
            fatal_sva(v, "SVA always bound too large");
         pa_t *p = compile_prop(b, vlog_param(v, 0), true);
         if (b->multiclock)
            p = pa_align_start(b, p, clk);
         pa_t *r;
         if (hi < 0) {
            pa_t *au = pa_always_unbounded(b, p);
            if (lo > 0)
               r = pa_delay(b, au, (int)lo, clk);
            else
               r = pa_clone(au);
            pa_free(au);
         }
         else {
            if (lo > hi)
               fatal_sva(v, "reversed SVA always range");
            pa_t *acc = NULL;
            for (int64_t k = lo; k <= hi; k++) {
               pa_t *d = pa_delay(b, p, (int)k, clk);
               if (acc == NULL)
                  acc = d;
               else {
                  pa_t *n = pa_product(b, acc, d, true);
                  pa_free(acc); pa_free(d);
                  acc = n;
               }
            }
            r = acc;
         }
         pa_free(p);
         r = pa_force_nv(r);
         FINISH_ALWAYS(r);
      }
   case V_SVA_UNTIL:
   case V_SVA_S_UNTIL:
   case V_SVA_UNTIL_WITH:
   case V_SVA_S_UNTIL_WITH:
      {
         if (op == V_SVA_S_UNTIL || op == V_SVA_S_UNTIL_WITH)
            fatal_sva(v, "strong SVA until (liveness)");
         vlog_node_t pl = vlog_param(v, 0);
         vlog_node_t ql = vlog_param(v, 1);
         if (vlog_kind(pl) == V_SVA_OP || vlog_kind(ql) == V_SVA_OP)
            fatal_sva(v, "non-Boolean SVA until operand");
         int p_leaf = get_leaf(b, pl);
         int q_leaf = get_leaf(b, ql);
         bool with = op == V_SVA_UNTIL_WITH;
         pa_t *r = pa_new(1, b->nleaves);
         r->start = 0;
         for (int val = 0; val < r->nvals; val++) {
            r->nv[val] = 1;
            if (b->multiclock && !val_edge(b, val, clk)) {
               r->out[val] = TEMP_OUT_NEXT;
               r->nxt[val] = 0;
               continue;
            }
            bool p = (val >> p_leaf) & 1;
            bool q = (val >> q_leaf) & 1;
            if (q) {
               if (!with)
                  r->out[val] = TEMP_OUT_SUCC_NV;
               else
                  r->out[val] = p ? TEMP_OUT_SUCC_NV : TEMP_OUT_FAIL;
            }
            else if (!p)
               r->out[val] = TEMP_OUT_FAIL;
            else {
               r->out[val] = TEMP_OUT_NEXT;
               r->nxt[val] = 0;
            }
         }
         FINISH_ALWAYS(r);
      }
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      {
         int cond_leaf = get_leaf(b, vlog_value(v));
         pa_t *p = compile_prop(b, vlog_param(v, 0), true);
         bool accept = op == V_SVA_ACCEPT_ON || op == V_SVA_SYNC_ACCEPT_ON;
         bool sync = op == V_SVA_SYNC_ACCEPT_ON
            || op == V_SVA_SYNC_REJECT_ON;
         pa_t *r = pa_abort(b, cond_leaf, p, accept, clk, sync);
         pa_free(p);
         FINISH_PROP(r);
      }
   case V_SVA_DISABLE:
      fatal_sva(v, "nested SVA disable iff");
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
      {
         seq_dfa_t *ante = compile_seq_dfa(b, vlog_param(v, 0));
         pa_t *cons = compile_prop(b, vlog_param(v, 1), true);
         pa_t *r = pa_implication(b, ante, cons, op == V_SVA_IMPL_OVER);
         seq_dfa_free(ante);
         pa_free(cons);
         FINISH_PROP(r);
      }
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      {
         seq_dfa_t *ante = compile_seq_dfa(b, vlog_param(v, 0));
         pa_t *cons = compile_prop(b, vlog_param(v, 1), true);
         pa_t *r = pa_followed_by(b, ante, cons,
                                  op == V_SVA_FOLLOW_OVER);
         seq_dfa_free(ante);
         pa_free(cons);
         FINISH_PROP(r);
      }
   case V_SVA_STRONG:
      fatal_sva(v, "strong SVA sequence (liveness)");
   case V_SVA_WEAK:
      {
         vlog_node_t child = vlog_param(v, 0);
         pa_t *r;
         if (vlog_kind(child) != V_SVA_OP) {
            r = compile_leaf_prop(b, child);
         }
         else {
            seq_dfa_t *d = compile_seq_dfa(b, child);
            r = pa_from_dfa(d, b->nleaves);
            seq_dfa_free(d);
         }
         FINISH_PROP(r);
      }
   case V_SVA_MATCH:
      fatal_sva(v, "SVA local variables");
   default:
      break;
   }

   // Sequence expression used as a property
   if (is_seq_combinator(op) || op == V_SVA_DELAY || op == V_SVA_REPEAT
       || op == V_SVA_GOTO || op == V_SVA_NONCONS) {
      seq_dfa_t *d = compile_seq_dfa(b, v);
      pa_t *p = pa_from_dfa(d, b->nleaves);
      seq_dfa_free(d);
      FINISH_PROP(p);
   }

   fatal_sva(v, "unsupported SVA property operator");
   #undef FINISH_PROP
   #undef FINISH_ALWAYS
}


// ---------------------------------------------------------------------------
// M4 LV-free sub-expression monitors with custom start trigger

static bool is_const0_sig(rtlil_sig_t s);
static bool is_const1_sig(rtlil_sig_t s);

static rtlil_sig_t m4_truth(rtlil_mod_t *m, rtlil_sig_t *leaf_sigs,
                            const uint8_t *table, int level)
{
   if (level < 0)
      return table[0] ? rtlil_sig_one(m, 1) : rtlil_sig_zero(m, 1);
   int half = 1 << level;
   bool all0 = true, all1 = true;
   for (int i = 0; i < half * 2; i++) {
      if (table[i]) all0 = false;
      else all1 = false;
   }
   if (all0)
      return rtlil_sig_zero(m, 1);
   if (all1)
      return rtlil_sig_one(m, 1);
   rtlil_sig_t low = m4_truth(m, leaf_sigs, table, level - 1);
   rtlil_sig_t high = m4_truth(m, leaf_sigs, table + half, level - 1);
   return rtlil_mux(m, leaf_sigs[level], high, low);
}

static rtlil_sig_t m4_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (is_const0_sig(a) || is_const0_sig(b))
      return rtlil_sig_zero(m, 1);
   if (is_const1_sig(a))
      return b;
   if (is_const1_sig(b))
      return a;
   return rtlil_binop(m, "$logic_and", a, b, 1, false, false);
}

static rtlil_sig_t m4_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (is_const1_sig(a) || is_const1_sig(b))
      return rtlil_sig_one(m, 1);
   if (is_const0_sig(a))
      return b;
   if (is_const0_sig(b))
      return a;
   return rtlil_binop(m, "$logic_or", a, b, 1, false, false);
}

static bool is_const0_sig(rtlil_sig_t s)
{
   return s.width == 1 && s.bits[0].is_const && s.bits[0].cval == RTLIL_CONST_0;
}

static bool is_const1_sig(rtlil_sig_t s)
{
   return s.width == 1 && s.bits[0].is_const && s.bits[0].cval == RTLIL_CONST_1;
}

static rtlil_sig_t m4_leaf_sig(rtlil_mod_t *m, synth_ctx_t *ctx, vlog_node_t v)
{
   rtlil_sig_t s = synth_vlog_expr(m, v, ctx);
   if (s.width != 1)
      s = rtlil_sig_bool(m, s);
   return s;
}

static void m4_ff_bit(rtlil_mod_t *m, rtlil_sig_t clk, bool rising,
                      bool multiclock, rtlil_sig_t mc_edge,
                      const char *name, rtlil_sig_t d, rtlil_sig_t q)
{
   if (multiclock) {
      rtlil_cell_t *c = rtlil_add_cell(m, "$ff", name);
      rtlil_cell_param_int(c, "WIDTH", 1);
      rtlil_cell_connect(c, "D", rtlil_mux(m, mc_edge, d, q));
      rtlil_cell_connect(c, "Q", q);
   }
   else {
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", name);
      rtlil_cell_param_int(c, "WIDTH", 1);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1, rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", clk);
      rtlil_cell_connect(c, "D", d);
      rtlil_cell_connect(c, "Q", q);
   }
}

sva_m4_t sva_emit_lvfree_seq(rtlil_mod_t *m, synth_ctx_t *ctx,
                             vlog_node_t mod, vlog_node_t node,
                             vlog_node_t clk_expr, bool rising,
                             rtlil_sig_t start_en, rtlil_sig_t enable,
                             bool multiclock, rtlil_sig_t mc_edge,
                             int tag)
{
   sva_builder_t b = {
      .mod = m, .ctx = ctx, .vmod = mod,
      .clock_expr = clk_expr, .clk_rising = rising,
      .root_clk = 0, .nclks = 0, .multiclock = false,
   };
   collect_leaves(&b, node);
   b.nvals = 1 << b.nleaves;

   seq_dfa_t *d = compile_seq_dfa(&b, node);
   rtlil_sig_t *leaf = xcalloc_array(b.nleaves > 0 ? b.nleaves : 1,
                                     sizeof(rtlil_sig_t));
   for (int i = 0; i < b.nleaves; i++)
      leaf[i] = m4_leaf_sig(m, ctx, b.leaves[i]);

   rtlil_sig_t clk = { 0, NULL };
   if (!multiclock)
      clk = m4_leaf_sig(m, ctx, clk_expr);

   const int ns = d->nstates;
   const int nvals = b.nvals;
   rtlil_sig_t *q = xcalloc_array(ns > 0 ? ns : 1, sizeof(rtlil_sig_t));
   rtlil_sig_t *act = xcalloc_array(ns > 0 ? ns : 1, sizeof(rtlil_sig_t));
   rtlil_sig_t *nxt = xcalloc_array(ns > 0 ? ns : 1, sizeof(rtlil_sig_t));
   uint8_t *table = xcalloc_array(nvals, sizeof(uint8_t));
   for (int s = 0; s < ns; s++) {
      char name[64];
      snprintf(name, sizeof(name), "m4_%d_seq_q%d", tag, s);
      rtlil_wire_t *w = rtlil_add_wire(m, name, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(w, rtlil_sig_zero(m, 1));
      q[s] = rtlil_sig_from_wire(m, w);
      rtlil_sig_t base = q[s];
      if (s == d->start)
         base = m4_or(m, base, start_en);
      act[s] = m4_and(m, base, enable);
      nxt[s] = rtlil_sig_zero(m, 1);
   }

   rtlil_sig_t match = rtlil_sig_zero(m, 1);
   rtlil_sig_t fail = rtlil_sig_zero(m, 1);
   for (int s = 0; s < ns; s++) {
      bool any_succ = false, any_fail = false;
      for (int v = 0; v < nvals; v++) {
         size_t idx = (size_t)s * nvals + v;
         bool sc = d->succ[idx] != 0;
         bool fl = !sc && d->nxt[idx] < 0;
         table[v] = sc;
         any_succ |= sc;
         if (fl) any_fail = true;
      }
      if (any_succ) {
         rtlil_sig_t cond = m4_truth(m, leaf, table, b.nleaves - 1);
         match = m4_or(m, match, m4_and(m, act[s], cond));
      }
      if (any_fail) {
         for (int v = 0; v < nvals; v++) {
            size_t idx = (size_t)s * nvals + v;
            table[v] = !d->succ[idx] && d->nxt[idx] < 0;
         }
         rtlil_sig_t cond = m4_truth(m, leaf, table, b.nleaves - 1);
         fail = m4_or(m, fail, m4_and(m, act[s], cond));
      }
      for (int t = 0; t < ns; t++) {
         bool any = false;
         for (int v = 0; v < nvals; v++) {
            size_t idx = (size_t)s * nvals + v;
            bool hit = d->nxt[idx] == t;
            table[v] = hit;
            any |= hit;
         }
         if (!any)
            continue;
         rtlil_sig_t cond = m4_truth(m, leaf, table, b.nleaves - 1);
         nxt[t] = m4_or(m, nxt[t], m4_and(m, act[s], cond));
      }
   }
   if (d->empty)
      match = m4_or(m, match, m4_and(m, start_en, enable));

   if (multiclock) {
      match = m4_and(m, match, mc_edge);
      fail = m4_and(m, fail, mc_edge);
   }

   for (int s = 0; s < ns; s++) {
      char name[64];
      snprintf(name, sizeof(name), "m4_%d_seq_ff%d", tag, s);
      m4_ff_bit(m, clk, rising, multiclock, mc_edge, name, nxt[s], q[s]);
   }

   rtlil_sig_t alive = rtlil_sig_zero(m, 1);
   for (int s = 0; s < ns; s++)
      alive = m4_or(m, alive, act[s]);

   free(table);
   free(nxt);
   free(act);
   free(q);
   free(leaf);
   free(b.leaves);
   free(b.leaf_edge_clk);
   seq_dfa_free(d);
   return (sva_m4_t){ .match = match, .fail = fail,
                      .succ_vac = rtlil_sig_zero(m, 1), .alive = alive };
}

sva_m4_t sva_emit_lvfree_prop(rtlil_mod_t *m, synth_ctx_t *ctx,
                              vlog_node_t mod, vlog_node_t node,
                              vlog_node_t clk_expr, bool rising,
                              rtlil_sig_t start_en, rtlil_sig_t enable,
                              bool multiclock, rtlil_sig_t mc_edge,
                              int tag)
{
   sva_builder_t b = {
      .mod = m, .ctx = ctx, .vmod = mod,
      .clock_expr = clk_expr, .clk_rising = rising,
      .root_clk = 0, .nclks = 0, .multiclock = false,
   };
   collect_leaves(&b, node);
   b.nvals = 1 << b.nleaves;

   pa_t *p = compile_prop(&b, node, true);
   rtlil_sig_t *leaf = xcalloc_array(b.nleaves > 0 ? b.nleaves : 1,
                                     sizeof(rtlil_sig_t));
   for (int i = 0; i < b.nleaves; i++)
      leaf[i] = m4_leaf_sig(m, ctx, b.leaves[i]);

   rtlil_sig_t clk = { 0, NULL };
   if (!multiclock)
      clk = m4_leaf_sig(m, ctx, clk_expr);

   const int ns = p->nstates;
   const int nvals = b.nvals;
   rtlil_sig_t *q = xcalloc_array(ns > 0 ? ns : 1, sizeof(rtlil_sig_t));
   rtlil_sig_t *act = xcalloc_array(ns > 0 ? ns : 1, sizeof(rtlil_sig_t));
   rtlil_sig_t *nxt = xcalloc_array(ns > 0 ? ns : 1, sizeof(rtlil_sig_t));
   uint8_t *table = xcalloc_array(nvals, sizeof(uint8_t));
   for (int s = 0; s < ns; s++) {
      char name[64];
      snprintf(name, sizeof(name), "m4_%d_prop_q%d", tag, s);
      rtlil_wire_t *w = rtlil_add_wire(m, name, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(w, rtlil_sig_zero(m, 1));
      q[s] = rtlil_sig_from_wire(m, w);
      rtlil_sig_t base = q[s];
      if (s == p->start)
         base = m4_or(m, base, start_en);
      act[s] = m4_and(m, base, enable);
      nxt[s] = rtlil_sig_zero(m, 1);
   }

   rtlil_sig_t succ_nv = rtlil_sig_zero(m, 1);
   rtlil_sig_t succ_vac = rtlil_sig_zero(m, 1);
   rtlil_sig_t fail = rtlil_sig_zero(m, 1);
   rtlil_sig_t alive = rtlil_sig_zero(m, 1);
   for (int s = 0; s < ns; s++) {
      for (int kind = TEMP_OUT_SUCC_NV; kind <= TEMP_OUT_FAIL; kind++) {
         bool any = false;
         for (int v = 0; v < nvals; v++) {
            size_t idx = (size_t)s * nvals + v;
            bool hit = p->out[idx] == kind;
            table[v] = hit;
            any |= hit;
         }
         if (!any)
            continue;
         rtlil_sig_t cond = m4_truth(m, leaf, table, b.nleaves - 1);
         rtlil_sig_t ev = m4_and(m, act[s], cond);
         if (kind == TEMP_OUT_FAIL)
            fail = m4_or(m, fail, ev);
         else if (kind == TEMP_OUT_SUCC_NV)
            succ_nv = m4_or(m, succ_nv, ev);
         else
            succ_vac = m4_or(m, succ_vac, ev);
      }
      for (int t = 0; t < ns; t++) {
         bool any = false;
         for (int v = 0; v < nvals; v++) {
            size_t idx = (size_t)s * nvals + v;
            bool hit = p->out[idx] == TEMP_OUT_NEXT && p->nxt[idx] == t;
            table[v] = hit;
            any |= hit;
         }
         if (!any)
            continue;
         rtlil_sig_t cond = m4_truth(m, leaf, table, b.nleaves - 1);
         nxt[t] = m4_or(m, nxt[t], m4_and(m, act[s], cond));
      }
      {
         bool any = false;
         for (int v = 0; v < nvals; v++) {
            size_t idx = (size_t)s * nvals + v;
            bool hit = p->out[idx] == TEMP_OUT_NEXT;
            table[v] = hit;
            any |= hit;
         }
         if (any) {
            rtlil_sig_t cond = m4_truth(m, leaf, table, b.nleaves - 1);
            alive = m4_or(m, alive, m4_and(m, act[s], cond));
         }
      }
   }
   if (multiclock) {
      succ_nv = m4_and(m, succ_nv, mc_edge);
      succ_vac = m4_and(m, succ_vac, mc_edge);
      fail = m4_and(m, fail, mc_edge);
   }
   for (int s = 0; s < ns; s++) {
      char name[64];
      snprintf(name, sizeof(name), "m4_%d_prop_ff%d", tag, s);
      m4_ff_bit(m, clk, rising, multiclock, mc_edge, name, nxt[s], q[s]);
   }
   free(table);
   free(nxt);
   free(act);
   free(q);
   free(leaf);
   free(b.leaves);
   free(b.leaf_edge_clk);
   pa_free(p);
   return (sva_m4_t){ .match = succ_nv, .fail = fail,
                      .succ_vac = succ_vac, .alive = alive };
}

// ---------------------------------------------------------------------------
// Assertion extraction and emission

typedef struct {
   vlog_node_t *items;
   void       **envs;
   int         *nenvs;
   int          n, cap;
} assert_list_t;

// ---------------------------------------------------------------------------
// Immediate and deferred assertions

typedef struct {
   vlog_node_t node;
   vlog_node_t expr;
   vlog_node_t clk_expr;
   vlog_node_t clk_evc;
   bool        has_clk;
   bool        rising;
   vlog_kind_t kind;
} sva_imm_t;

typedef struct {
   sva_imm_t *items;
   int        n, cap;
} sva_imm_list_t;

static void imm_list_add(sva_imm_list_t *list, vlog_node_t node,
                         vlog_node_t expr, vlog_node_t clk_expr,
                         vlog_node_t clk_evc, bool has_clk, bool rising,
                         vlog_kind_t kind)
{
   if (list->n == list->cap) {
      int cap = list->cap ? list->cap * 2 : 8;
      list->items = xrealloc_array(list->items, cap, sizeof(sva_imm_t));
      list->cap = cap;
   }
   list->items[list->n++] = (sva_imm_t){
      .node = node, .expr = expr, .clk_expr = clk_expr, .clk_evc = clk_evc,
      .has_clk = has_clk, .rising = rising, .kind = kind,
   };
}

static bool is_deferred_helper_always(vlog_node_t v)
{
   if (!vlog_has_ident(v))
      return false;
   const char *name = istr(vlog_ident(v));
   return strncmp(name, "$deferred", 9) == 0
      || strncmp(name, "$postponed", 10) == 0;
}

static bool parse_timing_event(vlog_node_t timing, vlog_node_t *clk_expr,
                               vlog_node_t *clk_evc, bool *rising)
{
   if (timing == NULL || vlog_kind(timing) != V_TIMING
       || !vlog_has_value(timing))
      return false;
   vlog_node_t ctrl = vlog_value(timing);
   if (vlog_kind(ctrl) != V_EVENT_CONTROL || vlog_params(ctrl) != 1)
      return false;
   vlog_node_t ev = vlog_param(ctrl, 0);
   if (vlog_kind(ev) != V_EVENT)
      return false;
   switch (vlog_subkind(ev)) {
   case V_EVENT_POSEDGE: *rising = true; break;
   case V_EVENT_NEGEDGE: *rising = false; break;
   default: return false;
   }
   *clk_expr = vlog_value(ev);
   if (clk_evc != NULL)
      *clk_evc = ctrl;
   return true;
}

typedef struct {
   const char *name;
   vlog_node_t expr;
   vlog_node_t clk_expr;
   vlog_node_t clk_evc;
   bool        has_clk;
   bool        rising;
   vlog_kind_t kind;
} dexpr_entry_t;

typedef struct {
   dexpr_entry_t *entries;
   int            n, cap;
   sva_imm_list_t *out;
   bool            collect;
   bool            conditional;
   vlog_node_t     clk_expr;
   vlog_node_t     clk_evc;
   bool            has_clk;
   bool            rising;
} imm_walk_t;

static dexpr_entry_t *dexpr_find(imm_walk_t *w, const char *name)
{
   for (int i = 0; i < w->n; i++)
      if (strcmp(w->entries[i].name, name) == 0)
         return &w->entries[i];
   return NULL;
}

static dexpr_entry_t *dexpr_get(imm_walk_t *w, const char *name)
{
   dexpr_entry_t *e = dexpr_find(w, name);
   if (e != NULL)
      return e;
   if (w->n == w->cap) {
      int cap = w->cap ? w->cap * 2 : 8;
      w->entries = xrealloc_array(w->entries, cap, sizeof(dexpr_entry_t));
      w->cap = cap;
   }
   e = &w->entries[w->n++];
   memset(e, 0, sizeof(*e));
   e->name = name;
   return e;
}

static bool is_dexpr_ref(vlog_node_t v, const char **name)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;
   vlog_node_t d = vlog_ref(v);
   if (!vlog_has_ident(d))
      return false;
   const char *n = istr(vlog_ident(d));
   if (strncmp(n, "$dexpr", 6) != 0)
      return false;
   *name = n;
   return true;
}

static void imm_walk_stmt(imm_walk_t *w, vlog_node_t v);

static void imm_walk_timing_body(imm_walk_t *w, vlog_node_t timing)
{
   vlog_node_t saved_clk = w->clk_expr;
   vlog_node_t saved_evc = w->clk_evc;
   bool saved_has = w->has_clk;
   bool saved_rising = w->rising;
   vlog_node_t clk = NULL, evc = NULL;
   bool rising = true;
   if (parse_timing_event(timing, &clk, &evc, &rising)) {
      w->clk_expr = clk;
      w->clk_evc = evc;
      w->has_clk = true;
      w->rising = rising;
   }
   for (int i = 0; i < vlog_stmts(timing); i++)
      imm_walk_stmt(w, vlog_stmt(timing, i));
   w->clk_expr = saved_clk;
   w->clk_evc = saved_evc;
   w->has_clk = saved_has;
   w->rising = saved_rising;
}

static void imm_walk_stmt(imm_walk_t *w, vlog_node_t v)
{
   if (v == NULL)
      return;
   switch (vlog_kind(v)) {
   case V_ALWAYS:
      if (is_deferred_helper_always(v))
         return;
      if (vlog_stmts(v) > 0)
         imm_walk_stmt(w, vlog_stmt(v, 0));
      return;
   case V_TIMING:
      imm_walk_timing_body(w, v);
      return;
   case V_SEQ_BLOCK:
   case V_GEN_BLOCK:
      for (int i = 0; i < vlog_stmts(v); i++)
         imm_walk_stmt(w, vlog_stmt(v, i));
      return;
   case V_IF:
      {
         bool saved_cond = w->conditional;
         w->conditional = true;
         for (int i = 0; i < vlog_conds(v); i++) {
            vlog_node_t c = vlog_cond(v, i);
            for (int j = 0; j < vlog_stmts(c); j++)
               imm_walk_stmt(w, vlog_stmt(c, j));
         }
         w->conditional = saved_cond;
      }
      return;
   case V_CASE:
   case V_CASE_ITEM:
      {
         bool saved_cond = w->conditional;
         w->conditional = true;
         for (int i = 0; i < vlog_stmts(v); i++)
            imm_walk_stmt(w, vlog_stmt(v, i));
         w->conditional = saved_cond;
      }
      return;
   case V_WHILE:
   case V_REPEAT:
   case V_FOREVER:
   case V_DO_WHILE:
   case V_FOR_LOOP:
   case V_FOREACH:
   case V_FORK:
   case V_WAIT:
      {
         bool saved_cond = w->conditional;
         w->conditional = true;
         for (int i = 0; i < vlog_stmts(v); i++)
            imm_walk_stmt(w, vlog_stmt(v, i));
         w->conditional = saved_cond;
      }
      return;
   case V_BASSIGN:
   case V_ASSIGN:
      {
         vlog_node_t tgt = vlog_target(v);
         const char *name = NULL;
         if (is_dexpr_ref(tgt, &name) && !w->collect) {
            dexpr_entry_t *e = dexpr_get(w, name);
            e->expr = vlog_value(v);
            e->clk_expr = w->clk_expr;
            e->clk_evc = w->clk_evc;
            e->has_clk = w->has_clk;
            e->rising = w->rising;
         }
      }
      return;
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      {
         if (!vlog_has_value(v))
            return;
         vlog_node_t val = vlog_value(v);
         if (vlog_kind(val) == V_PROP_SPEC)
            return;
         const char *name = NULL;
         if (is_dexpr_ref(val, &name))
            return;
         if (vlog_subkind(v) != V_ASSERT_SIMPLE)
            return;
         if (!w->collect)
            return;
         if (w->conditional)
            fatal_at(vlog_loc(v), "sorry, immediate assertions inside "
                     "conditional or looping blocks are not synthesizable "
                     "for formal yet");
         imm_list_add(w->out, v, val, w->clk_expr, w->clk_evc, w->has_clk,
                      w->rising, vlog_kind(v));
      }
      return;
   default:
      return;
   }
}

static void imm_dexpr_kind_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) != V_ASSERT && vlog_kind(v) != V_ASSUME
       && vlog_kind(v) != V_COVER)
      return;
   if (!vlog_has_value(v))
      return;
   const char *name = NULL;
   if (!is_dexpr_ref(vlog_value(v), &name))
      return;
   imm_walk_t *w = ctx;
   dexpr_entry_t *e = dexpr_find(w, name);
   if (e != NULL)
      e->kind = vlog_kind(v);
}

static void collect_imm_dirs(vlog_node_t mod, sva_imm_list_t *out)
{
   imm_walk_t w = { .out = out };

   // Pass 1: find assignments to parser-generated $dexprN temporaries in the
   // original procedural blocks (skipping the deferred report helpers).
   for (int i = 0; i < vlog_stmts(mod); i++)
      imm_walk_stmt(&w, vlog_stmt(mod, i));

   // Find the directive kind of each deferred assertion from its helper.
   vlog_visit(mod, imm_dexpr_kind_cb, &w);

   // Pass 2: collect immediate assertions and reconstructed deferred ones.
   w.collect = true;
   for (int i = 0; i < vlog_stmts(mod); i++)
      imm_walk_stmt(&w, vlog_stmt(mod, i));
   for (int i = 0; i < w.n; i++) {
      dexpr_entry_t *e = &w.entries[i];
      if (e->expr == NULL || e->kind == 0)
         continue;
      imm_list_add(out, NULL, e->expr, e->clk_expr, e->clk_evc, e->has_clk,
                   e->rising, e->kind);
      // Use the helper's assertion node for the location/label if available:
      // locate it once more below is unnecessary; location is not critical.
   }
   free(w.entries);
}

static char *sva_loc_attr(const loc_t *loc)
{
   if (loc == NULL || loc_invalid_p(loc))
      return NULL;
   char *buf = NULL;
   size_t len = 0;
   FILE *f = open_memstream(&buf, &len);
   if (f == NULL)
      return NULL;
   loc_print_plain(f, loc);
   fclose(f);
   return buf;
}

typedef struct {
   vlog_node_t decl;
   int64_t     value;
} sva_genvar_t;

typedef struct {
   sva_genvar_t *v;
   int           n, cap;
} sva_genenv_t;

static void assert_list_add(assert_list_t *list, vlog_node_t node,
                            const sva_genenv_t *env)
{
   if (list->n == list->cap) {
      int cap = list->cap ? list->cap * 2 : 8;
      list->items = xrealloc_array(list->items, cap, sizeof(vlog_node_t));
      list->envs = xrealloc_array(list->envs, cap, sizeof(sva_genvar_t *));
      list->nenvs = xrealloc_array(list->nenvs, cap, sizeof(int));
      list->cap = cap;
   }
   list->items[list->n] = node;
   list->nenvs[list->n] = env != NULL ? env->n : 0;
   if (env != NULL && env->n > 0) {
      list->envs[list->n] = xmalloc_array(env->n, sizeof(sva_genvar_t));
      memcpy(list->envs[list->n], env->v, env->n * sizeof(sva_genvar_t));
   }
   else
      list->envs[list->n] = NULL;
   list->n++;
}

static void assert_list_free(assert_list_t *list)
{
   for (int i = 0; i < list->n; i++)
      free(list->envs[i]);
   free(list->items);
   free(list->envs);
   free(list->nenvs);
   memset(list, 0, sizeof(*list));
}

static bool genenv_lookup(const sva_genenv_t *env, vlog_node_t decl,
                          int64_t *value)
{
   if (env == NULL)
      return false;
   for (int i = env->n - 1; i >= 0; i--) {
      if (env->v[i].decl == decl) {
         *value = env->v[i].value;
         return true;
      }
   }
   return false;
}

static void genenv_set(sva_genenv_t *env, vlog_node_t decl, int64_t value)
{
   for (int i = env->n - 1; i >= 0; i--) {
      if (env->v[i].decl == decl) {
         env->v[i].value = value;
         return;
      }
   }
   if (env->n == env->cap) {
      int cap = env->cap ? env->cap * 2 : 4;
      env->v = xrealloc_array(env->v, cap, sizeof(sva_genvar_t));
      env->cap = cap;
   }
   env->v[env->n].decl = decl;
   env->v[env->n].value = value;
   env->n++;
}

static bool eval_gen_const(vlog_node_t v, const sva_genenv_t *env,
                           int64_t *out)
{
   if (v == NULL)
      return false;

   int64_t c;
   if (vlog_get_const(v, &c)) {
      *out = c;
      return true;
   }

   switch (vlog_kind(v)) {
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         if (vlog_kind(d) == V_GENVAR_DECL)
            return genenv_lookup(env, d, out);
         if ((vlog_kind(d) == V_PARAM_DECL || vlog_kind(d) == V_LOCALPARAM
              || vlog_kind(d) == V_ENUM_NAME) && vlog_has_value(d))
            return eval_gen_const(vlog_value(d), env, out);
      }
      return false;
   case V_UNARY:
      {
         int64_t a;
         if (!eval_gen_const(vlog_value(v), env, &a))
            return false;
         switch (vlog_subkind(v)) {
         case V_UNARY_NEG:
            if (a == INT64_MIN) return false;
            *out = -a; return true;
         case V_UNARY_NOT: *out = !a; return true;
         case V_UNARY_IDENTITY: *out = a; return true;
         case V_UNARY_BITNEG: *out = ~a; return true;
         default: return false;
         }
      }
   case V_BINARY:
      {
         int64_t a, b, res;
         if (!eval_gen_const(vlog_left(v), env, &a)
             || !eval_gen_const(vlog_right(v), env, &b))
            return false;
         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:
            if (__builtin_add_overflow(a, b, &res)) return false;
            *out = res; return true;
         case V_BINARY_MINUS:
            if (__builtin_sub_overflow(a, b, &res)) return false;
            *out = res; return true;
         case V_BINARY_TIMES:
            if (__builtin_mul_overflow(a, b, &res)) return false;
            *out = res; return true;
         case V_BINARY_DIVIDE:
            if (b == 0 || (a == INT64_MIN && b == -1)) return false;
            *out = a / b; return true;
         case V_BINARY_MOD:
            if (b == 0 || (a == INT64_MIN && b == -1)) return false;
            *out = a % b; return true;
         case V_BINARY_SHIFT_LL:
         case V_BINARY_SHIFT_LA:
            if (b < 0 || b >= 64) return false;
            *out = (int64_t)((uint64_t)a << b); return true;
         case V_BINARY_SHIFT_RL:
            if (b < 0 || b >= 64) return false;
            *out = (int64_t)((uint64_t)a >> b); return true;
         case V_BINARY_SHIFT_RA:
            if (b < 0 || b >= 64) return false;
            *out = a >> b; return true;
         case V_BINARY_AND: *out = a & b; return true;
         case V_BINARY_OR: *out = a | b; return true;
         case V_BINARY_XOR: *out = a ^ b; return true;
         case V_BINARY_LOG_AND: *out = a && b; return true;
         case V_BINARY_LOG_OR: *out = a || b; return true;
         case V_BINARY_LOG_EQ: *out = a == b; return true;
         case V_BINARY_LOG_NEQ: *out = a != b; return true;
         case V_BINARY_CASE_EQ: *out = a == b; return true;
         case V_BINARY_CASE_NEQ: *out = a != b; return true;
         case V_BINARY_LT: *out = a < b; return true;
         case V_BINARY_GT: *out = a > b; return true;
         case V_BINARY_LEQ: *out = a <= b; return true;
         case V_BINARY_GEQ: *out = a >= b; return true;
         default: return false;
         }
      }
   case V_COND_EXPR:
      {
         int64_t cond;
         if (!eval_gen_const(vlog_value(v), env, &cond))
            return false;
         return eval_gen_const(cond ? vlog_left(v) : vlog_right(v),
                               env, out);
      }
   default:
      return false;
   }
}

static bool apply_gen_step(vlog_node_t step, sva_genenv_t *env)
{
   if (step == NULL)
      return true;
   for (int i = 0; i < vlog_stmts(step); i++) {
      vlog_node_t st = vlog_stmt(step, i);
      vlog_node_t target = vlog_target(st);
      if (target == NULL || vlog_kind(target) != V_REF
          || !vlog_has_ref(target)
          || vlog_kind(vlog_ref(target)) != V_GENVAR_DECL)
         return false;
      vlog_node_t decl = vlog_ref(target);
      int64_t cur;
      if (!genenv_lookup(env, decl, &cur))
         return false;
      switch (vlog_kind(st)) {
      case V_PREFIX:
      case V_POSTFIX:
         genenv_set(env, decl, cur
                    + (vlog_subkind(st) == V_INCDEC_PLUS ? 1 : -1));
         break;
      case V_BASSIGN:
         {
            int64_t v;
            if (!eval_gen_const(vlog_value(st), env, &v))
               return false;
            genenv_set(env, decl, v);
         }
         break;
      case V_OP_ASSIGN:
         {
            int64_t v;
            if (!eval_gen_const(vlog_value(st), env, &v))
               return false;
            switch (vlog_subkind(st)) {
            case V_ASSIGN_PLUS:
               if (__builtin_add_overflow(cur, v, &cur)) return false;
               break;
            case V_ASSIGN_MINUS:
               if (__builtin_sub_overflow(cur, v, &cur)) return false;
               break;
            case V_ASSIGN_TIMES:
               if (__builtin_mul_overflow(cur, v, &cur)) return false;
               break;
            case V_ASSIGN_DIVIDE:
               if (v == 0 || (cur == INT64_MIN && v == -1)) return false;
               cur /= v;
               break;
            case V_ASSIGN_MOD:
               if (v == 0 || (cur == INT64_MIN && v == -1)) return false;
               cur %= v;
               break;
            case V_ASSIGN_AND: cur &= v; break;
            case V_ASSIGN_OR: cur |= v; break;
            case V_ASSIGN_XOR: cur ^= v; break;
            case V_ASSIGN_SHIFT_LL:
            case V_ASSIGN_SHIFT_LA:
               if (v < 0 || v >= 64) return false;
               cur = (int64_t)((uint64_t)cur << v);
               break;
            case V_ASSIGN_SHIFT_RL:
               if (v < 0 || v >= 64) return false;
               cur = (int64_t)((uint64_t)cur >> v);
               break;
            case V_ASSIGN_SHIFT_RA:
               if (v < 0 || v >= 64) return false;
               cur >>= v;
               break;
            default: return false;
            }
            genenv_set(env, decl, cur);
         }
         break;
      default:
         return false;
      }
   }
   return true;
}

static void collect_generate_stmt(vlog_node_t stmt, sva_genenv_t *env,
                                  assert_list_t *list);

static void collect_asserts_env_cb(vlog_node_t v, void *ctx)
{
   struct {
      assert_list_t *list;
      sva_genenv_t  *env;
   } *c = ctx;

   if (vlog_kind(v) != V_ASSERT && vlog_kind(v) != V_ASSUME
       && vlog_kind(v) != V_COVER)
      return;
   if (vlog_subkind(v) == V_ASSERT_PROCEDURAL_HOISTED)
      return;
   if (vlog_subkind(v) == V_ASSERT_PROCEDURAL)
      fatal_at(vlog_loc(v), "sorry, procedural concurrent assertion in an "
               "unsupported context is not synthesizable for formal yet");
   if (!vlog_has_value(v) || vlog_kind(vlog_value(v)) != V_PROP_SPEC)
      return;
   assert_list_add(c->list, v, c->env);
}

static void collect_generate_stmt(vlog_node_t stmt, sva_genenv_t *env,
                                  assert_list_t *list)
{
   if (stmt == NULL)
      return;

   switch (vlog_kind(stmt)) {
   case V_GEN_BLOCK:
      for (int i = 0; i < vlog_stmts(stmt); i++)
         collect_generate_stmt(vlog_stmt(stmt, i), env, list);
      return;
   case V_IF_GENERATE:
      for (int i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         bool take = true;
         if (vlog_has_value(c)) {
            int64_t cv;
            if (!eval_gen_const(vlog_value(c), env, &cv))
               fatal_at(vlog_loc(stmt), "sorry, generate if condition is "
                        "not a constant expression for formal synthesis");
            take = cv != 0;
         }
         if (take) {
            for (int j = 0; j < vlog_stmts(c); j++)
               collect_generate_stmt(vlog_stmt(c, j), env, list);
            break;
         }
      }
      return;
   case V_FOR_GENERATE:
      {
         vlog_node_t init = vlog_left(stmt);
         vlog_node_t step = vlog_right(stmt);
         vlog_node_t gdecl = NULL;
         int64_t gval = 0;
         for (int i = 0; i < vlog_stmts(init); i++) {
            vlog_node_t st = vlog_stmt(init, i);
            if (vlog_kind(st) == V_BASSIGN) {
               vlog_node_t target = vlog_target(st);
               if (vlog_kind(target) == V_REF && vlog_has_ref(target)
                   && vlog_kind(vlog_ref(target)) == V_GENVAR_DECL) {
                  gdecl = vlog_ref(target);
                  if (!eval_gen_const(vlog_value(st), env, &gval))
                     fatal_at(vlog_loc(st), "sorry, generate loop initial "
                              "value is not a constant expression for formal "
                              "synthesis");
               }
            }
         }
         if (gdecl == NULL)
            fatal_at(vlog_loc(stmt), "sorry, unsupported generate loop "
                     "for formal synthesis");

         int saved_n = env->n;
         sva_genvar_t *saved = NULL;
         if (saved_n > 0) {
            saved = xmalloc_array(saved_n, sizeof(sva_genvar_t));
            memcpy(saved, env->v, saved_n * sizeof(sva_genvar_t));
         }
         genenv_set(env, gdecl, gval);

         int iters = 0;
         for (;;) {
            int64_t cond;
            if (!eval_gen_const(vlog_value(stmt), env, &cond))
               fatal_at(vlog_loc(stmt), "sorry, generate loop condition is "
                        "not a constant expression for formal synthesis");
            if (!cond)
               break;
            if (++iters > 100000)
               fatal_at(vlog_loc(stmt), "sorry, generate loop iteration "
                        "limit exceeded for formal synthesis");

            for (int i = 0; i < vlog_stmts(stmt); i++)
               collect_generate_stmt(vlog_stmt(stmt, i), env, list);

            if (!apply_gen_step(step, env))
               fatal_at(vlog_loc(stmt), "sorry, unsupported generate loop "
                        "step for formal synthesis");
         }

         if (saved_n > 0) {
            memcpy(env->v, saved, saved_n * sizeof(sva_genvar_t));
            free(saved);
         }
         env->n = saved_n;
      }
      return;
   default:
      {
         struct {
            assert_list_t *list;
            sva_genenv_t  *env;
         } c = { list, env };
         vlog_visit(stmt, collect_asserts_env_cb, &c);
      }
      return;
   }
}

static void collect_formal_asserts(vlog_node_t mod, assert_list_t *list)
{
   sva_genenv_t env = {};
   for (int i = 0; i < vlog_stmts(mod); i++)
      collect_generate_stmt(vlog_stmt(mod, i), &env, list);
   free(env.v);
}

static bool parse_event_control(vlog_node_t evc, vlog_node_t *clk_expr,
                                bool *rising, vlog_node_t *clk_enable)
{
   if (evc == NULL || vlog_kind(evc) != V_EVENT_CONTROL
       || vlog_params(evc) != 1)
      return false;
   vlog_node_t ev = vlog_param(evc, 0);
   if (vlog_kind(ev) != V_EVENT)
      return false;
   switch (vlog_subkind(ev)) {
   case V_EVENT_POSEDGE: *rising = true; break;
   case V_EVENT_NEGEDGE: *rising = false; break;
   default: return false;
   }
   *clk_expr = vlog_value(ev);
   if (clk_enable != NULL)
      *clk_enable = vlog_has_left(ev) ? vlog_left(ev) : NULL;
   return true;
}

static bool parse_clock_event(vlog_node_t spec, vlog_node_t *clk_expr,
                              bool *rising, vlog_node_t *clk_enable)
{
   if (!vlog_has_target(spec))
      return false;
   return parse_event_control(vlog_target(spec), clk_expr, rising,
                              clk_enable);
}

static bool clock_event_has_iff(vlog_node_t evc)
{
   if (evc == NULL || vlog_kind(evc) != V_EVENT_CONTROL)
      return false;
   for (int i = 0; i < vlog_params(evc); i++) {
      vlog_node_t ev = vlog_param(evc, i);
      if (vlog_kind(ev) == V_EVENT && vlog_has_left(ev))
         return true;
   }
   return false;
}

static bool is_disable_helper_ref(vlog_node_t v)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;
   vlog_node_t d = vlog_ref(v);
   return vlog_has_ident(d)
      && ident_starts_with(vlog_ident(d), ident_new("$disable"));
}

static vlog_node_t strip_disable_helper(vlog_node_t v)
{
   if (v == NULL)
      return NULL;
   if (vlog_kind(v) == V_BINARY
       && vlog_subkind(v) == V_BINARY_LOG_OR) {
      vlog_node_t l = vlog_left(v), r = vlog_right(v);
      if (is_disable_helper_ref(r))
         return strip_disable_helper(l);
      if (is_disable_helper_ref(l))
         return strip_disable_helper(r);
   }
   return v;
}

static buchi_seq_dfa_t *sva_buchi_seq_cb(void *user, vlog_node_t seq)
{
   sva_builder_t *b = user;
   seq_dfa_t *d = compile_seq_dfa(b, seq);
   buchi_seq_dfa_t *out = xcalloc(sizeof(buchi_seq_dfa_t));
   out->nstates = d->nstates;
   out->nvals = d->nvals;
   out->start = d->start;
   out->empty = d->empty;
   out->succ = d->succ;
   out->nxt = d->nxt;
   free(d);
   return out;
}

static int sva_buchi_leaf_cb(void *user, vlog_node_t expr)
{
   return get_leaf((sva_builder_t *)user, expr);
}

bool formal_sva_present(vlog_node_t mod)
{
   assert_list_t list = {};
   collect_formal_asserts(mod, &list);
   sva_imm_list_t imm = {};
   collect_imm_dirs(mod, &imm);
   bool present = list.n > 0 || imm.n > 0;
   assert_list_free(&list);
   free(imm.items);
   return present;
}

int formal_sva_emit(rtlil_mod_t *m, synth_ctx_t *ctx, vlog_node_t mod)
{
   assert_list_t list = {};
   collect_formal_asserts(mod, &list);
   sva_imm_list_t imm = {};
   collect_imm_dirs(mod, &imm);
   if (list.n == 0 && imm.n == 0) {
      assert_list_free(&list);
      free(imm.items);
      return 0;
   }

   // If the module uses more than one distinct clock across its assertions
   // (either inside a multi-clock property or across separate assertions),
   // promote all clocked assertions to global-$ff edge-pulse mode so SBY
   // `multiclock on` handles single- and multi-clock monitors uniformly.
   bool mod_multiclock = false;
   {
      vlog_node_t mod_clks[2];
      int nmod_clks = 0;
      for (int i = 0; i < list.n && !mod_multiclock; i++) {
         vlog_node_t tmp[MAX_CLOCKS + 1];
         int nc = vlog_sva_collect_clocks(vlog_value(list.items[i]), tmp,
                                          MAX_CLOCKS + 1);
         if (nc > 1) {
            mod_multiclock = true;
            break;
         }
         for (int c = 0; c < nc; c++) {
            if (vlog_sva_find_clock(tmp[c], mod_clks, nmod_clks) < 0) {
               if (nmod_clks >= 1) {
                  mod_multiclock = true;
                  break;
               }
               mod_clks[nmod_clks++] = tmp[c];
            }
         }
      }
      for (int i = 0; i < imm.n && !mod_multiclock; i++) {
         if (!imm.items[i].has_clk || imm.items[i].clk_evc == NULL)
            continue;
         if (vlog_sva_find_clock(imm.items[i].clk_evc, mod_clks,
                                 nmod_clks) < 0) {
            if (nmod_clks >= 1) {
               mod_multiclock = true;
               break;
            }
            mod_clks[nmod_clks++] = imm.items[i].clk_evc;
         }
      }
   }

   sva_builder_t b = {
      .mod = m,
      .vmod = mod,
      .ctx = ctx,
   };
   int emitted = 0;

   if (list.n > 0) {
      vlog_visit(mod, collect_sampled_cb, &b);
      synth_ctx_set_vlog_callback(ctx, sva_vlog_cb, &b);

      for (int i = 0; i < list.n; i++) {
         vlog_node_t v = list.items[i];
         vlog_node_t spec = vlog_value(v);

         synth_ctx_clear_genvars(ctx);
         sva_genvar_t *genv = list.envs[i];
         for (int g = 0; g < list.nenvs[i]; g++)
            synth_ctx_add_genvar(ctx, genv[g].decl, genv[g].value);

         vlog_node_t tmp_clks[MAX_CLOCKS + 1];
         int nclks = vlog_sva_collect_clocks(spec, tmp_clks, MAX_CLOCKS + 1);
         if (nclks > MAX_CLOCKS)
            fatal_sva(v, "more than 8 distinct clocks in one SVA property");

         vlog_node_t clk_expr = NULL, clk_enable = NULL;
         bool rising = true;
         if (!parse_clock_event(spec, &clk_expr, &rising, &clk_enable)) {
            if (nclks == 0
                || !parse_event_control(tmp_clks[0], &clk_expr, &rising,
                                        &clk_enable))
               fatal_sva(v, "unsupported or missing SVA clocking event");
         }

         b.clock_expr = clk_expr;
         b.clock_enable = clk_enable;
         b.clk_ready = false;
         b.clk_rising = rising;
         b.clk_sig = (rtlil_sig_t){ 0, NULL };

         b.nleaves = 0;
         b.leaves = NULL;
         b.leaf_edge_clk = NULL;
         b.nnode_clks = 0;
         b.node_clks = NULL;
         for (int c = 0; c < MAX_CLOCKS; c++) {
            b.edge_leaf[c] = -1;
            b.mc_clk_ready[c] = false;
         }
         b.mc_any_edge_ready = false;
         b.npast = 0;
         b.past = NULL;
         b.cap_past = 0;
         b.cover_seq = false;

         vlog_node_t body = vlog_value(spec);
         vlog_node_t disable = vlog_has_left(spec)
            ? strip_disable_helper(vlog_left(spec)) : NULL;

         temp_directive_t dir;
         if (vlog_kind(v) == V_ASSUME)
            dir = vlog_subkind(v) == V_ASSERT_RESTRICT
               ? TEMP_RESTRICT : TEMP_ASSUME;
         else if (vlog_kind(v) == V_COVER)
            dir = vlog_subkind(v) == V_ASSERT_COVER_SEQ
               ? TEMP_COVER_SEQ : TEMP_COVER;
         else
            dir = TEMP_ASSERT;

         if (sva_lvar_needed(body)) {
            if (nclks > 1)
               fatal_sva(v, "multi-clock SVA with local variables");
            if (clk_enable != NULL)
               fatal_at(vlog_loc(v), "sorry, a clocking event with iff is "
                        "not supported with SVA local variables for formal "
                        "synthesis yet");
            b.nclks = nclks;
            for (int c = 0; c < nclks; c++)
               b.clks[c] = tmp_clks[c];
            b.root_clk = 0;
            b.multiclock = mod_multiclock;
            if (sva_lvar_emit(m, ctx, mod, v, body, clk_expr, rising,
                              disable, dir, emitted, mod_multiclock))
               emitted++;
            free(b.past);
            continue;
         }

         b.nclks = nclks;
         for (int c = 0; c < nclks; c++)
            b.clks[c] = tmp_clks[c];
         b.root_clk = 0;
         b.multiclock = b.nclks > 1 || mod_multiclock;
         if (b.multiclock) {
            for (int c = 0; c < b.nclks; c++)
               get_edge_leaf(&b, c);
         }
         collect_leaves(&b, body);
         const bool use_buchi = dir != TEMP_COVER_SEQ
            && sva_has_liveness(body);
         bool any_clock_iff = clk_enable != NULL;
         for (int c = 0; c < nclks && !any_clock_iff; c++)
            any_clock_iff = clock_event_has_iff(tmp_clks[c]);
         if (use_buchi && any_clock_iff)
            fatal_at(vlog_loc(v), "sorry, a clocking event with iff is not "
                     "supported with liveness properties for formal "
                     "synthesis yet");
         if (use_buchi && disable != NULL)
            (void)get_leaf(&b, disable);
         if (b.multiclock)
            map_clocks(&b, body, b.root_clk);
         b.nvals = 1 << b.nleaves;

         if (use_buchi) {
            int *leaf_clk = xcalloc_array(b.nleaves > 0 ? b.nleaves : 1,
                                          sizeof(int));
            for (int l = 0; l < b.nleaves; l++)
               leaf_clk[l] = b.leaf_edge_clk[l] >= 0
                  ? 0 : (b.multiclock ? node_clk(&b, b.leaves[l]) : 0);
            if (sva_buchi_emit(m, ctx, v, body, disable, dir, emitted,
                               b.nleaves, b.leaves, clk_expr, rising,
                               b.multiclock, b.nclks, b.root_clk, b.clks,
                               b.leaf_edge_clk, leaf_clk,
                               sva_buchi_seq_cb, sva_buchi_leaf_cb, &b))
               emitted++;
            free(leaf_clk);
            free(b.leaves);
            free(b.leaf_edge_clk);
            free(b.node_clks);
            free(b.past);
            continue;
         }

         pa_t *pa = NULL;
         seq_dfa_t *cover_dfa = NULL;
         if (dir == TEMP_COVER_SEQ) {
            b.cover_seq = true;
            cover_dfa = compile_seq_dfa(&b, body);
            b.cover_seq = false;
         }
         else
            pa = compile_prop(&b, body, true);

         const char *label = vlog_has_ident(v) ? istr(vlog_ident(v)) : NULL;
         temp_nfa_t *nfa = temp_nfa_new(dir, label, vlog_loc(v));
         nfa->nleaves = b.nleaves;
         nfa->nvals = b.nvals;
         nfa->leaves = xcalloc_array(b.nleaves > 0 ? b.nleaves : 1,
                                     sizeof(temp_leaf_t));
         for (int l = 0; l < b.nleaves; l++) {
            nfa->leaves[l].clk_domain = b.leaf_edge_clk[l] >= 0
               ? 0 : (b.multiclock ? node_clk(&b, b.leaves[l]) : 0);
            if (b.leaf_edge_clk[l] >= 0) {
               nfa->leaves[l].expr.kind = TEMP_EXPR_CLOCK_EDGE;
               nfa->leaves[l].expr.u.clock_id = b.leaf_edge_clk[l];
            }
            else {
               nfa->leaves[l].expr.kind = TEMP_EXPR_VLOG;
               nfa->leaves[l].expr.u.vlog = b.leaves[l];
            }
         }
         nfa->clock.kind = TEMP_EXPR_VLOG;
         nfa->clock.u.vlog = clk_expr;
         nfa->clock_rising = rising;
         if (clk_enable != NULL) {
            nfa->has_clock_enable = true;
            nfa->clock_enable.kind = TEMP_EXPR_VLOG;
            nfa->clock_enable.u.vlog = clk_enable;
         }
         if (b.multiclock) {
            nfa->nclocks = b.nclks;
            nfa->root_clk = b.root_clk;
            nfa->clocks = xcalloc_array(b.nclks, sizeof(temp_clock_t));
            for (int c = 0; c < b.nclks; c++) {
               vlog_node_t ce = NULL, c_en = NULL;
               bool cr = true;
               if (!parse_event_control(b.clks[c], &ce, &cr, &c_en))
                  fatal_sva(v, "unsupported SVA clocking event");
               nfa->clocks[c].expr.kind = TEMP_EXPR_VLOG;
               nfa->clocks[c].expr.u.vlog = ce;
               nfa->clocks[c].rising = cr;
               if (c_en != NULL) {
                  nfa->clocks[c].has_enable = true;
                  nfa->clocks[c].enable.kind = TEMP_EXPR_VLOG;
                  nfa->clocks[c].enable.u.vlog = c_en;
               }
            }
         }
         if (disable != NULL) {
            nfa->has_disable = true;
            nfa->disable.kind = TEMP_EXPR_VLOG;
            nfa->disable.u.vlog = disable;
         }

         if (cover_dfa != NULL) {
            nfa->nstates = cover_dfa->nstates;
            nfa->states = xcalloc_array(cover_dfa->nstates,
                                        sizeof(temp_nfa_state_t));
            for (int s = 0; s < cover_dfa->nstates; s++) {
               nfa->states[s].id = s;
               nfa->states[s].is_initial = (s == cover_dfa->start);
               nfa->states[s].outcome =
                  xmalloc_array(cover_dfa->nvals, sizeof(uint8_t));
               nfa->states[s].next =
                  xmalloc_array(cover_dfa->nvals, sizeof(int));
               for (int val = 0; val < cover_dfa->nvals; val++) {
                  size_t di = (size_t)s * cover_dfa->nvals + val;
                  bool succ = cover_dfa->succ[di] != 0;
                  int nxt = cover_dfa->nxt[di];
                  nfa->states[s].outcome[val] = succ ? TEMP_OUT_SUCC_NV
                     : (nxt >= 0 ? TEMP_OUT_NEXT : TEMP_OUT_FAIL);
                  nfa->states[s].next[val] = nxt;
               }
            }
            seq_dfa_free(cover_dfa);
         }
         else {
            nfa->nstates = pa->nstates;
            nfa->states = xcalloc_array(pa->nstates, sizeof(temp_nfa_state_t));
            for (int s = 0; s < pa->nstates; s++) {
               nfa->states[s].id = s;
               nfa->states[s].is_initial = (s == pa->start);
               nfa->states[s].outcome =
                  xmalloc_array(pa->nvals, sizeof(uint8_t));
               nfa->states[s].next =
                  xmalloc_array(pa->nvals, sizeof(int));
               memcpy(nfa->states[s].outcome,
                      pa->out + (size_t)s * pa->nvals, pa->nvals);
               memcpy(nfa->states[s].next,
                      pa->nxt + (size_t)s * pa->nvals,
                      pa->nvals * sizeof(int));
            }
            pa_free(pa);
         }

         if (temp_nfa_emit_rtlil(nfa, m, ctx, emitted))
            emitted++;

         temp_nfa_free(nfa);
         free(b.leaves);
         free(b.leaf_edge_clk);
         free(b.node_clks);
         free(b.past);
      }

      free(b.sampled_decl);
      free(b.sampled_expr);
      synth_ctx_set_vlog_callback(ctx, NULL, NULL);
      synth_ctx_clear_genvars(ctx);
   }

   sva_builder_t ib = {
      .mod = m,
      .vmod = mod,
      .ctx = ctx,
   };
   if (imm.n > 0)
      vlog_visit(mod, collect_sampled_cb, &ib);

   for (int i = 0; i < imm.n; i++) {
      sva_imm_t *im = &imm.items[i];
      temp_directive_t dir;
      if (im->kind == V_ASSUME)
         dir = TEMP_ASSUME;
      else if (im->kind == V_COVER)
         dir = TEMP_COVER;
      else
         dir = TEMP_ASSERT;

      const loc_t *loc = im->node != NULL ? vlog_loc(im->node)
         : vlog_loc(mod);
      const char *label = (im->node != NULL && vlog_has_ident(im->node))
         ? istr(vlog_ident(im->node)) : NULL;

      if (im->has_clk) {
         ib.clock_expr = im->clk_expr;
         ib.clock_enable = NULL;
         ib.clk_ready = false;
         ib.clk_rising = im->rising;
         ib.clk_sig = (rtlil_sig_t){ 0, NULL };
         ib.nleaves = 0;
         ib.leaves = NULL;
         ib.npast = 0;
         ib.past = NULL;
         ib.cap_past = 0;
         ib.multiclock = mod_multiclock;
         ib.nclks = mod_multiclock ? 1 : 0;
         ib.root_clk = 0;
         ib.clks[0] = im->clk_evc;
         ib.mc_clk_ready[0] = false;
         ib.mc_any_edge_ready = false;
         synth_ctx_set_vlog_callback(ctx, sva_vlog_cb, &ib);
         temp_nfa_t *nfa = temp_nfa_new(dir, label, loc);
         nfa->nleaves = 1;
         nfa->nvals = 2;
         nfa->leaves = xcalloc_array(1, sizeof(temp_leaf_t));
         nfa->leaves[0].expr.kind = TEMP_EXPR_VLOG;
         nfa->leaves[0].expr.u.vlog = im->expr;
         nfa->clock.kind = TEMP_EXPR_VLOG;
         nfa->clock.u.vlog = im->clk_expr;
         nfa->clock_rising = im->rising;
         if (mod_multiclock) {
            nfa->nclocks = 1;
            nfa->root_clk = 0;
            nfa->clocks = xcalloc_array(1, sizeof(temp_clock_t));
            nfa->clocks[0].expr.kind = TEMP_EXPR_VLOG;
            nfa->clocks[0].expr.u.vlog = im->clk_expr;
            nfa->clocks[0].rising = im->rising;
         }
         nfa->nstates = 1;
         nfa->states = xcalloc_array(1, sizeof(temp_nfa_state_t));
         nfa->states[0].id = 0;
         nfa->states[0].is_initial = true;
         nfa->states[0].outcome = xmalloc_array(2, sizeof(uint8_t));
         nfa->states[0].next = xmalloc_array(2, sizeof(int));
         nfa->states[0].outcome[0] = TEMP_OUT_FAIL;
         nfa->states[0].outcome[1] = TEMP_OUT_SUCC_NV;
         nfa->states[0].next[0] = -1;
         nfa->states[0].next[1] = -1;
         if (temp_nfa_emit_rtlil(nfa, m, ctx, emitted))
            emitted++;
         temp_nfa_free(nfa);
         free(ib.past);
         synth_ctx_set_vlog_callback(ctx, NULL, NULL);
      }
      else {
         rtlil_sig_t cond = synth_vlog_expr(m, im->expr, ctx);
         if (cond.width != 1)
            cond = rtlil_sig_bool(m, cond);
         rtlil_sig_t one = rtlil_sig_one(m, 1);
         char cname[64], oname[64];
         char *src = sva_loc_attr(loc);
         if (dir == TEMP_ASSERT || dir == TEMP_ASSUME || dir == TEMP_RESTRICT) {
            snprintf(cname, sizeof(cname), "sva_%d_%s", emitted,
                     dir == TEMP_ASSERT ? "assert" : "assume");
            rtlil_cell_t *fc;
            if (dir == TEMP_ASSERT)
               fc = rtlil_assert(m, cname, cond, one);
            else
               fc = rtlil_assume(m, cname, cond, one);
            rtlil_cell_set_src(fc, src);
            snprintf(oname, sizeof(oname), "formal_fail_%d", emitted);
            rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1,
                                              RTLIL_PORT_OUTPUT);
            rtlil_sig_t fail = rtlil_not(m, cond);
            rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
            rtlil_cell_param_int(bc, "WIDTH", 1);
            rtlil_cell_set_src(bc, src);
            rtlil_cell_connect(bc, "A", fail);
            rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
         }
         else {
            snprintf(cname, sizeof(cname), "sva_%d_cover", emitted);
            rtlil_cell_t *fc = rtlil_cover(m, cname, cond, one);
            rtlil_cell_set_src(fc, src);
            snprintf(oname, sizeof(oname), "formal_cover_%d", emitted);
            rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1,
                                              RTLIL_PORT_OUTPUT);
            rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
            rtlil_cell_param_int(bc, "WIDTH", 1);
            rtlil_cell_set_src(bc, src);
            rtlil_cell_connect(bc, "A", cond);
            rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
         }
         free(src);
         emitted++;
      }
   }

   free(ib.sampled_decl);
   free(ib.sampled_expr);
   assert_list_free(&list);
   free(imm.items);
   synth_ctx_set_vlog_callback(ctx, NULL, NULL);
   return emitted;
}
