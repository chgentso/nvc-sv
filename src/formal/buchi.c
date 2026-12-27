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

#include "formal/buchi.h"

#include "diag.h"
#include "ident.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LTL_FORMS    128
#define MAX_LTL_DFAS     32
#define MAX_LTL_ACC      32
#define MAX_TGBA_STATES  256
#define MAX_TGBA_DEG     32

// ---------------------------------------------------------------------------
// Liveness detection on SVA property AST

static bool has_liveness_rec(vlog_node_t v, bool neg)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return false;

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_S_EVENTUALLY:
   case V_SVA_EVENTUALLY:
   case V_SVA_S_ALWAYS:
   case V_SVA_S_NEXTTIME:
   case V_SVA_S_UNTIL:
   case V_SVA_S_UNTIL_WITH:
   case V_SVA_STRONG:
      return true;

   case V_SVA_ALWAYS:
      {
         bool unbounded = true;
         if (vlog_has_left(v) && vlog_kind(vlog_right(v)) != V_DOLLAR)
            unbounded = false;
         if (neg && unbounded)
            return true;
         return np > 0 && has_liveness_rec(vlog_param(v, 0), neg);
      }

   case V_SVA_UNTIL:
   case V_SVA_UNTIL_WITH:
      if (neg)
         return true;
      if (np >= 2 && (vlog_kind(vlog_param(v, 0)) == V_SVA_OP
                      || vlog_kind(vlog_param(v, 1)) == V_SVA_OP))
         return true;
      return false;

   case V_SVA_NOT:
      return np > 0 && has_liveness_rec(vlog_param(v, 0), !neg);

   case V_SVA_IMPLIES:
      return (np > 0 && has_liveness_rec(vlog_param(v, 0), !neg))
         || (np > 1 && has_liveness_rec(vlog_param(v, 1), neg));

   case V_SVA_IFF:
      return (np > 0 && (has_liveness_rec(vlog_param(v, 0), false)
                         || has_liveness_rec(vlog_param(v, 0), true)))
         || (np > 1 && (has_liveness_rec(vlog_param(v, 1), false)
                        || has_liveness_rec(vlog_param(v, 1), true)));

   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      return np > 1 && has_liveness_rec(vlog_param(v, 1), neg);

   case V_SVA_CLOCKED:
   case V_SVA_DISABLE:
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
   case V_SVA_NEXTTIME:
      return np > 0 && has_liveness_rec(vlog_param(v, 0), neg);

   case V_SVA_AND:
   case V_SVA_OR:
   case V_SVA_IF:
      for (int i = 0; i < np; i++)
         if (has_liveness_rec(vlog_param(v, i), neg))
            return true;
      return false;

   default:
      return false;
   }
}

bool sva_has_liveness(vlog_node_t body)
{
   return has_liveness_rec(body, false);
}

// ---------------------------------------------------------------------------
// 128-bit formula set

typedef struct {
   uint64_t lo;
   uint64_t hi;
} fset_t;

static inline fset_t fset_empty(void)
{
   return (fset_t){ 0, 0 };
}

static inline bool fset_is_empty(fset_t s)
{
   return s.lo == 0 && s.hi == 0;
}

static inline bool fset_eq(fset_t a, fset_t b)
{
   return a.lo == b.lo && a.hi == b.hi;
}

static inline bool fset_has(fset_t s, int id)
{
   if (id < 64)
      return ((s.lo >> id) & 1ULL) != 0;
   return ((s.hi >> (id - 64)) & 1ULL) != 0;
}

static inline fset_t fset_add(fset_t s, int id)
{
   if (id < 64)
      s.lo |= 1ULL << id;
   else
      s.hi |= 1ULL << (id - 64);
   return s;
}

static inline fset_t fset_del(fset_t s, int id)
{
   if (id < 64)
      s.lo &= ~(1ULL << id);
   else
      s.hi &= ~(1ULL << (id - 64));
   return s;
}

static inline int fset_first(fset_t s)
{
   if (s.lo != 0)
      return __builtin_ctzll(s.lo);
   if (s.hi != 0)
      return 64 + __builtin_ctzll(s.hi);
   return -1;
}

// ---------------------------------------------------------------------------
// Hash-consed NNF LTL + Sequence-DFA Formula Manager

typedef enum {
   LTL_TRUE,
   LTL_FALSE,
   LTL_ATOM,
   LTL_AND,
   LTL_OR,
   LTL_NEXT,
   LTL_UNTIL,
   LTL_RELEASE,
   LTL_SEQ_POS,     // a=dfa_id, b=q, flag=strong, abort=accept_leaf (-1 none)
   LTL_SEQ_NEG,     // a=dfa_id, b=q, flag=strong, abort=accept_leaf (-1 none)
   LTL_SEQ_IMPL,    // a=dfa_id, b=q, cons=formula_id, flag=overlap
   LTL_SEQ_FOLLOW,  // a=dfa_id, b=q, cons=formula_id, flag=overlap, abort=accept_leaf
} ltl_kind_t;

typedef struct {
   ltl_kind_t kind;
   int        a;
   int        b;
   int        cons;
   int        abort_leaf;  // >=0 means immediate TRUE on leaf (accept_on)
   bool       flag;        // neg for ATOM, strong for SEQ_POS/NEG, overlap for IMPL/FOLLOW
} ltl_form_t;

typedef struct {
   ltl_form_t       forms[MAX_LTL_FORMS];
   int              nforms;
   int              f_true;
   int              f_false;

   buchi_seq_dfa_t *dfas[MAX_LTL_DFAS];
   int              ndfas;

   // Eventuality acceptance set mapping
   // Each eventuality key is (kind, id1, id2, flag) -> acc bit 0..nacc-1
   struct {
      ltl_kind_t kind;
      int        k1;     // form id for UNTIL, dfa_id for SEQ_*
      int        k2;     // cons for SEQ_FOLLOW, else 0
      bool       flag;   // overlap for SEQ_FOLLOW, else false
   } acc_keys[MAX_LTL_ACC];
   int nacc;

   int              nleaves;
   int              nvals;
   buchi_seq_fn_t   seq_fn;
   buchi_leaf_fn_t  leaf_fn;
   void            *user;
   const loc_t     *loc;
} ltl_mgr_t;

static void __attribute__((noreturn)) fatal_ltl(const loc_t *loc,
                                                const char *msg)
{
   fatal_at(loc, "sorry, %s is not synthesizable for formal", msg);
}

static int ltl_intern(ltl_mgr_t *g, ltl_form_t f)
{
   for (int i = 0; i < g->nforms; i++) {
      if (g->forms[i].kind == f.kind && g->forms[i].a == f.a
          && g->forms[i].b == f.b && g->forms[i].cons == f.cons
          && g->forms[i].abort_leaf == f.abort_leaf
          && g->forms[i].flag == f.flag)
         return i;
   }
   if (g->nforms >= MAX_LTL_FORMS)
      fatal_ltl(g->loc, "LTL property exceeded formula limit (128)");
   int id = g->nforms++;
   g->forms[id] = f;
   return id;
}

static void ltl_mgr_init(ltl_mgr_t *g, int nleaves, int nvals,
                         buchi_seq_fn_t seq_fn, buchi_leaf_fn_t leaf_fn,
                         void *user, const loc_t *loc)
{
   memset(g, 0, sizeof(*g));
   g->nleaves = nleaves;
   g->nvals = nvals;
   g->seq_fn = seq_fn;
   g->leaf_fn = leaf_fn;
   g->user = user;
   g->loc = loc;
   g->f_true = ltl_intern(g, (ltl_form_t){ .kind = LTL_TRUE, .abort_leaf = -1 });
   g->f_false = ltl_intern(g, (ltl_form_t){ .kind = LTL_FALSE, .abort_leaf = -1 });
}

static void ltl_mgr_free(ltl_mgr_t *g)
{
   for (int i = 0; i < g->ndfas; i++) {
      free(g->dfas[i]->succ);
      free(g->dfas[i]->nxt);
      free(g->dfas[i]);
   }
}

static int ltl_add_dfa(ltl_mgr_t *g, buchi_seq_dfa_t *dfa)
{
   if (g->ndfas >= MAX_LTL_DFAS)
      fatal_ltl(g->loc, "too many sequence operands in one LTL property");
   int id = g->ndfas++;
   g->dfas[id] = dfa;
   return id;
}

