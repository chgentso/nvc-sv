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

#include "formal/sva-automaton.h"

#include "diag.h"
#include "util.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static void auto_fail_at(sva_auto_ctx_t *b, vlog_node_t v, const char *msg)
{
   if (b->fatal_on_error) {
      if (v != NULL)
         fatal_at(vlog_loc(v), "sorry, %s is not synthesizable for formal yet",
                  msg);
      else
         fatal("sorry, %s is not synthesizable for formal yet", msg);
   }
   b->failed = true;
}

static void auto_fail_limit(sva_auto_ctx_t *b, vlog_node_t where,
                            const char *msg)
{
   if (b->fatal_on_error) {
      if (where != NULL)
         fatal_at(vlog_loc(where), "%s", msg);
      else
         fatal("%s", msg);
   }
   b->failed = true;
}

void sva_auto_init(sva_auto_ctx_t *b, bool fatal_on_error)
{
   memset(b, 0, sizeof(*b));
   for (int c = 0; c < SVA_AUTO_MAX_CLOCKS; c++)
      b->edge_leaf[c] = -1;
   b->fatal_on_error = fatal_on_error;
}

void sva_auto_fini(sva_auto_ctx_t *b)
{
   free(b->leaves);
   free(b->leaf_edge_clk);
   free(b->node_clks);
   b->leaves = NULL;
   b->leaf_edge_clk = NULL;
   b->node_clks = NULL;
   b->nleaves = 0;
   b->nnode_clks = 0;
}

// ---------------------------------------------------------------------------
// Leaves and clock domains

int sva_auto_get_leaf(sva_auto_ctx_t *b, vlog_node_t v)
{
   if (b->failed)
      return 0;
   for (int i = 0; i < b->nleaves; i++) {
      if (b->leaves[i] == v)
         return i;
   }
   if (b->nleaves >= SVA_AUTO_MAX_LEAVES) {
      auto_fail_at(b, v, "too many distinct Boolean leaves in one SVA property");
      return 0;
   }
   b->leaves = xrealloc_array(b->leaves, b->nleaves + 1, sizeof(vlog_node_t));
   b->leaf_edge_clk = xrealloc_array(b->leaf_edge_clk, b->nleaves + 1,
                                     sizeof(int));
   b->leaves[b->nleaves] = v;
   b->leaf_edge_clk[b->nleaves] = -1;
   return b->nleaves++;
}

int sva_auto_get_edge_leaf(sva_auto_ctx_t *b, int clk)
{
   if (b->failed)
      return 0;
   if (b->edge_leaf[clk] >= 0)
      return b->edge_leaf[clk];
   if (b->nleaves >= SVA_AUTO_MAX_LEAVES) {
      auto_fail_limit(b, b->node_clks != NULL ? b->node_clks[0].node : NULL,
                      "sorry, too many Boolean leaves and clock edges in one "
                      "SVA property for formal synthesis");
      return 0;
   }
   int id = b->nleaves++;
   b->leaves = xrealloc_array(b->leaves, b->nleaves, sizeof(vlog_node_t));
   b->leaf_edge_clk = xrealloc_array(b->leaf_edge_clk, b->nleaves, sizeof(int));
   b->leaves[id] = NULL;
   b->leaf_edge_clk[id] = clk;
   b->edge_leaf[clk] = id;
   return id;
}

static bool val_edge(const sva_auto_ctx_t *b, int val, int clk)
{
   if (!b->multiclock)
      return true;
   return ((val >> b->edge_leaf[clk]) & 1) != 0;
}

int sva_auto_node_clk(const sva_auto_ctx_t *b, vlog_node_t v)
{
   for (int i = 0; i < b->nnode_clks; i++)
      if (b->node_clks[i].node == v)
         return b->node_clks[i].clk;
   if (vlog_kind(v) == V_SVA_OP && vlog_subkind(v) == V_SVA_CLOCKED
       && vlog_params(v) > 0)
      return sva_auto_node_clk(b, vlog_param(v, 0));
   return b->root_clk;
}

void sva_auto_map_clocks(sva_auto_ctx_t *b, vlog_node_t v, int clk)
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
         sva_auto_map_clocks(b, vlog_param(v, 0), clk);
      return;
   }
   b->node_clks = xrealloc_array(b->node_clks, b->nnode_clks + 1,
                                 sizeof(*b->node_clks));
   b->node_clks[b->nnode_clks].node = v;
   b->node_clks[b->nnode_clks].clk = clk;
   b->nnode_clks++;
   if (vlog_has_value(v) && vlog_kind(v) == V_SVA_OP)
      sva_auto_map_clocks(b, vlog_value(v), clk);
   for (int i = 0; i < vlog_params(v); i++)
      sva_auto_map_clocks(b, vlog_param(v, i), clk);
}

