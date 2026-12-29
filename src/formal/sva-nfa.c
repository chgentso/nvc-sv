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

#include "array.h"
#include "diag.h"
#include "formal/buchi.h"
#include "formal/sva-automaton.h"
#include "formal/sva-lvar.h"
#include "formal/temp-nfa.h"
#include "hash.h"
#include "ident.h"
#include "lib.h"
#include "object.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CLOCKS SVA_AUTO_MAX_CLOCKS

typedef struct {
   sva_auto_ctx_t ac;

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
   if (clk < 0 || clk >= b->ac.nclks)
      clk = b->ac.root_clk;
   if (b->mc_clk_ready[clk])
      return b->mc_edge_sig[clk];

   vlog_node_t ce = NULL, c_en = NULL;
   bool cr = true;
   if (b->ac.clks[clk] != NULL) {
      if (!parse_event_control(b->ac.clks[clk], &ce, &cr, &c_en))
         fatal_sva(b->ac.clks[clk], "unsupported SVA clocking event");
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
   for (int c = 1; c < b->ac.nclks; c++) {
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
   if (b->ac.multiclock)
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
            vlog_node_t expr = b->sampled_expr[i];
            if (vlog_kind(expr) == V_HIER_REF && !vlog_has_ref(expr)) {
               int width = (int)synth_vlog_width(decl);
               if (width > 0)
                  return synth_vlog_hier_input(ctx, expr, width);
            }
            rtlil_sig_t s = synth_vlog_expr(m, expr, ctx);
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
               return synth_ctx_input_sv(ctx, base, NULL, width);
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
   if (vlog_kind(v) != V_ASSIGN && vlog_kind(v) != V_BASSIGN)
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
   sva_auto_ctx_t ac;
   sva_auto_init(&ac, true);
   sva_auto_collect_leaves(&ac, node);
   ac.nvals = 1 << ac.nleaves;

   sva_auto_seq_t *d = sva_auto_compile_seq(&ac, node);
   rtlil_sig_t *leaf = xcalloc_array(ac.nleaves > 0 ? ac.nleaves : 1,
                                     sizeof(rtlil_sig_t));
   for (int i = 0; i < ac.nleaves; i++)
      leaf[i] = m4_leaf_sig(m, ctx, ac.leaves[i]);

   rtlil_sig_t clk = { 0, NULL };
   if (!multiclock)
      clk = m4_leaf_sig(m, ctx, clk_expr);

   const int ns = d->nstates;
   const int nvals = ac.nvals;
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
         rtlil_sig_t cond = m4_truth(m, leaf, table, ac.nleaves - 1);
         match = m4_or(m, match, m4_and(m, act[s], cond));
      }
      if (any_fail) {
         for (int v = 0; v < nvals; v++) {
            size_t idx = (size_t)s * nvals + v;
            table[v] = !d->succ[idx] && d->nxt[idx] < 0;
         }
         rtlil_sig_t cond = m4_truth(m, leaf, table, ac.nleaves - 1);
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
         rtlil_sig_t cond = m4_truth(m, leaf, table, ac.nleaves - 1);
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
   sva_auto_fini(&ac);
   sva_auto_seq_free(d);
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
   sva_auto_ctx_t ac;
   sva_auto_init(&ac, true);
   sva_auto_collect_leaves(&ac, node);
   ac.nvals = 1 << ac.nleaves;

   sva_auto_pa_t *p = sva_auto_compile_prop(&ac, node, true);
   rtlil_sig_t *leaf = xcalloc_array(ac.nleaves > 0 ? ac.nleaves : 1,
                                     sizeof(rtlil_sig_t));
   for (int i = 0; i < ac.nleaves; i++)
      leaf[i] = m4_leaf_sig(m, ctx, ac.leaves[i]);

   rtlil_sig_t clk = { 0, NULL };
   if (!multiclock)
      clk = m4_leaf_sig(m, ctx, clk_expr);

   const int ns = p->nstates;
   const int nvals = ac.nvals;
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
         rtlil_sig_t cond = m4_truth(m, leaf, table, ac.nleaves - 1);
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
         rtlil_sig_t cond = m4_truth(m, leaf, table, ac.nleaves - 1);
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
            rtlil_sig_t cond = m4_truth(m, leaf, table, ac.nleaves - 1);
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
   sva_auto_fini(&ac);
   sva_auto_pa_free(p);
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
   vlog_node_t clk_enable;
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
                         vlog_node_t clk_evc, vlog_node_t clk_enable,
                         bool has_clk, bool rising, vlog_kind_t kind)
{
   if (list->n == list->cap) {
      int cap = list->cap ? list->cap * 2 : 8;
      list->items = xrealloc_array(list->items, cap, sizeof(sva_imm_t));
      list->cap = cap;
   }
   list->items[list->n++] = (sva_imm_t){
      .node = node, .expr = expr, .clk_expr = clk_expr, .clk_evc = clk_evc,
      .clk_enable = clk_enable, .has_clk = has_clk, .rising = rising,
      .kind = kind,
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
                               vlog_node_t *clk_evc, bool *rising,
                               vlog_node_t *clk_enable)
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
   if (clk_enable != NULL)
      *clk_enable = vlog_has_left(ev) ? vlog_left(ev) : NULL;
   return true;
}

typedef struct {
   const char  *name;
   vlog_node_t  expr;
   vlog_node_t  clk_expr;
   vlog_node_t  clk_evc;
   vlog_node_t  clk_enable;
   const loc_t *loc;
   bool         has_clk;
   bool         rising;
   bool         unsupported_timing;
   vlog_kind_t  kind;
} dexpr_entry_t;

typedef struct {
   dexpr_entry_t  *entries;
   int             n, cap;
   sva_imm_list_t *out;
   bool            collect;
   bool            conditional;
   bool            unsupported_timing;
   bool            in_timing;
   vlog_node_t     clk_expr;
   vlog_node_t     clk_evc;
   vlog_node_t     clk_enable;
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
   vlog_node_t saved_en = w->clk_enable;
   bool saved_has = w->has_clk;
   bool saved_rising = w->rising;
   bool saved_in_timing = w->in_timing;
   vlog_node_t clk = NULL, evc = NULL, clk_en = NULL;
   bool rising = true;
   vlog_node_t ctrl = vlog_has_value(timing) ? vlog_value(timing) : NULL;
   const bool is_star_evc = ctrl != NULL
      && vlog_kind(ctrl) == V_EVENT_CONTROL
      && (vlog_params(ctrl) == 0
          || (vlog_flags(ctrl) & VLOG_F_EVENT_STAR));
   if (!w->has_clk && !w->in_timing
       && parse_timing_event(timing, &clk, &evc, &rising, &clk_en)) {
      w->clk_expr = clk;
      w->clk_evc = evc;
      w->clk_enable = clk_en;
      w->has_clk = true;
      w->rising = rising;
   }
   else if (!w->has_clk && !w->in_timing && is_star_evc) {
      // @* / @(*) combinational event control (even after simp_timing
      // expanded its sensitivity list)
   }
   else {
      w->unsupported_timing = true;
   }
   if (vlog_stmts(timing) == 0) {
      w->clk_expr = saved_clk;
      w->clk_evc = saved_evc;
      w->clk_enable = saved_en;
      w->has_clk = saved_has;
      w->rising = saved_rising;
      w->in_timing = saved_in_timing;
      // Standalone timing control (e.g. `#1;` in a begin..end block)
      // taints subsequent statements in the enclosing block.
      if (!(!saved_has && !saved_in_timing && is_star_evc))
         w->unsupported_timing = true;
      return;
   }
   w->in_timing = true;
   for (int i = 0; i < vlog_stmts(timing); i++)
      imm_walk_stmt(w, vlog_stmt(timing, i));
   w->clk_expr = saved_clk;
   w->clk_evc = saved_evc;
   w->clk_enable = saved_en;
   w->has_clk = saved_has;
   w->rising = saved_rising;
   w->in_timing = saved_in_timing;
}

static void imm_walk_stmt(imm_walk_t *w, vlog_node_t v)
{
   if (v == NULL)
      return;
   switch (vlog_kind(v)) {
   case V_ALWAYS:
      if (is_deferred_helper_always(v))
         return;
      {
         bool saved_unsup = w->unsupported_timing;
         bool saved_in_timing = w->in_timing;
         if (vlog_stmts(v) > 0)
            imm_walk_stmt(w, vlog_stmt(v, 0));
         w->unsupported_timing = saved_unsup;
         w->in_timing = saved_in_timing;
      }
      return;
   case V_TIMING:
      imm_walk_timing_body(w, v);
      return;
   case V_SEQ_BLOCK:
      for (int i = 0; i < vlog_stmts(v); i++)
         imm_walk_stmt(w, vlog_stmt(v, i));
      return;
   case V_GEN_BLOCK:
      {
         bool saved_unsup = w->unsupported_timing;
         bool saved_in_timing = w->in_timing;
         for (int i = 0; i < vlog_stmts(v); i++)
            imm_walk_stmt(w, vlog_stmt(v, i));
         w->unsupported_timing = saved_unsup;
         w->in_timing = saved_in_timing;
      }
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
      {
         bool saved_cond = w->conditional;
         w->conditional = true;
         for (int i = 0; i < vlog_stmts(v); i++)
            imm_walk_stmt(w, vlog_stmt(v, i));
         w->conditional = saved_cond;
      }
      return;
   case V_WAIT:
      {
         bool saved_cond = w->conditional;
         w->conditional = true;
         w->unsupported_timing = true;
         for (int i = 0; i < vlog_stmts(v); i++)
            imm_walk_stmt(w, vlog_stmt(v, i));
         w->conditional = saved_cond;
      }
      return;
   case V_NBASSIGN:
      if (vlog_has_delay(v))
         w->unsupported_timing = true;
      return;
   case V_BASSIGN:
   case V_ASSIGN:
      {
         if (vlog_kind(v) == V_BASSIGN && vlog_has_delay(v))
            w->unsupported_timing = true;
         vlog_node_t tgt = vlog_target(v);
         const char *name = NULL;
         if (is_dexpr_ref(tgt, &name) && !w->collect) {
            dexpr_entry_t *e = dexpr_get(w, name);
            e->expr = vlog_value(v);
            e->clk_expr = w->clk_expr;
            e->clk_evc = w->clk_evc;
            e->clk_enable = w->clk_enable;
            e->loc = vlog_loc(v);
            e->has_clk = w->has_clk;
            e->rising = w->rising;
            e->unsupported_timing = w->unsupported_timing;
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
         if (w->unsupported_timing)
            fatal_at(vlog_loc(v), "sorry, immediate assertions inside "
                     "multi-event, level-sensitive, delayed, or nested timing "
                     "controls are not synthesizable for formal yet");
         if (w->conditional)
            fatal_at(vlog_loc(v), "sorry, immediate assertions inside "
                     "conditional or looping blocks are not synthesizable "
                     "for formal yet");
         imm_list_add(w->out, v, val, w->clk_expr, w->clk_evc, w->clk_enable,
                      w->has_clk, w->rising, vlog_kind(v));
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
      if (e->unsupported_timing)
         fatal_at(e->loc != NULL ? e->loc : vlog_loc(e->expr),
                  "sorry, deferred assertions inside multi-event, "
                  "level-sensitive, delayed, or nested timing controls are "
                  "not synthesizable for formal yet");
      imm_list_add(out, NULL, e->expr, e->clk_expr, e->clk_evc, e->clk_enable,
                   e->has_clk, e->rising, e->kind);
      // Use the helper's assertion node for the location/label if available:
      // locate it once more below is unnecessary; location is not critical.
   }
   free(w.entries);
}

static char *sva_loc_attr(const loc_t *loc)
{
   if (loc == NULL || loc_invalid_p(loc))
      return NULL;
   const char *file = loc_file_str(loc);
   if (file != NULL)
      return xasprintf("%s:%u", file, loc->first_line);
   else
      return xasprintf("%u", loc->first_line);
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
   sva_auto_seq_t *d = sva_auto_compile_seq(&b->ac, seq);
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
   return sva_auto_get_leaf(&((sva_builder_t *)user)->ac, expr);
}

static ident_t bind_sv_key(ident_t name)
{
   const char *str = istr(name);
   lib_t work = lib_work();
   if (work != NULL) {
      const char *wname = istr(lib_name(work));
      size_t wlen = strlen(wname);
      if (strncasecmp(str, wname, wlen) == 0 && str[wlen] == '.')
         str += wlen + 1;
   }
   LOCAL_TEXT_BUF tb = tb_new();
   tb_cat(tb, str);
   tb_upcase(tb);
   return ident_new(tb_get(tb));
}

static vlog_node_t bind_load_sv_mod(lib_t work, ident_t name)
{
   ident_t key = bind_sv_key(name);
   ident_t qual = ident_prefix(lib_name(work), key, '.');
   object_t *obj = lib_get_generic(work, qual, NULL);
   vlog_node_t mod = obj != NULL ? vlog_from_object(obj) : NULL;
   return (mod != NULL && vlog_kind(mod) == V_MODULE) ? mod : NULL;
}

typedef A(vlog_node_t) bind_node_list_t;

static void bind_collect_units_cb(lib_t lib, ident_t name, int kind, void *ctx)
{
   if (strstr(istr(name), ".BIND#") == NULL)
      return;
   object_t *obj = lib_get_generic(lib, name, NULL);
   vlog_node_t b = obj != NULL ? vlog_from_object(obj) : NULL;
   if (b != NULL && vlog_kind(b) == V_BIND)
      APUSH(*(bind_node_list_t *)ctx, b);
}

static void bind_collect_inst_lists_cb(vlog_node_t v, void *ctx)
{
   if (vlog_kind(v) == V_INST_LIST)
      APUSH(*(A(ident_t) *)ctx, vlog_ident(v));
}

static void bind_reach_sv(lib_t work, vlog_node_t mod, hset_t *all_seen,
                          hset_t *child_seen, bool is_root)
{
   ident_t key = bind_sv_key(vlog_ident2(mod));
   if (hset_contains(all_seen, key))
      return;
   hset_insert(all_seen, key);
   if (!is_root)
      hset_insert(child_seen, key);

   A(ident_t) insts = AINIT;
   vlog_visit(mod, bind_collect_inst_lists_cb, &insts);
   for (unsigned i = 0; i < insts.count; i++) {
      vlog_node_t child = bind_load_sv_mod(work, insts.items[i]);
      if (child != NULL)
         bind_reach_sv(work, child, all_seen, child_seen, false);
   }
   ACLEAR(insts);
}

static bool bind_scope_active_sv(vlog_node_t b, hset_t *all_seen)
{
   const char *name = istr(vlog_ident(b));
   const char *p = strstr(name, ".BIND#");
   const char *s1 = p != NULL ? strchr(p + 6, '#') : NULL;
   const char *scope = s1 != NULL ? strchr(s1 + 1, '#') : NULL;
   if (scope == NULL)
      return true;
   return hset_contains(all_seen, bind_sv_key(ident_new(scope + 1)));
}

static bool bind_matches_mod_sv(vlog_node_t b, vlog_node_t mod)
{
   return vlog_ident2(b) == vlog_ident(mod);
}

static bool is_sva_synth_target(vlog_node_t tgt, const char *prefix)
{
   if (tgt == NULL || vlog_kind(tgt) != V_REF || !vlog_has_ref(tgt))
      return false;
   vlog_node_t d = vlog_ref(tgt);
   return vlog_has_ident(d)
      && strncmp(istr(vlog_ident(d)), prefix, strlen(prefix)) == 0;
}

static bool bind_checker_stmt_has_rtl(vlog_node_t stmt)
{
   if (stmt == NULL)
      return false;
   switch (vlog_kind(stmt)) {
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
   case V_EMPTY:
      return false;
   case V_GEN_BLOCK:
   case V_FOR_GENERATE:
      for (int i = 0; i < vlog_stmts(stmt); i++) {
         if (bind_checker_stmt_has_rtl(vlog_stmt(stmt, i)))
            return true;
      }
      return false;
   case V_IF_GENERATE:
      for (int i = 0; i < vlog_conds(stmt); i++) {
         vlog_node_t c = vlog_cond(stmt, i);
         for (int j = 0; j < vlog_stmts(c); j++) {
            if (bind_checker_stmt_has_rtl(vlog_stmt(c, j)))
               return true;
         }
      }
      return false;
   case V_ALWAYS:
      if (is_deferred_helper_always(stmt))
         return false;
      for (int i = 0; i < vlog_stmts(stmt); i++) {
         if (bind_checker_stmt_has_rtl(vlog_stmt(stmt, i)))
            return true;
      }
      return false;
   case V_TIMING:
   case V_SEQ_BLOCK:
      for (int i = 0; i < vlog_stmts(stmt); i++) {
         if (bind_checker_stmt_has_rtl(vlog_stmt(stmt, i)))
            return true;
      }
      return false;
   case V_BASSIGN:
      return !is_sva_synth_target(vlog_target(stmt), "$dexpr")
         && !is_sva_synth_target(vlog_target(stmt), "$sampled.");
   case V_NBASSIGN:
      return !is_sva_synth_target(vlog_target(stmt), "$tick")
         && !is_sva_synth_target(vlog_target(stmt), "$disable");
   case V_SYS_TCALL:
      return !(vlog_has_ident(stmt)
               && strcmp(istr(vlog_ident(stmt)), "$__sample") == 0);
   default:
      return true;
   }
}

static bool bind_checker_has_rtl(vlog_node_t chk)
{
   for (int i = 0; i < vlog_stmts(chk); i++) {
      if (bind_checker_stmt_has_rtl(vlog_stmt(chk, i)))
         return true;
   }
   return false;
}

typedef struct {
   vlog_node_t  mod;
   vlog_node_t  bind;
   const loc_t *inst_loc;
   vlog_node_t *formals;
   vlog_node_t *actuals;
   int          n;
   vlog_node_t *sampled_decl;
   vlog_node_t *sampled_expr;
   int          nsampled;
} bind_port_map_t;

static bool bind_copy_pred(vlog_node_t v, void *ctx)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_HIER_REF:
   case V_MOD_REF:
   case V_PORT_CONN:
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return true;
   default:
      return false;
   }
}

static vlog_node_t find_mod_decl(vlog_node_t mod, ident_t id)
{
   for (int i = 0; i < vlog_ports(mod); i++) {
      vlog_node_t p = vlog_port(mod, i);
      if (vlog_kind(p) == V_REF && vlog_has_ref(p))
         p = vlog_ref(p);
      if (vlog_has_ident(p) && vlog_ident(p) == id)
         return p;
   }
   for (int i = 0; i < vlog_decls(mod); i++) {
      vlog_node_t d = vlog_decl(mod, i);
      switch (vlog_kind(d)) {
      case V_PORT_DECL:
      case V_VAR_DECL:
      case V_NET_DECL:
      case V_PARAM_DECL:
      case V_LOCALPARAM:
         if (vlog_has_ident(d) && vlog_ident(d) == id)
            return d;
         break;
      default:
         break;
      }
   }
   return NULL;
}

static bool bind_ref_is_external_arena(vlog_node_t ref, vlog_node_t mod,
                                       vlog_node_t bind_node)
{
   object_arena_t *ra = object_arena(vlog_to_object(ref));
   if (ra == NULL)
      return false;
   if (mod != NULL && ra == object_arena(vlog_to_object(mod)))
      return false;
   if (bind_node != NULL && ra == object_arena(vlog_to_object(bind_node)))
      return false;
   object_t *root = arena_root(ra);
   vlog_node_t vr = vlog_from_object(root);
   if (vr == NULL)
      return false;
   vlog_kind_t k = vlog_kind(vr);
   return k == V_PACKAGE || k == V_NAMESPACE;
}

static vlog_node_t bind_retarget_mod_ref_cb(vlog_node_t v, void *ctx)
{
   bind_port_map_t *map = ctx;
   if (vlog_kind(v) == V_REF && vlog_has_ident(v)) {
      if (vlog_has_ref(v)
          && bind_ref_is_external_arena(vlog_ref(v), map->mod, map->bind))
         return v;
      vlog_node_t d = find_mod_decl(map->mod, vlog_ident(v));
      if (d != NULL)
         vlog_set_ref(v, d);
   }
   return v;
}

static void bind_const_ref_check_cb(vlog_node_t v, void *ctx)
{
   bool *ok = ctx;
   if (!*ok || vlog_kind(v) != V_REF)
      return;
   if (!vlog_has_ref(v)) {
      *ok = false;
      return;
   }
   switch (vlog_kind(vlog_ref(v))) {
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_ENUM_NAME:
      break;
   default:
      *ok = false;
      break;
   }
}

static bool bind_is_safe_const_default(vlog_node_t expr)
{
   if (expr == NULL || !vlog_is_const(expr))
      return false;
   bool ok = true;
   vlog_visit(expr, bind_const_ref_check_cb, &ok);
   return ok;
}

static vlog_node_t bind_clone_rewrite(vlog_node_t node, bind_port_map_t *map);

static vlog_node_t bind_subst_port_cb(vlog_node_t v, void *ctx)
{
   bind_port_map_t *map = ctx;
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return v;
   vlog_node_t ref = vlog_ref(v);
   for (int i = 0; i < map->nsampled; i++) {
      if (map->sampled_decl[i] == ref)
         return bind_clone_rewrite(map->sampled_expr[i], map);
   }
   for (int i = 0; i < map->n; i++) {
      vlog_node_t fp = map->formals[i];
      if (fp == ref
          || (fp != NULL && vlog_kind(fp) == V_PORT_DECL && vlog_has_ref(fp)
              && vlog_ref(fp) == ref)) {
         if (map->actuals[i] == NULL) {
            if (fp != NULL && vlog_kind(fp) == V_PORT_DECL
                && vlog_subkind(fp) == V_PORT_INPUT
                && vlog_has_value(fp)
                && bind_is_safe_const_default(vlog_value(fp)))
               return vlog_copy(vlog_value(fp), bind_copy_pred, NULL);
            fatal_at(map->inst_loc != NULL ? map->inst_loc : vlog_loc(v),
                     "sorry, unconnected bind-attached SVA checker port '%s' "
                     "is not synthesizable for formal yet",
                     istr(vlog_ident(ref)));
         }
         vlog_node_t c = vlog_copy(map->actuals[i], bind_copy_pred, NULL);
         c = vlog_rewrite(c, NULL, bind_retarget_mod_ref_cb, map);
         return c;
      }
   }
   return v;
}

static vlog_node_t bind_clone_rewrite(vlog_node_t node, bind_port_map_t *map)
{
   if (node == NULL)
      return NULL;
   vlog_node_t c = vlog_copy(node, bind_copy_pred, NULL);
   return vlog_rewrite(c, NULL, bind_subst_port_cb, map);
}

static bool bind_module_desc_has_sva(lib_t work, vlog_node_t mod,
                                     hset_t *visited, bool check_self)
{
   ident_t key = bind_sv_key(vlog_ident2(mod));
   if (hset_contains(visited, key))
      return false;
   hset_insert(visited, key);

   if (check_self) {
      assert_list_t clist = {};
      sva_imm_list_t cimm = {};
      collect_formal_asserts(mod, &clist);
      collect_imm_dirs(mod, &cimm);
      const bool has = clist.n > 0 || cimm.n > 0;
      assert_list_free(&clist);
      free(cimm.items);
      if (has)
         return true;
   }

   A(ident_t) insts = AINIT;
   vlog_visit(mod, bind_collect_inst_lists_cb, &insts);
   bool found = false;
   for (unsigned i = 0; i < insts.count && !found; i++) {
      vlog_node_t child = bind_load_sv_mod(work, insts.items[i]);
      if (child != NULL)
         found = bind_module_desc_has_sva(work, child, visited, true);
   }
   ACLEAR(insts);
   return found;
}

static bool collect_bound_sva(vlog_node_t mod, assert_list_t *list,
                              sva_imm_list_t *imm, bool allow_fatal)
{
   lib_t work = lib_work();
   bind_node_list_t binds = AINIT;
   lib_walk_index(work, bind_collect_units_cb, &binds);
   if (binds.count == 0) {
      ACLEAR(binds);
      return false;
   }

   hset_t *all_seen = hset_new(32);
   hset_t *child_seen = hset_new(32);
   bind_reach_sv(work, mod, all_seen, child_seen, true);

   // Fixed-point: include modules attached via active V_BIND directives so
   // transitive binds on bound modules are discovered.
   bool changed = true;
   while (changed) {
      changed = false;
      for (unsigned bi = 0; bi < binds.count; bi++) {
         vlog_node_t b = binds.items[bi];
         if (!bind_scope_active_sv(b, all_seen))
            continue;
         ident_t tkey = bind_sv_key(vlog_ident2(b));
         if (!hset_contains(all_seen, tkey))
            continue;
         for (int si = 0; si < vlog_stmts(b); si++) {
            vlog_node_t il = vlog_stmt(b, si);
            if (vlog_kind(il) != V_INST_LIST)
               continue;
            vlog_node_t tgt = bind_load_sv_mod(work, vlog_ident(il));
            if (tgt == NULL)
               continue;
            ident_t ckey = bind_sv_key(vlog_ident2(tgt));
            if (!hset_contains(all_seen, ckey)) {
               bind_reach_sv(work, tgt, all_seen, child_seen, false);
               changed = true;
            }
         }
      }
   }

   bool any_sva = false;

   for (unsigned bi = 0; bi < binds.count; bi++) {
      vlog_node_t b = binds.items[bi];
      if (!bind_scope_active_sv(b, all_seen))
         continue;

      const bool targets_top = bind_matches_mod_sv(b, mod);
      const bool targets_child = !targets_top
         && hset_contains(child_seen, bind_sv_key(vlog_ident2(b)));
      if (!targets_top && !targets_child)
         continue;

      for (int si = 0; si < vlog_stmts(b); si++) {
         vlog_node_t il = vlog_stmt(b, si);
         if (vlog_kind(il) != V_INST_LIST)
            continue;

         vlog_node_t chk = bind_load_sv_mod(work, vlog_ident(il));
         if (chk == NULL)
            continue;

         assert_list_t clist = {};
         sva_imm_list_t cimm = {};
         collect_formal_asserts(chk, &clist);
         collect_imm_dirs(chk, &cimm);
         const bool chk_has_sva = clist.n > 0 || cimm.n > 0;
         hset_t *desc_seen = hset_new(16);
         const bool desc_has_sva = bind_module_desc_has_sva(work, chk,
                                                            desc_seen, false);
         hset_free(desc_seen);
         if (!chk_has_sva && !desc_has_sva) {
            assert_list_free(&clist);
            free(cimm.items);
            continue;
         }

         any_sva = true;
         if (!allow_fatal) {
            assert_list_free(&clist);
            free(cimm.items);
            continue;
         }

         if (targets_child)
            fatal_at(vlog_loc(b), "sorry, bind-attached SVA on submodule "
                     "'%s' is not synthesizable for formal yet",
                     istr(vlog_ident2(b)));
         if (desc_has_sva)
            fatal_at(vlog_loc(b), "sorry, bind-attached SVA checker '%s' "
                     "with child-module assertions is not synthesizable for "
                     "formal yet", istr(vlog_ident2(chk)));
         if (vlog_params(b) > 0)
            fatal_at(vlog_loc(b), "sorry, selective bind-attached SVA on "
                     "'%s' is not synthesizable for formal yet",
                     istr(vlog_ident2(b)));
         if (vlog_params(il) > 0)
            fatal_at(vlog_loc(b), "sorry, parameterized bind-attached SVA "
                     "checker '%s' is not synthesizable for formal yet",
                     istr(vlog_ident2(chk)));
         if (bind_checker_has_rtl(chk))
            fatal_at(vlog_loc(b), "sorry, bind-attached SVA checker '%s' "
                     "with internal RTL is not synthesizable for formal yet",
                     istr(vlog_ident2(chk)));
         if (vlog_unit_protect_loc(b) != NULL
             || vlog_unit_protect_loc(chk) != NULL)
            fatal_at(vlog_loc(b), "cannot export protected bind-attached "
                     "SVA checker '%s'", istr(vlog_ident2(chk)));

         sva_builder_t csamp = {};
         vlog_visit(chk, collect_sampled_cb, &csamp);

         const int ncp = vlog_ports(chk);
         for (int mi = 0; mi < vlog_stmts(il); mi++) {
            vlog_node_t inst = vlog_stmt(il, mi);
            if (vlog_kind(inst) != V_MOD_INST)
               continue;

            bind_port_map_t map = {
               .mod = mod,
               .bind = b,
               .inst_loc = vlog_loc(inst),
               .formals = xcalloc_array(MAX(ncp, 1), sizeof(vlog_node_t)),
               .actuals = xcalloc_array(MAX(ncp, 1), sizeof(vlog_node_t)),
               .n = ncp,
               .sampled_decl = csamp.sampled_decl,
               .sampled_expr = csamp.sampled_expr,
               .nsampled = csamp.nsampled,
            };
            for (int k = 0; k < ncp; k++) {
               vlog_node_t cp = vlog_port(chk, k);
               if (vlog_kind(cp) == V_REF && vlog_has_ref(cp))
                  cp = vlog_ref(cp);
               map.formals[k] = cp;
            }

            bool *explicit_conn = xcalloc_array(MAX(ncp, 1), sizeof(bool));
            bool has_wildcard = false;
            const loc_t *wildcard_loc = NULL;
            const int npc = vlog_params(inst);
            // Pass 1: named and positional connections (including empty `.b()`).
            for (int k = 0; k < npc; k++) {
               vlog_node_t pc = vlog_param(inst, k);
               if (vlog_kind(pc) != V_PORT_CONN)
                  continue;
               if (vlog_flags(pc) & VLOG_F_WILDCARD) {
                  has_wildcard = true;
                  wildcard_loc = vlog_loc(pc);
                  continue;
               }
               if (vlog_has_ident(pc)) {
                  ident_t pname = vlog_ident(pc);
                  for (int p = 0; p < ncp; p++) {
                     if (map.formals[p] != NULL
                         && vlog_ident(map.formals[p]) == pname) {
                        explicit_conn[p] = true;
                        if (vlog_has_value(pc)
                            && vlog_kind(vlog_value(pc)) != V_EMPTY)
                           map.actuals[p] = vlog_value(pc);
                        break;
                     }
                  }
               }
               else if (k < ncp) {
                  explicit_conn[k] = true;
                  if (vlog_has_value(pc)
                      && vlog_kind(vlog_value(pc)) != V_EMPTY)
                     map.actuals[k] = vlog_value(pc);
               }
            }
            // Pass 2: `.*` connects only ports without an explicit connection.
            if (has_wildcard) {
               for (int p = 0; p < ncp; p++) {
                  if (explicit_conn[p] || map.formals[p] == NULL)
                     continue;
                  vlog_node_t md = find_mod_decl(mod,
                                                 vlog_ident(map.formals[p]));
                  if (md != NULL) {
                     vlog_node_t r = vlog_new(V_REF);
                     vlog_set_ident(r, vlog_ident(md));
                     vlog_set_ref(r, md);
                     vlog_set_loc(r, wildcard_loc);
                     map.actuals[p] = r;
                  }
               }
            }
            free(explicit_conn);

            for (int ai = 0; ai < clist.n; ai++) {
               vlog_node_t cloned = bind_clone_rewrite(clist.items[ai], &map);
               sva_genenv_t genv = {
                  .v = clist.envs[ai],
                  .n = clist.nenvs[ai],
               };
               assert_list_add(list, cloned, &genv);
            }
            for (int ii = 0; ii < cimm.n; ii++) {
               sva_imm_t *cim = &cimm.items[ii];
               vlog_node_t cexpr = bind_clone_rewrite(cim->expr, &map);
               vlog_node_t cclk = bind_clone_rewrite(cim->clk_expr, &map);
               vlog_node_t cevc = bind_clone_rewrite(cim->clk_evc, &map);
               vlog_node_t cen = bind_clone_rewrite(cim->clk_enable, &map);
               imm_list_add(imm, cim->node, cexpr, cclk, cevc, cen,
                            cim->has_clk, cim->rising, cim->kind);
            }

            free(map.formals);
            free(map.actuals);
         }

         free(csamp.sampled_decl);
         free(csamp.sampled_expr);
         assert_list_free(&clist);
         free(cimm.items);
      }
   }

   hset_free(all_seen);
   hset_free(child_seen);
   ACLEAR(binds);
   return any_sva;
}

bool formal_sva_present(vlog_node_t mod)
{
   assert_list_t list = {};
   collect_formal_asserts(mod, &list);
   sva_imm_list_t imm = {};
   collect_imm_dirs(mod, &imm);
   bool bound = collect_bound_sva(mod, &list, &imm, false);
   bool present = list.n > 0 || imm.n > 0 || bound;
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
   collect_bound_sva(mod, &list, &imm, true);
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

         sva_auto_init(&b.ac, true);
         for (int c = 0; c < MAX_CLOCKS; c++)
            b.mc_clk_ready[c] = false;
         b.mc_any_edge_ready = false;
         b.npast = 0;
         b.past = NULL;
         b.cap_past = 0;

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
            b.ac.nclks = nclks;
            for (int c = 0; c < nclks; c++)
               b.ac.clks[c] = tmp_clks[c];
            b.ac.root_clk = 0;
            b.ac.multiclock = mod_multiclock;
            if (sva_lvar_emit(m, ctx, mod, v, body, clk_expr, rising,
                              disable, dir, emitted, mod_multiclock))
               emitted++;
            sva_auto_fini(&b.ac);
            free(b.past);
            continue;
         }

         b.ac.nclks = nclks;
         for (int c = 0; c < nclks; c++)
            b.ac.clks[c] = tmp_clks[c];
         b.ac.root_clk = 0;
         b.ac.multiclock = b.ac.nclks > 1 || mod_multiclock;
         if (b.ac.multiclock) {
            for (int c = 0; c < b.ac.nclks; c++)
               sva_auto_get_edge_leaf(&b.ac, c);
         }
         sva_auto_collect_leaves(&b.ac, body);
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
            (void)sva_auto_get_leaf(&b.ac, disable);
         if (b.ac.multiclock)
            sva_auto_map_clocks(&b.ac, body, b.ac.root_clk);
         b.ac.nvals = 1 << b.ac.nleaves;

         if (use_buchi) {
            int *leaf_clk = xcalloc_array(b.ac.nleaves > 0 ? b.ac.nleaves : 1,
                                          sizeof(int));
            for (int l = 0; l < b.ac.nleaves; l++)
               leaf_clk[l] = b.ac.leaf_edge_clk[l] >= 0
                  ? 0 : (b.ac.multiclock
                         ? sva_auto_node_clk(&b.ac, b.ac.leaves[l]) : 0);
            if (sva_buchi_emit(m, ctx, v, body, disable, dir, emitted,
                               b.ac.nleaves, b.ac.leaves, clk_expr, rising,
                               b.ac.multiclock, b.ac.nclks, b.ac.root_clk,
                               b.ac.clks, b.ac.leaf_edge_clk, leaf_clk,
                               sva_buchi_seq_cb, sva_buchi_leaf_cb, &b))
               emitted++;
            free(leaf_clk);
            sva_auto_fini(&b.ac);
            free(b.past);
            continue;
         }

         sva_auto_pa_t *pa = NULL;
         sva_auto_seq_t *cover_dfa = NULL;
         if (dir == TEMP_COVER_SEQ) {
            b.ac.cover_seq = true;
            cover_dfa = sva_auto_compile_seq(&b.ac, body);
            b.ac.cover_seq = false;
         }
         else
            pa = sva_auto_compile_prop(&b.ac, body, true);

         const char *label = vlog_has_ident(v) ? istr(vlog_ident(v)) : NULL;
         temp_nfa_t *nfa = temp_nfa_new(dir, label, vlog_loc(v));
         nfa->nleaves = b.ac.nleaves;
         nfa->nvals = b.ac.nvals;
         nfa->leaves = xcalloc_array(b.ac.nleaves > 0 ? b.ac.nleaves : 1,
                                     sizeof(temp_leaf_t));
         for (int l = 0; l < b.ac.nleaves; l++) {
            nfa->leaves[l].clk_domain = b.ac.leaf_edge_clk[l] >= 0
               ? 0 : (b.ac.multiclock
                      ? sva_auto_node_clk(&b.ac, b.ac.leaves[l]) : 0);
            if (b.ac.leaf_edge_clk[l] >= 0) {
               nfa->leaves[l].expr.kind = TEMP_EXPR_CLOCK_EDGE;
               nfa->leaves[l].expr.u.clock_id = b.ac.leaf_edge_clk[l];
            }
            else {
               nfa->leaves[l].expr.kind = TEMP_EXPR_VLOG;
               nfa->leaves[l].expr.u.vlog = b.ac.leaves[l];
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
         if (b.ac.multiclock) {
            nfa->nclocks = b.ac.nclks;
            nfa->root_clk = b.ac.root_clk;
            nfa->clocks = xcalloc_array(b.ac.nclks, sizeof(temp_clock_t));
            for (int c = 0; c < b.ac.nclks; c++) {
               vlog_node_t ce = NULL, c_en = NULL;
               bool cr = true;
               if (!parse_event_control(b.ac.clks[c], &ce, &cr, &c_en))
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
            sva_auto_seq_free(cover_dfa);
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
            sva_auto_pa_free(pa);
         }

         if (temp_nfa_emit_rtlil(nfa, m, ctx, emitted))
            emitted++;

         temp_nfa_free(nfa);
         sva_auto_fini(&b.ac);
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
         ib.clock_enable = im->clk_enable;
         ib.clk_ready = false;
         ib.clk_rising = im->rising;
         ib.clk_sig = (rtlil_sig_t){ 0, NULL };
         sva_auto_init(&ib.ac, true);
         ib.npast = 0;
         ib.past = NULL;
         ib.cap_past = 0;
         ib.ac.multiclock = mod_multiclock;
         ib.ac.nclks = mod_multiclock ? 1 : 0;
         ib.ac.root_clk = 0;
         ib.ac.clks[0] = im->clk_evc;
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
         if (im->clk_enable != NULL) {
            nfa->has_clock_enable = true;
            nfa->clock_enable.kind = TEMP_EXPR_VLOG;
            nfa->clock_enable.u.vlog = im->clk_enable;
         }
         if (mod_multiclock) {
            nfa->nclocks = 1;
            nfa->root_clk = 0;
            nfa->clocks = xcalloc_array(1, sizeof(temp_clock_t));
            nfa->clocks[0].expr.kind = TEMP_EXPR_VLOG;
            nfa->clocks[0].expr.u.vlog = im->clk_expr;
            nfa->clocks[0].rising = im->rising;
            if (im->clk_enable != NULL) {
               nfa->clocks[0].has_enable = true;
               nfa->clocks[0].enable.kind = TEMP_EXPR_VLOG;
               nfa->clocks[0].enable.u.vlog = im->clk_enable;
            }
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