static buchi_seq_dfa_t *clone_dfa(const buchi_seq_dfa_t *src)
{
   buchi_seq_dfa_t *d = xcalloc(sizeof(buchi_seq_dfa_t));
   d->nstates = src->nstates;
   d->nvals = src->nvals;
   d->start = src->start;
   d->empty = src->empty;
   size_t sz = (size_t)src->nstates * src->nvals;
   d->succ = xmalloc_array(sz, sizeof(uint8_t));
   d->nxt = xmalloc_array(sz, sizeof(int));
   memcpy(d->succ, src->succ, sz * sizeof(uint8_t));
   memcpy(d->nxt, src->nxt, sz * sizeof(int));
   return d;
}

static int ltl_atom(ltl_mgr_t *g, int leaf, bool neg)
{
   return ltl_intern(g, (ltl_form_t){
      .kind = LTL_ATOM, .a = leaf, .abort_leaf = -1, .flag = neg,
   });
}

static int ltl_and(ltl_mgr_t *g, int a, int b)
{
   if (a == g->f_false || b == g->f_false)
      return g->f_false;
   if (a == g->f_true)
      return b;
   if (b == g->f_true)
      return a;
   if (a == b)
      return a;
   if (a > b) { int t = a; a = b; b = t; }
   if (g->forms[a].kind == LTL_ATOM && g->forms[b].kind == LTL_ATOM
       && g->forms[a].a == g->forms[b].a && g->forms[a].flag != g->forms[b].flag)
      return g->f_false;
   return ltl_intern(g, (ltl_form_t){
      .kind = LTL_AND, .a = a, .b = b, .abort_leaf = -1,
   });
}

static int ltl_or(ltl_mgr_t *g, int a, int b)
{
   if (a == g->f_true || b == g->f_true)
      return g->f_true;
   if (a == g->f_false)
      return b;
   if (b == g->f_false)
      return a;
   if (a == b)
      return a;
   if (a > b) { int t = a; a = b; b = t; }
   if (g->forms[a].kind == LTL_ATOM && g->forms[b].kind == LTL_ATOM
       && g->forms[a].a == g->forms[b].a && g->forms[a].flag != g->forms[b].flag)
      return g->f_true;
   return ltl_intern(g, (ltl_form_t){
      .kind = LTL_OR, .a = a, .b = b, .abort_leaf = -1,
   });
}

static int ltl_next(ltl_mgr_t *g, int a)
{
   if (a == g->f_true || a == g->f_false)
      return a;
   return ltl_intern(g, (ltl_form_t){
      .kind = LTL_NEXT, .a = a, .abort_leaf = -1,
   });
}

static int ltl_until(ltl_mgr_t *g, int a, int b)
{
   if (b == g->f_true)
      return g->f_true;
   if (b == g->f_false)
      return g->f_false;
   if (a == g->f_false)
      return b;
   // F (F x) = F x
   if (a == g->f_true && g->forms[b].kind == LTL_UNTIL
       && g->forms[b].a == g->f_true)
      return b;
   return ltl_intern(g, (ltl_form_t){
      .kind = LTL_UNTIL, .a = a, .b = b, .abort_leaf = -1,
   });
}

static int ltl_release(ltl_mgr_t *g, int a, int b)
{
   if (b == g->f_false)
      return g->f_false;
   if (b == g->f_true)
      return g->f_true;
   if (a == g->f_true)
      return b;
   // G (G x) = G x
   if (a == g->f_false && g->forms[b].kind == LTL_RELEASE
       && g->forms[b].a == g->f_false)
      return b;
   return ltl_intern(g, (ltl_form_t){
      .kind = LTL_RELEASE, .a = a, .b = b, .abort_leaf = -1,
   });
}

static int ltl_neg(ltl_mgr_t *g, int id)
{
   ltl_form_t f = g->forms[id];
   switch (f.kind) {
   case LTL_TRUE:    return g->f_false;
   case LTL_FALSE:   return g->f_true;
   case LTL_ATOM:    return ltl_atom(g, f.a, !f.flag);
   case LTL_AND:     return ltl_or(g, ltl_neg(g, f.a), ltl_neg(g, f.b));
   case LTL_OR:      return ltl_and(g, ltl_neg(g, f.a), ltl_neg(g, f.b));
   case LTL_NEXT:    return ltl_next(g, ltl_neg(g, f.a));
   case LTL_UNTIL:   return ltl_release(g, ltl_neg(g, f.a), ltl_neg(g, f.b));
   case LTL_RELEASE: return ltl_until(g, ltl_neg(g, f.a), ltl_neg(g, f.b));
   case LTL_SEQ_POS:
      {
         int base = ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_NEG, .a = f.a, .b = f.b,
            .abort_leaf = -1, .flag = !f.flag,
         });
         if (f.abort_leaf >= 0) {
            // !(abort_leaf || inner) == (!abort_leaf) && (!inner)
            // Handled via DFA abort transform below; if present, fold here.
            buchi_seq_dfa_t *d = clone_dfa(g->dfas[f.a]);
            for (int q = 0; q < d->nstates; q++) {
               for (int val = 0; val < d->nvals; val++) {
                  if ((val >> f.abort_leaf) & 1) {
                     d->succ[(size_t)q * d->nvals + val] = 1;
                     d->nxt[(size_t)q * d->nvals + val] = -1;
                  }
               }
            }
            int did = ltl_add_dfa(g, d);
            return ltl_intern(g, (ltl_form_t){
               .kind = LTL_SEQ_NEG, .a = did, .b = f.b,
               .abort_leaf = -1, .flag = !f.flag,
            });
         }
         return base;
      }
   case LTL_SEQ_NEG:
      {
         int base = ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = f.a, .b = f.b,
            .abort_leaf = -1, .flag = !f.flag,
         });
         if (f.abort_leaf >= 0) {
            buchi_seq_dfa_t *d = clone_dfa(g->dfas[f.a]);
            for (int q = 0; q < d->nstates; q++) {
               for (int val = 0; val < d->nvals; val++) {
                  if ((val >> f.abort_leaf) & 1) {
                     d->succ[(size_t)q * d->nvals + val] = 0;
                     d->nxt[(size_t)q * d->nvals + val] = -1;
                  }
               }
            }
            int did = ltl_add_dfa(g, d);
            return ltl_intern(g, (ltl_form_t){
               .kind = LTL_SEQ_POS, .a = did, .b = f.b,
               .abort_leaf = -1, .flag = !f.flag,
            });
         }
         return base;
      }
   case LTL_SEQ_IMPL:
      return ltl_intern(g, (ltl_form_t){
         .kind = LTL_SEQ_FOLLOW, .a = f.a, .b = f.b,
         .cons = ltl_neg(g, f.cons), .abort_leaf = -1, .flag = f.flag,
      });
   case LTL_SEQ_FOLLOW:
      {
         // If f had an abort_leaf (accept_on on follow), !(c || follow)
         // becomes reject_on(c, impl) which we build via DFA + cons.
         int nc = ltl_neg(g, f.cons);
         if (f.abort_leaf >= 0) {
            // !accept_on(c, follow(d, P)) = reject_on(c, impl(d, !P))
            // On c=1, impl must fail immediately: achieved by forcing match
            // to FALSE on c=1!
            buchi_seq_dfa_t *d = clone_dfa(g->dfas[f.a]);
            for (int q = 0; q < d->nstates; q++) {
               for (int val = 0; val < d->nvals; val++) {
                  if ((val >> f.abort_leaf) & 1) {
                     d->succ[(size_t)q * d->nvals + val] = 1;
                     d->nxt[(size_t)q * d->nvals + val] = -1;
                  }
               }
            }
            int did = ltl_add_dfa(g, d);
            int not_c = ltl_atom(g, f.abort_leaf, true);
            int rcons = ltl_and(g, not_c, nc);
            return ltl_intern(g, (ltl_form_t){
               .kind = LTL_SEQ_IMPL, .a = did, .b = f.b,
               .cons = rcons, .abort_leaf = -1, .flag = true,
            });
         }
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_IMPL, .a = f.a, .b = f.b,
            .cons = nc, .abort_leaf = -1, .flag = f.flag,
         });
      }
   }
   should_not_reach_here();
}