void sva_auto_collect_leaves(sva_auto_ctx_t *b, vlog_node_t v)
{
   if (v == NULL || b->failed)
      return;

   if (vlog_kind(v) != V_SVA_OP) {
      (void)sva_auto_get_leaf(b, v);
      return;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_DELAY:
      for (int i = 0; i < np; i++)
         sva_auto_collect_leaves(b, vlog_param(v, i));
      break;
   case V_SVA_REPEAT:
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      if (np > 0)
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_IF:
      sva_auto_get_leaf(b, vlog_value(v));
      if (np > 0)
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      if (np > 1)
         sva_auto_collect_leaves(b, vlog_param(v, 1));
      break;
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
   case V_SVA_DISABLE:
      sva_auto_get_leaf(b, vlog_value(v));
      if (np > 0)
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_CLOCKED:
      if (np > 0)
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_MATCH:
      if (np > 0)
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      break;
   case V_SVA_THROUGHOUT:
      sva_auto_get_leaf(b, vlog_param(v, 0));
      sva_auto_collect_leaves(b, vlog_param(v, 1));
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
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      if (np > 1)
         sva_auto_collect_leaves(b, vlog_param(v, 1));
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
         sva_auto_collect_leaves(b, vlog_param(v, 0));
      break;
   default:
      for (int i = 0; i < np; i++)
         sva_auto_collect_leaves(b, vlog_param(v, i));
      break;
   }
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

static uint8_t *guard_table(const sva_auto_ctx_t *b, int leaf, bool neg)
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

static int snfa_add_state(sva_auto_ctx_t *b, snfa_t *nfa, vlog_node_t where,
                          int domain)
{
   if (b->failed)
      return 0;
   if (nfa->nstates >= SVA_AUTO_MAX_NFA_STATES) {
      auto_fail_limit(b, where, "sorry, SVA sequence automaton is too large "
                      "for formal synthesis");
      return 0;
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

static int64_t sva_bound(sva_auto_ctx_t *b, vlog_node_t v, vlog_node_t where)
{
   if (vlog_kind(v) == V_DOLLAR)
      return -1;
   int64_t value;
   if (!vlog_get_const(v, &value) || value < 0) {
      auto_fail_at(b, where, "non-constant or negative SVA bound");
      return 0;
   }
   return value;
}

static void get_delay_bounds(sva_auto_ctx_t *b, vlog_node_t v, int64_t *lo,
                             int64_t *hi)
{
   if (vlog_has_left(v)) {
      *lo = sva_bound(b, vlog_left(v), v);
      *hi = sva_bound(b, vlog_right(v), v);
   }
   else
      *lo = *hi = 0;
   if (!b->failed && *lo > *hi && *hi >= 0)
      auto_fail_at(b, v, "reversed SVA delay range");
}

static void connect_delay(sva_auto_ctx_t *b, snfa_t *nfa, int src, int64_t lo,
                          int64_t hi, int dst, vlog_node_t where, int clk)
{
   if (b->failed)
      return;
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
   for (int64_t k = start; !b->failed && (hi < 0 || k <= hi); k++) {
      int cur = snfa_add_state(b, nfa, where, clk);
      if (b->failed)
         return;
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

static nfa_frag_t build_nfa_frag(sva_auto_ctx_t *b, snfa_t *nfa, vlog_node_t v);
static sva_auto_seq_t *nfa_to_dfa(sva_auto_ctx_t *b, snfa_t *nfa, int start,
                                  nfa_acc_t *acc, int nacc);

static nfa_frag_t add_dfa_as_nfa(sva_auto_ctx_t *b, snfa_t *nfa,
                                 sva_auto_seq_t *dfa, vlog_node_t where)
{
   nfa_frag_t empty = { .start = -1 };
   if (b->failed || dfa == NULL)
      return empty;

   int base = nfa->nstates;
   if (base + dfa->nstates + 1 > SVA_AUTO_MAX_NFA_STATES) {
      auto_fail_limit(b, where, "sorry, SVA sequence automaton is too large "
                      "for formal synthesis");
      return empty;
   }
   int map[SVA_AUTO_MAX_NFA_STATES];
   for (int i = 0; i < dfa->nstates; i++)
      map[i] = snfa_add_state(b, nfa, where, -1);
   int acc_state = snfa_add_state(b, nfa, where, -1);
   if (b->failed)
      return empty;

   for (int s = 0; s < dfa->nstates; s++) {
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

static nfa_frag_t build_nfa_frag(sva_auto_ctx_t *b, snfa_t *nfa, vlog_node_t v)
{
   nfa_frag_t empty = { .start = -1 };
   if (b->failed)
      return empty;

   if (vlog_kind(v) != V_SVA_OP) {
      int leaf = sva_auto_get_leaf(b, v);
      int clk = sva_auto_node_clk(b, v);
      int s = snfa_add_state(b, nfa, v, clk);
      int a = snfa_add_state(b, nfa, v, clk);
      if (b->failed)
         return empty;
      snfa_add_edge(nfa, s, a, false, guard_table(b, leaf, false));
      nfa_frag_t f = { .start = s };
      frag_add_acc(&f, a, 1);
      return f;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   if (op == V_SVA_CLOCKED)
      return build_nfa_frag(b, nfa, vlog_param(v, 0));
   if (is_seq_combinator(op)) {
      sva_auto_seq_t *dfa = sva_auto_compile_seq(b, v);
      if (dfa == NULL || b->failed) {
         sva_auto_seq_free(dfa);
         return empty;
      }
      nfa_frag_t f = add_dfa_as_nfa(b, nfa, dfa, v);
      sva_auto_seq_free(dfa);
      return f;
   }

   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         get_delay_bounds(b, v, &lo, &hi);
         if (b->failed)
            return empty;
         if (np == 2) {
            int rclk = sva_auto_node_clk(b, vlog_param(v, 1));
            nfa_frag_t fl = build_nfa_frag(b, nfa, vlog_param(v, 0));
            nfa_frag_t fr = build_nfa_frag(b, nfa, vlog_param(v, 1));
            if (b->failed) {
               frag_free(&fl);
               frag_free(&fr);
               return empty;
            }
            bool fr_empty = false;
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind == 2)
                  fr_empty = true;
            int rempty_acc = -1;
            if (fr_empty)
               rempty_acc = snfa_add_state(b, nfa, v, rclk);
            if (b->failed) {
               frag_free(&fl);
               frag_free(&fr);
               return empty;
            }

            bool delay_empty = false;
            if (lo >= 1) {
               for (int i = 0; i < fl.nacc && !b->failed; i++) {
                  int src = fl.acc[i].state;
                  if (fl.acc[i].kind == 2) {
                     int64_t dlo = lo - 1;
                     int64_t dhi = hi < 0 ? -1 : hi - 1;
                     if (dhi < 0 || dhi >= dlo)
                        connect_delay(b, nfa, src, dlo, dhi, fr.start, v, rclk);
                     if (fr_empty && rempty_acc >= 0) {
                        if (lo == 1)
                           delay_empty = true;
                        // empty ##k empty (k >= 2) matches 1[*k-1], ending at
                        // tick start + k - 2 (IEEE 1800-2017 16.9.2.1).
                        int64_t k2lo = lo < 2 ? 2 : lo;
                        if (hi < 0 || hi >= k2lo) {
                           int64_t d2lo = k2lo - 2;
                           int64_t d2hi = hi < 0 ? -1 : hi - 2;
                           connect_delay(b, nfa, src, d2lo, d2hi,
                                         rempty_acc, v, rclk);
                        }
                     }
                  }
                  else {
                     connect_delay(b, nfa, src, lo, hi, fr.start, v, rclk);
                     if (fr_empty && rempty_acc >= 0) {
                        // w1 ##k empty (k >= 1) ends at tick e1 + k - 1
                        // (e.g. w1 ##1 empty == w1, ending at e1).
                        int64_t dlo = lo - 1;
                        int64_t dhi = hi < 0 ? -1 : hi - 1;
                        connect_delay(b, nfa, src, dlo, dhi,
                                      rempty_acc, v, rclk);
                     }
                  }
               }
            }
            else {
               for (int i = 0; i < fl.nacc && !b->failed; i++) {
                  int src = fl.acc[i].state;
                  if (fl.acc[i].kind == 2) {
                     if (hi != 0) {
                        int64_t dhi = hi < 0 ? -1 : hi - 1;
                        connect_delay(b, nfa, src, 0, dhi, fr.start, v, rclk);
                     }
                     if (fr_empty && rempty_acc >= 0) {
                        if (hi != 0 || b->fatal_on_error)
                           delay_empty = true;
                        if (hi < 0 || hi >= 2) {
                           int64_t d2hi = hi < 0 ? -1 : hi - 2;
                           connect_delay(b, nfa, src, 0, d2hi, rempty_acc, v,
                                         rclk);
                        }
                     }
                  }
                  else {
                     connect_delay(b, nfa, src, lo, hi, fr.start, v, rclk);
                     if (fr_empty && rempty_acc >= 0 && hi != 0) {
                        int64_t dhi = hi < 0 ? -1 : hi - 1;
                        connect_delay(b, nfa, src, 0, dhi, rempty_acc, v, rclk);
                     }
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
            if (b->failed) {
               frag_free(&out);
               return empty;
            }
            return out;
         }
         else if (np == 1) {
            int rclk = sva_auto_node_clk(b, vlog_param(v, 0));
            nfa_frag_t fr = build_nfa_frag(b, nfa, vlog_param(v, 0));
            if (b->failed) {
               frag_free(&fr);
               return empty;
            }
            bool fr_empty = false;
            for (int i = 0; i < fr.nacc; i++)
               if (fr.acc[i].kind == 2)
                  fr_empty = true;
            int s = snfa_add_state(b, nfa, v, rclk);
            connect_delay(b, nfa, s, lo, hi, fr.start, v, rclk);
            int rempty_acc = -1;
            if (fr_empty && !b->failed) {
               rempty_acc = snfa_add_state(b, nfa, v, rclk);
               // ##k empty (k >= 1) matches 1[*k], ending at tick start + k - 1.
               int64_t klo = lo < 1 ? 1 : lo;
               if (hi < 0 || hi >= klo) {
                  int64_t dlo = klo - 1;
                  int64_t dhi = hi < 0 ? -1 : hi - 1;
                  connect_delay(b, nfa, s, dlo, dhi, rempty_acc, v, rclk);
               }
            }
            if (b->failed) {
               frag_free(&fr);
               return empty;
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
         else {
            auto_fail_at(b, v, "malformed SVA delay");
            return empty;
         }
      }
   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         get_delay_bounds(b, v, &lo, &hi);
         if (b->failed)
            return empty;
         if (hi == 0) {
            int s = snfa_add_state(b, nfa, v, sva_auto_node_clk(b, v));
            if (b->failed)
               return empty;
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
               if (b->failed) {
                  frag_free(&copy);
                  frag_free(&out);
                  return empty;
               }
               if (!b->fatal_on_error) {
                  for (int i = 0; i < copy.nacc; i++) {
                     if (copy.acc[i].kind == 2) {
                        frag_free(&copy);
                        frag_free(&out);
                        b->failed = true;
                        return empty;
                     }
                  }
               }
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
               for (int i = 0; i < copy.nacc && i < 128; i++)
                  prev_accepts[i] = copy.acc[i].state;
               frag_free(&copy);
            }
            out.start = start_state;
            if (lo == 0)
               frag_add_acc(&out, out.start, 2);
            return out;
         }

         for (int64_t k = 1; k <= hi; k++) {
            nfa_frag_t copy = build_nfa_frag(b, nfa, vlog_param(v, 0));
            if (b->failed) {
               frag_free(&copy);
               frag_free(&out);
               return empty;
            }
            if (!b->fatal_on_error) {
               for (int i = 0; i < copy.nacc; i++) {
                  if (copy.acc[i].kind == 2) {
                     frag_free(&copy);
                     frag_free(&out);
                     b->failed = true;
                     return empty;
                  }
               }
            }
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
            for (int i = 0; i < copy.nacc && i < 128; i++)
               prev_accepts[i] = copy.acc[i].state;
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
         if (vlog_kind(operand) == V_SVA_OP) {
            auto_fail_at(b, v, "non-Boolean goto/non-consecutive repetition");
            return empty;
         }
         int leaf = sva_auto_get_leaf(b, operand);
         int64_t lo, hi;
         get_delay_bounds(b, v, &lo, &hi);
         if (b->failed)
            return empty;
         bool noncons = op == V_SVA_NONCONS;

         if (lo < 1) {
            auto_fail_at(b, v,
                         "goto/non-consecutive repetition with lower bound 0");
            return empty;
         }

         int gclk = sva_auto_node_clk(b, v);
         nfa_frag_t out = { .start = -1 };
         int acc_state = snfa_add_state(b, nfa, v, gclk);
         if (b->failed)
            return empty;

         if (hi < 0) {
            int states[64];
            int nst = (int)lo + 1;
            if (nst > 64) {
               auto_fail_at(b, v, "repetition bound too large");
               return empty;
            }
            for (int i = 0; i < nst; i++)
               states[i] = snfa_add_state(b, nfa, v, gclk);
            if (b->failed)
               return empty;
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
            return out;
         }

         int nstates = (int)hi + 1;
         if (nstates > 64) {
            auto_fail_at(b, v, "repetition bound too large");
            return empty;
         }
         int states[64];
         for (int i = 0; i < nstates; i++)
            states[i] = snfa_add_state(b, nfa, v, gclk);
         if (b->failed)
            return empty;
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
         return out;
      }
   default:
      auto_fail_at(b, v, "unsupported SVA sequence operator");
      return empty;
   }
}

// ---------------------------------------------------------------------------
// Sequence determinization and combinators

static sva_auto_seq_t *seq_dfa_new(int nstates, int nvals)
{
   sva_auto_seq_t *d = xcalloc(sizeof(sva_auto_seq_t));
   d->nstates = nstates;
   d->nvals = nvals;
   d->succ = xcalloc_array((size_t)nstates * nvals, sizeof(uint8_t));
   d->nxt = xmalloc_array((size_t)nstates * nvals, sizeof(int));
   for (int i = 0; i < nstates * nvals; i++)
      d->nxt[i] = -1;
   return d;
}

void sva_auto_seq_free(sva_auto_seq_t *d)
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

static sva_auto_seq_t *nfa_to_dfa(sva_auto_ctx_t *b, snfa_t *nfa, int start,
                                  nfa_acc_t *acc, int nacc)
{
   if (b->failed)
      return NULL;
   const int nvals = b->nvals;
   if (nfa->nstates > 64) {
      auto_fail_limit(b, NULL, "sorry, SVA sequence automaton is too large "
                      "for formal synthesis");
      return NULL;
   }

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
            if (nstates >= SVA_AUTO_MAX_DFA_STATES) {                     \
               auto_fail_limit(b, NULL,                                   \
                               "sorry, SVA sequence DFA exceeded state "  \
                               "limit (1024) for formal synthesis");      \
               __id = -1;                                                 \
            }                                                             \
            else {                                                        \
               if (nstates == cap) {                                      \
                  cap = cap ? cap * 2 : 16;                               \
                  keys = xrealloc_array(keys, cap, sizeof(dfa_key_t));    \
               }                                                          \
               __id = nstates++;                                          \
               keys[__id].subset = (SUB);                                 \
               keys[__id].adv = (ADV);                                    \
            }                                                             \
         }                                                                \
         __id;                                                            \
      })

   int start_id = ADD_DFA_STATE(1ULL << start, false);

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
      for (int si = 0; si < nstates && !b->failed; si++) {
         if (si >= cap_states) {
            int old = cap_states;
            while (cap_states <= si)
               cap_states *= 2;
            succ = xrealloc_array(succ, (size_t)cap_states * nvals,
                                  sizeof(uint8_t));
            memset(succ + (size_t)old * nvals, 0,
                   (size_t)(cap_states - old) * nvals);
            nxt = xrealloc_array(nxt, (size_t)cap_states * nvals, sizeof(int));
            for (int i = old * nvals; i < cap_states * nvals; i++)
               nxt[i] = -1;
         }
         uint64_t subset = keys[si].subset;
         for (int val = 0; val < nvals && !b->failed; val++) {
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
               if (nid < 0)
                  break;
               nxt[(size_t)si * nvals + val] = nid;
            }
         }
      }
   }
   else {
      for (int si = 0; si < nstates && !b->failed; si++) {
         if (si >= cap_states) {
            int old = cap_states;
            while (cap_states <= si)
               cap_states *= 2;
            succ = xrealloc_array(succ, (size_t)cap_states * nvals,
                                  sizeof(uint8_t));
            memset(succ + (size_t)old * nvals, 0,
                   (size_t)(cap_states - old) * nvals);
            nxt = xrealloc_array(nxt, (size_t)cap_states * nvals, sizeof(int));
            for (int i = old * nvals; i < cap_states * nvals; i++)
               nxt[i] = -1;
         }

         uint64_t subset = keys[si].subset;

         for (int val = 0; val < nvals && !b->failed; val++) {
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
               if (nid < 0)
                  break;
               nxt[(size_t)si * nvals + val] = nid;
            }
         }
      }
   }

   #undef ADD_DFA_STATE

   sva_auto_seq_t *dfa = NULL;
   if (!b->failed) {
      dfa = seq_dfa_new(nstates, nvals);
      dfa->start = start_id;
      dfa->empty = dfa_empty;
      for (int s = 0; s < nstates; s++) {
         memcpy(dfa->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
         memcpy(dfa->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));
      }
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

static sva_auto_seq_t *seq_dfa_or(sva_auto_ctx_t *b, sva_auto_seq_t *a,
                                  sva_auto_seq_t *c)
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
         if (nstates >= SVA_AUTO_MAX_DFA_STATES) {                       \
            auto_fail_limit(b, NULL,                                     \
                            "sorry, SVA sequence DFA exceeded state "    \
                            "limit (1024) for formal synthesis");        \
         }                                                               \
         else {                                                          \
            if (nstates == cap) {                                        \
               cap = cap ? cap * 2 : 16;                                 \
               keys = xrealloc_array(keys, cap, sizeof(pair_key_t));     \
            }                                                            \
            __id = nstates++;                                            \
            keys[__id] = (KEY);                                          \
         }                                                               \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_OR_STATES();
      pair_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         bool sa = k.a >= 0 && a->succ[(size_t)k.a * nvals + val];
         bool sc = k.b >= 0 && c->succ[(size_t)k.b * nvals + val];
         int na = k.a >= 0 ? a->nxt[(size_t)k.a * nvals + val] : -1;
         int nc = k.b >= 0 ? c->nxt[(size_t)k.b * nvals + val] : -1;
         succ[(size_t)si * nvals + val] = (sa || sc) ? 1 : 0;
         if (na >= 0 || nc >= 0) {
            pair_key_t nk = { na, nc, 0, 0 };
            ADD_OR_STATE(nk);
            if (!b->failed)
               nxt[(size_t)si * nvals + val] = pair_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_OR_STATES();

   sva_auto_seq_t *d = NULL;
   if (!b->failed) {
      d = seq_dfa_new(nstates, nvals);
      d->start = 0;
      d->empty = a->empty || c->empty;
      for (int s = 0; s < nstates; s++) {
         memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
         memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));
      }
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_OR_STATE
   #undef ENSURE_OR_STATES
   return d;
}

static sva_auto_seq_t *seq_dfa_and(sva_auto_ctx_t *b, sva_auto_seq_t *a,
                                   sva_auto_seq_t *c)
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
         if (nstates >= SVA_AUTO_MAX_DFA_STATES) {                       \
            auto_fail_limit(b, NULL,                                     \
                            "sorry, SVA sequence DFA exceeded state "    \
                            "limit (1024) for formal synthesis");        \
         }                                                               \
         else {                                                          \
            if (nstates == cap) {                                        \
               cap = cap ? cap * 2 : 16;                                 \
               keys = xrealloc_array(keys, cap, sizeof(pair_key_t));     \
            }                                                            \
            __id = nstates++;                                            \
            keys[__id] = (KEY);                                          \
         }                                                               \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_AND_STATES();
      pair_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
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
            if (!b->failed)
               nxt[(size_t)si * nvals + val] = pair_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_AND_STATES();

   sva_auto_seq_t *d = NULL;
   if (!b->failed) {
      d = seq_dfa_new(nstates, nvals);
      d->start = 0;
      d->empty = a->empty && c->empty;
      for (int s = 0; s < nstates; s++) {
         memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
         memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));
      }
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_AND_STATE
   #undef ENSURE_AND_STATES
   return d;
}

static sva_auto_seq_t *seq_dfa_intersect(sva_auto_ctx_t *b, sva_auto_seq_t *a,
                                         sva_auto_seq_t *c)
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
         if (nstates >= SVA_AUTO_MAX_DFA_STATES) {                       \
            auto_fail_limit(b, NULL,                                     \
                            "sorry, SVA sequence DFA exceeded state "    \
                            "limit (1024) for formal synthesis");        \
         }                                                               \
         else {                                                          \
            if (nstates == cap) {                                        \
               cap = cap ? cap * 2 : 16;                                 \
               keys = xrealloc_array(keys, cap, sizeof(pair_key_t));     \
            }                                                            \
            __id = nstates++;                                            \
            keys[__id] = (KEY);                                          \
         }                                                               \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_IN_STATES();
      pair_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         bool sa = a->succ[(size_t)k.a * nvals + val];
         bool sc = c->succ[(size_t)k.b * nvals + val];
         int na = a->nxt[(size_t)k.a * nvals + val];
         int nc = c->nxt[(size_t)k.b * nvals + val];
         succ[(size_t)si * nvals + val] = (sa && sc) ? 1 : 0;
         if (na >= 0 && nc >= 0) {
            pair_key_t nk = { na, nc, 0, 0 };
            ADD_IN_STATE(nk);
            if (!b->failed)
               nxt[(size_t)si * nvals + val] = pair_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_IN_STATES();

   sva_auto_seq_t *d = NULL;
   if (!b->failed) {
      d = seq_dfa_new(nstates, nvals);
      d->start = 0;
      d->empty = a->empty && c->empty;
      for (int s = 0; s < nstates; s++) {
         memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
         memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));
      }
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_IN_STATE
   #undef ENSURE_IN_STATES
   return d;
}

static sva_auto_seq_t *seq_dfa_throughout(sva_auto_ctx_t *b, int guard_leaf,
                                          sva_auto_seq_t *s)
{
   const int nvals = b->nvals;
   sva_auto_seq_t *d = seq_dfa_new(s->nstates, nvals);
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

static sva_auto_seq_t *seq_dfa_first_match(sva_auto_ctx_t *b,
                                           sva_auto_seq_t *s)
{
   const int nvals = b->nvals;
   sva_auto_seq_t *d = seq_dfa_new(s->nstates, nvals);
   d->start = s->start;
   d->empty = s->empty;
   for (int st = 0; st < s->nstates; st++) {
      for (int val = 0; val < nvals; val++) {
         if (s->empty) {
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

static sva_auto_seq_t *seq_dfa_within(sva_auto_ctx_t *b, sva_auto_seq_t *s1,
                                      sva_auto_seq_t *s2)
{
   if (s1->nstates > 64) {
      auto_fail_limit(b, NULL,
                      "sorry, SVA within sequence automaton is too large "
                      "for formal synthesis");
      return NULL;
   }
   const int nvals = b->nvals;
   within_key_t *keys = NULL;
   int nstates = 0, cap = 0;
   uint8_t *succ = NULL;
   int *nxt = NULL;
   int cap_states = 0;

   #define ADD_W_STATE(KEY) do {                                          \
      int __id = within_find(&keys, nstates, (KEY));                     \
      if (__id < 0) {                                                    \
         if (nstates >= SVA_AUTO_MAX_DFA_STATES) {                       \
            auto_fail_limit(b, NULL,                                     \
                            "sorry, SVA sequence DFA exceeded state "    \
                            "limit (1024) for formal synthesis");        \
         }                                                               \
         else {                                                          \
            if (nstates == cap) {                                        \
               cap = cap ? cap * 2 : 16;                                 \
               keys = xrealloc_array(keys, cap, sizeof(within_key_t));   \
            }                                                            \
            __id = nstates++;                                            \
            keys[__id] = (KEY);                                          \
         }                                                               \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_W_STATES();
      within_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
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
            if (!b->failed)
               nxt[(size_t)si * nvals + val] =
                  within_find(&keys, nstates, nk);
         }
      }
   }
   ENSURE_W_STATES();

   sva_auto_seq_t *d = NULL;
   if (!b->failed) {
      d = seq_dfa_new(nstates, nvals);
      d->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(d->succ + (size_t)s * nvals, succ + (size_t)s * nvals, nvals);
         memcpy(d->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));
      }
   }
   free(succ); free(nxt); free(keys);
   #undef ADD_W_STATE
   #undef ENSURE_W_STATES
   return d;
}

sva_auto_seq_t *sva_auto_compile_seq(sva_auto_ctx_t *b, vlog_node_t v)
{
   if (b->failed)
      return NULL;

   if (vlog_kind(v) == V_SVA_OP) {
      vlog_sva_op_t op = vlog_subkind(v);
      if (op == V_SVA_CLOCKED)
         return sva_auto_compile_seq(b, vlog_param(v, 0));
      switch (op) {
      case V_SVA_AND:
         {
            sva_auto_seq_t *a = sva_auto_compile_seq(b, vlog_param(v, 0));
            sva_auto_seq_t *c = sva_auto_compile_seq(b, vlog_param(v, 1));
            sva_auto_seq_t *d = (a && c && !b->failed)
               ? seq_dfa_and(b, a, c) : NULL;
            sva_auto_seq_free(a); sva_auto_seq_free(c);
            return d;
         }
      case V_SVA_OR:
         {
            sva_auto_seq_t *a = sva_auto_compile_seq(b, vlog_param(v, 0));
            sva_auto_seq_t *c = sva_auto_compile_seq(b, vlog_param(v, 1));
            sva_auto_seq_t *d = (a && c && !b->failed)
               ? seq_dfa_or(b, a, c) : NULL;
            sva_auto_seq_free(a); sva_auto_seq_free(c);
            return d;
         }
      case V_SVA_INTERSECT:
         {
            sva_auto_seq_t *a = sva_auto_compile_seq(b, vlog_param(v, 0));
            sva_auto_seq_t *c = sva_auto_compile_seq(b, vlog_param(v, 1));
            sva_auto_seq_t *d = (a && c && !b->failed)
               ? seq_dfa_intersect(b, a, c) : NULL;
            sva_auto_seq_free(a); sva_auto_seq_free(c);
            return d;
         }
      case V_SVA_WITHIN:
         {
            sva_auto_seq_t *a = sva_auto_compile_seq(b, vlog_param(v, 0));
            sva_auto_seq_t *c = sva_auto_compile_seq(b, vlog_param(v, 1));
            sva_auto_seq_t *d = (a && c && !b->failed)
               ? seq_dfa_within(b, a, c) : NULL;
            sva_auto_seq_free(a); sva_auto_seq_free(c);
            return d;
         }
      case V_SVA_THROUGHOUT:
         {
            int leaf = sva_auto_get_leaf(b, vlog_param(v, 0));
            sva_auto_seq_t *s = sva_auto_compile_seq(b, vlog_param(v, 1));
            sva_auto_seq_t *d = (s && !b->failed)
               ? seq_dfa_throughout(b, leaf, s) : NULL;
            sva_auto_seq_free(s);
            return d;
         }
      case V_SVA_FIRST_MATCH:
         {
            sva_auto_seq_t *s = sva_auto_compile_seq(b, vlog_param(v, 0));
            sva_auto_seq_t *d = (s && !b->failed)
               ? seq_dfa_first_match(b, s) : NULL;
            sva_auto_seq_free(s);
            return d;
         }
      default:
         break;
      }
   }

   snfa_t nfa = {};
   nfa_frag_t f = build_nfa_frag(b, &nfa, v);
   sva_auto_seq_t *d = NULL;
   if (!b->failed && f.start >= 0)
      d = nfa_to_dfa(b, &nfa, f.start, f.acc, f.nacc);
   frag_free(&f);
   snfa_free(&nfa);
   return d;
}

// ---------------------------------------------------------------------------
// Property automaton

static sva_auto_pa_t *pa_new(int nstates, int nleaves)
{
   sva_auto_pa_t *p = xcalloc(sizeof(sva_auto_pa_t));
   p->nstates = nstates;
   p->nleaves = nleaves;
   p->nvals = 1 << nleaves;
   p->out = xcalloc_array((size_t)nstates * p->nvals, sizeof(uint8_t));
   p->nv = xcalloc_array((size_t)nstates * p->nvals, sizeof(uint8_t));
   p->nxt = xmalloc_array((size_t)nstates * p->nvals, sizeof(int));
   for (int i = 0; i < nstates * p->nvals; i++)
      p->nxt[i] = -1;
   p->eot = xmalloc_array(nstates, sizeof(uint8_t));
   p->eot_nv = xmalloc_array(nstates, sizeof(uint8_t));
   for (int i = 0; i < nstates; i++) {
      p->eot[i] = SVA_AUTO_OUT_SUCC_NV;
      p->eot_nv[i] = 1;
   }
   return p;
}

void sva_auto_pa_free(sva_auto_pa_t *p)
{
   if (p == NULL)
      return;
   free(p->out);
   free(p->nv);
   free(p->nxt);
   free(p->eot);
   free(p->eot_nv);
   free(p);
}

static sva_auto_pa_t *pa_clone(const sva_auto_pa_t *src)
{
   sva_auto_pa_t *p = pa_new(src->nstates, src->nleaves);
   p->start = src->start;
   memcpy(p->out, src->out, (size_t)src->nstates * src->nvals);
   memcpy(p->nv, src->nv, (size_t)src->nstates * src->nvals);
   memcpy(p->nxt, src->nxt, (size_t)src->nstates * src->nvals * sizeof(int));
   memcpy(p->eot, src->eot, src->nstates);
   memcpy(p->eot_nv, src->eot_nv, src->nstates);
   return p;
}

static sva_auto_pa_t *pa_from_dfa(sva_auto_seq_t *d, int nleaves)
{
   sva_auto_pa_t *p = pa_new(d->nstates, nleaves);
   p->start = d->start;
   for (int s = 0; s < d->nstates; s++) {
      p->eot[s] = SVA_AUTO_OUT_SUCC_NV;
      p->eot_nv[s] = 1;
      for (int val = 0; val < p->nvals; val++) {
         size_t idx = (size_t)s * p->nvals + val;
         if (d->succ[(size_t)s * d->nvals + val])
            p->out[idx] = SVA_AUTO_OUT_SUCC_NV;
         else if (d->nxt[(size_t)s * d->nvals + val] >= 0) {
            p->out[idx] = SVA_AUTO_OUT_NEXT;
            p->nxt[idx] = d->nxt[(size_t)s * d->nvals + val];
         }
         else
            p->out[idx] = SVA_AUTO_OUT_FAIL;
         p->nv[idx] = 1;
      }
   }
   return p;
}

static sva_auto_pa_t *pa_force_nv(sva_auto_pa_t *p)
{
   if (p == NULL)
      return NULL;
   for (int i = 0; i < p->nstates * p->nvals; i++) {
      if (p->out[i] == SVA_AUTO_OUT_SUCC_VAC)
         p->out[i] = SVA_AUTO_OUT_SUCC_NV;
      p->nv[i] = 1;
   }
   for (int s = 0; s < p->nstates; s++) {
      if (p->eot[s] == SVA_AUTO_OUT_SUCC_VAC)
         p->eot[s] = SVA_AUTO_OUT_SUCC_NV;
      p->eot_nv[s] = 1;
   }
   return p;
}

static sva_auto_pa_t *pa_align_start(sva_auto_ctx_t *b, sva_auto_pa_t *p,
                                     int clk)
{
   if (!b->multiclock || p == NULL)
      return p;
   const int nvals = b->nvals;
   const int nstates = 1 + p->nstates;
   if (nstates > SVA_AUTO_MAX_PA_STATES) {
      pa_free_and_fail:
      sva_auto_pa_free(p);
      auto_fail_limit(b, NULL,
                      "sorry, SVA property automaton exceeded state limit "
                      "(1024) for formal synthesis");
      return NULL;
   }
   sva_auto_pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   r->eot[0] = p->eot[p->start];
   r->eot_nv[0] = p->eot_nv[p->start];
   for (int val = 0; val < nvals; val++) {
      if (!val_edge(b, val, clk)) {
         r->out[val] = SVA_AUTO_OUT_NEXT;
         r->nv[val] = 1;
         r->nxt[val] = 0;
      }
      else {
         size_t src = (size_t)p->start * nvals + val;
         r->out[val] = p->out[src];
         r->nv[val] = p->nv[src];
         if (p->out[src] == SVA_AUTO_OUT_NEXT)
            r->nxt[val] = p->nxt[src] + 1;
      }
   }
   for (int s = 0; s < p->nstates; s++) {
      r->eot[s + 1] = p->eot[s];
      r->eot_nv[s + 1] = p->eot_nv[s];
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)s * nvals + val;
         size_t dst = (size_t)(s + 1) * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == SVA_AUTO_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + 1;
      }
   }
   sva_auto_pa_free(p);
   return r;
   (void)&&pa_free_and_fail;
}

