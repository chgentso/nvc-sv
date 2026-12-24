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

#include "diag.h"
#include "formal/psl-rtlil.h"

#include "common.h"
#include "ident.h"
#include "psl/psl-fsm.h"
#include "psl/psl-node.h"
#include "tree.h"
#include "type.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
   tree_t      expr;
   int         cycles;
   rtlil_sig_t sig;
} psl_prev_t;

typedef struct {
   rtlil_mod_t *m;
   synth_ctx_t *ctx;
   rtlil_sig_t  clk;
   rtlil_sig_t  init;
   bool         has_clk;
   bool         rising;
   int          didx;
   psl_prev_t  *prevs;
   int          nprevs;
   int          cap_prevs;
} psl_state_t;

static rtlil_sig_t psl_bool_node(psl_state_t *st, psl_node_t p);
static rtlil_sig_t sig_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);

static bool contains_ci(const char *haystack, const char *needle)
{
   size_t nlen = strlen(needle);
   for (const char *p = haystack; *p != '\0'; p++) {
      size_t i = 0;
      while (i < nlen && p[i] != '\0'
             && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
         i++;
      if (i == nlen)
         return true;
   }
   return false;
}

static rtlil_sig_t const1(rtlil_mod_t *m)
{
   return rtlil_sig_one(m, 1);
}

static rtlil_sig_t const0(rtlil_mod_t *m)
{
   return rtlil_sig_zero(m, 1);
}

static char *psl_loc_attr(const loc_t *loc)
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

static rtlil_sig_t psl_dff_init(rtlil_mod_t *m, rtlil_sig_t clk,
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

static rtlil_sig_t psl_dff_zero(rtlil_mod_t *m, rtlil_sig_t clk,
                                rtlil_sig_t d, bool rising)
{
   return psl_dff_init(m, clk, d, rising, 0);
}

static rtlil_sig_t psl_prev(psl_state_t *st, tree_t expr, int cycles)
{
   if (!st->has_clk)
      fatal_at(tree_loc(expr), "sorry, PSL sampled-value function in an "
               "unclocked directive is not synthesizable for formal");
   for (int i = 0; i < st->nprevs; i++) {
      if (st->prevs[i].expr == expr && st->prevs[i].cycles == cycles)
         return st->prevs[i].sig;
   }

   rtlil_sig_t cur = synth_vhdl_expr(st->m, expr, st->ctx);
   rtlil_sig_t sig = cur;
   for (int i = 0; i < cycles; i++)
      sig = psl_dff_zero(st->m, st->clk, sig, st->rising);

   if (st->nprevs == st->cap_prevs) {
      int cap = st->cap_prevs ? st->cap_prevs * 2 : 8;
      psl_prev_t *np = xrealloc_array(st->prevs, cap, sizeof(psl_prev_t));
      st->prevs = np;
      st->cap_prevs = cap;
   }
   st->prevs[st->nprevs++] = (psl_prev_t){ expr, cycles, sig };
   return sig;
}

static rtlil_sig_t psl_fcall_cb(synth_ctx_t *ctx, psl_node_t p, type_t type)
{
   psl_state_t *st = synth_ctx_user(ctx);
   const int nops = psl_operands(p);

   for (int i = 0; i < nops; i++) {
      if (psl_kind(psl_operand(p, i)) == P_CLOCK_DECL)
         fatal_at(psl_loc(p), "sorry, explicit clock on a PSL built-in "
                  "function is not synthesizable for formal yet");
   }

   switch (psl_subkind(p)) {
   case PSL_BUILTIN_PREV:
      {
         if (nops < 1)
            fatal_at(psl_loc(p), "sorry, malformed prev is not synthesizable "
                     "for formal");
         tree_t expr = psl_tree(psl_operand(p, 0));
         int cycles = 1;
         if (nops > 1 && psl_kind(psl_operand(p, 1)) == P_HDL_EXPR) {
            int64_t n;
            if (!folded_int(psl_tree(psl_operand(p, 1)), &n) || n < 1
                || n > 512)
               fatal_at(psl_loc(p), "sorry, prev count must be a constant "
                        "between 1 and 512 for formal synthesis");
            cycles = (int)n;
         }
         return psl_prev(st, expr, cycles);
      }
   case PSL_BUILTIN_STABLE:
      {
         tree_t expr = psl_tree(psl_operand(p, 0));
         rtlil_sig_t prev = psl_prev(st, expr, 1);
         rtlil_sig_t cur = synth_vhdl_expr(st->m, expr, ctx);
         return rtlil_binop(st->m, "$eq", prev, cur, 1, false, false);
      }
   case PSL_BUILTIN_ROSE:
   case PSL_BUILTIN_FELL:
      {
         tree_t expr = psl_tree(psl_operand(p, 0));
         rtlil_sig_t prev = psl_prev(st, expr, 1);
         rtlil_sig_t cur = synth_vhdl_expr(st->m, expr, ctx);
         if (cur.width != 1)
            fatal_at(psl_loc(p), "sorry, rose/fell on a vector is not "
                     "synthesizable for formal");
         rtlil_sig_t zero = const0(st->m);
         rtlil_sig_t one = const1(st->m);
         rtlil_sig_t was = psl_subkind(p) == PSL_BUILTIN_ROSE
            ? rtlil_binop(st->m, "$eq", prev, zero, 1, false, false)
            : rtlil_binop(st->m, "$eq", prev, one, 1, false, false);
         rtlil_sig_t now = psl_subkind(p) == PSL_BUILTIN_ROSE
            ? rtlil_binop(st->m, "$eq", cur, one, 1, false, false)
            : rtlil_binop(st->m, "$eq", cur, zero, 1, false, false);
         return rtlil_binop(st->m, "$logic_and", was, now, 1, false, false);
      }
   case PSL_BUILTIN_NONDET:
   case PSL_BUILTIN_NONDET_VECTOR:
      fatal_at(psl_loc(p), "sorry, PSL nondet is not synthesizable for "
               "formal");
   case PSL_BUILTIN_ENDED:
      fatal_at(psl_loc(p), "sorry, PSL ended() is not synthesizable for "
               "formal yet");
   default:
      fatal_at(psl_loc(p), "sorry, PSL built-in function is not "
               "synthesizable for formal");
   }
}

static rtlil_sig_t psl_bool_node(psl_state_t *st, psl_node_t p)
{
   if (p == NULL)
      return const1(st->m);

   switch (psl_kind(p)) {
   case P_HDL_EXPR:
      {
         tree_t t = psl_tree(p);
         rtlil_sig_t s = synth_vhdl_expr(st->m, t, st->ctx);
         if (s.width == 1)
            return s;
         fatal_at(psl_loc(p), "sorry, PSL Boolean expression of width %d "
                  "is not synthesizable for formal", s.width);
      }
   case P_CLOCKED:
   case P_CLOCK_DECL:
      fatal_at(psl_loc(p), "sorry, nested clock in PSL property is not "
               "synthesizable for formal yet");
   default:
      fatal_at(psl_loc(p), "sorry, PSL expression kind %s is not "
               "synthesizable for formal", psl_kind_str(psl_kind(p)));
   }
}

static rtlil_sig_t psl_guard(psl_state_t *st, psl_guard_t g)
{
   if (g == NULL)
      return const1(st->m);

   switch (psl_guard_kind(g)) {
   case GUARD_EXPR:
      return psl_bool_node(st, psl_guard_expr(g));
   case GUARD_NOT:
      return rtlil_not(st->m, psl_bool_node(st, psl_guard_expr(g)));
   case GUARD_FALSE:
      return const0(st->m);
   case GUARD_BINOP:
      {
         const guard_binop_t *bop = psl_guard_binop(g);
         rtlil_sig_t l = psl_guard(st, bop->left);
         rtlil_sig_t r = psl_guard(st, bop->right);
         if (bop->kind == BINOP_AND)
            return rtlil_binop(st->m, "$logic_and", l, r, 1, false, false);
         else
            return rtlil_binop(st->m, "$logic_or", l, r, 1, false, false);
      }
   case GUARD_ACTION:
      fatal_at(psl_loc(psl_guard_action(g)->block), "sorry, PSL procedural "
               "blocks are not synthesizable for formal yet");
   case GUARD_BOUND:
   case GUARD_NOT_BOUND:
      fatal_at(psl_loc(psl_guard_atom(g)->expr), "sorry, PSL local "
               "variables are not synthesizable for formal yet");
   }
   should_not_reach_here();
}

static void expose_output(rtlil_mod_t *m, const char *name, rtlil_sig_t sig)
{
   rtlil_wire_t *w = rtlil_add_wire(m, name, 1, RTLIL_PORT_OUTPUT);
   rtlil_cell_t *c = rtlil_add_cell(m, "$buf", NULL);
   rtlil_cell_param_int(c, "WIDTH", 1);
   rtlil_cell_connect(c, "A", sig);
   rtlil_cell_connect(c, "Y", rtlil_sig_from_wire(m, w));
}

static rtlil_sig_t sig_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (a.width == 1 && a.bits[0].is_const
       && a.bits[0].cval == RTLIL_CONST_0)
      return b;
   if (b.width == 1 && b.bits[0].is_const
       && b.bits[0].cval == RTLIL_CONST_0)
      return a;
   if (a.width == 1 && a.bits[0].is_const
       && a.bits[0].cval == RTLIL_CONST_1)
      return a;
   if (b.width == 1 && b.bits[0].is_const
       && b.bits[0].cval == RTLIL_CONST_1)
      return b;
   return rtlil_binop(m, "$logic_or", a, b, 1, false, false);
}

static rtlil_sig_t sig_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (a.width == 1 && a.bits[0].is_const
       && a.bits[0].cval == RTLIL_CONST_0)
      return a;
   if (b.width == 1 && b.bits[0].is_const
       && b.bits[0].cval == RTLIL_CONST_0)
      return b;
   if (a.width == 1 && a.bits[0].is_const
       && a.bits[0].cval == RTLIL_CONST_1)
      return b;
   if (b.width == 1 && b.bits[0].is_const
       && b.bits[0].cval == RTLIL_CONST_1)
      return a;
   return rtlil_binop(m, "$logic_and", a, b, 1, false, false);
}