static int ltl_accept_on(ltl_mgr_t *g, int cond_leaf, int id)
{
   int c = ltl_atom(g, cond_leaf, false);
   ltl_form_t f = g->forms[id];
   switch (f.kind) {
   case LTL_TRUE:
      return g->f_true;
   case LTL_FALSE:
      return c;
   case LTL_ATOM:
      return ltl_or(g, c, id);
   case LTL_AND:
      return ltl_and(g, ltl_accept_on(g, cond_leaf, f.a),
                     ltl_accept_on(g, cond_leaf, f.b));
   case LTL_OR:
      return ltl_or(g, ltl_accept_on(g, cond_leaf, f.a),
                    ltl_accept_on(g, cond_leaf, f.b));
   case LTL_NEXT:
      return ltl_or(g, c, ltl_next(g, ltl_accept_on(g, cond_leaf, f.a)));
   case LTL_UNTIL:
      return ltl_until(g, ltl_accept_on(g, cond_leaf, f.a),
                       ltl_or(g, c, ltl_accept_on(g, cond_leaf, f.b)));
   case LTL_RELEASE:
      return ltl_release(g, ltl_or(g, c, ltl_accept_on(g, cond_leaf, f.a)),
                         ltl_or(g, c, ltl_accept_on(g, cond_leaf, f.b)));
   case LTL_SEQ_POS:
      {
         buchi_seq_dfa_t *d = clone_dfa(g->dfas[f.a]);
         for (int q = 0; q < d->nstates; q++) {
            for (int val = 0; val < d->nvals; val++) {
               if ((val >> cond_leaf) & 1) {
                  d->succ[(size_t)q * d->nvals + val] = 1;
                  d->nxt[(size_t)q * d->nvals + val] = -1;
               }
            }
         }
         int did = ltl_add_dfa(g, d);
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = did, .b = f.b,
            .abort_leaf = -1, .flag = f.flag,
         });
      }
   case LTL_SEQ_NEG:
      {
         buchi_seq_dfa_t *d = clone_dfa(g->dfas[f.a]);
         for (int q = 0; q < d->nstates; q++) {
            for (int val = 0; val < d->nvals; val++) {
               if ((val >> cond_leaf) & 1) {
                  d->succ[(size_t)q * d->nvals + val] = 0;
                  d->nxt[(size_t)q * d->nvals + val] = -1;
               }
            }
         }
         int did = ltl_add_dfa(g, d);
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_NEG, .a = did, .b = f.b,
            .abort_leaf = -1, .flag = f.flag,
         });
      }
   case LTL_SEQ_IMPL:
      {
         buchi_seq_dfa_t *d = clone_dfa(g->dfas[f.a]);
         for (int q = 0; q < d->nstates; q++) {
            for (int val = 0; val < d->nvals; val++) {
               if ((val >> cond_leaf) & 1) {
                  d->succ[(size_t)q * d->nvals + val] = 0;
                  d->nxt[(size_t)q * d->nvals + val] = -1;
               }
            }
         }
         int did = ltl_add_dfa(g, d);
         int ac = ltl_accept_on(g, cond_leaf, f.cons);
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_IMPL, .a = did, .b = f.b,
            .cons = ac, .abort_leaf = -1, .flag = f.flag,
         });
      }
   case LTL_SEQ_FOLLOW:
      {
         int ac = ltl_accept_on(g, cond_leaf, f.cons);
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_FOLLOW, .a = f.a, .b = f.b,
            .cons = ac, .abort_leaf = cond_leaf, .flag = f.flag,
         });
      }
   }
   should_not_reach_here();
}

static int ltl_reject_on(ltl_mgr_t *g, int cond_leaf, int id)
{
   return ltl_neg(g, ltl_accept_on(g, cond_leaf, ltl_neg(g, id)));
}

// ---------------------------------------------------------------------------
// SVA AST -> NNF LTL compiler

static int64_t ltl_bound(vlog_node_t v, const loc_t *loc)
{
   if (vlog_kind(v) == V_DOLLAR)
      return -1;
   int64_t val;
   if (!vlog_get_const(v, &val) || val < 0)
      fatal_ltl(loc, "non-constant or negative SVA bound in LTL property");
   return val;
}

static bool ltl_is_seq_expr(vlog_node_t v)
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
   case V_SVA_CLOCKED:
      return vlog_params(v) > 0 && ltl_is_seq_expr(vlog_param(v, 0));
   case V_SVA_AND:
   case V_SVA_OR:
      return vlog_params(v) == 2
         && ltl_is_seq_expr(vlog_param(v, 0))
         && ltl_is_seq_expr(vlog_param(v, 1));
   default:
      return false;
   }
}

static int compile_ltl(ltl_mgr_t *g, vlog_node_t v)
{
   if (vlog_kind(v) != V_SVA_OP) {
      int leaf = g->leaf_fn(g->user, v);
      return ltl_atom(g, leaf, false);
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   if (op == V_SVA_CLOCKED)
      return compile_ltl(g, vlog_param(v, 0));

   switch (op) {
   case V_SVA_NOT:
      return ltl_neg(g, compile_ltl(g, vlog_param(v, 0)));

   case V_SVA_AND:
      if (ltl_is_seq_expr(v)) {
         int did = ltl_add_dfa(g, g->seq_fn(g->user, v));
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = did, .b = g->dfas[did]->start,
            .abort_leaf = -1, .flag = false,
         });
      }
      return ltl_and(g, compile_ltl(g, vlog_param(v, 0)),
                     compile_ltl(g, vlog_param(v, 1)));

   case V_SVA_OR:
      if (ltl_is_seq_expr(v)) {
         int did = ltl_add_dfa(g, g->seq_fn(g->user, v));
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = did, .b = g->dfas[did]->start,
            .abort_leaf = -1, .flag = false,
         });
      }
      return ltl_or(g, compile_ltl(g, vlog_param(v, 0)),
                    compile_ltl(g, vlog_param(v, 1)));

   case V_SVA_IMPLIES:
      {
         int a = compile_ltl(g, vlog_param(v, 0));
         int b = compile_ltl(g, vlog_param(v, 1));
         return ltl_or(g, ltl_neg(g, a), b);
      }

   case V_SVA_IFF:
      {
         int a = compile_ltl(g, vlog_param(v, 0));
         int b = compile_ltl(g, vlog_param(v, 1));
         return ltl_and(g, ltl_or(g, ltl_neg(g, a), b),
                        ltl_or(g, ltl_neg(g, b), a));
      }

   case V_SVA_IF:
      {
         int c = g->leaf_fn(g->user, vlog_value(v));
         int pt = compile_ltl(g, vlog_param(v, 0));
         int p1 = ltl_or(g, ltl_atom(g, c, true), pt);
         if (np > 1) {
            int pf = compile_ltl(g, vlog_param(v, 1));
            int p2 = ltl_or(g, ltl_atom(g, c, false), pf);
            return ltl_and(g, p1, p2);
         }
         return p1;
      }

   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
      {
         int64_t lo = 1, hi = 1;
         if (vlog_has_left(v)) {
            lo = ltl_bound(vlog_left(v), vlog_loc(v));
            hi = ltl_bound(vlog_right(v), vlog_loc(v));
         }
         if (hi < 0 || lo > hi || hi > 32)
            fatal_ltl(vlog_loc(v), "unsupported SVA nexttime range in LTL");
         int p = compile_ltl(g, vlog_param(v, 0));
         int acc = g->f_true;
         for (int64_t k = lo; k <= hi; k++) {
            int d = p;
            for (int64_t j = 0; j < k; j++)
               d = ltl_next(g, d);
            acc = ltl_and(g, acc, d);
         }
         return acc;
      }

   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
      {
         int64_t lo = 0, hi = -1;
         if (vlog_has_left(v)) {
            lo = ltl_bound(vlog_left(v), vlog_loc(v));
            hi = ltl_bound(vlog_right(v), vlog_loc(v));
         }
         if (lo > 32 || (hi >= 0 && (lo > hi || hi > 32)))
            fatal_ltl(vlog_loc(v), "unsupported SVA always range in LTL");
         int p = compile_ltl(g, vlog_param(v, 0));
         if (hi < 0) {
            int r = ltl_release(g, g->f_false, p);
            for (int64_t j = 0; j < lo; j++)
               r = ltl_next(g, r);
            return r;
         }
         int acc = g->f_true;
         for (int64_t k = lo; k <= hi; k++) {
            int d = p;
            for (int64_t j = 0; j < k; j++)
               d = ltl_next(g, d);
            acc = ltl_and(g, acc, d);
         }
         return acc;
      }

   case V_SVA_EVENTUALLY:
   case V_SVA_S_EVENTUALLY:
      {
         int64_t lo = 0, hi = -1;
         if (vlog_has_left(v)) {
            lo = ltl_bound(vlog_left(v), vlog_loc(v));
            hi = ltl_bound(vlog_right(v), vlog_loc(v));
         }
         if (lo > 32 || (hi >= 0 && (lo > hi || hi > 32)))
            fatal_ltl(vlog_loc(v), "unsupported SVA eventually range in LTL");
         int p = compile_ltl(g, vlog_param(v, 0));
         if (hi < 0) {
            int r = ltl_until(g, g->f_true, p);
            for (int64_t j = 0; j < lo; j++)
               r = ltl_next(g, r);
            return r;
         }
         int acc = g->f_false;
         for (int64_t k = lo; k <= hi; k++) {
            int d = p;
            for (int64_t j = 0; j < k; j++)
               d = ltl_next(g, d);
            acc = ltl_or(g, acc, d);
         }
         return acc;
      }

   case V_SVA_S_UNTIL:
      return ltl_until(g, compile_ltl(g, vlog_param(v, 0)),
                       compile_ltl(g, vlog_param(v, 1)));

   case V_SVA_S_UNTIL_WITH:
      {
         int a = compile_ltl(g, vlog_param(v, 0));
         int b = compile_ltl(g, vlog_param(v, 1));
         return ltl_until(g, a, ltl_and(g, a, b));
      }

   case V_SVA_UNTIL:
      {
         // Weak until: a W b == b R (a || b)
         int a = compile_ltl(g, vlog_param(v, 0));
         int b = compile_ltl(g, vlog_param(v, 1));
         return ltl_release(g, b, ltl_or(g, a, b));
      }

   case V_SVA_UNTIL_WITH:
      {
         // Weak until_with: (a && b) R a
         int a = compile_ltl(g, vlog_param(v, 0));
         int b = compile_ltl(g, vlog_param(v, 1));
         return ltl_release(g, ltl_and(g, a, b), a);
      }

   case V_SVA_STRONG:
   case V_SVA_WEAK:
      {
         vlog_node_t child = vlog_param(v, 0);
         if (vlog_kind(child) != V_SVA_OP)
            return compile_ltl(g, child);
         int did = ltl_add_dfa(g, g->seq_fn(g->user, child));
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = did, .b = g->dfas[did]->start,
            .abort_leaf = -1, .flag = (op == V_SVA_STRONG),
         });
      }

   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
      {
         vlog_node_t ante = vlog_param(v, 0);
         int cons = compile_ltl(g, vlog_param(v, 1));
         bool ov = op == V_SVA_IMPL_OVER;
         if (vlog_kind(ante) != V_SVA_OP) {
            int leaf = g->leaf_fn(g->user, ante);
            return ltl_or(g, ltl_atom(g, leaf, true),
                          ov ? cons : ltl_next(g, cons));
         }
         int did = ltl_add_dfa(g, g->seq_fn(g->user, ante));
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_IMPL, .a = did, .b = g->dfas[did]->start,
            .cons = cons, .abort_leaf = -1, .flag = ov,
         });
      }

   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      {
         vlog_node_t ante = vlog_param(v, 0);
         int cons = compile_ltl(g, vlog_param(v, 1));
         bool ov = op == V_SVA_FOLLOW_OVER;
         if (vlog_kind(ante) != V_SVA_OP) {
            int leaf = g->leaf_fn(g->user, ante);
            return ltl_and(g, ltl_atom(g, leaf, false),
                           ov ? cons : ltl_next(g, cons));
         }
         int did = ltl_add_dfa(g, g->seq_fn(g->user, ante));
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_FOLLOW, .a = did, .b = g->dfas[did]->start,
            .cons = cons, .abort_leaf = -1, .flag = ov,
         });
      }

   case V_SVA_ACCEPT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
      {
         int cl = g->leaf_fn(g->user, vlog_value(v));
         return ltl_accept_on(g, cl, compile_ltl(g, vlog_param(v, 0)));
      }

   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_REJECT_ON:
      {
         int cl = g->leaf_fn(g->user, vlog_value(v));
         return ltl_reject_on(g, cl, compile_ltl(g, vlog_param(v, 0)));
      }

   default:
      if (ltl_is_seq_expr(v)) {
         int did = ltl_add_dfa(g, g->seq_fn(g->user, v));
         return ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = did, .b = g->dfas[did]->start,
            .abort_leaf = -1, .flag = false,
         });
      }
      fatal_ltl(vlog_loc(v), "unsupported SVA operator in LTL property");
   }
}