static sva_auto_pa_t *pa_not(const sva_auto_pa_t *a)
{
   sva_auto_pa_t *p = pa_clone(a);
   for (int i = 0; i < p->nstates * p->nvals; i++) {
      switch (p->out[i]) {
      case SVA_AUTO_OUT_SUCC_NV:
      case SVA_AUTO_OUT_SUCC_VAC:
         p->out[i] = SVA_AUTO_OUT_FAIL;
         break;
      case SVA_AUTO_OUT_FAIL:
         p->out[i] = SVA_AUTO_OUT_SUCC_NV;
         break;
      default:
         break;
      }
      p->nv[i] = 1;
   }
   for (int s = 0; s < p->nstates; s++) {
      if (p->eot[s] == SVA_AUTO_OUT_SUCC_NV
          || p->eot[s] == SVA_AUTO_OUT_SUCC_VAC)
         p->eot[s] = SVA_AUTO_OUT_FAIL;
      else if (p->eot[s] == SVA_AUTO_OUT_FAIL)
         p->eot[s] = SVA_AUTO_OUT_SUCC_NV;
      p->eot_nv[s] = 1;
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

static void pa_eval_component(const sva_auto_pa_t *p, int state, int nvals,
                              int val, bool *is_true, bool *is_false,
                              bool *is_pend, bool *nv, int *next_code)
{
   *is_true = *is_false = *is_pend = false;
   *nv = false;
   *next_code = -3;
   if (state >= 0) {
      size_t idx = (size_t)state * nvals + val;
      uint8_t o = p->out[idx];
      uint8_t n = p->nv[idx];
      if (o == SVA_AUTO_OUT_SUCC_NV) {
         *is_true = true; *nv = true; *next_code = -1;
      }
      else if (o == SVA_AUTO_OUT_SUCC_VAC) {
         *is_true = true; *nv = false; *next_code = -2;
      }
      else if (o == SVA_AUTO_OUT_FAIL) {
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

static void pa_eval_eot_component(const sva_auto_pa_t *p, int state,
                                  bool *is_true, bool *is_false, bool *nv)
{
   *is_true = *is_false = false;
   *nv = false;
   if (state >= 0) {
      uint8_t o = p->eot[state];
      if (o == SVA_AUTO_OUT_SUCC_NV) {
         *is_true = true; *nv = true;
      }
      else if (o == SVA_AUTO_OUT_SUCC_VAC) {
         *is_true = true; *nv = false;
      }
      else {
         *is_false = true; *nv = p->eot_nv[state] != 0;
      }
   }
   else if (state == -1) {
      *is_true = true; *nv = true;
   }
   else if (state == -2) {
      *is_true = true; *nv = false;
   }
   else {
      *is_false = true; *nv = (state == -4);
   }
}

static sva_auto_pa_t *pa_product(sva_auto_ctx_t *b, sva_auto_pa_t *a,
                                 sva_auto_pa_t *c, bool is_and)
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
         if (nstates >= SVA_AUTO_MAX_PA_STATES) {                        \
            auto_fail_limit(b, NULL,                                     \
                            "sorry, SVA property automaton exceeded "    \
                            "state limit (1024) for formal synthesis");  \
         }                                                               \
         else {                                                          \
            if (nstates == cap) {                                        \
               cap = cap ? cap * 2 : 16;                                 \
               keys = xrealloc_array(keys, cap, sizeof(pakey_t));        \
            }                                                            \
            __id = nstates++;                                            \
            keys[__id] = (KEY);                                          \
         }                                                               \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_PA_STATES();
      pakey_t k = keys[si];

      for (int val = 0; val < nvals && !b->failed; val++) {
         bool at, af, ap, b_t, bf, bp;
         bool anv, bnv;
         int anext, bnext;
         pa_eval_component(a, k.a, nvals, val, &at, &af, &ap, &anv, &anext);
         pa_eval_component(c, k.c, nvals, val, &b_t, &bf, &bp, &bnv, &bnext);
         bool rnv = anv || bnv;
         size_t idx = (size_t)si * nvals + val;
         nvout[idx] = rnv ? 1 : 0;
         if (is_and) {
            if (af || bf) {
               out[idx] = SVA_AUTO_OUT_FAIL;
               nxt[idx] = -1;
            }
            else if (at && b_t) {
               out[idx] = rnv ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
               nxt[idx] = -1;
            }
            else {
               pakey_t nk = { anext, 0, bnext, 0 };
               ADD_PA_STATE(nk);
               out[idx] = SVA_AUTO_OUT_NEXT;
               nxt[idx] = -1;
            }
         }
         else {
            if (at || b_t) {
               out[idx] = rnv ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
               nxt[idx] = -1;
            }
            else if (af && bf) {
               out[idx] = SVA_AUTO_OUT_FAIL;
               nxt[idx] = -1;
            }
            else {
               pakey_t nk = { anext, 0, bnext, 0 };
               ADD_PA_STATE(nk);
               out[idx] = SVA_AUTO_OUT_NEXT;
               nxt[idx] = -1;
            }
         }
      }
   }
   ENSURE_PA_STATES();

   sva_auto_pa_t *p = NULL;
   if (!b->failed) {
      for (int si = 0; si < nstates; si++) {
         pakey_t k = keys[si];
         for (int val = 0; val < nvals; val++) {
            size_t idx = (size_t)si * nvals + val;
            if (out[idx] != SVA_AUTO_OUT_NEXT)
               continue;
            bool at, af, ap, b_t, bf, bp;
            bool anv, bnv;
            int anext, bnext;
            pa_eval_component(a, k.a, nvals, val, &at, &af, &ap, &anv, &anext);
            pa_eval_component(c, k.c, nvals, val, &b_t, &bf, &bp, &bnv, &bnext);
            pakey_t nk = { anext, 0, bnext, 0 };
            int id = pa_key_find(&keys, nstates, nk);
            assert(id >= 0);
            nxt[idx] = id;
         }
      }

      p = pa_new(nstates, nleaves);
      p->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(p->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
         memcpy(p->nv + (size_t)s * nvals, nvout + (size_t)s * nvals, nvals);
         memcpy(p->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));

         bool at, af, bt, bf, anv, bnv;
         pa_eval_eot_component(a, keys[s].a, &at, &af, &anv);
         pa_eval_eot_component(c, keys[s].c, &bt, &bf, &bnv);
         bool rnv = anv || bnv;
         p->eot_nv[s] = rnv ? 1 : 0;
         if (is_and) {
            if (af || bf)
               p->eot[s] = SVA_AUTO_OUT_FAIL;
            else
               p->eot[s] = rnv ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
         }
         else {
            if (at || bt)
               p->eot[s] = rnv ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
            else
               p->eot[s] = SVA_AUTO_OUT_FAIL;
         }
      }
   }
   free(out); free(nvout); free(nxt); free(keys);
   #undef ADD_PA_STATE
   #undef ENSURE_PA_STATES
   return p;
}

static sva_auto_pa_t *pa_select(sva_auto_ctx_t *b, int cond_leaf,
                                sva_auto_pa_t *p, sva_auto_pa_t *q)
{
   const int nvals = b->nvals;
   const int off_p = 1;
   const int off_q = 1 + p->nstates;
   const int nstates = 1 + p->nstates + (q ? q->nstates : 0);
   if (nstates > SVA_AUTO_MAX_PA_STATES) {
      auto_fail_limit(b, NULL,
                      "sorry, SVA property automaton exceeded state limit "
                      "(1024) for formal synthesis");
      return NULL;
   }
   sva_auto_pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   r->eot[0] = SVA_AUTO_OUT_SUCC_NV;
   r->eot_nv[0] = 1;

   for (int val = 0; val < nvals; val++) {
      bool cond = (val >> cond_leaf) & 1;
      if (cond) {
         size_t src = (size_t)p->start * nvals + val;
         uint8_t o = p->out[src];
         r->out[val] = o;
         r->nv[val] = p->nv[src];
         if (o == SVA_AUTO_OUT_NEXT)
            r->nxt[val] = p->nxt[src] + off_p;
      }
      else if (q != NULL) {
         size_t src = (size_t)q->start * nvals + val;
         uint8_t o = q->out[src];
         r->out[val] = o;
         r->nv[val] = q->nv[src];
         if (o == SVA_AUTO_OUT_NEXT)
            r->nxt[val] = q->nxt[src] + off_q;
      }
      else {
         r->out[val] = SVA_AUTO_OUT_SUCC_VAC;
         r->nv[val] = 0;
      }
   }

   for (int s = 0; s < p->nstates; s++) {
      r->eot[s + off_p] = p->eot[s];
      r->eot_nv[s + off_p] = p->eot_nv[s];
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)s * nvals + val;
         size_t dst = (size_t)(s + off_p) * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == SVA_AUTO_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + off_p;
      }
   }
   if (q != NULL) {
      for (int s = 0; s < q->nstates; s++) {
         r->eot[s + off_q] = q->eot[s];
         r->eot_nv[s + off_q] = q->eot_nv[s];
         for (int val = 0; val < nvals; val++) {
            size_t src = (size_t)s * nvals + val;
            size_t dst = (size_t)(s + off_q) * nvals + val;
            r->out[dst] = q->out[src];
            r->nv[dst] = q->nv[src];
            if (q->out[src] == SVA_AUTO_OUT_NEXT)
               r->nxt[dst] = q->nxt[src] + off_q;
         }
      }
   }
   return r;
}

