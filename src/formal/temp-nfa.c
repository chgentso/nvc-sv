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

static rtlil_sig_t synth_bool_expr(temp_nfa_t *nfa, rtlil_mod_t *m,
                                    synth_ctx_t *ctx, temp_expr_t expr)
{
   rtlil_sig_t s;
   if (expr.kind == TEMP_EXPR_VLOG) {
      s = synth_vlog_expr(m, expr.u.vlog, ctx);
      if (s.width != 1)
         s = rtlil_sig_bool(m, s);
   }
   else {
      s = synth_vhdl_expr(m, expr.u.vhdl, ctx);
      if (s.width != 1)
         s = rtlil_sig_bool(m, s);
   }
   return s;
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

   rtlil_sig_t clk = synth_clock_expr(nfa, m, ctx);
   rtlil_sig_t enable = const_sig(m, true);
   if (nfa->has_disable) {
      rtlil_sig_t dis = synth_bool_expr(nfa, m, ctx, nfa->disable);
      enable = not_sig(m, dis);
   }

   rtlil_sig_t *leaf_sigs = xcalloc_array(nfa->nleaves > 0 ? nfa->nleaves : 1,
                                          sizeof(rtlil_sig_t));
   for (unsigned i = 0; i < nfa->nleaves; i++)
      leaf_sigs[i] = synth_bool_expr(nfa, m, ctx, nfa->leaves[i].expr);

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

      rtlil_sig_t base = nfa->states[i].is_initial
         ? const_sig(m, true) : q[i];
      active[i] = and_sig(m, base, enable);
   }

   rtlil_sig_t fail = const_sig(m, false);
   rtlil_sig_t succ_nv = const_sig(m, false);
   rtlil_sig_t succ_vac = const_sig(m, false);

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
         if (st->outcome[v] != TEMP_OUT_NEXT)
            continue;
         int dst = st->next[v];
         if (dst < 0 || (unsigned)dst >= n)
            fatal_at(nfa->loc, "formal synthesis: invalid NFA transition");
         if (seen[dst])
            continue;
         seen[dst] = true;
         for (unsigned v2 = 0; v2 < nvals; v2++)
            table[v2] = st->outcome[v2] == TEMP_OUT_NEXT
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

   for (unsigned i = 0; i < n; i++) {
      char name[64];
      snprintf(name, sizeof(name), "tnfa_%d_dff%u", didx, i);
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", name);
      rtlil_cell_param_int(c, "WIDTH", 1);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                            nfa->clock_rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", clk);
      rtlil_cell_connect(c, "D", next[i]);
      rtlil_cell_connect(c, "Q", q[i]);
   }

   char cname[64], oname[64];
   switch (nfa->directive) {
   case TEMP_ASSERT:
      snprintf(cname, sizeof(cname), "sva_%d_assert", didx);
      snprintf(oname, sizeof(oname), "formal_fail_%d", didx);
      rtlil_assert(m, cname, not_sig(m, fail), const_sig(m, true));
      {
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_connect(bc, "A", fail);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   case TEMP_ASSUME:
   case TEMP_RESTRICT:
      snprintf(cname, sizeof(cname), "sva_%d_assume", didx);
      snprintf(oname, sizeof(oname), "formal_fail_%d", didx);
      rtlil_assume(m, cname, not_sig(m, fail), const_sig(m, true));
      {
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_connect(bc, "A", fail);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   case TEMP_COVER:
      snprintf(cname, sizeof(cname), "sva_%d_cover", didx);
      snprintf(oname, sizeof(oname), "formal_cover_%d", didx);
      rtlil_cover(m, cname, succ_nv, const_sig(m, true));
      {
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_connect(bc, "A", succ_nv);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   case TEMP_FAIRNESS:
      snprintf(cname, sizeof(cname), "sva_%d_fair", didx);
      snprintf(oname, sizeof(oname), "formal_fair_%d", didx);
      rtlil_fair(m, cname, succ_nv, const_sig(m, true));
      {
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_connect(bc, "A", succ_nv);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   }

   free(seen);
   free(table);
   free(leaf_sigs);
   free(q);
   free(active);
   free(next);
   return true;
}