// ---------------------------------------------------------------------------
// On-the-Fly GPVW Tableau -> Transition-Based Generalized Buchi Automaton

static int get_acc_id(ltl_mgr_t *g, ltl_kind_t kind, int k1, int k2, bool flag)
{
   for (int i = 0; i < g->nacc; i++) {
      if (g->acc_keys[i].kind == kind && g->acc_keys[i].k1 == k1
          && g->acc_keys[i].k2 == k2 && g->acc_keys[i].flag == flag)
         return i;
   }
   if (g->nacc >= MAX_LTL_ACC)
      fatal_ltl(g->loc, "too many liveness acceptance sets (>32)");
   int id = g->nacc++;
   g->acc_keys[id].kind = kind;
   g->acc_keys[id].k1 = k1;
   g->acc_keys[id].k2 = k2;
   g->acc_keys[id].flag = flag;
   return id;
}

typedef struct {
   int      dst;
   uint32_t acc;
} tgba_tr_t;

typedef struct {
   int       n;
   tgba_tr_t tr[MAX_TGBA_DEG];
} tgba_cell_t;

typedef struct {
   int          nstates;
   int          nvals;
   int          nacc;
   fset_t       oblig[MAX_TGBA_STATES];
   tgba_cell_t *cells;   // nstates * nvals
} tgba_t;

static int tgba_find_or_add(tgba_t *t, fset_t ob, const loc_t *loc)
{
   for (int i = 0; i < t->nstates; i++)
      if (fset_eq(t->oblig[i], ob))
         return i;
   if (t->nstates >= MAX_TGBA_STATES)
      fatal_ltl(loc, "Buchi tableau exceeded state limit (256)");
   int id = t->nstates++;
   t->oblig[id] = ob;
   return id;
}

static void tgba_add_tr(tgba_cell_t *cell, int dst, uint32_t acc,
                        const loc_t *loc)
{
   for (int i = 0; i < cell->n; i++) {
      if (cell->tr[i].dst == dst) {
         if ((cell->tr[i].acc & acc) == acc)
            return;  // subsumed by existing
         if ((acc & cell->tr[i].acc) == cell->tr[i].acc) {
            cell->tr[i].acc = acc;
            return;
         }
      }
   }
   if (cell->n >= MAX_TGBA_DEG)
      fatal_ltl(loc, "Buchi transition degree exceeded");
   cell->tr[cell->n].dst = dst;
   cell->tr[cell->n].acc = acc;
   cell->n++;
}

typedef struct {
   fset_t   next_ob;
   uint32_t deferred;
} exp_out_t;

typedef struct {
   exp_out_t *items;
   int        n, cap;
} exp_list_t;

static void exp_list_add(exp_list_t *list, fset_t next_ob, uint32_t deferred)
{
   for (int i = 0; i < list->n; i++) {
      if (fset_eq(list->items[i].next_ob, next_ob)) {
         // Smaller deferred bitmask (fewer deferred eventualities) dominates!
         if ((list->items[i].deferred & deferred) == list->items[i].deferred)
            return;
         if ((deferred & list->items[i].deferred) == deferred) {
            list->items[i].deferred = deferred;
            return;
         }
      }
   }
   if (list->n == list->cap) {
      int cap = list->cap ? list->cap * 2 : 8;
      list->items = xrealloc_array(list->items, cap, sizeof(exp_out_t));
      list->cap = cap;
   }
   list->items[list->n].next_ob = next_ob;
   list->items[list->n].deferred = deferred;
   list->n++;
}

