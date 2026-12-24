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

#include "formal/temp-nfa.h"
#include "ident.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LEAVES 8
#define MAX_NFA_STATES 64
#define MAX_DFA_STATES 1024
#define MAX_PA_STATES 1024

typedef struct {
   vlog_node_t *leaves;
   int          nleaves;
   int          nvals;

   vlog_node_t  clock_expr;

   vlog_node_t *sampled_decl;
   vlog_node_t *sampled_expr;
   int          nsampled;

   struct {
      vlog_node_t expr;
      vlog_node_t gate;
      int         ticks;
      rtlil_sig_t sig;
   } *past;
   int npast, cap_past;

   rtlil_sig_t clk_sig;
   bool        clk_ready;
   bool        clk_rising;

   rtlil_mod_t *mod;
   vlog_node_t  vmod;
   synth_ctx_t *ctx;
} sva_builder_t;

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
   b->leaves[b->nleaves] = v;
   return b->nleaves++;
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

static rtlil_sig_t sva_past_sig(sva_builder_t *b, vlog_node_t expr,
                                int ticks, vlog_node_t gate)
{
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
   rtlil_sig_t sig = cur;
   for (int i = 0; i < ticks; i++) {
      if (gate != NULL) {
         rtlil_wire_t *w = rtlil_add_wire(m, NULL, sig.width,
                                          RTLIL_PORT_NONE);
         rtlil_wire_set_init(w, rtlil_sig_zero(m, sig.width));
         rtlil_sig_t q = rtlil_sig_from_wire(m, w);
         rtlil_sig_t d = rtlil_mux(m, gate_sig, sig, q);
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
            int width = (int)vlog_width(decl);
            if (width <= 0) {
               // Resolve the original declaration
               vlog_node_t mod = b->vmod;
               for (int i = 0; i < (int)vlog_ports(mod); i++) {
                  vlog_node_t p = vlog_port(mod, i);
                  if (vlog_kind(p) == V_REF && vlog_has_ref(p))
                     p = vlog_ref(p);
                  if (vlog_has_ident(p)
                      && strcmp(istr(vlog_ident(p)), base) == 0) {
                     width = (int)vlog_width(p);
                     break;
                  }
               }
               for (int i = 0; width <= 0 && i < (int)vlog_decls(mod); i++) {
                  vlog_node_t d = vlog_decl(mod, i);
                  if (vlog_has_ident(d)
                      && strcmp(istr(vlog_ident(d)), base) == 0) {
                     width = (int)vlog_width(d);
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

static int snfa_add_state(snfa_t *nfa, vlog_node_t where)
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
                          int64_t hi, int dst, vlog_node_t where)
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
      int cur = snfa_add_state(nfa, where);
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
      map[i] = snfa_add_state(nfa, where);
   int acc_state = snfa_add_state(nfa, where);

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
      int s = snfa_add_state(nfa, v);
      int a = snfa_add_state(nfa, v);
      snfa_add_edge(nfa, s, a, false, guard_table(b, leaf, false));
      nfa_frag_t f = { .start = s };
      frag_add_acc(&f, a, 1);
      return f;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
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
            nfa_frag_t fl = build_nfa_frag(b, nfa, vlog_param(v, 0));
            nfa_frag_t fr = build_nfa_frag(b, nfa, vlog_param(v, 1));
            bool fr_empty = false;
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind == 2)
                  fr_empty = true;
            int rempty_acc = -1;
            if (fr_empty)
               rempty_acc = snfa_add_state(nfa, v);

            bool delay_empty = false;
            if (lo >= 1) {
               for (int i = 0; i < fl.nacc; i++) {
                  int src = fl.acc[i].state;
                  if (fl.acc[i].kind == 2) {
                     // Left matches the empty word ending at start - 1.
                     int64_t dlo = lo - 1;
                     int64_t dhi = hi < 0 ? -1 : hi - 1;
                     if (dhi < 0 || dhi >= dlo)
                        connect_delay(b, nfa, src, dlo, dhi, fr.start, v);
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
                                         rempty_acc, v);
                     }
                  }
                  else {
                     connect_delay(b, nfa, src, lo, hi, fr.start, v);
                     if (fr_empty && rempty_acc >= 0)
                        connect_delay(b, nfa, src, lo, hi, rempty_acc, v);
                  }
               }
            }
            else {
               for (int i = 0; i < fl.nacc; i++)
                  connect_delay(b, nfa, fl.acc[i].state, lo, hi, fr.start, v);
            }
            nfa_frag_t out = { .start = fl.start };
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind != 2)
                  frag_add_acc(&out, fr.acc[i].state, fr.acc[i].kind);
            if (rempty_acc >= 0)
               frag_add_acc(&out, rempty_acc, 1);
            if (delay_empty)
               frag_add_acc(&out, out.start, 2);
            frag_free(&fl);
            frag_free(&fr);
            return out;
         }
         else if (np == 1) {
            nfa_frag_t fr = build_nfa_frag(b, nfa, vlog_param(v, 0));
            bool fr_empty = false;
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind == 2)
                  fr_empty = true;
            int s = snfa_add_state(nfa, v);
            connect_delay(b, nfa, s, lo, hi, fr.start, v);
            int rempty_acc = -1;
            if (fr_empty && lo >= 1) {
               rempty_acc = snfa_add_state(nfa, v);
               // Empty matches of the right operand are discovered at the
               // tick where the right operand is evaluated (s2 = start + k).
               connect_delay(b, nfa, s, lo, hi, rempty_acc, v);
            }
            nfa_frag_t out = { .start = s };
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind != 2)
                  frag_add_acc(&out, fr.acc[i].state, fr.acc[i].kind);
            if (rempty_acc >= 0)
               frag_add_acc(&out, rempty_acc, 1);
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
            int s = snfa_add_state(nfa, v);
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

         nfa_frag_t out = { .start = -1 };
         int acc_state = snfa_add_state(nfa, v);
         nfa_frag_t tmp = { .start = -1 };
         frag_add_acc(&tmp, acc_state, 1);

         if (hi < 0) {
            int states[64];
            int nst = (int)lo + 1;
            if (nst > 64)
               fatal_sva(v, "repetition bound too large");
            for (int i = 0; i < nst; i++)
               states[i] = snfa_add_state(nfa, v);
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
            states[i] = snfa_add_state(nfa, v);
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
      else
         acc_kind[acc[i].state] |= 2;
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
            if (acc_kind[s] & 1)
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

static pa_t *pa_abort(sva_builder_t *b, int cond_leaf, pa_t *p, bool accept)
{
   pa_t *r = pa_clone(p);
   const int nvals = b->nvals;
   for (int s = 0; s < r->nstates; s++) {
      for (int val = 0; val < nvals; val++) {
         if ((val >> cond_leaf) & 1) {
            size_t idx = (size_t)s * nvals + val;
            r->out[idx] = accept ? TEMP_OUT_SUCC_NV : TEMP_OUT_FAIL;
            r->nv[idx] = 1;
            r->nxt[idx] = -1;
         }
      }
   }
   return r;
}

static pa_t *pa_delay(sva_builder_t *b, pa_t *p, int ticks)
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
         r->out[idx] = TEMP_OUT_NEXT;
         r->nv[idx] = 1;
         r->nxt[idx] = i + 1;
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

static pa_t *compile_prop(sva_builder_t *b, vlog_node_t v)
{
   if (vlog_kind(v) != V_SVA_OP) {
      seq_dfa_t *d = compile_seq_dfa(b, v);
      pa_t *p = pa_from_dfa(d, b->nleaves);
      seq_dfa_free(d);
      return p;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_NOT:
      {
         pa_t *a = compile_prop(b, vlog_param(v, 0));
         pa_t *r = pa_not(b, a);
         pa_free(a);
         return r;
      }
   case V_SVA_AND:
      {
         if (is_sva_seq_expr(v)) {
            seq_dfa_t *d = compile_seq_dfa(b, v);
            pa_t *r = pa_from_dfa(d, b->nleaves);
            seq_dfa_free(d);
            return r;
         }
         pa_t *a = compile_prop(b, vlog_param(v, 0));
         pa_t *c = compile_prop(b, vlog_param(v, 1));
         pa_t *r = pa_product(b, a, c, true);
         pa_free(a); pa_free(c);
         return r;
      }
   case V_SVA_OR:
      {
         if (is_sva_seq_expr(v)) {
            seq_dfa_t *d = compile_seq_dfa(b, v);
            pa_t *r = pa_from_dfa(d, b->nleaves);
            seq_dfa_free(d);
            return r;
         }
         pa_t *a = compile_prop(b, vlog_param(v, 0));
         pa_t *c = compile_prop(b, vlog_param(v, 1));
         pa_t *r = pa_product(b, a, c, false);
         pa_free(a); pa_free(c);
         return r;
      }
   case V_SVA_IMPLIES:
      {
         pa_t *a = compile_prop(b, vlog_param(v, 0));
         pa_t *c = compile_prop(b, vlog_param(v, 1));
         pa_t *r = pa_implies(b, a, c);
         pa_free(a); pa_free(c);
         return r;
      }
   case V_SVA_IFF:
      {
         pa_t *a = compile_prop(b, vlog_param(v, 0));
         pa_t *c = compile_prop(b, vlog_param(v, 1));
         pa_t *r = pa_iff(b, a, c);
         pa_free(a); pa_free(c);
         return r;
      }
   case V_SVA_IF:
      {
         int cond_leaf = get_leaf(b, vlog_value(v));
         pa_t *p = compile_prop(b, vlog_param(v, 0));
         pa_t *q = np > 1 ? compile_prop(b, vlog_param(v, 1)) : NULL;
         pa_t *r = pa_select(b, cond_leaf, p, q);
         pa_free(p); pa_free(q);
         return r;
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
         pa_t *p = compile_prop(b, vlog_param(v, 0));
         pa_t *acc = NULL;
         for (int64_t k = lo; k <= hi; k++) {
            pa_t *d = pa_delay(b, p, (int)k);
            if (acc == NULL)
               acc = d;
            else {
               pa_t *n = pa_product(b, acc, d, true);
               pa_free(acc); pa_free(d);
               acc = n;
            }
         }
         pa_free(p);
         return pa_force_nv(acc);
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
         pa_t *p = compile_prop(b, vlog_param(v, 0));
         pa_t *r;
         if (hi < 0) {
            pa_t *au = pa_always_unbounded(b, p);
            if (lo > 0)
               r = pa_delay(b, au, (int)lo);
            else
               r = pa_clone(au);
            pa_free(au);
         }
         else {
            if (lo > hi)
               fatal_sva(v, "reversed SVA always range");
            pa_t *acc = NULL;
            for (int64_t k = lo; k <= hi; k++) {
               pa_t *d = pa_delay(b, p, (int)k);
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
         return pa_force_nv(r);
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
            r->nv[val] = 1;
         }
         return r;
      }
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      {
         int cond_leaf = get_leaf(b, vlog_value(v));
         pa_t *p = compile_prop(b, vlog_param(v, 0));
         bool accept = op == V_SVA_ACCEPT_ON || op == V_SVA_SYNC_ACCEPT_ON;
         pa_t *r = pa_abort(b, cond_leaf, p, accept);
         pa_free(p);
         return r;
      }
   case V_SVA_DISABLE:
      fatal_sva(v, "nested SVA disable iff");
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
      {
         seq_dfa_t *ante = compile_seq_dfa(b, vlog_param(v, 0));
         pa_t *cons = compile_prop(b, vlog_param(v, 1));
         pa_t *r = pa_implication(b, ante, cons, op == V_SVA_IMPL_OVER);
         seq_dfa_free(ante);
         pa_free(cons);
         return r;
      }
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      {
         seq_dfa_t *ante = compile_seq_dfa(b, vlog_param(v, 0));
         pa_t *cons = compile_prop(b, vlog_param(v, 1));
         pa_t *r = pa_followed_by(b, ante, cons,
                                  op == V_SVA_FOLLOW_OVER);
         seq_dfa_free(ante);
         pa_free(cons);
         return r;
      }
   case V_SVA_STRONG:
      fatal_sva(v, "strong SVA sequence (liveness)");
   case V_SVA_WEAK:
      {
         seq_dfa_t *d = compile_seq_dfa(b, vlog_param(v, 0));
         pa_t *r = pa_from_dfa(d, b->nleaves);
         seq_dfa_free(d);
         return r;
      }
   case V_SVA_CLOCKED:
      fatal_sva(v, "multi-clock SVA property");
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
      return p;
   }

   fatal_sva(v, "unsupported SVA property operator");
}

// ---------------------------------------------------------------------------
// Assertion extraction and emission

typedef struct {
   vlog_node_t *items;
   int          n, cap;
} assert_list_t;

// ---------------------------------------------------------------------------
// Immediate and deferred assertions

typedef struct {
   vlog_node_t node;
   vlog_node_t expr;
   vlog_node_t clk_expr;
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
                         bool has_clk, bool rising, vlog_kind_t kind)
{
   if (list->n == list->cap) {
      int cap = list->cap ? list->cap * 2 : 8;
      list->items = xrealloc_array(list->items, cap, sizeof(sva_imm_t));
      list->cap = cap;
   }
   list->items[list->n++] = (sva_imm_t){
      .node = node, .expr = expr, .clk_expr = clk_expr,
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
                               bool *rising)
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
   return true;
}

typedef struct {
   const char *name;
   vlog_node_t expr;
   vlog_node_t clk_expr;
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
   bool saved_has = w->has_clk;
   bool saved_rising = w->rising;
   vlog_node_t clk = NULL;
   bool rising = true;
   if (parse_timing_event(timing, &clk, &rising)) {
      w->clk_expr = clk;
      w->has_clk = true;
      w->rising = rising;
   }
   for (int i = 0; i < vlog_stmts(timing); i++)
      imm_walk_stmt(w, vlog_stmt(timing, i));
   w->clk_expr = saved_clk;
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
   case V_WHILE:
   case V_REPEAT:
   case V_FOREVER:
      {
         bool saved_cond = w->conditional;
         w->conditional = true;
         for (int i = 0; i < vlog_conds(v); i++) {
            vlog_node_t c = vlog_cond(v, i);
            for (int j = 0; j < vlog_stmts(c); j++)
               imm_walk_stmt(w, vlog_stmt(c, j));
         }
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
         imm_list_add(w->out, v, val, w->clk_expr, w->has_clk, w->rising,
                      vlog_kind(v));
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
      imm_list_add(out, NULL, e->expr, e->clk_expr, e->has_clk, e->rising,
                   e->kind);
      // Use the helper's assertion node for the location/label if available:
      // locate it once more below is unnecessary; location is not critical.
   }
   free(w.entries);
}

static void collect_asserts_cb(vlog_node_t v, void *ctx)
{
   assert_list_t *list = ctx;
   if (vlog_kind(v) != V_ASSERT && vlog_kind(v) != V_ASSUME
       && vlog_kind(v) != V_COVER)
      return;
   if (!vlog_has_value(v) || vlog_kind(vlog_value(v)) != V_PROP_SPEC)
      return;

   if (list->n == list->cap) {
      int cap = list->cap ? list->cap * 2 : 8;
      list->items = xrealloc_array(list->items, cap, sizeof(vlog_node_t));
      list->cap = cap;
   }
   list->items[list->n++] = v;
}

static bool parse_clock_event(vlog_node_t spec, vlog_node_t *clk_expr,
                              bool *rising)
{
   if (!vlog_has_target(spec))
      return false;
   vlog_node_t evc = vlog_target(spec);
   if (vlog_kind(evc) != V_EVENT_CONTROL || vlog_params(evc) != 1)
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
   return true;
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

bool formal_sva_present(vlog_node_t mod)
{
   assert_list_t list = {};
   vlog_visit(mod, collect_asserts_cb, &list);
   sva_imm_list_t imm = {};
   collect_imm_dirs(mod, &imm);
   bool present = list.n > 0 || imm.n > 0;
   free(list.items);
   free(imm.items);
   return present;
}

int formal_sva_emit(rtlil_mod_t *m, synth_ctx_t *ctx, vlog_node_t mod)
{
   assert_list_t list = {};
   vlog_visit(mod, collect_asserts_cb, &list);
   sva_imm_list_t imm = {};
   collect_imm_dirs(mod, &imm);
   if (list.n == 0 && imm.n == 0) {
      free(list.items);
      free(imm.items);
      return 0;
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

         vlog_node_t clk_expr = NULL;
         bool rising = true;
         if (!parse_clock_event(spec, &clk_expr, &rising))
            fatal_sva(v, "unsupported or missing SVA clocking event");

         b.clock_expr = clk_expr;
         b.clk_ready = false;
         b.clk_rising = rising;
         b.clk_sig = (rtlil_sig_t){ 0, NULL };

         b.nleaves = 0;
         b.leaves = NULL;
         b.npast = 0;
         b.past = NULL;
         b.cap_past = 0;

         vlog_node_t body = vlog_value(spec);
         vlog_node_t disable = vlog_has_left(spec)
            ? strip_disable_helper(vlog_left(spec)) : NULL;
         collect_leaves(&b, body);
         b.nvals = 1 << b.nleaves;

         pa_t *pa = compile_prop(&b, body);

         temp_directive_t dir;
         if (vlog_kind(v) == V_ASSUME)
            dir = vlog_subkind(v) == V_ASSERT_RESTRICT
               ? TEMP_RESTRICT : TEMP_ASSUME;
         else if (vlog_kind(v) == V_COVER)
            dir = TEMP_COVER;
         else
            dir = TEMP_ASSERT;

         const char *label = vlog_has_ident(v) ? istr(vlog_ident(v)) : NULL;
         temp_nfa_t *nfa = temp_nfa_new(dir, label, vlog_loc(v));
         nfa->nleaves = b.nleaves;
         nfa->nvals = b.nvals;
         nfa->leaves = xcalloc_array(b.nleaves > 0 ? b.nleaves : 1,
                                     sizeof(temp_leaf_t));
         for (int l = 0; l < b.nleaves; l++) {
            nfa->leaves[l].expr.kind = TEMP_EXPR_VLOG;
            nfa->leaves[l].expr.u.vlog = b.leaves[l];
         }
         nfa->clock.kind = TEMP_EXPR_VLOG;
         nfa->clock.u.vlog = clk_expr;
         nfa->clock_rising = rising;
         if (disable != NULL) {
            nfa->has_disable = true;
            nfa->disable.kind = TEMP_EXPR_VLOG;
            nfa->disable.u.vlog = disable;
         }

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

         if (temp_nfa_emit_rtlil(nfa, m, ctx, emitted))
            emitted++;

         temp_nfa_free(nfa);
         pa_free(pa);
         free(b.leaves);
         free(b.past);
      }

      free(b.sampled_decl);
      free(b.sampled_expr);
      synth_ctx_set_vlog_callback(ctx, NULL, NULL);
   }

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
         temp_nfa_t *nfa = temp_nfa_new(dir, label, loc);
         nfa->nleaves = 1;
         nfa->nvals = 2;
         nfa->leaves = xcalloc_array(1, sizeof(temp_leaf_t));
         nfa->leaves[0].expr.kind = TEMP_EXPR_VLOG;
         nfa->leaves[0].expr.u.vlog = im->expr;
         nfa->clock.kind = TEMP_EXPR_VLOG;
         nfa->clock.u.vlog = im->clk_expr;
         nfa->clock_rising = im->rising;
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
      }
      else {
         rtlil_sig_t cond = synth_vlog_expr(m, im->expr, ctx);
         if (cond.width != 1)
            cond = rtlil_sig_bool(m, cond);
         rtlil_sig_t one = rtlil_sig_one(m, 1);
         char cname[64], oname[64];
         if (dir == TEMP_ASSERT || dir == TEMP_ASSUME || dir == TEMP_RESTRICT) {
            snprintf(cname, sizeof(cname), "sva_%d_%s", emitted,
                     dir == TEMP_ASSERT ? "assert" : "assume");
            if (dir == TEMP_ASSERT)
               rtlil_assert(m, cname, cond, one);
            else
               rtlil_assume(m, cname, cond, one);
            snprintf(oname, sizeof(oname), "formal_fail_%d", emitted);
            rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1,
                                              RTLIL_PORT_OUTPUT);
            rtlil_sig_t fail = rtlil_not(m, cond);
            rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
            rtlil_cell_param_int(bc, "WIDTH", 1);
            rtlil_cell_connect(bc, "A", fail);
            rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
         }
         else {
            snprintf(cname, sizeof(cname), "sva_%d_cover", emitted);
            rtlil_cover(m, cname, cond, one);
            snprintf(oname, sizeof(oname), "formal_cover_%d", emitted);
            rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1,
                                              RTLIL_PORT_OUTPUT);
            rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
            rtlil_cell_param_int(bc, "WIDTH", 1);
            rtlil_cell_connect(bc, "A", cond);
            rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
         }
         emitted++;
      }
   }

   free(list.items);
   free(imm.items);
   synth_ctx_set_vlog_callback(ctx, NULL, NULL);
   return emitted;
}