static sva_auto_pa_t *pa_abort(const sva_auto_ctx_t *b, int cond_leaf,
                               const sva_auto_pa_t *p, bool accept, int clk,
                               bool sync)
{
   sva_auto_pa_t *r = pa_clone(p);
   const int nvals = b->nvals;
   for (int s = 0; s < r->nstates; s++) {
      for (int val = 0; val < nvals; val++) {
         bool cond = ((val >> cond_leaf) & 1) != 0;
         if (cond && (!b->multiclock || !sync || val_edge(b, val, clk))) {
            size_t idx = (size_t)s * nvals + val;
            r->out[idx] = accept ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_FAIL;
            r->nv[idx] = 1;
            r->nxt[idx] = -1;
         }
      }
   }
   return r;
}

static sva_auto_pa_t *pa_delay(sva_auto_ctx_t *b, const sva_auto_pa_t *p,
                               int ticks, int clk)
{
   if (ticks == 0)
      return pa_clone(p);

   const int nvals = b->nvals;
   // When a delayed property (nexttime / always [lo:hi]) has not yet reached
   // tick start+ticks at end-of-trace, sva.c treats it as weak-true without
   // evaluating p's own eot outcome.  If p->start's eot differs from SUCC_NV,
   // insert a dedicated unstarted-p entry state so both unstarted eot and any
   // self-loop back to p->start remain exact.
   const bool need_entry = (p->eot[p->start] != SVA_AUTO_OUT_SUCC_NV
                            || p->eot_nv[p->start] == 0);
   const int off = ticks + (need_entry ? 1 : 0);
   if (ticks > SVA_AUTO_MAX_PA_STATES
       || off + p->nstates > SVA_AUTO_MAX_PA_STATES) {
      auto_fail_limit(b, NULL,
                      "sorry, SVA property delay exceeded state limit "
                      "(1024) for formal synthesis");
      return NULL;
   }
   const int nstates = off + p->nstates;
   sva_auto_pa_t *r = pa_new(nstates, b->nleaves);
   r->start = 0;
   for (int i = 0; i < ticks; i++) {
      r->eot[i] = SVA_AUTO_OUT_SUCC_NV;
      r->eot_nv[i] = 1;
      for (int val = 0; val < nvals; val++) {
         size_t idx = (size_t)i * nvals + val;
         if (b->multiclock && !val_edge(b, val, clk)) {
            r->out[idx] = SVA_AUTO_OUT_NEXT;
            r->nv[idx] = 1;
            r->nxt[idx] = i;
         }
         else {
            r->out[idx] = SVA_AUTO_OUT_NEXT;
            r->nv[idx] = 1;
            r->nxt[idx] = (i + 1 < ticks) ? (i + 1)
               : (need_entry ? ticks : (off + p->start));
         }
      }
   }
   if (need_entry) {
      r->eot[ticks] = SVA_AUTO_OUT_SUCC_NV;
      r->eot_nv[ticks] = 1;
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)p->start * nvals + val;
         size_t dst = (size_t)ticks * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == SVA_AUTO_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + off;
      }
   }
   for (int s = 0; s < p->nstates; s++) {
      r->eot[s + off] = p->eot[s];
      r->eot_nv[s + off] = p->eot_nv[s];
      for (int val = 0; val < nvals; val++) {
         size_t src = (size_t)s * nvals + val;
         size_t dst = (size_t)(s + off) * nvals + val;
         r->out[dst] = p->out[src];
         r->nv[dst] = p->nv[src];
         if (p->out[src] == SVA_AUTO_OUT_NEXT)
            r->nxt[dst] = p->nxt[src] + off;
      }
   }
   return r;
}