static void expand_oblig(ltl_mgr_t *g, int val, fset_t todo, fset_t done,
                         fset_t next_ob, uint32_t deferred, exp_list_t *out)
{
   int fid = fset_first(todo);
   if (fid < 0) {
      exp_list_add(out, next_ob, deferred);
      return;
   }
   todo = fset_del(todo, fid);
   if (fset_has(done, fid)) {
      expand_oblig(g, val, todo, done, next_ob, deferred, out);
      return;
   }
   done = fset_add(done, fid);

   ltl_form_t f = g->forms[fid];
   switch (f.kind) {
   case LTL_TRUE:
      expand_oblig(g, val, todo, done, next_ob, deferred, out);
      return;

   case LTL_FALSE:
      return;

   case LTL_ATOM:
      {
         bool bit = ((val >> f.a) & 1) != 0;
         if (f.flag ? bit : !bit)
            return;
         expand_oblig(g, val, todo, done, next_ob, deferred, out);
         return;
      }

   case LTL_AND:
      todo = fset_add(fset_add(todo, f.a), f.b);
      expand_oblig(g, val, todo, done, next_ob, deferred, out);
      return;

   case LTL_OR:
      expand_oblig(g, val, fset_add(todo, f.a), done, next_ob, deferred, out);
      expand_oblig(g, val, fset_add(todo, f.b), done, next_ob, deferred, out);
      return;

   case LTL_NEXT:
      next_ob = fset_add(next_ob, f.a);
      expand_oblig(g, val, todo, done, next_ob, deferred, out);
      return;

   case LTL_UNTIL:
      {
         int aid = get_acc_id(g, LTL_UNTIL, fid, 0, false);
         // Branch 1: fulfill b now
         expand_oblig(g, val, fset_add(todo, f.b), done, next_ob, deferred,
                      out);
         // Branch 2: require a now and defer (a U b) to next tick
         expand_oblig(g, val, fset_add(todo, f.a), done,
                      fset_add(next_ob, fid), deferred | (1u << aid), out);
         return;
      }

   case LTL_RELEASE:
      // Branch 1: a && b now (released)
      expand_oblig(g, val, fset_add(fset_add(todo, f.a), f.b), done,
                   next_ob, deferred, out);
      // Branch 2: b now and continue (a R b) next tick
      expand_oblig(g, val, fset_add(todo, f.b), done,
                   fset_add(next_ob, fid), deferred, out);
      return;

   case LTL_SEQ_POS:
      {
         if (f.abort_leaf >= 0 && ((val >> f.abort_leaf) & 1)) {
            expand_oblig(g, val, todo, done, next_ob, deferred, out);
            return;
         }
         buchi_seq_dfa_t *d = g->dfas[f.a];
         size_t idx = (size_t)f.b * d->nvals + val;
         if (d->succ[idx]) {
            expand_oblig(g, val, todo, done, next_ob, deferred, out);
            return;
         }
         int nxt = d->nxt[idx];
         if (nxt < 0)
            return;
         int nf = ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_POS, .a = f.a, .b = nxt,
            .abort_leaf = f.abort_leaf, .flag = f.flag,
         });
         uint32_t def = deferred;
         if (f.flag) {
            int aid = get_acc_id(g, LTL_SEQ_POS, f.a, 0, true);
            def |= 1u << aid;
         }
         expand_oblig(g, val, todo, done, fset_add(next_ob, nf), def, out);
         return;
      }

   case LTL_SEQ_NEG:
      {
         if (f.abort_leaf >= 0 && ((val >> f.abort_leaf) & 1)) {
            expand_oblig(g, val, todo, done, next_ob, deferred, out);
            return;
         }
         buchi_seq_dfa_t *d = g->dfas[f.a];
         size_t idx = (size_t)f.b * d->nvals + val;
         if (d->succ[idx])
            return;
         int nxt = d->nxt[idx];
         if (nxt < 0) {
            expand_oblig(g, val, todo, done, next_ob, deferred, out);
            return;
         }
         int nf = ltl_intern(g, (ltl_form_t){
            .kind = LTL_SEQ_NEG, .a = f.a, .b = nxt,
            .abort_leaf = f.abort_leaf, .flag = f.flag,
         });
         uint32_t def = deferred;
         if (f.flag) {
            int aid = get_acc_id(g, LTL_SEQ_NEG, f.a, 0, true);
            def |= 1u << aid;
         }
         expand_oblig(g, val, todo, done, fset_add(next_ob, nf), def, out);
         return;
      }

   case LTL_SEQ_IMPL:
      {
         buchi_seq_dfa_t *d = g->dfas[f.a];
         size_t idx = (size_t)f.b * d->nvals + val;
         fset_t nt = todo;
         fset_t no = next_ob;
         if (d->succ[idx])
            nt = fset_add(nt, f.flag ? f.cons : ltl_next(g, f.cons));
         int nxt = d->nxt[idx];
         if (nxt >= 0) {
            int nf = ltl_intern(g, (ltl_form_t){
               .kind = LTL_SEQ_IMPL, .a = f.a, .b = nxt,
               .cons = f.cons, .abort_leaf = -1, .flag = f.flag,
            });
            no = fset_add(no, nf);
         }
         expand_oblig(g, val, nt, done, no, deferred, out);
         return;
      }

   case LTL_SEQ_FOLLOW:
      {
         if (f.abort_leaf >= 0 && ((val >> f.abort_leaf) & 1)) {
            expand_oblig(g, val, todo, done, next_ob, deferred, out);
            return;
         }
         buchi_seq_dfa_t *d = g->dfas[f.a];
         size_t idx = (size_t)f.b * d->nvals + val;
         if (d->succ[idx]) {
            int cf = f.flag ? f.cons : ltl_next(g, f.cons);
            expand_oblig(g, val, fset_add(todo, cf), done, next_ob, deferred,
                         out);
         }
         int nxt = d->nxt[idx];
         if (nxt >= 0) {
            int nf = ltl_intern(g, (ltl_form_t){
               .kind = LTL_SEQ_FOLLOW, .a = f.a, .b = nxt,
               .cons = f.cons, .abort_leaf = f.abort_leaf, .flag = f.flag,
            });
            int aid = get_acc_id(g, LTL_SEQ_FOLLOW, f.a, f.cons, f.flag);
            expand_oblig(g, val, todo, done, fset_add(next_ob, nf),
                         deferred | (1u << aid), out);
         }
         return;
      }
   }
}

static tgba_t *build_tgba(ltl_mgr_t *g, int root_formula)
{
   tgba_t *t = xcalloc(sizeof(tgba_t));
   t->nvals = g->nvals;
   t->cells = xcalloc_array((size_t)MAX_TGBA_STATES * g->nvals,
                            sizeof(tgba_cell_t));

   fset_t init = fset_add(fset_empty(), root_formula);
   (void)tgba_find_or_add(t, init, g->loc);

   // Pass 1: discover all reachable states and acceptance keys, storing
   // raw deferred masks in tr.acc temporarily.
   for (int s = 0; s < t->nstates; s++) {
      for (int val = 0; val < g->nvals; val++) {
         exp_list_t list = {};
         expand_oblig(g, val, t->oblig[s], fset_empty(), fset_empty(), 0,
                      &list);
         tgba_cell_t *cell = &t->cells[(size_t)s * g->nvals + val];
         // Check if an empty-obligation (TRUE_SINK) with deferred==0 exists
         bool dom_true = false;
         for (int i = 0; i < list.n; i++) {
            if (fset_is_empty(list.items[i].next_ob)
                && list.items[i].deferred == 0) {
               int dst = tgba_find_or_add(t, fset_empty(), g->loc);
               cell->n = 1;
               cell->tr[0].dst = dst;
               cell->tr[0].acc = ~0u;
               dom_true = true;
               break;
            }
         }
         if (!dom_true) {
            for (int i = 0; i < list.n; i++) {
               int dst = tgba_find_or_add(t, list.items[i].next_ob, g->loc);
               // Temporarily store ~deferred; we finalize with all_acc below.
               tgba_add_tr(cell, dst, ~list.items[i].deferred, g->loc);
            }
         }
         free(list.items);
      }
   }

   t->nacc = g->nacc;
   uint32_t all_acc = t->nacc == 32 ? 0xffffffffu : ((1u << t->nacc) - 1u);
   for (int s = 0; s < t->nstates; s++) {
      for (int val = 0; val < g->nvals; val++) {
         tgba_cell_t *cell = &t->cells[(size_t)s * g->nvals + val];
         for (int i = 0; i < cell->n; i++)
            cell->tr[i].acc &= all_acc;
      }
   }
   return t;
}

// ---------------------------------------------------------------------------
// Tarjan SCC analysis -> Weak/Co-Buchi classification & dead-state pruning

typedef enum {
   SCC_TRANSIENT = 0,
   SCC_NO_ACC,
   SCC_ALL_ACC,
   SCC_MIXED,
} scc_kind_t;

typedef struct {
   int        nscc;
   int        scc_of[MAX_TGBA_STATES];
   scc_kind_t scc_kind[MAX_TGBA_STATES];
   bool       can_reach_acc[MAX_TGBA_STATES];
   bool       is_weak;
} scc_info_t;

typedef struct {
   tgba_t *t;
   int     idx[MAX_TGBA_STATES];
   int     low[MAX_TGBA_STATES];
   bool    onstack[MAX_TGBA_STATES];
   int     stack[MAX_TGBA_STATES];
   int     sp;
   int     timer;
   scc_info_t *info;
} tarjan_t;