static rtlil_sig_t sig_not(rtlil_mod_t *m, rtlil_sig_t a)
{
   if (a.width == 1 && a.bits[0].is_const) {
      if (a.bits[0].cval == RTLIL_CONST_0)
         return const1(m);
      if (a.bits[0].cval == RTLIL_CONST_1)
         return const0(m);
   }
   return rtlil_not(m, a);
}

typedef struct {
   tree_t sig;
   bool   rising;
} psl_clock_t;

static psl_clock_t psl_extract_clock(psl_node_t top)
{
   psl_node_t clk = (psl_kind(top) == P_CLOCKED && psl_has_ref(top))
      ? psl_ref(top) : top;
   tree_t expr = psl_tree(clk);

   if (tree_kind(expr) == T_PSL_FCALL) {
      psl_node_t f = tree_psl(expr);
      if (psl_kind(f) == P_BUILTIN_FCALL
          && (psl_subkind(f) == PSL_BUILTIN_ROSE
              || psl_subkind(f) == PSL_BUILTIN_FELL)
          && psl_operands(f) >= 1) {
         psl_clock_t c = {
            .sig = psl_tree(psl_operand(f, 0)),
            .rising = psl_subkind(f) == PSL_BUILTIN_ROSE,
         };
         return c;
      }
      fatal_at(psl_loc(clk), "sorry, PSL clock expression is not "
               "synthesizable for formal yet");
   }

   if (tree_kind(expr) == T_FCALL) {
      tree_t decl = tree_ref(expr);
      const char *name = decl ? istr(tree_ident(decl)) : "";
      const char *name2 = decl && tree_has_ident2(decl)
         ? istr(tree_ident2(decl)) : "";
      bool rising = contains_ci(name, "rising_edge")
         || contains_ci(name2, "rising_edge");
      bool falling = contains_ci(name, "falling_edge")
         || contains_ci(name2, "falling_edge");
      if ((rising || falling) && tree_params(expr) >= 1) {
         psl_clock_t c = {
            .sig = tree_value(tree_param(expr, 0)),
            .rising = rising,
         };
         return c;
      }
      fatal_at(tree_loc(expr), "sorry, PSL clock function '%s' is not "
               "synthesizable for formal yet", name);
   }

   if (tree_kind(expr) == T_REF) {
      // A bare clock signal is treated as a positive-edge clock
      psl_clock_t c = { .sig = expr, .rising = true };
      return c;
   }

   fatal_at(tree_loc(expr), "sorry, PSL clock expression kind %s is not "
            "synthesizable for formal yet", tree_kind_str(tree_kind(expr)));
}