static sva_auto_pa_t *pa_always_unbounded(sva_auto_ctx_t *b,
                                          const sva_auto_pa_t *p)
{
   if (p->nstates > 64) {
      auto_fail_limit(b, NULL,
                      "sorry, SVA always property automaton is too large "
                      "for formal synthesis");
      return NULL;
   }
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
         if (nstates >= SVA_AUTO_MAX_PA_STATES) {                         \
            auto_fail_limit(b, NULL,                                      \
                            "sorry, SVA property automaton exceeded "     \
                            "state limit (1024) for formal synthesis");   \
         }                                                                \
         else {                                                           \
            if (nstates == cap) {                                         \
               cap = cap ? cap * 2 : 16;                                  \
               keys = xrealloc_array(keys, cap, sizeof(uint64_t));        \
            }                                                             \
            __id = nstates++;                                             \
            keys[__id] = (SUB);                                           \
         }                                                                \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_ALW_STATES();
      uint64_t sub = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         bool fail = false;
         uint64_t nextsub = 0;
         for (int st = 0; st < p->nstates; st++) {
            if (!((sub >> st) & 1))
               continue;
            size_t idx = (size_t)st * nvals + val;
            uint8_t o = p->out[idx];
            if (o == SVA_AUTO_OUT_FAIL) {
               fail = true;
               break;
            }
            else if (o == SVA_AUTO_OUT_NEXT)
               nextsub |= 1ULL << p->nxt[idx];
         }
         size_t idx = (size_t)si * nvals + val;
         if (fail) {
            out[idx] = SVA_AUTO_OUT_FAIL;
            nxt[idx] = -1;
         }
         else {
            nextsub |= 1ULL << p->start;
            ADD_ALW_STATE(nextsub);
            out[idx] = SVA_AUTO_OUT_NEXT;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_ALW_STATES();

   sva_auto_pa_t *r = NULL;
   if (!b->failed) {
      for (int si = 0; si < nstates; si++) {
         uint64_t sub = keys[si];
         for (int val = 0; val < nvals; val++) {
            size_t idx = (size_t)si * nvals + val;
            if (out[idx] != SVA_AUTO_OUT_NEXT)
               continue;
            uint64_t nextsub = 0;
            for (int st = 0; st < p->nstates; st++) {
               if (!((sub >> st) & 1))
                  continue;
               size_t pidx = (size_t)st * nvals + val;
               if (p->out[pidx] == SVA_AUTO_OUT_NEXT)
                  nextsub |= 1ULL << p->nxt[pidx];
            }
            nextsub |= 1ULL << p->start;
            int id = -1;
            for (int k = 0; k < nstates; k++)
               if (keys[k] == nextsub) { id = k; break; }
            assert(id >= 0);
            nxt[idx] = id;
         }
      }

      r = pa_new(nstates, b->nleaves);
      r->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
         for (int v = 0; v < nvals; v++)
            r->nv[(size_t)s * nvals + v] = 1;
         memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));

         // At end-of-trace, every already-launched sub-attempt evaluates its
         // eot outcome; the unstarted future sub-attempts are weak (TRUE).
         uint64_t sub = keys[s];
         bool eot_fail = false;
         for (int st = 0; st < p->nstates; st++) {
            if (((sub >> st) & 1) && st != p->start
                && p->eot[st] == SVA_AUTO_OUT_FAIL) {
               eot_fail = true;
               break;
            }
         }
         r->eot[s] = eot_fail ? SVA_AUTO_OUT_FAIL : SVA_AUTO_OUT_SUCC_NV;
         r->eot_nv[s] = 1;
      }
   }
   free(out); free(nxt); free(keys);
   #undef ADD_ALW_STATE
   #undef ENSURE_ALW_STATES
   return r;
}