static void tarjan_dfs(tarjan_t *tj, int u)
{
   tj->idx[u] = tj->low[u] = ++tj->timer;
   tj->stack[tj->sp++] = u;
   tj->onstack[u] = true;

   bool seen[MAX_TGBA_STATES] = { false };
   for (int val = 0; val < tj->t->nvals; val++) {
      tgba_cell_t *cell = &tj->t->cells[(size_t)u * tj->t->nvals + val];
      for (int k = 0; k < cell->n; k++) {
         int v = cell->tr[k].dst;
         if (seen[v])
            continue;
         seen[v] = true;
         if (tj->idx[v] == 0) {
            tarjan_dfs(tj, v);
            if (tj->low[v] < tj->low[u])
               tj->low[u] = tj->low[v];
         }
         else if (tj->onstack[v] && tj->idx[v] < tj->low[u]) {
            tj->low[u] = tj->idx[v];
         }
      }
   }

   if (tj->low[u] == tj->idx[u]) {
      int cid = tj->info->nscc++;
      for (;;) {
         int w = tj->stack[--tj->sp];
         tj->onstack[w] = false;
         tj->info->scc_of[w] = cid;
         if (w == u)
            break;
      }
   }
}

static void analyze_sccs(tgba_t *t, scc_info_t *info)
{
   memset(info, 0, sizeof(*info));
   tarjan_t tj = { .t = t, .info = info };
   for (int s = 0; s < t->nstates; s++)
      info->scc_of[s] = -1;
   for (int s = 0; s < t->nstates; s++)
      if (tj.idx[s] == 0)
         tarjan_dfs(&tj, s);

   uint32_t all_acc = t->nacc == 32 ? 0xffffffffu : ((1u << t->nacc) - 1u);
   bool has_edge[MAX_TGBA_STATES] = { false };
   bool all_full[MAX_TGBA_STATES];
   uint32_t union_acc[MAX_TGBA_STATES] = { 0 };
   for (int c = 0; c < info->nscc; c++)
      all_full[c] = true;

   for (int s = 0; s < t->nstates; s++) {
      int cs = info->scc_of[s];
      for (int val = 0; val < t->nvals; val++) {
         tgba_cell_t *cell = &t->cells[(size_t)s * t->nvals + val];
         for (int k = 0; k < cell->n; k++) {
            int dst = cell->tr[k].dst;
            if (info->scc_of[dst] == cs) {
               has_edge[cs] = true;
               union_acc[cs] |= cell->tr[k].acc;
               if (cell->tr[k].acc != all_acc)
                  all_full[cs] = false;
            }
         }
      }
   }

   info->is_weak = true;
   for (int c = 0; c < info->nscc; c++) {
      if (!has_edge[c])
         info->scc_kind[c] = SCC_TRANSIENT;
      else if (all_full[c])
         info->scc_kind[c] = SCC_ALL_ACC;
      else if (union_acc[c] != all_acc)
         info->scc_kind[c] = SCC_NO_ACC;
      else {
         info->scc_kind[c] = SCC_MIXED;
         info->is_weak = false;
      }
   }

   // Backward reachability to accepting SCCs (SCC_ALL_ACC or SCC_MIXED)
   for (int s = 0; s < t->nstates; s++) {
      scc_kind_t k = info->scc_kind[info->scc_of[s]];
      info->can_reach_acc[s] = (k == SCC_ALL_ACC || k == SCC_MIXED);
   }
   bool changed = true;
   while (changed) {
      changed = false;
      for (int s = 0; s < t->nstates; s++) {
         if (info->can_reach_acc[s])
            continue;
         for (int val = 0; val < t->nvals && !info->can_reach_acc[s]; val++) {
            tgba_cell_t *cell = &t->cells[(size_t)s * t->nvals + val];
            for (int k = 0; k < cell->n; k++) {
               if (info->can_reach_acc[cell->tr[k].dst]) {
                  info->can_reach_acc[s] = true;
                  changed = true;
                  break;
               }
            }
         }
      }
   }
}

// ---------------------------------------------------------------------------
// RTLIL Emission Helpers

static rtlil_sig_t b_c0(rtlil_mod_t *m) { return rtlil_sig_zero(m, 1); }
static rtlil_sig_t b_c1(rtlil_mod_t *m) { return rtlil_sig_one(m, 1); }

static bool b_is0(rtlil_sig_t s)
{
   return s.width == 1 && s.bits[0].is_const && s.bits[0].cval == RTLIL_CONST_0;
}

static bool b_is1(rtlil_sig_t s)
{
   return s.width == 1 && s.bits[0].is_const && s.bits[0].cval == RTLIL_CONST_1;
}

static rtlil_sig_t b_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (b_is0(a) || b_is0(b)) return b_c0(m);
   if (b_is1(a)) return b;
   if (b_is1(b)) return a;
   return rtlil_binop(m, "$logic_and", a, b, 1, false, false);
}

static rtlil_sig_t b_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (b_is1(a) || b_is1(b)) return b_c1(m);
   if (b_is0(a)) return b;
   if (b_is0(b)) return a;
   return rtlil_binop(m, "$logic_or", a, b, 1, false, false);
}

static rtlil_sig_t b_not(rtlil_mod_t *m, rtlil_sig_t a)
{
   if (b_is0(a)) return b_c1(m);
   if (b_is1(a)) return b_c0(m);
   return rtlil_not(m, a);
}

static rtlil_sig_t b_synth_truth(rtlil_mod_t *m, rtlil_sig_t *leaf_sigs,
                                 const uint8_t *table, int level)
{
   const int n = 1 << (level + 1);
   bool all0 = true, all1 = true;
   for (int i = 0; i < n; i++) {
      if (table[i]) all0 = false;
      else all1 = false;
   }
   if (all0) return b_c0(m);
   if (all1) return b_c1(m);
   if (level < 0) return table[0] ? b_c1(m) : b_c0(m);

   const int half = 1 << level;
   rtlil_sig_t low = b_synth_truth(m, leaf_sigs, table, level - 1);
   rtlil_sig_t high = b_synth_truth(m, leaf_sigs, table + half, level - 1);
   if (low.width == 1 && high.width == 1 && low.bits[0].is_const
       && high.bits[0].is_const && low.bits[0].cval == high.bits[0].cval)
      return low;
   return rtlil_mux(m, leaf_sigs[level], high, low);
}

static rtlil_sig_t b_reg_global_ff(rtlil_mod_t *m, rtlil_sig_t d, uint64_t init)
{
   rtlil_wire_t *w = rtlil_add_wire(m, NULL, d.width, RTLIL_PORT_NONE);
   rtlil_wire_set_init(w, rtlil_sig_const(m, d.width, init));
   rtlil_sig_t q = rtlil_sig_from_wire(m, w);
   rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
   rtlil_cell_param_int(c, "WIDTH", d.width);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

static int ceil_log2(int n)
{
   int w = 1;
   while ((1 << w) < n)
      w++;
   return w;
}

static char *buchi_loc_attr(const loc_t *loc)
{
   if (loc == NULL || loc_invalid_p(loc))
      return NULL;
   const char *file = loc_file_str(loc);
   if (file != NULL)
      return xasprintf("%s:%u", file, loc->first_line);
   else
      return xasprintf("%u", loc->first_line);
}

static bool parse_evc(vlog_node_t evc, vlog_node_t *clk_expr, bool *rising)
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
   return true;
}

// ---------------------------------------------------------------------------
// Public Entry Point

