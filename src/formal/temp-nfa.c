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

#include "formal/temp-nfa.h"

#include "diag.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

temp_nfa_t *temp_nfa_new(temp_directive_t directive, const char *label,
                         const loc_t *loc)
{
   temp_nfa_t *nfa = xcalloc(sizeof(temp_nfa_t));
   nfa->directive = directive;
   nfa->label = label != NULL ? xstrdup(label) : NULL;
   nfa->loc = loc;
   return nfa;
}

void temp_nfa_free(temp_nfa_t *nfa)
{
   if (nfa == NULL)
      return;

   for (unsigned i = 0; i < nfa->nstates; i++) {
      free(nfa->states[i].outcome);
      free(nfa->states[i].next);
   }
   free(nfa->states);

   temp_edge_t *e = nfa->edges;
   while (e != NULL) {
      temp_edge_t *next = e->next;
      free(e);
      e = next;
   }
   free(nfa->leaves);
   free(nfa->clocks);
   free((char *)nfa->label);
   free(nfa);
}

temp_nfa_state_t *temp_nfa_add_state(temp_nfa_t *nfa)
{
   temp_nfa_state_t *ns = xrealloc_array(nfa->states, nfa->nstates + 1,
                                         sizeof(temp_nfa_state_t));
   nfa->states = ns;
   temp_nfa_state_t *s = &nfa->states[nfa->nstates];
   memset(s, 0, sizeof(*s));
   s->id = nfa->nstates++;
   return s;
}

void temp_nfa_add_edge(temp_nfa_t *nfa, unsigned src, unsigned dst,
                       temp_edge_kind_t kind, int guard_leaf)
{
   temp_edge_t *e = xcalloc(sizeof(temp_edge_t));
   e->src = src;
   e->dst = dst;
   e->kind = kind;
   e->guard_leaf = guard_leaf;
   e->next = nfa->edges;
   nfa->edges = e;
   nfa->nedges++;
}

int temp_nfa_add_leaf(temp_nfa_t *nfa, temp_expr_t expr)
{
   for (unsigned i = 0; i < nfa->nleaves; i++) {
      temp_expr_t *old = &nfa->leaves[i].expr;
      if (old->kind == expr.kind
          && (expr.kind == TEMP_EXPR_VLOG
              ? old->u.vlog == expr.u.vlog
              : old->u.vhdl == expr.u.vhdl))
         return (int)i;
   }

   temp_leaf_t *ls = xrealloc_array(nfa->leaves, nfa->nleaves + 1,
                                    sizeof(temp_leaf_t));
   nfa->leaves = ls;
   nfa->leaves[nfa->nleaves].expr = expr;
   return (int)nfa->nleaves++;
}

static char *loc_attr(const loc_t *loc)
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

static rtlil_sig_t const_sig(rtlil_mod_t *m, bool one)
{
   return rtlil_sig_const(m, 1, one ? 1 : 0);
}

static rtlil_sig_t and_sig(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (a.width == 1 && a.bits[0].is_const) {
      if (a.bits[0].cval == RTLIL_CONST_0)
         return a;
      if (a.bits[0].cval == RTLIL_CONST_1)
         return b;
   }
   if (b.width == 1 && b.bits[0].is_const) {
      if (b.bits[0].cval == RTLIL_CONST_0)
         return b;
      if (b.bits[0].cval == RTLIL_CONST_1)
         return a;
   }
   return rtlil_binop(m, "$logic_and", a, b, 1, false, false);
}

static rtlil_sig_t or_sig(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (a.width == 1 && a.bits[0].is_const) {
      if (a.bits[0].cval == RTLIL_CONST_1)
         return a;
      if (a.bits[0].cval == RTLIL_CONST_0)
         return b;
   }
   if (b.width == 1 && b.bits[0].is_const) {
      if (b.bits[0].cval == RTLIL_CONST_1)
         return b;
      if (b.bits[0].cval == RTLIL_CONST_0)
         return a;
   }
   return rtlil_binop(m, "$logic_or", a, b, 1, false, false);
}