static sva_auto_pa_t *pa_implication(sva_auto_ctx_t *b, sva_auto_seq_t *ante,
                                     const sva_auto_pa_t *cons, bool overlap)
{
   if (cons->nstates > 64) {
      auto_fail_limit(b, NULL,
                      "sorry, SVA implication consequent automaton is too "
                      "large for formal synthesis");
      return NULL;
   }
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
         if (nstates >= SVA_AUTO_MAX_PA_STATES) {                         \
            auto_fail_limit(b, NULL,                                      \
                            "sorry, SVA property automaton exceeded "     \
                            "state limit (1024) for formal synthesis");   \
         }                                                                \
         else {                                                           \
            if (nstates == cap) {                                         \
               cap = cap ? cap * 2 : 16;                                  \
               keys = xrealloc_array(keys, cap, sizeof(imp_key_t));       \
            }                                                             \
            __id = nstates++;                                             \
            keys[__id] = (KEY);                                           \
         }                                                                \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_IMP_STATES();
      imp_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         bool a_succ = k.a >= 0 && ante->succ[(size_t)k.a * nvals + val];
         int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;

         bool fail = false;
         bool any = k.any;
         bool tick_nv = any;
         uint64_t next_cset = 0;

         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            size_t cidx = (size_t)st * nvals + val;
            uint8_t o = cons->out[cidx];
            any |= cons->nv[cidx] != 0;
            tick_nv |= cons->nv[cidx] != 0;
            if (o == SVA_AUTO_OUT_FAIL)
               fail = true;
            else if (o == SVA_AUTO_OUT_NEXT)
               next_cset |= 1ULL << cons->nxt[cidx];
         }

         if (a_succ) {
            if (overlap) {
               size_t cidx = (size_t)cons->start * nvals + val;
               uint8_t o = cons->out[cidx];
               any |= cons->nv[cidx] != 0;
               tick_nv |= cons->nv[cidx] != 0;
               if (o == SVA_AUTO_OUT_FAIL)
                  fail = true;
               else if (o == SVA_AUTO_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            else {
               next_cset |= 1ULL << cons->start;
               // Do not mark `any` yet so a vacuous consequent on the next
               // tick (e.g. a |=> (b |-> c) with b==0) stays vacuous; report
               // non-vacuous while pending iff cons itself is non-vacuous
               // when unstarted at cons->start.
               tick_nv |= cons->eot_nv[cons->start] != 0;
            }
         }

         size_t idx = (size_t)si * nvals + val;
         nvout[idx] = tick_nv ? 1 : 0;
         if (fail) {
            out[idx] = SVA_AUTO_OUT_FAIL;
            nxt[idx] = -1;
            continue;
         }

         bool a_open = a_next >= 0;
         bool c_pending = next_cset != 0;
         if (a_open || c_pending) {
            imp_key_t nk = { a_next, next_cset, any };
            ADD_IMP_STATE(nk);
            out[idx] = SVA_AUTO_OUT_NEXT;
            nxt[idx] = -1;
         }
         else {
            out[idx] = any ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_IMP_STATES();

   sva_auto_pa_t *r = NULL;
   if (!b->failed) {
      for (int si = 0; si < nstates; si++) {
         imp_key_t k = keys[si];
         for (int val = 0; val < nvals; val++) {
            size_t idx = (size_t)si * nvals + val;
            if (out[idx] != SVA_AUTO_OUT_NEXT)
               continue;
            bool a_succ = k.a >= 0 && ante->succ[(size_t)k.a * nvals + val];
            int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;
            bool any = k.any;
            uint64_t next_cset = 0;
            for (int st = 0; st < cons->nstates; st++) {
               if (!((k.cset >> st) & 1))
                  continue;
               size_t cidx = (size_t)st * nvals + val;
               uint8_t o = cons->out[cidx];
               any |= cons->nv[cidx] != 0;
               if (o == SVA_AUTO_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            if (a_succ) {
               if (overlap) {
                  size_t cidx = (size_t)cons->start * nvals + val;
                  uint8_t o = cons->out[cidx];
                  any |= cons->nv[cidx] != 0;
                  if (o == SVA_AUTO_OUT_NEXT)
                     next_cset |= 1ULL << cons->nxt[cidx];
               }
               else
                  next_cset |= 1ULL << cons->start;
            }
            imp_key_t nk = { a_next, next_cset, any };
            int id = -1;
            for (int q = 0; q < nstates; q++) {
               if (keys[q].a == nk.a && keys[q].cset == nk.cset
                   && keys[q].any == nk.any) { id = q; break; }
            }
            assert(id >= 0);
            nxt[idx] = id;
         }
      }

      r = pa_new(nstates, b->nleaves);
      r->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
         memcpy(r->nv + (size_t)s * nvals, nvout + (size_t)s * nvals, nvals);
         memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));

         imp_key_t k = keys[s];
         bool eot_fail = false;
         bool eot_any = k.any;
         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            if (cons->eot[st] == SVA_AUTO_OUT_FAIL)
               eot_fail = true;
            eot_any |= cons->eot_nv[st] != 0;
         }
         r->eot_nv[s] = eot_any ? 1 : 0;
         if (eot_fail)
            r->eot[s] = SVA_AUTO_OUT_FAIL;
         else
            r->eot[s] = eot_any ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
      }
   }
   free(out); free(nvout); free(nxt); free(keys);
   #undef ADD_IMP_STATE
   #undef ENSURE_IMP_STATES
   return r;
}

static sva_auto_pa_t *pa_implies(sva_auto_ctx_t *b, const sva_auto_pa_t *a,
                                 const sva_auto_pa_t *c)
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
         if (nstates >= SVA_AUTO_MAX_PA_STATES) {                         \
            auto_fail_limit(b, NULL,                                      \
                            "sorry, SVA property automaton exceeded "     \
                            "state limit (1024) for formal synthesis");   \
         }                                                                \
         else {                                                           \
            if (nstates == cap) {                                         \
               cap = cap ? cap * 2 : 16;                                  \
               keys = xrealloc_array(keys, cap, sizeof(imp2_key_t));      \
            }                                                             \
            __id = nstates++;                                             \
            keys[__id] = (KEY);                                           \
         }                                                                \
      }                                                                   \
   } while (0)

   #define ENSURE_IMPL_STATES() do {                                      \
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

   imp2_key_t k0 = { a->start, c->start };
   ADD_IMPL_STATE(k0);
   ENSURE_IMPL_STATES();

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_IMPL_STATES();
      imp2_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         bool a_true = false, a_false = false;
         int a_next = -1;
         if (k.sa == -1)
            a_true = true;
         else if (k.sa >= 0) {
            uint8_t o = a->out[(size_t)k.sa * nvals + val];
            if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
               a_true = true;
            else if (o == SVA_AUTO_OUT_FAIL)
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
            if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
               b_true = true;
            else if (o == SVA_AUTO_OUT_FAIL)
               b_false = true;
            else
               b_next = c->nxt[(size_t)k.sc * nvals + val];
         }

         size_t idx = (size_t)si * nvals + val;
         nvout[idx] = a_true ? 1 : 0;
         if (a_false) {
            out[idx] = SVA_AUTO_OUT_SUCC_VAC;
            nxt[idx] = -1;
         }
         else if (b_true) {
            out[idx] = a_true ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_SUCC_VAC;
            nxt[idx] = -1;
         }
         else if (a_true && b_false) {
            out[idx] = SVA_AUTO_OUT_FAIL;
            nxt[idx] = -1;
         }
         else {
            int nsa = a_true ? -1 : a_next;
            int nsc = b_false ? -1 : b_next;
            imp2_key_t nk = { nsa, nsc };
            ADD_IMPL_STATE(nk);
            out[idx] = SVA_AUTO_OUT_NEXT;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_IMPL_STATES();

   sva_auto_pa_t *r = NULL;
   if (!b->failed) {
      for (int si = 0; si < nstates; si++) {
         imp2_key_t k = keys[si];
         for (int val = 0; val < nvals; val++) {
            size_t idx = (size_t)si * nvals + val;
            if (out[idx] != SVA_AUTO_OUT_NEXT)
               continue;
            bool a_true = k.sa == -1;
            int a_next = -1;
            if (k.sa >= 0) {
               uint8_t o = a->out[(size_t)k.sa * nvals + val];
               if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
                  a_true = true;
               else if (o == SVA_AUTO_OUT_NEXT)
                  a_next = a->nxt[(size_t)k.sa * nvals + val];
            }
            bool b_false = k.sc == -1;
            int b_next = -1;
            if (k.sc >= 0) {
               uint8_t o = c->out[(size_t)k.sc * nvals + val];
               if (o == SVA_AUTO_OUT_FAIL)
                  b_false = true;
               else if (o == SVA_AUTO_OUT_NEXT)
                  b_next = c->nxt[(size_t)k.sc * nvals + val];
            }
            int nsa = a_true ? -1 : a_next;
            int nsc = b_false ? -1 : b_next;
            int id = -1;
            for (int q = 0; q < nstates; q++) {
               if (keys[q].sa == nsa && keys[q].sc == nsc) { id = q; break; }
            }
            assert(id >= 0);
            nxt[idx] = id;
         }
      }

      r = pa_new(nstates, b->nleaves);
      r->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
         memcpy(r->nv + (size_t)s * nvals, nvout + (size_t)s * nvals, nvals);
         memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));

         imp2_key_t k = keys[s];
         bool a_true = (k.sa == -1)
            || (k.sa >= 0 && (a->eot[k.sa] == SVA_AUTO_OUT_SUCC_NV
                              || a->eot[k.sa] == SVA_AUTO_OUT_SUCC_VAC));
         bool b_false = (k.sc == -1)
            || (k.sc >= 0 && c->eot[k.sc] == SVA_AUTO_OUT_FAIL);
         r->eot_nv[s] = a_true ? 1 : 0;
         if (!a_true)
            r->eot[s] = SVA_AUTO_OUT_SUCC_VAC;
         else if (!b_false)
            r->eot[s] = SVA_AUTO_OUT_SUCC_NV;
         else
            r->eot[s] = SVA_AUTO_OUT_FAIL;
      }
   }
   free(out); free(nvout); free(nxt); free(keys);
   #undef ADD_IMPL_STATE
   #undef ENSURE_IMPL_STATES
   return r;
}