static void psl_emit_fsm(rtlil_mod_t *m, synth_ctx_t *ctx, psl_state_t *st,
                         psl_node_t decl, psl_node_t top, int didx)
{
   psl_fsm_t *fsm = psl_fsm_new(decl, ident_new("psl"));

   if (fsm->locals.count > 0) {
      psl_fsm_free(fsm);
      fatal_at(psl_loc(decl), "sorry, PSL local variables are not "
               "synthesizable for formal yet");
   }

   bool has_strong = false;
   for (fsm_state_t *s = fsm->states; s != NULL; s = s->next) {
      if (s->clock != NULL) {
         psl_fsm_free(fsm);
         fatal_at(psl_loc(decl), "sorry, multi-clock PSL properties are "
                  "not synthesizable for formal yet");
      }
      if (s->strong)
         has_strong = true;
   }

   if (has_strong && psl_kind(decl) != P_ASSERT) {
      psl_fsm_free(fsm);
      fatal_at(psl_loc(decl), "sorry, strong PSL temporal operators in "
               "non-assert directives are not synthesizable for formal yet");
   }

   int nstates = (int)fsm->next_id;
   rtlil_sig_t *q = xcalloc_array(nstates, sizeof(rtlil_sig_t));
   rtlil_sig_t *active = xcalloc_array(nstates, sizeof(rtlil_sig_t));
   rtlil_sig_t *next = xcalloc_array(nstates, sizeof(rtlil_sig_t));

   rtlil_sig_t init = st->init;
   for (int i = 0; i < nstates; i++) {
      char name[64];
      snprintf(name, sizeof(name), "psl_%d_q%d", didx, i);
      rtlil_wire_t *w = rtlil_add_wire(m, name, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(w, const0(m));
      q[i] = rtlil_sig_from_wire(m, w);
      next[i] = const0(m);
   }

   rtlil_sig_t fire_start = init;
   if (has_strong && psl_fsm_repeating(fsm)) {
      // Single-attempt free-start prophet so repeating strong properties
      // (e.g. `always (req -> eventually! ack)`) track one arbitrary attempt
      // without false cycles from overlapping re-entries.
      rtlil_sig_t pick = rtlil_anyseq(m, 1);
      rtlil_wire_t *pw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(pw, const0(m));
      rtlil_sig_t picked_q = rtlil_sig_from_wire(m, pw);
      fire_start = sig_and(m, pick, sig_not(m, picked_q));
      rtlil_sig_t picked_d = sig_or(m, picked_q, fire_start);
      rtlil_cell_t *pc = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(pc, "WIDTH", 1);
      rtlil_cell_param_bits(pc, "CLK_POLARITY", 1, st->rising ? 1 : 0);
      rtlil_cell_connect(pc, "CLK", st->clk);
      rtlil_cell_connect(pc, "D", picked_d);
      rtlil_cell_connect(pc, "Q", picked_q);
   }

   for (fsm_state_t *s = fsm->states; s != NULL; s = s->next) {
      int id = (int)s->id;
      if (has_strong)
         active[id] = s->initial ? sig_or(m, fire_start, q[id]) : q[id];
      else
         active[id] = rtlil_mux(m, init,
                                s->initial ? const1(m) : const0(m), q[id]);
   }

   rtlil_sig_t fail = const0(m);
   rtlil_sig_t hit = const0(m);
   rtlil_sig_t any_accept = const0(m);
   rtlil_sig_t stuck_strong = const0(m);

   for (fsm_state_t *s = fsm->states; s != NULL; s = s->next) {
      int id = (int)s->id;
      rtlil_sig_t sa = active[id];

      const bool more = psl_fsm_matches(fsm) && s->edges != NULL;

      bool has_guard = false;
      rtlil_sig_t guard = const1(m);
      if (s->accept && s->guard != NULL) {
         guard = psl_guard(st, s->guard);
         has_guard = true;
      }

      bool has_accept_fire = s->accept;
      rtlil_sig_t accept_fire = const0(m);
      if (s->accept) {
         if (!has_guard)
            accept_fire = sa;
         else
            accept_fire = sig_and(m, sa, guard);
         any_accept = sig_or(m, any_accept, accept_fire);
      }

      if (has_strong && s->strong) {
         rtlil_sig_t rem = s->accept
            ? sig_and(m, sa, sig_not(m, accept_fire)) : sa;
         stuck_strong = sig_or(m, stuck_strong, rem);
      }

      switch (fsm->kind) {
      case FSM_COVER:
         if (has_accept_fire)
            hit = sig_or(m, hit, accept_fire);
         break;
      case FSM_NEVER:
         if (has_accept_fire)
            fail = sig_or(m, fail, accept_fire);
         break;
      case FSM_BARE:
      case FSM_ALWAYS:
         break;
      }

      // Re-enter the initial state on every tick for repeating safety FSMs
      if (!has_strong && s->initial && psl_fsm_repeating(fsm))
         next[id] = sig_or(m, next[id], sa);

      bool edges_enabled = true;
      rtlil_sig_t edge_base = sa;
      bool final_assert_enabled = true;
      rtlil_sig_t final_enable = const1(m);

      if (s->accept) {
         if (s->guard == NULL) {
            if (!more) {
               edges_enabled = false;
               final_assert_enabled = false;
            }
         }
         else if (!more) {
            // Guard true accepts and returns; guard false continues to edges
            edge_base = sig_and(m, sa, sig_not(m, guard));
            final_enable = sig_not(m, guard);
         }
      }

      if (edges_enabled) {
         rtlil_sig_t taken = const0(m);
         for (fsm_edge_t *e = s->edges; e != NULL; e = e->next) {
            if (e->kind != EDGE_NEXT) {
               psl_fsm_free(fsm);
               fatal_at(psl_loc(decl), "sorry, unsupported PSL FSM edge kind "
                        "is not synthesizable for formal");
            }
            rtlil_sig_t eg = e->guard != NULL
               ? psl_guard(st, e->guard) : const1(m);
            taken = sig_or(m, taken, eg);
            rtlil_sig_t trans = sig_and(m, edge_base, eg);
            next[e->dest->id] = sig_or(m, next[e->dest->id], trans);
         }

         if (fsm->kind != FSM_COVER && fsm->kind != FSM_NEVER
             && final_assert_enabled) {
            rtlil_sig_t ffail = sig_and(m, sa,
               sig_and(m, final_enable, sig_not(m, taken)));
            fail = sig_or(m, fail, ffail);
         }
      }
      else if (fsm->kind != FSM_COVER && fsm->kind != FSM_NEVER) {
         // No edges and accept without guard: property completed successfully
      }
   }

   rtlil_sig_t live_ok = const1(m);
   if (has_strong) {
      // Once the single tracked attempt accepts, kill all remaining states
      // (e.g. nondeterministic `eventually! {SERE}` wait loops).
      rtlil_wire_t *dw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(dw, const0(m));
      rtlil_sig_t done_q = rtlil_sig_from_wire(m, dw);
      rtlil_sig_t done = sig_or(m, done_q, any_accept);
      rtlil_cell_t *dc = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(dc, "WIDTH", 1);
      rtlil_cell_param_bits(dc, "CLK_POLARITY", 1, st->rising ? 1 : 0);
      rtlil_cell_connect(dc, "CLK", st->clk);
      rtlil_cell_connect(dc, "D", done);
      rtlil_cell_connect(dc, "Q", done_q);

      // Latch finite dead-end failures so mode live catches BOTH finite
      // safety failures (e.g. `a until! b` when !a && !b) and infinite loops.
      rtlil_wire_t *fw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(fw, const0(m));
      rtlil_sig_t failed_q = rtlil_sig_from_wire(m, fw);
      rtlil_sig_t failed = sig_or(m, failed_q,
                                  sig_and(m, fail, sig_not(m, done)));
      rtlil_cell_t *fc = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(fc, "WIDTH", 1);
      rtlil_cell_param_bits(fc, "CLK_POLARITY", 1, st->rising ? 1 : 0);
      rtlil_cell_connect(fc, "CLK", st->clk);
      rtlil_cell_connect(fc, "D", failed);
      rtlil_cell_connect(fc, "Q", failed_q);

      rtlil_sig_t still_running = sig_not(m, done);
      for (int i = 0; i < nstates; i++)
         next[i] = sig_and(m, next[i], still_running);

      rtlil_sig_t bad = sig_or(m, failed,
                               sig_and(m, stuck_strong, still_running));
      live_ok = sig_not(m, bad);
   }

   for (int i = 0; i < nstates; i++) {
      char name[64];
      snprintf(name, sizeof(name), "psl_%d_dff%d", didx, i);
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", name);
      rtlil_cell_param_int(c, "WIDTH", 1);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1, st->rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", st->clk);
      rtlil_cell_connect(c, "D", next[i]);
      rtlil_cell_connect(c, "Q", q[i]);
   }

   char name[64];
   char outname[64];
   char *src = psl_loc_attr(psl_loc(decl));
   if (has_strong) {
      snprintf(name, sizeof(name), "psl_%d_live", didx);
      snprintf(outname, sizeof(outname), "formal_live_%d", didx);
      rtlil_cell_set_src(rtlil_live(m, name, live_ok, const1(m)), src);
      expose_output(m, outname, live_ok);
   }
   else switch (psl_kind(decl)) {
   case P_ASSERT:
      snprintf(name, sizeof(name), "psl_%d_assert", didx);
      snprintf(outname, sizeof(outname), "formal_fail_%d", didx);
      rtlil_cell_set_src(rtlil_assert(m, name, sig_not(m, fail), const1(m)),
                         src);
      expose_output(m, outname, fail);
      break;
   case P_ASSUME:
   case P_RESTRICT:
      snprintf(name, sizeof(name), "psl_%d_assume", didx);
      snprintf(outname, sizeof(outname), "formal_fail_%d", didx);
      rtlil_cell_set_src(rtlil_assume(m, name, sig_not(m, fail), const1(m)),
                         src);
      expose_output(m, outname, fail);
      break;
   case P_COVER:
      snprintf(name, sizeof(name), "psl_%d_cover", didx);
      snprintf(outname, sizeof(outname), "formal_cover_%d", didx);
      rtlil_cell_set_src(rtlil_cover(m, name, hit, const1(m)), src);
      expose_output(m, outname, hit);
      break;
   default:
      should_not_reach_here();
   }
   free(src);

   free(q);
   free(active);
   free(next);
   psl_fsm_free(fsm);
}

static void psl_emit_fairness(rtlil_mod_t *m, synth_ctx_t *ctx,
                              psl_state_t *st, psl_node_t decl, int didx)
{
   const int nops = psl_operands(decl);
   rtlil_sig_t cond;

   if (nops == 1 && psl_kind(psl_operand(decl, 0)) == P_HDL_EXPR) {
      cond = psl_bool_node(st, psl_operand(decl, 0));
   }
   else if (nops == 2 && (psl_flags(decl) & PSL_F_STRONG)
            && psl_kind(psl_operand(decl, 0)) == P_HDL_EXPR
            && psl_kind(psl_operand(decl, 1)) == P_HDL_EXPR) {
      // Exact Streett strong fairness: (G F a) -> (G F b) == (F G !a) || (G F b)
      // Zero-$assume encoding:
      //   guess   = $anyseq(1)
      //   frozen  = frozen_q || guess
      //   poison  = poison_q || (frozen && a)
      //   $fair(b || (frozen && !poison), 1'1)
      if (!st->has_clk)
         fatal_at(psl_loc(decl), "sorry, PSL strong fairness without a clock "
                  "is not synthesizable for formal");
      rtlil_sig_t a = psl_bool_node(st, psl_operand(decl, 0));
      rtlil_sig_t b = psl_bool_node(st, psl_operand(decl, 1));

      rtlil_sig_t guess = rtlil_anyseq(m, 1);

      rtlil_wire_t *fw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(fw, const0(m));
      rtlil_sig_t frozen_q = rtlil_sig_from_wire(m, fw);
      rtlil_sig_t frozen = sig_or(m, frozen_q, guess);
      rtlil_cell_t *fc = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(fc, "WIDTH", 1);
      rtlil_cell_param_bits(fc, "CLK_POLARITY", 1, st->rising ? 1 : 0);
      rtlil_cell_connect(fc, "CLK", st->clk);
      rtlil_cell_connect(fc, "D", frozen);
      rtlil_cell_connect(fc, "Q", frozen_q);

      rtlil_wire_t *pw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
      rtlil_wire_set_init(pw, const0(m));
      rtlil_sig_t poison_q = rtlil_sig_from_wire(m, pw);
      rtlil_sig_t poison = sig_or(m, poison_q, sig_and(m, frozen, a));
      rtlil_cell_t *pc = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(pc, "WIDTH", 1);
      rtlil_cell_param_bits(pc, "CLK_POLARITY", 1, st->rising ? 1 : 0);
      rtlil_cell_connect(pc, "CLK", st->clk);
      rtlil_cell_connect(pc, "D", poison);
      rtlil_cell_connect(pc, "Q", poison_q);

      rtlil_sig_t good_freeze = sig_and(m, frozen, sig_not(m, poison));
      cond = sig_or(m, b, good_freeze);
   }
   else {
      fatal_at(psl_loc(decl), "sorry, this PSL fairness form is not "
               "synthesizable for formal yet");
   }

   char name[64], outname[64];
   snprintf(name, sizeof(name), "psl_%d_fair", didx);
   snprintf(outname, sizeof(outname), "formal_fair_%d", didx);
   char *src = psl_loc_attr(psl_loc(decl));
   rtlil_cell_set_src(rtlil_fair(m, name, cond, const1(m)), src);
   free(src);
   expose_output(m, outname, cond);
}

static bool find_default_psl_clock(tree_t arch, psl_clock_t *out)
{
   for (int i = 0; i < (int)tree_decls(arch); i++) {
      tree_t d = tree_decl(arch, i);
      if (tree_kind(d) == T_PSL_DECL) {
         psl_node_t p = tree_psl(d);
         if (psl_kind(p) == P_CLOCK_DECL) {
            *out = psl_extract_clock(p);
            return true;
         }
      }
   }
   // Fallback: find the clock of any clocked PSL directive in the architecture.
   for (int i = 0; i < (int)tree_stmts(arch); i++) {
      tree_t stmt = tree_stmt(arch, i);
      if (tree_kind(stmt) == T_CONCURRENT && tree_stmts(stmt) > 0)
         stmt = tree_stmt(stmt, 0);
      if (tree_kind(stmt) == T_PSL_DIRECT) {
         psl_node_t decl = tree_psl(stmt);
         if (psl_kind(decl) != P_FAIRNESS) {
            psl_node_t top = psl_value(decl);
            if (psl_kind(top) == P_CLOCKED) {
               *out = psl_extract_clock(top);
               return true;
            }
         }
      }
   }
   return false;
}

static int emit_directive(rtlil_mod_t *m, synth_ctx_t *ctx, tree_t arch,
                          tree_t wrapper, int didx)
{
   psl_node_t decl = tree_psl(wrapper);

   if (psl_kind(decl) == P_FAIRNESS) {
      psl_clock_t c = { NULL, true };
      bool has_clk = find_default_psl_clock(arch, &c);
      rtlil_sig_t clk = const0(m);
      if (has_clk) {
         clk = synth_vhdl_expr(m, c.sig, ctx);
         if (clk.width != 1)
            fatal_at(tree_loc(c.sig), "sorry, PSL clock signal must be one bit "
                     "for formal synthesis");
      }
      psl_state_t st = {
         .m = m,
         .ctx = ctx,
         .clk = clk,
         .init = rtlil_initstate(m),
         .has_clk = has_clk,
         .rising = c.rising,
         .didx = didx,
         .prevs = NULL,
         .nprevs = 0,
         .cap_prevs = 0,
      };
      synth_ctx_set_psl_callback(ctx, psl_fcall_cb, &st);
      psl_emit_fairness(m, ctx, &st, decl, didx);
      synth_ctx_set_psl_callback(ctx, NULL, NULL);
      free(st.prevs);
      return 1;
   }

   psl_node_t top = psl_value(decl);
   if (psl_kind(top) != P_CLOCKED)
      fatal_at(psl_loc(decl), "sorry, PSL directive without a clock is not "
               "synthesizable for formal");

   psl_clock_t c = psl_extract_clock(top);
   rtlil_sig_t clk = synth_vhdl_expr(m, c.sig, ctx);
   if (clk.width != 1)
      fatal_at(tree_loc(c.sig), "sorry, PSL clock signal must be one bit "
               "for formal synthesis");

   psl_state_t st = {
      .m = m,
      .ctx = ctx,
      .clk = clk,
      .init = rtlil_initstate(m),
      .has_clk = true,
      .rising = c.rising,
      .didx = didx,
      .prevs = NULL,
      .nprevs = 0,
      .cap_prevs = 0,
   };

   synth_ctx_set_psl_callback(ctx, psl_fcall_cb, &st);

   switch (psl_kind(decl)) {
   case P_ASSERT:
   case P_ASSUME:
   case P_RESTRICT:
   case P_COVER:
      psl_emit_fsm(m, ctx, &st, decl, top, didx);
      break;
   default:
      fatal_at(psl_loc(decl), "sorry, PSL directive kind %s is not "
               "synthesizable for formal", psl_kind_str(psl_kind(decl)));
   }

   synth_ctx_set_psl_callback(ctx, NULL, NULL);
   free(st.prevs);
   return 1;
}

bool formal_psl_present(tree_t arch)
{
   for (int i = 0; i < (int)tree_stmts(arch); i++) {
      tree_t stmt = tree_stmt(arch, i);
      if (tree_kind(stmt) == T_PSL_DIRECT)
         return true;
      if (tree_kind(stmt) == T_CONCURRENT && tree_stmts(stmt) > 0
          && tree_kind(tree_stmt(stmt, 0)) == T_PSL_DIRECT)
         return true;
   }
   return false;
}

int formal_psl_emit(rtlil_mod_t *m, synth_ctx_t *ctx, tree_t arch)
{
   int didx = 0;
   for (int i = 0; i < (int)tree_stmts(arch); i++) {
      tree_t stmt = tree_stmt(arch, i);
      if (tree_kind(stmt) == T_CONCURRENT && tree_stmts(stmt) > 0)
         stmt = tree_stmt(stmt, 0);
      if (tree_kind(stmt) == T_PSL_DIRECT)
         didx += emit_directive(m, ctx, arch, stmt, didx);
   }
   return didx;
}