static rtlil_sig_t not_sig(rtlil_mod_t *m, rtlil_sig_t a)
{
   if (a.width == 1 && a.bits[0].is_const) {
      if (a.bits[0].cval == RTLIL_CONST_0)
         return const_sig(m, true);
      if (a.bits[0].cval == RTLIL_CONST_1)
         return const_sig(m, false);
   }
   return rtlil_not(m, a);
}

static rtlil_sig_t reg_global_ff(rtlil_mod_t *m, rtlil_sig_t d)
{
   rtlil_wire_t *w = rtlil_add_wire(m, NULL, d.width, RTLIL_PORT_NONE);
   rtlil_wire_set_init(w, rtlil_sig_zero(m, d.width));
   rtlil_sig_t q = rtlil_sig_from_wire(m, w);
   rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
   rtlil_cell_param_int(c, "WIDTH", d.width);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

// Synthesize a boolean function of leaf signals from a truth table indexed by
// valuation v where bit i is leaf i.
static rtlil_sig_t synth_truth(rtlil_mod_t *m, rtlil_sig_t *leaf_sigs,
                               const uint8_t *table, int level)
{
   const int n = 1 << (level + 1);
   bool all0 = true, all1 = true;
   for (int i = 0; i < n; i++) {
      if (table[i])
         all0 = false;
      else
         all1 = false;
   }
   if (all0)
      return const_sig(m, false);
   if (all1)
      return const_sig(m, true);
   if (level < 0)
      return const_sig(m, table[0] != 0);

   const int half = 1 << level;
   rtlil_sig_t low = synth_truth(m, leaf_sigs, table, level - 1);
   rtlil_sig_t high = synth_truth(m, leaf_sigs, table + half, level - 1);
   if (low.width == high.width && low.width == 1
       && low.bits[0].is_const && high.bits[0].is_const
       && low.bits[0].cval == high.bits[0].cval)
      return low;
   return rtlil_mux(m, leaf_sigs[level], high, low);
}

static rtlil_sig_t synth_temp_expr(rtlil_mod_t *m, synth_ctx_t *ctx,
                                    temp_expr_t expr, const loc_t *loc)
{
   rtlil_sig_t s;
   if (expr.kind == TEMP_EXPR_VLOG)
      s = synth_vlog_expr(m, expr.u.vlog, ctx);
   else if (expr.kind == TEMP_EXPR_VHDL)
      s = synth_vhdl_expr(m, expr.u.vhdl, ctx);
   else
      fatal_at(loc, "formal synthesis: invalid clock-edge expression");
   if (s.width != 1)
      s = rtlil_sig_bool(m, s);
   return s;
}

static rtlil_sig_t synth_bool_expr(temp_nfa_t *nfa, rtlil_mod_t *m,
                                    synth_ctx_t *ctx, temp_expr_t expr)
{
   return synth_temp_expr(m, ctx, expr, nfa->loc);
}

static rtlil_sig_t synth_clock_expr(temp_nfa_t *nfa, rtlil_mod_t *m,
                                    synth_ctx_t *ctx)
{
   rtlil_sig_t s;
   if (nfa->clock.kind == TEMP_EXPR_VLOG)
      s = synth_vlog_expr(m, nfa->clock.u.vlog, ctx);
   else
      s = synth_vhdl_expr(m, nfa->clock.u.vhdl, ctx);
   if (s.width != 1)
      fatal_at(nfa->loc, "formal synthesis: SVA clock must be one bit");
   return s;
}

bool temp_nfa_emit_rtlil(temp_nfa_t *nfa, rtlil_mod_t *m, synth_ctx_t *ctx,
                         int didx)
{
   const unsigned n = nfa->nstates;
   const unsigned nvals = nfa->nvals;
   if (n == 0 || nvals == 0)
      return false;

   const bool multiclock = nfa->nclocks > 0;
   rtlil_sig_t clk = { 0, NULL };
   rtlil_sig_t *edge_sig = NULL;
   rtlil_sig_t any_edge = const_sig(m, false);
   rtlil_sig_t root_edge = const_sig(m, true);
   if (multiclock) {
      edge_sig = xcalloc_array(nfa->nclocks, sizeof(rtlil_sig_t));
      for (unsigned c = 0; c < nfa->nclocks; c++) {
         synth_ctx_set_vlog_clock(ctx, 0);
         rtlil_sig_t cs = synth_temp_expr(m, ctx, nfa->clocks[c].expr,
                                          nfa->loc);
         rtlil_wire_t *pw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         // Match clk2fflogic: the sampled clock starts at its inactive level
         // so there is never an edge in the initial state.
         rtlil_wire_set_init(pw, nfa->clocks[c].rising
                                ? rtlil_sig_one(m, 1)
                                : rtlil_sig_zero(m, 1));
         rtlil_sig_t prev = rtlil_sig_from_wire(m, pw);
         char pname[64];
         snprintf(pname, sizeof(pname), "tnfa_%d_clkprev%u", didx, c);
         rtlil_cell_t *pc = rtlil_add_cell(m, "$ff", pname);
         rtlil_cell_param_int(pc, "WIDTH", 1);
         rtlil_cell_connect(pc, "D", cs);
         rtlil_cell_connect(pc, "Q", prev);
         if (nfa->clocks[c].rising)
            edge_sig[c] = and_sig(m, cs, not_sig(m, prev));
         else
            edge_sig[c] = and_sig(m, not_sig(m, cs), prev);
         if (nfa->clocks[c].has_enable) {
            synth_ctx_set_vlog_clock(ctx, 0);
            rtlil_sig_t en = synth_temp_expr(m, ctx,
                                             nfa->clocks[c].enable,
                                             nfa->loc);
            // Sample the iff condition before the clock edge, matching
            // clk2fflogic and leaf_sigs.
            en = reg_global_ff(m, en);
            edge_sig[c] = and_sig(m, edge_sig[c], en);
         }
         any_edge = or_sig(m, any_edge, edge_sig[c]);
      }
      root_edge = edge_sig[nfa->root_clk];
   }
   else
      clk = synth_clock_expr(nfa, m, ctx);

   rtlil_sig_t clk_enable = const_sig(m, true);
   if (!multiclock && nfa->has_clock_enable) {
      synth_ctx_set_vlog_clock(ctx, 0);
      clk_enable = synth_bool_expr(nfa, m, ctx, nfa->clock_enable);
   }

   rtlil_sig_t enable = const_sig(m, true);
   rtlil_sig_t disable_sig = const_sig(m, false);
   if (nfa->has_disable) {
      synth_ctx_set_vlog_clock(ctx, nfa->root_clk);
      disable_sig = synth_bool_expr(nfa, m, ctx, nfa->disable);
      synth_ctx_set_vlog_clock(ctx, 0);
      if (multiclock)
         disable_sig = reg_global_ff(m, disable_sig);
      enable = not_sig(m, disable_sig);
   }
   enable = and_sig(m, enable, clk_enable);

   rtlil_sig_t *leaf_sigs = xcalloc_array(nfa->nleaves > 0 ? nfa->nleaves : 1,
                                          sizeof(rtlil_sig_t));
   for (unsigned i = 0; i < nfa->nleaves; i++) {
      temp_expr_t e = nfa->leaves[i].expr;
      if (e.kind == TEMP_EXPR_CLOCK_EDGE) {
         if (e.u.clock_id < 0 || (unsigned)e.u.clock_id >= nfa->nclocks)
            fatal_at(nfa->loc, "formal synthesis: invalid clock leaf");
         leaf_sigs[i] = edge_sig[e.u.clock_id];
      }
      else {
         synth_ctx_set_vlog_clock(ctx, nfa->leaves[i].clk_domain);
         rtlil_sig_t raw = synth_bool_expr(nfa, m, ctx, e);
         synth_ctx_set_vlog_clock(ctx, 0);
         // With clk2fflogic the DUT register outputs and inputs at an edge
         // state are post-edge values; SVA samples the values just before
         // the edge, which are the previous global state's values.
         leaf_sigs[i] = multiclock ? reg_global_ff(m, raw) : raw;
      }
   }

   rtlil_sig_t *q = xcalloc_array(n, sizeof(rtlil_sig_t));
   rtlil_sig_t *active = xcalloc_array(n, sizeof(rtlil_sig_t));
   rtlil_sig_t *next = xcalloc_array(n, sizeof(rtlil_sig_t));

   for (unsigned i = 0; i < n; i++) {
      char name[64];
      snprintf(name, sizeof(name), "tnfa_%d_q%u", didx, i);
      rtlil_wire_t *w = rtlil_add_wire(m, name, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(w, rtlil_sig_zero(m, 1));
      q[i] = rtlil_sig_from_wire(m, w);
      next[i] = const_sig(m, false);

      rtlil_sig_t base;
      if (nfa->states[i].is_initial)
         base = multiclock ? or_sig(m, root_edge, q[i]) : const_sig(m, true);
      else
         base = q[i];
      active[i] = and_sig(m, base, enable);
   }

   rtlil_sig_t fail = const_sig(m, false);
   rtlil_sig_t succ_nv = const_sig(m, false);
   rtlil_sig_t succ_vac = const_sig(m, false);
   const bool cover_seq = nfa->directive == TEMP_COVER_SEQ;

   uint8_t *table = xcalloc_array(nvals, sizeof(uint8_t));
   bool *seen = xcalloc_array(n, sizeof(bool));

   for (unsigned s = 0; s < n; s++) {
      temp_nfa_state_t *st = &nfa->states[s];

      // fail / success conditions for this state
      for (int kind = TEMP_OUT_SUCC_NV; kind <= TEMP_OUT_FAIL; kind++) {
         bool any = false;
         for (unsigned v = 0; v < nvals; v++) {
            table[v] = st->outcome[v] == kind;
            any |= table[v] != 0;
         }
         if (!any)
            continue;

         rtlil_sig_t cond;
         if (nfa->nleaves == 0)
            cond = table[0] ? const_sig(m, true) : const_sig(m, false);
         else
            cond = synth_truth(m, leaf_sigs, table, (int)nfa->nleaves - 1);
         rtlil_sig_t ev = and_sig(m, active[s], cond);
         if (kind == TEMP_OUT_FAIL)
            fail = or_sig(m, fail, ev);
         else if (kind == TEMP_OUT_SUCC_NV)
            succ_nv = or_sig(m, succ_nv, ev);
         else
            succ_vac = or_sig(m, succ_vac, ev);
      }

      // Next-state transitions
      memset(seen, 0, n * sizeof(bool));
      for (unsigned v = 0; v < nvals; v++) {
         bool active_out = st->outcome[v] == TEMP_OUT_NEXT
            || (cover_seq && st->outcome[v] == TEMP_OUT_SUCC_NV);
         if (!active_out)
            continue;
         int dst = st->next[v];
         if (dst < 0)
            continue;
         if ((unsigned)dst >= n)
            fatal_at(nfa->loc, "formal synthesis: invalid NFA transition");
         if (seen[dst])
            continue;
         seen[dst] = true;
         for (unsigned v2 = 0; v2 < nvals; v2++)
            table[v2] = (st->outcome[v2] == TEMP_OUT_NEXT
                         || (cover_seq
                             && st->outcome[v2] == TEMP_OUT_SUCC_NV))
               && st->next[v2] == dst;
         rtlil_sig_t cond;
         if (nfa->nleaves == 0)
            cond = table[0] ? const_sig(m, true) : const_sig(m, false);
         else
            cond = synth_truth(m, leaf_sigs, table,
                               (int)nfa->nleaves - 1);
         rtlil_sig_t tr = and_sig(m, active[s], cond);
         next[dst] = or_sig(m, next[dst], tr);
      }
   }

   if (multiclock) {
      fail = and_sig(m, fail, any_edge);
      succ_nv = and_sig(m, succ_nv, any_edge);
      succ_vac = and_sig(m, succ_vac, any_edge);
   }

   for (unsigned i = 0; i < n; i++) {
      char name[64];
      if (multiclock) {
         snprintf(name, sizeof(name), "tnfa_%d_ff%u", didx, i);
         rtlil_cell_t *c = rtlil_add_cell(m, "$ff", name);
         rtlil_cell_param_int(c, "WIDTH", 1);
         rtlil_sig_t d = rtlil_mux(m, any_edge, next[i], q[i]);
         if (nfa->has_disable)
            d = rtlil_mux(m, disable_sig, const_sig(m, false), d);
         rtlil_cell_connect(c, "D", d);
         rtlil_cell_connect(c, "Q", q[i]);
      }
      else {
         snprintf(name, sizeof(name), "tnfa_%d_dff%u", didx, i);
         rtlil_cell_t *c = rtlil_add_cell(m, "$dff", name);
         rtlil_cell_param_int(c, "WIDTH", 1);
         rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                               nfa->clock_rising ? 1 : 0);
         rtlil_cell_connect(c, "CLK", clk);
         rtlil_sig_t d = next[i];
         if (nfa->has_clock_enable)
            d = rtlil_mux(m, clk_enable, d, q[i]);
         if (nfa->has_disable)
            d = rtlil_mux(m, disable_sig, const_sig(m, false), d);
         rtlil_cell_connect(c, "D", d);
         rtlil_cell_connect(c, "Q", q[i]);
      }
   }

   char cname[64], oname[64];
   char *src = loc_attr(nfa->loc);
   switch (nfa->directive) {
   case TEMP_ASSERT:
      snprintf(cname, sizeof(cname), "sva_%d_assert", didx);
      snprintf(oname, sizeof(oname), "formal_fail_%d", didx);
      {
         rtlil_cell_t *fc = rtlil_assert(m, cname, not_sig(m, fail),
                                         const_sig(m, true));
         rtlil_cell_set_src(fc, src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", fail);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   case TEMP_ASSUME:
   case TEMP_RESTRICT:
      snprintf(cname, sizeof(cname), "sva_%d_assume", didx);
      snprintf(oname, sizeof(oname), "formal_fail_%d", didx);
      {
         rtlil_cell_t *fc = rtlil_assume(m, cname, not_sig(m, fail),
                                         const_sig(m, true));
         rtlil_cell_set_src(fc, src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", fail);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   case TEMP_COVER:
   case TEMP_COVER_SEQ:
      snprintf(cname, sizeof(cname), "sva_%d_cover", didx);
      snprintf(oname, sizeof(oname), "formal_cover_%d", didx);
      {
         rtlil_cell_t *fc = rtlil_cover(m, cname, succ_nv,
                                        const_sig(m, true));
         rtlil_cell_set_src(fc, src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", succ_nv);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   case TEMP_FAIRNESS:
      snprintf(cname, sizeof(cname), "sva_%d_fair", didx);
      snprintf(oname, sizeof(oname), "formal_fair_%d", didx);
      {
         rtlil_cell_t *fc = rtlil_fair(m, cname, succ_nv,
                                       const_sig(m, true));
         rtlil_cell_set_src(fc, src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", succ_nv);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   }
   free(src);

   free(seen);
   free(table);
   free(edge_sig);
   free(leaf_sigs);
   free(q);
   free(active);
   free(next);
   return true;
}