static sva_auto_pa_t *pa_followed_by(sva_auto_ctx_t *b, sva_auto_seq_t *ante,
                                     const sva_auto_pa_t *cons, bool overlap)
{
   if (cons->nstates > 64) {
      auto_fail_limit(b, NULL,
                      "sorry, SVA followed-by consequent automaton is too "
                      "large for formal synthesis");
      return NULL;
   }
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
         if (nstates >= SVA_AUTO_MAX_PA_STATES) {                         \
            auto_fail_limit(b, NULL,                                      \
                            "sorry, SVA property automaton exceeded "     \
                            "state limit (1024) for formal synthesis");   \
         }                                                                \
         else {                                                           \
            if (nstates == cap) {                                         \
               cap = cap ? cap * 2 : 16;                                  \
               keys = xrealloc_array(keys, cap, sizeof(fb_key_t));        \
            }                                                             \
            __id = nstates++;                                             \
            keys[__id] = (KEY);                                           \
         }                                                                \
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

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_FB_STATES();
      fb_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         bool found = false;
         uint64_t next_cset = 0;
         for (int st = 0; st < cons->nstates; st++) {
            if (!((k.cset >> st) & 1))
               continue;
            size_t cidx = (size_t)st * nvals + val;
            uint8_t o = cons->out[cidx];
            if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
               found = true;
            else if (o == SVA_AUTO_OUT_NEXT)
               next_cset |= 1ULL << cons->nxt[cidx];
         }
         bool a_succ = k.a >= 0 && ante->succ[(size_t)k.a * nvals + val];
         int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;
         if (a_succ) {
            if (overlap) {
               size_t cidx = (size_t)cons->start * nvals + val;
               uint8_t o = cons->out[cidx];
               if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
                  found = true;
               else if (o == SVA_AUTO_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            else
               next_cset |= 1ULL << cons->start;
         }

         size_t idx = (size_t)si * nvals + val;
         if (found) {
            out[idx] = SVA_AUTO_OUT_SUCC_NV;
            nxt[idx] = -1;
         }
         else if (a_next >= 0 || next_cset != 0) {
            fb_key_t nk = { a_next, next_cset };
            ADD_FB_STATE(nk);
            out[idx] = SVA_AUTO_OUT_NEXT;
            nxt[idx] = -1;
         }
         else {
            out[idx] = SVA_AUTO_OUT_FAIL;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_FB_STATES();

   sva_auto_pa_t *r = NULL;
   if (!b->failed) {
      for (int si = 0; si < nstates; si++) {
         fb_key_t k = keys[si];
         for (int val = 0; val < nvals; val++) {
            size_t idx = (size_t)si * nvals + val;
            if (out[idx] != SVA_AUTO_OUT_NEXT)
               continue;
            uint64_t next_cset = 0;
            for (int st = 0; st < cons->nstates; st++) {
               if (!((k.cset >> st) & 1))
                  continue;
               size_t cidx = (size_t)st * nvals + val;
               if (cons->out[cidx] == SVA_AUTO_OUT_NEXT)
                  next_cset |= 1ULL << cons->nxt[cidx];
            }
            bool a_succ = k.a >= 0 && ante->succ[(size_t)k.a * nvals + val];
            int a_next = k.a >= 0 ? ante->nxt[(size_t)k.a * nvals + val] : -1;
            if (a_succ) {
               if (overlap) {
                  size_t cidx = (size_t)cons->start * nvals + val;
                  if (cons->out[cidx] == SVA_AUTO_OUT_NEXT)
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
            assert(id >= 0);
            nxt[idx] = id;
         }
      }

      r = pa_new(nstates, b->nleaves);
      r->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
         for (int v = 0; v < nvals; v++)
            r->nv[(size_t)s * nvals + v] = 1;
         memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));

         bool eot_found = false;
         for (int st = 0; st < cons->nstates; st++) {
            if (!((keys[s].cset >> st) & 1))
               continue;
            if (cons->eot[st] == SVA_AUTO_OUT_SUCC_NV
                || cons->eot[st] == SVA_AUTO_OUT_SUCC_VAC) {
               eot_found = true;
               break;
            }
         }
         r->eot[s] = eot_found ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_FAIL;
         r->eot_nv[s] = 1;
      }
   }
   free(out); free(nxt); free(keys);
   #undef ADD_FB_STATE
   #undef ENSURE_FB_STATES
   return r;
}

static sva_auto_pa_t *pa_iff(sva_auto_ctx_t *b, const sva_auto_pa_t *a,
                             const sva_auto_pa_t *c)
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
         if (nstates >= SVA_AUTO_MAX_PA_STATES) {                         \
            auto_fail_limit(b, NULL,                                      \
                            "sorry, SVA property automaton exceeded "     \
                            "state limit (1024) for formal synthesis");   \
         }                                                                \
         else {                                                           \
            if (nstates == cap) {                                         \
               cap = cap ? cap * 2 : 16;                                  \
               keys = xrealloc_array(keys, cap, sizeof(iff_key_t));       \
            }                                                             \
            __id = nstates++;                                             \
            keys[__id] = (KEY);                                           \
         }                                                                \
      }                                                                   \
   } while (0)

   #define ENSURE_IFF_STATES() do {                                       \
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

   iff_key_t k0 = { a->start, c->start };
   ADD_IFF_STATE(k0);
   ENSURE_IFF_STATES();

   for (int si = 0; si < nstates && !b->failed; si++) {
      ENSURE_IFF_STATES();
      iff_key_t k = keys[si];
      for (int val = 0; val < nvals && !b->failed; val++) {
         int nsa, nsc;
         if (k.sa < 0)
            nsa = k.sa;
         else {
            uint8_t o = a->out[(size_t)k.sa * nvals + val];
            if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
               nsa = -1;
            else if (o == SVA_AUTO_OUT_FAIL)
               nsa = -2;
            else
               nsa = a->nxt[(size_t)k.sa * nvals + val];
         }
         if (k.sc < 0)
            nsc = k.sc;
         else {
            uint8_t o = c->out[(size_t)k.sc * nvals + val];
            if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
               nsc = -1;
            else if (o == SVA_AUTO_OUT_FAIL)
               nsc = -2;
            else
               nsc = c->nxt[(size_t)k.sc * nvals + val];
         }

         size_t idx = (size_t)si * nvals + val;
         if (nsa < 0 && nsc < 0) {
            out[idx] = (nsa == nsc) ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_FAIL;
            nxt[idx] = -1;
         }
         else {
            iff_key_t nk = { nsa, nsc };
            ADD_IFF_STATE(nk);
            out[idx] = SVA_AUTO_OUT_NEXT;
            nxt[idx] = -1;
         }
      }
   }
   ENSURE_IFF_STATES();

   sva_auto_pa_t *r = NULL;
   if (!b->failed) {
      for (int si = 0; si < nstates; si++) {
         iff_key_t k = keys[si];
         for (int val = 0; val < nvals; val++) {
            size_t idx = (size_t)si * nvals + val;
            if (out[idx] != SVA_AUTO_OUT_NEXT)
               continue;
            int nsa, nsc;
            if (k.sa < 0)
               nsa = k.sa;
            else {
               uint8_t o = a->out[(size_t)k.sa * nvals + val];
               if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
                  nsa = -1;
               else if (o == SVA_AUTO_OUT_FAIL)
                  nsa = -2;
               else
                  nsa = a->nxt[(size_t)k.sa * nvals + val];
            }
            if (k.sc < 0)
               nsc = k.sc;
            else {
               uint8_t o = c->out[(size_t)k.sc * nvals + val];
               if (o == SVA_AUTO_OUT_SUCC_NV || o == SVA_AUTO_OUT_SUCC_VAC)
                  nsc = -1;
               else if (o == SVA_AUTO_OUT_FAIL)
                  nsc = -2;
               else
                  nsc = c->nxt[(size_t)k.sc * nvals + val];
            }
            int id = -1;
            for (int q = 0; q < nstates; q++) {
               if (keys[q].sa == nsa && keys[q].sc == nsc) { id = q; break; }
            }
            assert(id >= 0);
            nxt[idx] = id;
         }
      }

      r = pa_new(nstates, b->nleaves);
      r->start = 0;
      for (int s = 0; s < nstates; s++) {
         memcpy(r->out + (size_t)s * nvals, out + (size_t)s * nvals, nvals);
         for (int v = 0; v < nvals; v++)
            r->nv[(size_t)s * nvals + v] = 1;
         memcpy(r->nxt + (size_t)s * nvals, nxt + (size_t)s * nvals,
                nvals * sizeof(int));

         int nsa = keys[s].sa < 0 ? keys[s].sa
            : (a->eot[keys[s].sa] == SVA_AUTO_OUT_FAIL ? -2 : -1);
         int nsc = keys[s].sc < 0 ? keys[s].sc
            : (c->eot[keys[s].sc] == SVA_AUTO_OUT_FAIL ? -2 : -1);
         r->eot[s] = (nsa == nsc) ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_FAIL;
         r->eot_nv[s] = 1;
      }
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

static sva_auto_pa_t *compile_leaf_prop(sva_auto_ctx_t *b, vlog_node_t v)
{
   int leaf = sva_auto_get_leaf(b, v);
   if (b->failed)
      return NULL;
   sva_auto_pa_t *p = pa_new(1, b->nleaves);
   p->start = 0;
   p->eot[0] = SVA_AUTO_OUT_SUCC_NV;
   p->eot_nv[0] = 1;
   for (int val = 0; val < p->nvals; val++) {
      bool bit = ((val >> leaf) & 1) != 0;
      p->out[val] = bit ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_FAIL;
      p->nv[val] = 1;
      p->nxt[val] = -1;
   }
   return p;
}

sva_auto_pa_t *sva_auto_compile_prop(sva_auto_ctx_t *b, vlog_node_t v,
                                     bool align)
{
   if (b->failed)
      return NULL;

   if (vlog_kind(v) != V_SVA_OP) {
      sva_auto_pa_t *p = compile_leaf_prop(b, v);
      if (p && b->multiclock && align)
         p = pa_align_start(b, p, sva_auto_node_clk(b, v));
      return p;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   if (op == V_SVA_CLOCKED)
      return sva_auto_compile_prop(b, vlog_param(v, 0), align);

   const int np = vlog_params(v);
   const int clk = sva_auto_node_clk(b, v);
   #define FINISH_PROP(R) do {                                            \
      if ((R) && b->multiclock && align)                                  \
         (R) = pa_align_start(b, (R), clk);                               \
      return (R);                                                         \
   } while (0)
   #define FINISH_ALWAYS(R) do {                                          \
      if ((R) && b->multiclock)                                           \
         (R) = pa_align_start(b, (R), clk);                               \
      return (R);                                                         \
   } while (0)

   switch (op) {
   case V_SVA_NOT:
      {
         sva_auto_pa_t *a = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         sva_auto_pa_t *r = (a && !b->failed) ? pa_not(a) : NULL;
         sva_auto_pa_free(a);
         FINISH_PROP(r);
      }
   case V_SVA_AND:
      {
         if (is_sva_seq_expr(v)) {
            sva_auto_seq_t *d = sva_auto_compile_seq(b, v);
            sva_auto_pa_t *r = (d && !b->failed)
               ? pa_from_dfa(d, b->nleaves) : NULL;
            sva_auto_seq_free(d);
            FINISH_PROP(r);
         }
         sva_auto_pa_t *a = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         sva_auto_pa_t *c = sva_auto_compile_prop(b, vlog_param(v, 1), true);
         sva_auto_pa_t *r = (a && c && !b->failed)
            ? pa_product(b, a, c, true) : NULL;
         sva_auto_pa_free(a); sva_auto_pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_OR:
      {
         if (is_sva_seq_expr(v)) {
            sva_auto_seq_t *d = sva_auto_compile_seq(b, v);
            sva_auto_pa_t *r = (d && !b->failed)
               ? pa_from_dfa(d, b->nleaves) : NULL;
            sva_auto_seq_free(d);
            FINISH_PROP(r);
         }
         sva_auto_pa_t *a = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         sva_auto_pa_t *c = sva_auto_compile_prop(b, vlog_param(v, 1), true);
         sva_auto_pa_t *r = (a && c && !b->failed)
            ? pa_product(b, a, c, false) : NULL;
         sva_auto_pa_free(a); sva_auto_pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_IMPLIES:
      {
         sva_auto_pa_t *a = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         sva_auto_pa_t *c = sva_auto_compile_prop(b, vlog_param(v, 1), true);
         sva_auto_pa_t *r = (a && c && !b->failed)
            ? pa_implies(b, a, c) : NULL;
         sva_auto_pa_free(a); sva_auto_pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_IFF:
      {
         sva_auto_pa_t *a = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         sva_auto_pa_t *c = sva_auto_compile_prop(b, vlog_param(v, 1), true);
         sva_auto_pa_t *r = (a && c && !b->failed)
            ? pa_iff(b, a, c) : NULL;
         sva_auto_pa_free(a); sva_auto_pa_free(c);
         FINISH_PROP(r);
      }
   case V_SVA_IF:
      {
         int cond_leaf = sva_auto_get_leaf(b, vlog_value(v));
         sva_auto_pa_t *p = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         sva_auto_pa_t *q = np > 1
            ? sva_auto_compile_prop(b, vlog_param(v, 1), true) : NULL;
         sva_auto_pa_t *r = (p && (np <= 1 || q) && !b->failed)
            ? pa_select(b, cond_leaf, p, q) : NULL;
         sva_auto_pa_free(p); sva_auto_pa_free(q);
         FINISH_ALWAYS(r);
      }
   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
      {
         if (op == V_SVA_S_NEXTTIME) {
            auto_fail_at(b, v, "strong SVA nexttime (liveness)");
            return NULL;
         }
         int64_t lo, hi;
         if (vlog_has_left(v)) {
            lo = sva_bound(b, vlog_left(v), v);
            hi = sva_bound(b, vlog_right(v), v);
         }
         else
            lo = hi = 1;
         if (b->failed || hi < 0 || lo < 0 || lo > hi) {
            if (!b->failed)
               auto_fail_at(b, v, "unbounded SVA nexttime range");
            return NULL;
         }
         if (hi > SVA_AUTO_MAX_PA_STATES) {
            auto_fail_at(b, v, "SVA nexttime bound too large");
            return NULL;
         }
         sva_auto_pa_t *p = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         if (p && b->multiclock)
            p = pa_align_start(b, p, clk);
         if (p == NULL || b->failed) {
            sva_auto_pa_free(p);
            return NULL;
         }
         sva_auto_pa_t *acc = NULL;
         for (int64_t k = lo; k <= hi && !b->failed; k++) {
            sva_auto_pa_t *d = pa_delay(b, p, (int)k, clk);
            if (d == NULL || b->failed) {
               sva_auto_pa_free(d);
               break;
            }
            if (acc == NULL)
               acc = d;
            else {
               sva_auto_pa_t *n = pa_product(b, acc, d, true);
               sva_auto_pa_free(acc); sva_auto_pa_free(d);
               acc = n;
            }
         }
         sva_auto_pa_free(p);
         if (b->failed) {
            sva_auto_pa_free(acc);
            return NULL;
         }
         sva_auto_pa_t *r = pa_force_nv(acc);
         FINISH_ALWAYS(r);
      }
   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
      {
         if (op == V_SVA_S_ALWAYS) {
            auto_fail_at(b, v, "strong SVA always (liveness)");
            return NULL;
         }
         int64_t lo = 0, hi = -1;
         if (vlog_has_left(v)) {
            lo = sva_bound(b, vlog_left(v), v);
            hi = sva_bound(b, vlog_right(v), v);
         }
         if (b->failed || lo < 0) {
            if (!b->failed)
               auto_fail_at(b, v, "negative SVA always bound");
            return NULL;
         }
         if (lo > SVA_AUTO_MAX_PA_STATES
             || (hi >= 0 && hi > SVA_AUTO_MAX_PA_STATES)) {
            auto_fail_at(b, v, "SVA always bound too large");
            return NULL;
         }
         sva_auto_pa_t *p = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         if (p && b->multiclock)
            p = pa_align_start(b, p, clk);
         if (p == NULL || b->failed) {
            sva_auto_pa_free(p);
            return NULL;
         }
         sva_auto_pa_t *r = NULL;
         if (hi < 0) {
            sva_auto_pa_t *au = pa_always_unbounded(b, p);
            if (au != NULL && !b->failed) {
               if (lo > 0)
                  r = pa_delay(b, au, (int)lo, clk);
               else
                  r = pa_clone(au);
            }
            sva_auto_pa_free(au);
         }
         else {
            if (lo > hi) {
               sva_auto_pa_free(p);
               auto_fail_at(b, v, "reversed SVA always range");
               return NULL;
            }
            sva_auto_pa_t *acc = NULL;
            for (int64_t k = lo; k <= hi && !b->failed; k++) {
               sva_auto_pa_t *d = pa_delay(b, p, (int)k, clk);
               if (d == NULL || b->failed) {
                  sva_auto_pa_free(d);
                  break;
               }
               if (acc == NULL)
                  acc = d;
               else {
                  sva_auto_pa_t *n = pa_product(b, acc, d, true);
                  sva_auto_pa_free(acc); sva_auto_pa_free(d);
                  acc = n;
               }
            }
            if (b->failed) {
               sva_auto_pa_free(acc);
               acc = NULL;
            }
            r = acc;
         }
         sva_auto_pa_free(p);
         if (b->failed || r == NULL) {
            sva_auto_pa_free(r);
            return NULL;
         }
         r = pa_force_nv(r);
         FINISH_ALWAYS(r);
      }
   case V_SVA_UNTIL:
   case V_SVA_S_UNTIL:
   case V_SVA_UNTIL_WITH:
   case V_SVA_S_UNTIL_WITH:
      {
         if (op == V_SVA_S_UNTIL || op == V_SVA_S_UNTIL_WITH) {
            auto_fail_at(b, v, "strong SVA until (liveness)");
            return NULL;
         }
         vlog_node_t pl = vlog_param(v, 0);
         vlog_node_t ql = vlog_param(v, 1);
         if (vlog_kind(pl) == V_SVA_OP || vlog_kind(ql) == V_SVA_OP) {
            auto_fail_at(b, v, "non-Boolean SVA until operand");
            return NULL;
         }
         int p_leaf = sva_auto_get_leaf(b, pl);
         int q_leaf = sva_auto_get_leaf(b, ql);
         if (b->failed)
            return NULL;
         bool with = op == V_SVA_UNTIL_WITH;
         sva_auto_pa_t *r = pa_new(1, b->nleaves);
         r->start = 0;
         r->eot[0] = SVA_AUTO_OUT_SUCC_NV;
         r->eot_nv[0] = 1;
         for (int val = 0; val < r->nvals; val++) {
            r->nv[val] = 1;
            if (b->multiclock && !val_edge(b, val, clk)) {
               r->out[val] = SVA_AUTO_OUT_NEXT;
               r->nxt[val] = 0;
               continue;
            }
            bool p = (val >> p_leaf) & 1;
            bool q = (val >> q_leaf) & 1;
            if (q) {
               if (!with)
                  r->out[val] = SVA_AUTO_OUT_SUCC_NV;
               else
                  r->out[val] = p ? SVA_AUTO_OUT_SUCC_NV : SVA_AUTO_OUT_FAIL;
            }
            else if (!p)
               r->out[val] = SVA_AUTO_OUT_FAIL;
            else {
               r->out[val] = SVA_AUTO_OUT_NEXT;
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
         int cond_leaf = sva_auto_get_leaf(b, vlog_value(v));
         sva_auto_pa_t *p = sva_auto_compile_prop(b, vlog_param(v, 0), true);
         if (p == NULL || b->failed) {
            sva_auto_pa_free(p);
            return NULL;
         }
         bool accept = op == V_SVA_ACCEPT_ON || op == V_SVA_SYNC_ACCEPT_ON;
         bool sync = op == V_SVA_SYNC_ACCEPT_ON
            || op == V_SVA_SYNC_REJECT_ON;
         sva_auto_pa_t *r = pa_abort(b, cond_leaf, p, accept, clk, sync);
         sva_auto_pa_free(p);
         FINISH_PROP(r);
      }
   case V_SVA_DISABLE:
      auto_fail_at(b, v, "nested SVA disable iff");
      return NULL;
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
      {
         sva_auto_seq_t *ante = sva_auto_compile_seq(b, vlog_param(v, 0));
         sva_auto_pa_t *cons = sva_auto_compile_prop(b, vlog_param(v, 1), true);
         sva_auto_pa_t *r = (ante && cons && !b->failed)
            ? pa_implication(b, ante, cons, op == V_SVA_IMPL_OVER) : NULL;
         sva_auto_seq_free(ante);
         sva_auto_pa_free(cons);
         FINISH_PROP(r);
      }
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      {
         sva_auto_seq_t *ante = sva_auto_compile_seq(b, vlog_param(v, 0));
         sva_auto_pa_t *cons = sva_auto_compile_prop(b, vlog_param(v, 1), true);
         sva_auto_pa_t *r = (ante && cons && !b->failed)
            ? pa_followed_by(b, ante, cons, op == V_SVA_FOLLOW_OVER) : NULL;
         sva_auto_seq_free(ante);
         sva_auto_pa_free(cons);
         FINISH_PROP(r);
      }
   case V_SVA_STRONG:
      auto_fail_at(b, v, "strong SVA sequence (liveness)");
      return NULL;
   case V_SVA_WEAK:
      {
         vlog_node_t child = vlog_param(v, 0);
         sva_auto_pa_t *r = NULL;
         if (vlog_kind(child) != V_SVA_OP)
            r = compile_leaf_prop(b, child);
         else {
            sva_auto_seq_t *d = sva_auto_compile_seq(b, child);
            if (d && !b->failed)
               r = pa_from_dfa(d, b->nleaves);
            sva_auto_seq_free(d);
         }
         FINISH_PROP(r);
      }
   case V_SVA_MATCH:
      auto_fail_at(b, v, "SVA local variables");
      return NULL;
   default:
      break;
   }

   if (is_seq_combinator(op) || op == V_SVA_DELAY || op == V_SVA_REPEAT
       || op == V_SVA_GOTO || op == V_SVA_NONCONS) {
      sva_auto_seq_t *d = sva_auto_compile_seq(b, v);
      sva_auto_pa_t *p = (d && !b->failed) ? pa_from_dfa(d, b->nleaves) : NULL;
      sva_auto_seq_free(d);
      FINISH_PROP(p);
   }

   auto_fail_at(b, v, "unsupported SVA property operator");
   return NULL;
   #undef FINISH_PROP
   #undef FINISH_ALWAYS
}