bool sva_buchi_emit(rtlil_mod_t *m, synth_ctx_t *ctx,
                    vlog_node_t directive, vlog_node_t body,
                    vlog_node_t disable, temp_directive_t dir,
                    int didx, int nleaves, vlog_node_t *leaves,
                    vlog_node_t clk_expr, bool clk_rising,
                    bool multiclock, int nclks, int root_clk,
                    vlog_node_t *clks, int *leaf_edge_clk,
                    int *leaf_clk_domain,
                    buchi_seq_fn_t seq_fn, buchi_leaf_fn_t leaf_fn,
                    void *user)
{
   if (dir == TEMP_COVER || dir == TEMP_COVER_SEQ)
      fatal_at(vlog_loc(directive),
               "sorry, cover of infinite liveness SVA property is not "
               "synthesizable for formal");

   const int nvals = 1 << nleaves;
   ltl_mgr_t mgr;
   ltl_mgr_init(&mgr, nleaves, nvals, seq_fn, leaf_fn, user,
                vlog_loc(directive));

   int prop_f = compile_ltl(&mgr, body);
   if (disable != NULL) {
      int dis_leaf = leaf_fn(user, disable);
      prop_f = ltl_accept_on(&mgr, dis_leaf, prop_f);
   }

   // Note: `leaf_fn` may have added `disable` leaf (which must already be
   // registered in caller's leaf table before calling sva_buchi_emit!).
   const bool is_assume = (dir == TEMP_ASSUME || dir == TEMP_RESTRICT);
   int target_f;
   if (is_assume) {
      // Fairness assumption: G (prop_f)
      target_f = ltl_release(&mgr, mgr.f_false, prop_f);
   }
   else {
      // Assert property: counterexample language is !(G prop_f) == F (!prop_f)
      target_f = ltl_until(&mgr, mgr.f_true, ltl_neg(&mgr, prop_f));
   }

   tgba_t *tgba = build_tgba(&mgr, target_f);
   scc_info_t scc;
   analyze_sccs(tgba, &scc);

   // Prune states that cannot reach any accepting SCC and compact state IDs.
   int remap[MAX_TGBA_STATES];
   int ns = 0;
   for (int s = 0; s < tgba->nstates; s++)
      remap[s] = scc.can_reach_acc[s] ? ns++ : -1;

   char cname[64], oname[64];
   char *src = buchi_loc_attr(vlog_loc(directive));

   // Degenerate case: initial state cannot reach any accepting SCC!
   // For assert: property is tautologically TRUE (no counterexample exists).
   // For assume: fairness is unsatisfiable (emit $fair(0)).
   if (remap[0] < 0) {
      if (is_assume) {
         snprintf(cname, sizeof(cname), "sva_%d_fair", didx);
         snprintf(oname, sizeof(oname), "formal_fair_%d", didx);
         rtlil_cell_set_src(rtlil_fair(m, cname, b_c0(m), b_c1(m)), src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_connect(bc, "A", b_c0(m));
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      else {
         snprintf(cname, sizeof(cname), "sva_%d_live", didx);
         snprintf(oname, sizeof(oname), "formal_live_%d", didx);
         rtlil_cell_set_src(rtlil_live(m, cname, b_c1(m), b_c1(m)), src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_connect(bc, "A", b_c1(m));
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      free(src);
      free(tgba->cells);
      free(tgba);
      ltl_mgr_free(&mgr);
      return true;
   }

   // Clock / multiclock setup
   rtlil_sig_t clk = { 0, NULL };
   rtlil_sig_t *edge_sig = NULL;
   rtlil_sig_t any_edge = b_c0(m);
   if (multiclock) {
      edge_sig = xcalloc_array(nclks, sizeof(rtlil_sig_t));
      for (int c = 0; c < nclks; c++) {
         vlog_node_t ce = NULL;
         bool cr = true;
         if (!parse_evc(clks[c], &ce, &cr))
            fatal_at(vlog_loc(directive),
                     "sorry, unsupported clocking event in LTL property");
         rtlil_sig_t cs = synth_vlog_expr(m, ce, ctx);
         if (cs.width != 1)
            cs = rtlil_sig_bool(m, cs);
         rtlil_sig_t prev = b_reg_global_ff(m, cs, cr ? 1 : 0);
         edge_sig[c] = cr ? b_and(m, cs, b_not(m, prev))
                          : b_and(m, b_not(m, cs), prev);
         any_edge = b_or(m, any_edge, edge_sig[c]);
      }
   }
   else {
      clk = synth_vlog_expr(m, clk_expr, ctx);
      if (clk.width != 1)
         fatal_at(vlog_loc(clk_expr), "formal synthesis: SVA clock must be one bit");
   }

   // Synthesize leaf signals
   rtlil_sig_t *leaf_sigs = xcalloc_array(nleaves > 0 ? nleaves : 1,
                                          sizeof(rtlil_sig_t));
   for (int i = 0; i < nleaves; i++) {
      if (leaf_edge_clk != NULL && leaf_edge_clk[i] >= 0) {
         leaf_sigs[i] = edge_sig[leaf_edge_clk[i]];
      }
      else {
         if (leaf_clk_domain != NULL)
            synth_ctx_set_vlog_clock(ctx, leaf_clk_domain[i]);
         rtlil_sig_t raw = synth_vlog_expr(m, leaves[i], ctx);
         synth_ctx_set_vlog_clock(ctx, 0);
         if (raw.width != 1)
            raw = rtlil_sig_bool(m, raw);
         leaf_sigs[i] = multiclock ? b_reg_global_ff(m, raw, 0) : raw;
      }
   }

   // Compute maximum branching degree after dead-state pruning
   int max_deg = 1;
   for (int s = 0; s < tgba->nstates; s++) {
      if (remap[s] < 0)
         continue;
      for (int val = 0; val < nvals; val++) {
         tgba_cell_t *cell = &tgba->cells[(size_t)s * nvals + val];
         int deg = 0;
         for (int k = 0; k < cell->n; k++)
            if (remap[cell->tr[k].dst] >= 0)
               deg++;
         if (deg > max_deg)
            max_deg = deg;
      }
   }

   const int dead_id = ns;
   const int sw = ceil_log2(ns + 1);
   const int nacc = tgba->nacc;

   char stname[64];
   snprintf(stname, sizeof(stname), "buchi_%d_st", didx);
   rtlil_wire_t *stw = rtlil_add_wire(m, stname, sw, RTLIL_PORT_NONE);
   rtlil_wire_set_init(stw, rtlil_sig_const(m, sw, (uint64_t)remap[0]));
   rtlil_sig_t st_q = rtlil_sig_from_wire(m, stw);

   int cbits = max_deg > 1 ? ceil_log2(max_deg) : 0;
   rtlil_sig_t choice = cbits > 0 ? rtlil_anyseq(m, cbits) : b_c0(m);

   const bool use_weak_live = !is_assume && scc.is_weak;

   // Build per-state next-state (and acceptance mask when not weak)
   rtlil_sig_t *st_next_by_s = xcalloc_array(ns, sizeof(rtlil_sig_t));
   rtlil_sig_t *acc_by_s = NULL;
   if (!use_weak_live && nacc > 0)
      acc_by_s = xcalloc_array(ns, sizeof(rtlil_sig_t));

   uint8_t *tbl = xcalloc_array(nvals, sizeof(uint8_t));

   for (int orig_s = 0; orig_s < tgba->nstates; orig_s++) {
      int s = remap[orig_s];
      if (s < 0)
         continue;

      // Determine max degree specifically for state orig_s
      int s_max_deg = 0;
      for (int val = 0; val < nvals; val++) {
         tgba_cell_t *cell = &tgba->cells[(size_t)orig_s * nvals + val];
         int deg = 0;
         for (int k = 0; k < cell->n; k++)
            if (remap[cell->tr[k].dst] >= 0)
               deg++;
         if (deg > s_max_deg)
            s_max_deg = deg;
      }
      if (s_max_deg == 0) {
         st_next_by_s[s] = rtlil_sig_const(m, sw, (uint64_t)dead_id);
         if (acc_by_s != NULL)
            acc_by_s[s] = rtlil_sig_zero(m, nacc);
         continue;
      }

      rtlil_sig_t next_c[MAX_TGBA_DEG];
      rtlil_sig_t acc_c[MAX_TGBA_DEG];
      for (int c = 0; c < s_max_deg; c++) {
         // Synthesize each bit of next state for choice index c
         rtlil_sig_t bits[16];
         for (int b = 0; b < sw; b++) {
            for (int val = 0; val < nvals; val++) {
               tgba_cell_t *cell = &tgba->cells[(size_t)orig_s * nvals + val];
               int dst = dead_id;
               int idx = 0;
               for (int k = 0; k < cell->n; k++) {
                  if (remap[cell->tr[k].dst] >= 0) {
                     if (idx == c) {
                        dst = remap[cell->tr[k].dst];
                        break;
                     }
                     idx++;
                  }
               }
               tbl[val] = (dst >> b) & 1;
            }
            // Note: rtlil_sig_concat takes parts[0] as MSB!
            bits[sw - 1 - b] = nleaves > 0
               ? b_synth_truth(m, leaf_sigs, tbl, nleaves - 1)
               : (tbl[0] ? b_c1(m) : b_c0(m));
         }
         next_c[c] = sw == 1 ? bits[0] : rtlil_sig_concat(m, bits, sw);

         if (acc_by_s != NULL) {
            rtlil_sig_t abits[MAX_LTL_ACC];
            for (int a = 0; a < nacc; a++) {
               for (int val = 0; val < nvals; val++) {
                  tgba_cell_t *cell = &tgba->cells[(size_t)orig_s * nvals + val];
                  uint32_t amask = 0;
                  int idx = 0;
                  for (int k = 0; k < cell->n; k++) {
                     if (remap[cell->tr[k].dst] >= 0) {
                        if (idx == c) {
                           amask = cell->tr[k].acc;
                           break;
                        }
                        idx++;
                     }
                  }
                  tbl[val] = (amask >> a) & 1;
               }
               abits[nacc - 1 - a] = nleaves > 0
                  ? b_synth_truth(m, leaf_sigs, tbl, nleaves - 1)
                  : (tbl[0] ? b_c1(m) : b_c0(m));
            }
            acc_c[c] = nacc == 1 ? abits[0] : rtlil_sig_concat(m, abits, nacc);
         }
      }

      if (s_max_deg == 1 && cbits == 0) {
         st_next_by_s[s] = next_c[0];
         if (acc_by_s != NULL)
            acc_by_s[s] = acc_c[0];
      }
      else {
         rtlil_sig_t cur_n = rtlil_sig_const(m, sw, (uint64_t)dead_id);
         rtlil_sig_t cur_a = acc_by_s != NULL ? rtlil_sig_zero(m, nacc)
                                              : b_c0(m);
         for (int c = s_max_deg - 1; c >= 0; c--) {
            rtlil_sig_t eq = rtlil_binop(m, "$eq", choice,
                                         rtlil_sig_const(m, cbits, (uint64_t)c),
                                         1, false, false);
            cur_n = rtlil_mux(m, eq, next_c[c], cur_n);
            if (acc_by_s != NULL)
               cur_a = rtlil_mux(m, eq, acc_c[c], cur_a);
         }
         st_next_by_s[s] = cur_n;
         if (acc_by_s != NULL)
            acc_by_s[s] = cur_a;
      }
   }

   // Mux across st_q (DEAD defaults to DEAD and acc = 0)
   rtlil_sig_t st_next = rtlil_sig_const(m, sw, (uint64_t)dead_id);
   rtlil_sig_t acc_vec = acc_by_s != NULL ? rtlil_sig_zero(m, nacc) : b_c0(m);
   for (int s = ns - 1; s >= 0; s--) {
      rtlil_sig_t eq = rtlil_binop(m, "$eq", st_q,
                                   rtlil_sig_const(m, sw, (uint64_t)s),
                                   1, false, false);
      st_next = rtlil_mux(m, eq, st_next_by_s[s], st_next);
      if (acc_by_s != NULL)
         acc_vec = rtlil_mux(m, eq, acc_by_s[s], acc_vec);
   }

   // Register st_q
   if (multiclock) {
      rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
      rtlil_cell_param_int(c, "WIDTH", sw);
      rtlil_cell_connect(c, "D", rtlil_mux(m, any_edge, st_next, st_q));
      rtlil_cell_connect(c, "Q", st_q);
   }
   else {
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(c, "WIDTH", sw);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1, clk_rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", clk);
      rtlil_cell_connect(c, "D", st_next);
      rtlil_cell_connect(c, "Q", st_q);
   }

   rtlil_sig_t not_dead = rtlil_binop(m, "$ne", st_next,
                                      rtlil_sig_const(m, sw, (uint64_t)dead_id),
                                      1, false, false);

   if (use_weak_live) {
      // Weak/Co-Buchi TGBA: accepting iff F G (st_q in SCC_ALL_ACC && !DEAD).
      // Emit pure $live(!in_acc_scc, 1'1) — ZERO $fair cells!
      rtlil_sig_t in_acc = b_c0(m);
      for (int orig_s = 0; orig_s < tgba->nstates; orig_s++) {
         int s = remap[orig_s];
         if (s < 0)
            continue;
         if (scc.scc_kind[scc.scc_of[orig_s]] == SCC_ALL_ACC) {
            rtlil_sig_t eq = rtlil_binop(m, "$eq", st_q,
                                         rtlil_sig_const(m, sw, (uint64_t)s),
                                         1, false, false);
            in_acc = b_or(m, in_acc, eq);
         }
      }
      in_acc = b_and(m, in_acc, not_dead);
      rtlil_sig_t live_sig = b_not(m, in_acc);

      snprintf(cname, sizeof(cname), "sva_%d_live", didx);
      snprintf(oname, sizeof(oname), "formal_live_%d", didx);
      rtlil_cell_set_src(rtlil_live(m, cname, live_sig, b_c1(m)), src);
      rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
      rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
      rtlil_cell_param_int(bc, "WIDTH", 1);
      rtlil_cell_set_src(bc, src);
      rtlil_cell_connect(bc, "A", live_sig);
      rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
   }
   else {
      // General Buchi (or fairness assumption): degeneralize nacc sets via
      // round-robin counter into a single acceptance pulse `acc_hit`.
      rtlil_sig_t acc_hit;
      if (nacc == 0) {
         acc_hit = not_dead;
      }
      else if (nacc == 1) {
         acc_hit = b_and(m, not_dead, rtlil_sig_bit(m, acc_vec, 0));
      }
      else {
         int iw = ceil_log2(nacc);
         rtlil_wire_t *iw_w = rtlil_add_wire(m, NULL, iw, RTLIL_PORT_NONE);
         rtlil_wire_set_init(iw_w, rtlil_sig_zero(m, iw));
         rtlil_sig_t idx_q = rtlil_sig_from_wire(m, iw_w);

         rtlil_sig_t cur_bit = b_c0(m);
         for (int k = nacc - 1; k >= 0; k--) {
            rtlil_sig_t eq = rtlil_binop(m, "$eq", idx_q,
                                         rtlil_sig_const(m, iw, (uint64_t)k),
                                         1, false, false);
            cur_bit = rtlil_mux(m, eq, rtlil_sig_bit(m, acc_vec, k), cur_bit);
         }
         rtlil_sig_t at_last = rtlil_binop(m, "$eq", idx_q,
                                           rtlil_sig_const(m, iw,
                                                           (uint64_t)(nacc - 1)),
                                           1, false, false);
         rtlil_sig_t all_set = rtlil_reduce_and(m, acc_vec);
         rtlil_sig_t adv = b_and(m, not_dead, cur_bit);
         acc_hit = b_or(m, b_and(m, adv, at_last),
                        b_and(m, not_dead, all_set));

         rtlil_sig_t plus1 = rtlil_binop(m, "$add", idx_q,
                                         rtlil_sig_const(m, iw, 1),
                                         iw, false, false);
         rtlil_sig_t wrapped = rtlil_mux(m, at_last, rtlil_sig_zero(m, iw),
                                         plus1);
         rtlil_sig_t idx_next = rtlil_mux(m, adv, wrapped, idx_q);
         if (multiclock) {
            rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", iw);
            rtlil_cell_connect(c, "D", rtlil_mux(m, any_edge, idx_next, idx_q));
            rtlil_cell_connect(c, "Q", idx_q);
         }
         else {
            rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", iw);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", clk);
            rtlil_cell_connect(c, "D", idx_next);
            rtlil_cell_connect(c, "Q", idx_q);
         }
      }

      if (is_assume) {
         snprintf(cname, sizeof(cname), "sva_%d_fair", didx);
         snprintf(oname, sizeof(oname), "formal_fair_%d", didx);
         rtlil_cell_set_src(rtlil_fair(m, cname, acc_hit, b_c1(m)), src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", acc_hit);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      else {
         // Assert with general (non-weak) Buchi counterexample:
         // $fair(acc_hit, 1'1) + $live(1'0, 1'1) fails iff G F acc_hit holds!
         char fname[64];
         snprintf(fname, sizeof(fname), "sva_%d_buchi_fair", didx);
         snprintf(cname, sizeof(cname), "sva_%d_live", didx);
         snprintf(oname, sizeof(oname), "formal_live_%d", didx);
         rtlil_cell_set_src(rtlil_fair(m, fname, acc_hit, b_c1(m)), src);
         rtlil_cell_set_src(rtlil_live(m, cname, b_c0(m), b_c1(m)), src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", b_not(m, acc_hit));
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
   }

   free(src);
   free(tbl);
   free(st_next_by_s);
   free(acc_by_s);
   free(leaf_sigs);
   free(edge_sig);
   free(tgba->cells);
   free(tgba);
   ltl_mgr_free(&mgr);
   return true;
}
