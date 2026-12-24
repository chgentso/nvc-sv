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

#include "formal/sva-lvar.h"

#include "diag.h"
#include "formal/sva-nfa.h"
#include "ident.h"
#include "option.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"
#include "vlog/vlog-number.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LVARS        16
#define MAX_LV_SLOTS     64
#define MAX_LV_STREAMS   16
#define MAX_LV_UNROLL    64

typedef struct {
   rtlil_sig_t v[MAX_LVARS];
} lv_vec_t;

typedef struct {
   rtlil_sig_t match;
   lv_vec_t    lv;
   bool        empty;
} lv_stream_t;

typedef struct {
   lv_stream_t s[MAX_LV_STREAMS];
   int         ns;
   rtlil_sig_t alive;
} lv_seq_t;

typedef struct {
   rtlil_sig_t fail;
   rtlil_sig_t succ_nv;
   rtlil_sig_t succ_vac;
   rtlil_sig_t alive;
} lv_prop_t;

typedef struct {
   rtlil_mod_t       *m;
   synth_ctx_t       *ctx;
   vlog_node_t        mod;
   const loc_t       *loc;
   temp_directive_t   dir;
   int                didx;

   bool               multiclock;
   vlog_node_t        clk_expr;
   rtlil_sig_t        clk;
   bool               clk_rising;
   rtlil_sig_t        mc_edge;
   rtlil_sig_t        enable;
   rtlil_sig_t        slot_start;
   bool               retire_on_match;

   vlog_node_t        decls[MAX_LVARS];
   int                widths[MAX_LVARS];
   bool               is_signed[MAX_LVARS];
   int                nlocals;
} lv_builder_t;

// ---------------------------------------------------------------------------
// Helpers

static void __attribute__((noreturn)) fatal_lv(vlog_node_t v, const char *msg)
{
   fatal_at(v != NULL ? vlog_loc(v) : NULL,
            "sorry, %s is not synthesizable for formal", msg);
}

static rtlil_sig_t c0(rtlil_mod_t *m)
{
   return rtlil_sig_zero(m, 1);
}

static rtlil_sig_t c1(rtlil_mod_t *m)
{
   return rtlil_sig_one(m, 1);
}

static bool is_const0(rtlil_sig_t s)
{
   return s.width == 1 && s.bits[0].is_const && s.bits[0].cval == RTLIL_CONST_0;
}

static bool is_const1(rtlil_sig_t s)
{
   return s.width == 1 && s.bits[0].is_const && s.bits[0].cval == RTLIL_CONST_1;
}

static rtlil_sig_t s_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (is_const0(a) || is_const0(b))
      return c0(m);
   if (is_const1(a))
      return b;
   if (is_const1(b))
      return a;
   return rtlil_binop(m, "$logic_and", a, b, 1, false, false);
}

static rtlil_sig_t s_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   if (is_const1(a) || is_const1(b))
      return c1(m);
   if (is_const0(a))
      return b;
   if (is_const0(b))
      return a;
   return rtlil_binop(m, "$logic_or", a, b, 1, false, false);
}

static rtlil_sig_t s_not(rtlil_mod_t *m, rtlil_sig_t a)
{
   if (is_const0(a))
      return c1(m);
   if (is_const1(a))
      return c0(m);
   return rtlil_not(m, a);
}

static rtlil_sig_t s_mux(rtlil_mod_t *m, rtlil_sig_t sel, rtlil_sig_t when_t,
                         rtlil_sig_t when_f)
{
   if (is_const1(sel))
      return when_t;
   if (is_const0(sel))
      return when_f;
   return rtlil_mux(m, sel, when_t, when_f);
}

static rtlil_sig_t lv_reg_init(lv_builder_t *b, rtlil_sig_t d, uint64_t init)
{
   rtlil_mod_t *m = b->m;
   rtlil_wire_t *w = rtlil_add_wire(m, NULL, d.width, RTLIL_PORT_NONE);
   rtlil_wire_set_init(w, rtlil_sig_const(m, d.width, init));
   rtlil_sig_t q = rtlil_sig_from_wire(m, w);
   if (b->multiclock) {
      rtlil_sig_t dn = rtlil_mux(m, b->mc_edge, d, q);
      rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
      rtlil_cell_param_int(c, "WIDTH", d.width);
      rtlil_cell_connect(c, "D", dn);
      rtlil_cell_connect(c, "Q", q);
   }
   else {
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(c, "WIDTH", d.width);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", b->clk);
      rtlil_cell_connect(c, "D", d);
      rtlil_cell_connect(c, "Q", q);
   }
   return q;
}

static rtlil_sig_t lv_reg(lv_builder_t *b, rtlil_sig_t d)
{
   return lv_reg_init(b, d, 0);
}

static rtlil_sig_t lv_reg_global_ff(rtlil_mod_t *m, rtlil_sig_t d,
                                    uint64_t init)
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

static lv_vec_t lv_vec_zero(lv_builder_t *b)
{
   lv_vec_t r;
   memset(&r, 0, sizeof(r));
   for (int i = 0; i < b->nlocals; i++)
      r.v[i] = rtlil_sig_zero(b->m, b->widths[i]);
   return r;
}

static lv_vec_t lv_vec_reg(lv_builder_t *b, lv_vec_t d)
{
   lv_vec_t r;
   memset(&r, 0, sizeof(r));
   for (int i = 0; i < b->nlocals; i++)
      r.v[i] = lv_reg(b, d.v[i]);
   return r;
}

static lv_vec_t lv_vec_mux(lv_builder_t *b, rtlil_sig_t sel, lv_vec_t wt,
                           lv_vec_t wf)
{
   lv_vec_t r;
   memset(&r, 0, sizeof(r));
   for (int i = 0; i < b->nlocals; i++)
      r.v[i] = s_mux(b->m, sel, wt.v[i], wf.v[i]);
   return r;
}

static lv_vec_t lv_vec_hold(lv_builder_t *b, rtlil_sig_t load_en, lv_vec_t d)
{
   lv_vec_t cur;
   memset(&cur, 0, sizeof(cur));
   for (int i = 0; i < b->nlocals; i++) {
      rtlil_wire_t *w = rtlil_add_wire(b->m, NULL, b->widths[i],
                                       RTLIL_PORT_NONE);
      rtlil_wire_set_init(w, rtlil_sig_zero(b->m, b->widths[i]));
      rtlil_sig_t q = rtlil_sig_from_wire(b->m, w);
      cur.v[i] = s_mux(b->m, load_en, d.v[i], q);
      if (b->multiclock) {
         rtlil_sig_t dn = rtlil_mux(b->m, b->mc_edge, cur.v[i], q);
         rtlil_cell_t *c = rtlil_add_cell(b->m, "$ff", NULL);
         rtlil_cell_param_int(c, "WIDTH", b->widths[i]);
         rtlil_cell_connect(c, "D", dn);
         rtlil_cell_connect(c, "Q", q);
      }
      else {
         rtlil_cell_t *c = rtlil_add_cell(b->m, "$dff", NULL);
         rtlil_cell_param_int(c, "WIDTH", b->widths[i]);
         rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
         rtlil_cell_connect(c, "CLK", b->clk);
         rtlil_cell_connect(c, "D", cur.v[i]);
         rtlil_cell_connect(c, "Q", q);
      }
   }
   return cur;
}

static rtlil_sig_t lv_wire_q(lv_builder_t *b, int width, uint64_t init)
{
   rtlil_wire_t *w = rtlil_add_wire(b->m, NULL, width, RTLIL_PORT_NONE);
   rtlil_wire_set_init(w, rtlil_sig_const(b->m, width, init));
   return rtlil_sig_from_wire(b->m, w);
}

static void lv_ff_update(lv_builder_t *b, rtlil_sig_t q, rtlil_sig_t d)
{
   rtlil_mod_t *m = b->m;
   if (b->multiclock) {
      rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
      rtlil_cell_param_int(c, "WIDTH", d.width);
      rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, d, q));
      rtlil_cell_connect(c, "Q", q);
   }
   else {
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(c, "WIDTH", d.width);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", b->clk);
      rtlil_cell_connect(c, "D", d);
      rtlil_cell_connect(c, "Q", q);
   }
}

static lv_vec_t lv_vec_wire_q(lv_builder_t *b)
{
   lv_vec_t q;
   memset(&q, 0, sizeof(q));
   for (int i = 0; i < b->nlocals; i++)
      q.v[i] = lv_wire_q(b, b->widths[i], 0);
   return q;
}

static void lv_vec_ff_update(lv_builder_t *b, lv_vec_t q, lv_vec_t d)
{
   for (int i = 0; i < b->nlocals; i++)
      lv_ff_update(b, q.v[i], d.v[i]);
}

static void bind_lvars(lv_builder_t *b, const lv_vec_t *vec)
{
   synth_ctx_clear_lvars(b->ctx);
   for (int i = 0; i < b->nlocals; i++)
      synth_ctx_set_lvar(b->ctx, b->decls[i], vec->v[i]);
}

static rtlil_sig_t synth_bool_lv(lv_builder_t *b, vlog_node_t expr,
                                 const lv_vec_t *vec)
{
   bind_lvars(b, vec);
   rtlil_sig_t s = synth_vlog_expr(b->m, expr, b->ctx);
   if (s.width != 1)
      s = rtlil_sig_bool(b->m, s);
   return s;
}

static int find_lvar(lv_builder_t *b, vlog_node_t decl)
{
   for (int i = 0; i < b->nlocals; i++)
      if (b->decls[i] == decl)
         return i;
   return -1;
}

// ---------------------------------------------------------------------------
// AST inspection: detection, local collection, static lifetime bound

static bool is_local_ref(vlog_node_t v)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;
   vlog_node_t d = vlog_ref(v);
   return (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_PORT_DECL)
      && (vlog_flags(d) & VLOG_F_SVA_LOCAL) != 0;
}

static void lvar_detect_cb(vlog_node_t v, void *ctx)
{
   bool *found = ctx;
   if (*found)
      return;
   if ((vlog_kind(v) == V_SVA_OP && vlog_subkind(v) == V_SVA_MATCH)
       || is_local_ref(v))
      *found = true;
}

bool sva_lvar_needed(vlog_node_t body)
{
   if (body == NULL)
      return false;
   bool found = false;
   vlog_visit(body, lvar_detect_cb, &found);
   return found;
}

typedef struct {
   vlog_node_t *targets;
   int          ntargets, cap;
   bool         found;
} lv_read_ctx_t;

static void lv_read_pre_cb(vlog_node_t v, void *ctx)
{
   lv_read_ctx_t *rc = ctx;
   if (rc->found)
      return;
   if (vlog_kind(v) == V_BASSIGN) {
      vlog_node_t tgt = vlog_target(v);
      if (tgt != NULL && is_local_ref(tgt)) {
         if (rc->ntargets == rc->cap) {
            rc->cap = rc->cap ? rc->cap * 2 : 4;
            rc->targets = xrealloc_array(rc->targets, rc->cap,
                                         sizeof(vlog_node_t));
         }
         rc->targets[rc->ntargets++] = tgt;
      }
   }
}

static void lv_read_post_cb(vlog_node_t v, void *ctx)
{
   lv_read_ctx_t *rc = ctx;
   if (rc->found || !is_local_ref(v))
      return;
   for (int i = 0; i < rc->ntargets; i++)
      if (rc->targets[i] == v)
         return;
   rc->found = true;
}

static bool lv_node_has_read(vlog_node_t v)
{
   if (v == NULL)
      return false;
   lv_read_ctx_t rc = {};
   vlog_visit_prepost(v, lv_read_pre_cb, lv_read_post_cb, &rc);
   free(rc.targets);
   return rc.found;
}

static void lv_any_ref_cb(vlog_node_t v, void *ctx)
{
   bool *found = ctx;
   if (*found)
      return;
   if (is_local_ref(v))
      *found = true;
}

static bool lv_node_has_any_local(vlog_node_t v)
{
   if (v == NULL)
      return false;
   bool found = false;
   vlog_visit(v, lv_any_ref_cb, &found);
   return found;
}

static vlog_node_t lv_make_true(vlog_node_t where)
{
   vlog_node_t n = vlog_new(V_NUMBER);
   vlog_set_number(n, number_from_int(1));
   vlog_set_loc(n, vlog_loc(where));
   return n;
}

static vlog_node_t lv_make_match(vlog_node_t orig, vlog_node_t inner)
{
   vlog_node_t m = vlog_new(V_SVA_OP);
   vlog_set_subkind(m, V_SVA_MATCH);
   vlog_set_loc(m, vlog_loc(orig));
   vlog_add_param(m, inner);
   const int np = vlog_params(orig);
   for (int i = 1; i < np; i++)
      vlog_add_param(m, vlog_param(orig, i));
   return m;
}

static vlog_node_t lv_make_delay_bin(vlog_node_t orig, vlog_node_t left,
                                     vlog_node_t right, vlog_node_t bounds)
{
   vlog_node_t d = vlog_new(V_SVA_OP);
   vlog_set_subkind(d, V_SVA_DELAY);
   vlog_set_loc(d, vlog_loc(orig));
   if (bounds != NULL && vlog_has_left(bounds)) {
      vlog_set_left(d, vlog_left(bounds));
      vlog_set_right(d, vlog_right(bounds));
   }
   vlog_add_param(d, left);
   vlog_add_param(d, right);
   return d;
}

static vlog_node_t lv_make_delay_un(vlog_node_t orig, vlog_node_t child,
                                    vlog_node_t bounds)
{
   vlog_node_t d = vlog_new(V_SVA_OP);
   vlog_set_subkind(d, V_SVA_DELAY);
   vlog_set_loc(d, vlog_loc(orig));
   if (bounds != NULL && vlog_has_left(bounds)) {
      vlog_set_left(d, vlog_left(bounds));
      vlog_set_right(d, vlog_right(bounds));
   }
   vlog_add_param(d, child);
   return d;
}

typedef struct {
   vlog_node_t *comps;
   vlog_node_t *bounds;   // delay node connecting comps[i-1] to comps[i]
   int          n, cap;
   vlog_node_t  root;
} lv_chain_t;

static void lv_chain_append(lv_chain_t *c, vlog_node_t comp,
                            vlog_node_t bounds)
{
   if (c->n == c->cap) {
      c->cap = c->cap ? c->cap * 2 : 8;
      c->comps = xrealloc_array(c->comps, c->cap, sizeof(vlog_node_t));
      c->bounds = xrealloc_array(c->bounds, c->cap, sizeof(vlog_node_t));
   }
   c->comps[c->n] = comp;
   c->bounds[c->n] = bounds;
   c->n++;
}

static void lv_flatten_chain(vlog_node_t v, lv_chain_t *c)
{
   if (vlog_kind(v) == V_SVA_OP && vlog_subkind(v) == V_SVA_CLOCKED
       && vlog_params(v) > 0) {
      lv_flatten_chain(vlog_param(v, 0), c);
      return;
   }
   if (vlog_kind(v) == V_SVA_OP && vlog_subkind(v) == V_SVA_DELAY) {
      const int np = vlog_params(v);
      if (np == 2) {
         lv_flatten_chain(vlog_param(v, 0), c);
         lv_chain_append(c, vlog_param(v, 1), v);
         return;
      }
      else if (np == 1) {
         lv_chain_append(c, lv_make_true(v), NULL);
         lv_chain_append(c, vlog_param(v, 0), v);
         return;
      }
   }
   lv_chain_append(c, v, NULL);
}

static vlog_node_t lv_build_chain(lv_chain_t *c, int lo, int hi,
                                  vlog_node_t where)
{
   if (lo > hi)
      return NULL;
   vlog_node_t cur = c->comps[lo];
   for (int i = lo + 1; i <= hi; i++)
      cur = lv_make_delay_bin(where, cur, c->comps[i], c->bounds[i]);
   return cur;
}

static void collect_lvars_cb(vlog_node_t v, void *ctx)
{
   lv_builder_t *b = ctx;
   if (!is_local_ref(v))
      return;
   vlog_node_t decl = vlog_ref(v);
   if (find_lvar(b, decl) >= 0)
      return;
   if (b->nlocals >= MAX_LVARS)
      fatal_lv(v, "more than 16 SVA local variables in one property");

   unsigned w = synth_vlog_width(decl);
   if (w == 0 || w > 64)
      fatal_lv(v, "SVA local variable with unsupported width");

   int idx = b->nlocals++;
   b->decls[idx] = decl;
   b->widths[idx] = (int)w;
   b->is_signed[idx] = vlog_is_signed(decl);
}

static int64_t lv_bound(vlog_node_t v, vlog_node_t where)
{
   if (vlog_kind(v) == V_DOLLAR)
      return -1;
   int64_t val;
   if (!vlog_get_const(v, &val) || val < 0)
      fatal_lv(where, "non-constant or negative SVA bound");
   return val;
}

static void lv_delay_bounds(vlog_node_t v, int64_t *lo, int64_t *hi)
{
   if (vlog_has_left(v)) {
      *lo = lv_bound(vlog_left(v), v);
      *hi = lv_bound(vlog_right(v), v);
   }
   else
      *lo = *hi = 0;
   if (*hi >= 0 && *lo > *hi)
      fatal_lv(v, "reversed SVA delay range");
}

static bool lv_is_seq_expr(vlog_node_t v)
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
   case V_SVA_MATCH:
      return true;
   case V_SVA_CLOCKED:
      return vlog_params(v) > 0 && lv_is_seq_expr(vlog_param(v, 0));
   case V_SVA_AND:
   case V_SVA_OR:
      return vlog_params(v) == 2
         && lv_is_seq_expr(vlog_param(v, 0))
         && lv_is_seq_expr(vlog_param(v, 1));
   default:
      return false;
   }
}

int sva_lvar_max_lifetime(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return 1;

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   switch (op) {
   case V_SVA_CLOCKED:
   case V_SVA_MATCH:
   case V_SVA_FIRST_MATCH:
   case V_SVA_NOT:
   case V_SVA_WEAK:
   case V_SVA_STRONG:
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
   case V_SVA_DISABLE:
      return np > 0 ? sva_lvar_max_lifetime(vlog_param(v, 0)) : 1;

   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0)
            return -1;
         if (np == 2) {
            int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
            int l1 = sva_lvar_max_lifetime(vlog_param(v, 1));
            if (l0 < 0 || l1 < 0)
               return -1;
            int64_t total = (int64_t)l0 + hi + l1 - 1;
            return total > 10000 ? -1 : (int)total;
         }
         else if (np == 1) {
            int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
            if (l0 < 0)
               return -1;
            int64_t total = hi + l0;
            return total > 10000 ? -1 : (int)total;
         }
         return -1;
      }

   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0)
            return -1;
         if (hi == 0)
            return 1;
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         if (l0 < 0)
            return -1;
         int64_t total = hi * l0;
         return total > 10000 ? -1 : (int)total;
      }

   case V_SVA_GOTO:
   case V_SVA_NONCONS:
   case V_SVA_UNTIL:
   case V_SVA_S_UNTIL:
   case V_SVA_UNTIL_WITH:
   case V_SVA_S_UNTIL_WITH:
   case V_SVA_S_EVENTUALLY:
      return -1;

   case V_SVA_THROUGHOUT:
      return np > 1 ? sva_lvar_max_lifetime(vlog_param(v, 1)) : 1;

   case V_SVA_INTERSECT:
      {
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         int l1 = sva_lvar_max_lifetime(vlog_param(v, 1));
         if (l0 < 0 && l1 < 0)
            return -1;
         if (l0 < 0)
            return l1;
         if (l1 < 0)
            return l0;
         return l0 < l1 ? l0 : l1;
      }

   case V_SVA_WITHIN:
      return sva_lvar_max_lifetime(vlog_param(v, 1));

   case V_SVA_AND:
   case V_SVA_OR:
   case V_SVA_IMPLIES:
   case V_SVA_IFF:
      {
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         int l1 = sva_lvar_max_lifetime(vlog_param(v, 1));
         if (l0 < 0 || l1 < 0)
            return -1;
         return l0 > l1 ? l0 : l1;
      }

   case V_SVA_IF:
      {
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         int l1 = np > 1 ? sva_lvar_max_lifetime(vlog_param(v, 1)) : 1;
         if (l0 < 0 || l1 < 0)
            return -1;
         return l0 > l1 ? l0 : l1;
      }

   case V_SVA_IMPL_OVER:
   case V_SVA_FOLLOW_OVER:
      {
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         int l1 = sva_lvar_max_lifetime(vlog_param(v, 1));
         if (l0 < 0 || l1 < 0)
            return -1;
         int64_t total = (int64_t)l0 + l1 - 1;
         return total > 10000 ? -1 : (int)total;
      }

   case V_SVA_IMPL_NON:
   case V_SVA_FOLLOW_NON:
      {
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         int l1 = sva_lvar_max_lifetime(vlog_param(v, 1));
         if (l0 < 0 || l1 < 0)
            return -1;
         int64_t total = (int64_t)l0 + l1;
         return total > 10000 ? -1 : (int)total;
      }

   case V_SVA_NEXTTIME:
   case V_SVA_S_NEXTTIME:
      {
         int64_t lo = 1, hi = 1;
         if (vlog_has_left(v))
            lv_delay_bounds(v, &lo, &hi);
         if (hi < 0)
            return -1;
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         if (l0 < 0)
            return -1;
         int64_t total = hi + l0;
         return total > 10000 ? -1 : (int)total;
      }

   case V_SVA_ALWAYS:
   case V_SVA_S_ALWAYS:
   case V_SVA_EVENTUALLY:
      {
         int64_t lo = 0, hi = -1;
         if (vlog_has_left(v))
            lv_delay_bounds(v, &lo, &hi);
         if (hi < 0)
            return -1;
         int l0 = sva_lvar_max_lifetime(vlog_param(v, 0));
         if (l0 < 0)
            return -1;
         int64_t total = hi + l0;
         return total > 10000 ? -1 : (int)total;
      }

   default:
      return -1;
   }
}

static bool seq_is_single_match(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return true;
   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   switch (op) {
   case V_SVA_CLOCKED:
   case V_SVA_MATCH:
   case V_SVA_FIRST_MATCH:
      return np > 0 && seq_is_single_match(vlog_param(v, 0));
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (lo != hi || hi < 0)
            return false;
         if (np == 2)
            return seq_is_single_match(vlog_param(v, 0))
               && seq_is_single_match(vlog_param(v, 1));
         return np == 1 && seq_is_single_match(vlog_param(v, 0));
      }
   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (lo != hi || hi < 0)
            return false;
         return hi == 0 || seq_is_single_match(vlog_param(v, 0));
      }
   case V_SVA_THROUGHOUT:
      return seq_is_single_match(vlog_param(v, 1));
   default:
      return false;
   }
}

static bool seq_has_unbounded_multimatch(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return false;
   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   switch (op) {
   case V_SVA_FIRST_MATCH:
      return false;
   case V_SVA_CLOCKED:
   case V_SVA_MATCH:
      return np > 0 && seq_has_unbounded_multimatch(vlog_param(v, 0));
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0)
            return true;
         for (int i = 0; i < np; i++)
            if (seq_has_unbounded_multimatch(vlog_param(v, i)))
               return true;
         return false;
      }
   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0)
            return true;
         return np > 0 && seq_has_unbounded_multimatch(vlog_param(v, 0));
      }
   case V_SVA_NONCONS:
      return true;
   case V_SVA_GOTO:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         return hi < 0 || lo != hi;
      }
   case V_SVA_THROUGHOUT:
      return np > 1 && seq_has_unbounded_multimatch(vlog_param(v, 1));
   case V_SVA_AND:
   case V_SVA_OR:
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
      for (int i = 0; i < np; i++)
         if (seq_has_unbounded_multimatch(vlog_param(v, i)))
            return true;
      return false;
   default:
      return false;
   }
}

static uint32_t seq_assigned_mask(lv_builder_t *b, vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return 0;

   uint32_t mask = 0;
   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   if (op == V_SVA_MATCH) {
      if (np > 0)
         mask |= seq_assigned_mask(b, vlog_param(v, 0));
      for (int i = 1; i < np; i++) {
         vlog_node_t item = vlog_param(v, i);
         vlog_node_t tgt = NULL;
         if (vlog_kind(item) == V_BASSIGN || vlog_kind(item) == V_OP_ASSIGN
             || vlog_kind(item) == V_PREFIX || vlog_kind(item) == V_POSTFIX)
            tgt = vlog_target(item);
         if (tgt != NULL && is_local_ref(tgt)) {
            int idx = find_lvar(b, vlog_ref(tgt));
            if (idx >= 0)
               mask |= 1u << idx;
         }
      }
      return mask;
   }
   for (int i = 0; i < np; i++)
      mask |= seq_assigned_mask(b, vlog_param(v, i));
   return mask;
}

// ---------------------------------------------------------------------------
// Match item evaluation

static void apply_match_items(lv_builder_t *b, vlog_node_t match_node,
                              lv_vec_t *vec)
{
   rtlil_mod_t *m = b->m;
   const int np = vlog_params(match_node);
   for (int i = 1; i < np; i++) {
      vlog_node_t item = vlog_param(match_node, i);
      const vlog_kind_t k = vlog_kind(item);

      if (k == V_SYS_TCALL || k == V_USER_TCALL)
         fatal_lv(item, "subroutine call match item in SVA");

      if (k != V_BASSIGN && k != V_OP_ASSIGN
          && k != V_PREFIX && k != V_POSTFIX)
         fatal_lv(item, "unsupported SVA sequence match item");

      vlog_node_t tgt = vlog_target(item);
      if (tgt == NULL || !is_local_ref(tgt))
         fatal_lv(item, "SVA match item assignment to non-local variable");

      int idx = find_lvar(b, vlog_ref(tgt));
      if (idx < 0)
         fatal_lv(item, "unresolved SVA local variable in match item");

      int w = b->widths[idx];
      bool sgn = b->is_signed[idx];
      bind_lvars(b, vec);

      if (k == V_BASSIGN) {
         vec->v[idx] = synth_vlog_expr_sized(m, vlog_value(item), b->ctx, w);
      }
      else if (k == V_PREFIX || k == V_POSTFIX) {
         rtlil_sig_t one = rtlil_sig_const(m, w, 1);
         const char *op = vlog_subkind(item) == V_INCDEC_PLUS ? "$add" : "$sub";
         vec->v[idx] = rtlil_binop(m, op, vec->v[idx], one, w, sgn, sgn);
      }
      else {  // V_OP_ASSIGN
         rtlil_sig_t lhs = vec->v[idx];
         rtlil_sig_t rhs = synth_vlog_expr_sized(m, vlog_value(item),
                                                 b->ctx, w);
         switch (vlog_subkind(item)) {
         case V_ASSIGN_PLUS:
            vec->v[idx] = rtlil_binop(m, "$add", lhs, rhs, w, sgn, sgn);
            break;
         case V_ASSIGN_MINUS:
            vec->v[idx] = rtlil_binop(m, "$sub", lhs, rhs, w, sgn, sgn);
            break;
         case V_ASSIGN_TIMES:
            vec->v[idx] = rtlil_binop(m, "$mul", lhs, rhs, w, sgn, sgn);
            break;
         case V_ASSIGN_AND:
            vec->v[idx] = rtlil_binop(m, "$and", lhs, rhs, w, false, false);
            break;
         case V_ASSIGN_OR:
            vec->v[idx] = rtlil_binop(m, "$or", lhs, rhs, w, false, false);
            break;
         case V_ASSIGN_XOR:
            vec->v[idx] = rtlil_binop(m, "$xor", lhs, rhs, w, false, false);
            break;
         case V_ASSIGN_SHIFT_LL:
         case V_ASSIGN_SHIFT_LA:
            vec->v[idx] = rtlil_binop(m, "$shl", lhs, rhs, w, sgn, false);
            break;
         case V_ASSIGN_SHIFT_RL:
            vec->v[idx] = rtlil_binop(m, "$shr", lhs, rhs, w, false, false);
            break;
         case V_ASSIGN_SHIFT_RA:
            vec->v[idx] = rtlil_binop(m, "$sshr", lhs, rhs, w, sgn, false);
            break;
         default:
            fatal_lv(item, "unsupported compound assignment in SVA match item");
         }
      }
   }
}

// ---------------------------------------------------------------------------
// Single-slot deterministic compositional sequence and property synthesis

static void seq_add_stream(lv_seq_t *out, rtlil_sig_t match, lv_vec_t lv,
                           bool empty, vlog_node_t where)
{
   if (is_const0(match))
      return;
   if (out->ns >= MAX_LV_STREAMS)
      fatal_lv(where, "too many concurrent local-variable branches in SVA");
   out->s[out->ns].match = match;
   out->s[out->ns].lv = lv;
   out->s[out->ns].empty = empty;
   out->ns++;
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
   if (vlog_kind(v) == V_BINARY && vlog_subkind(v) == V_BINARY_LOG_OR) {
      vlog_node_t l = vlog_left(v), r = vlog_right(v);
      if (is_disable_helper_ref(r))
         return strip_disable_helper(l);
      if (is_disable_helper_ref(l))
         return strip_disable_helper(r);
   }
   return v;
}

static lv_seq_t synth_seq(lv_builder_t *b, vlog_node_t v,
                          rtlil_sig_t start_en, lv_vec_t in_lv);
static lv_prop_t synth_prop(lv_builder_t *b, vlog_node_t v,
                            rtlil_sig_t start_en, lv_vec_t in_lv);

static void emit_delay_chain(lv_builder_t *b, vlog_node_t s2,
                             rtlil_sig_t en0, lv_vec_t lv0,
                             int64_t lo, int64_t hi, bool single_src,
                             rtlil_sig_t reset_en,
                             lv_seq_t *out, vlog_node_t where)
{
   rtlil_mod_t *m = b->m;

   if (hi < 0) {
      if (lo > MAX_LV_UNROLL)
         fatal_at(where != NULL ? vlog_loc(where) : b->loc,
                  "sorry, SVA delay lower bound too large for formal "
                  "synthesis with local variables");

      lv_vec_t zero_lv = lv_vec_zero(b);
      if (lo == 0) {
         lv_vec_t held_q = lv_vec_wire_q(b);
         rtlil_sig_t pend_q = lv_wire_q(b, 1, 0);
         rtlil_sig_t clear_pend = s_or(m, reset_en, b->slot_start);
         rtlil_sig_t base_pend = s_and(m, s_and(m, pend_q, s_not(m, clear_pend)),
                                       b->enable);
         rtlil_sig_t en_stage = s_and(m, en0, b->enable);
         rtlil_sig_t active_now = s_and(m, s_or(m, en_stage, base_pend),
                                        b->enable);
         lv_vec_t lv_used = lv_vec_mux(b, en_stage, lv0, held_q);

         lv_seq_t r2 = synth_seq(b, s2, active_now, lv_used);
         rtlil_sig_t any_match = c0(m);
         for (int k = 0; k < r2.ns; k++) {
            seq_add_stream(out, r2.s[k].match, r2.s[k].lv, r2.s[k].empty,
                           where);
            any_match = s_or(m, any_match, r2.s[k].match);
         }
         rtlil_sig_t wait_now = b->retire_on_match
            ? s_and(m, s_and(m, active_now, b->enable), s_not(m, any_match))
            : s_and(m, active_now, b->enable);
         lv_vec_t held_d = lv_vec_mux(b, wait_now, lv_used, zero_lv);
         lv_vec_ff_update(b, held_q, held_d);
         out->alive = s_or(m, out->alive, wait_now);
         out->alive = s_or(m, out->alive, r2.alive);
         lv_ff_update(b, pend_q, wait_now);
         return;
      }

      rtlil_sig_t en_d[MAX_LV_UNROLL + 1];
      lv_vec_t lv_d[MAX_LV_UNROLL + 1];
      en_d[0] = en0;
      lv_d[0] = lv0;
      for (int64_t d = 1; d < lo; d++) {
         rtlil_sig_t step_en = s_and(m, en_d[d - 1], b->enable);
         en_d[d] = lv_reg(b, step_en);
         en_d[d] = s_and(m, s_and(m, en_d[d], b->enable),
                         s_not(m, b->slot_start));
         lv_d[d] = lv_vec_reg(b, lv_vec_mux(b, step_en, lv_d[d - 1], zero_lv));
      }
      for (int64_t d = 0; d < lo; d++)
         out->alive = s_or(m, out->alive, s_and(m, en_d[d], b->enable));

      rtlil_sig_t en_in = s_and(m, en_d[lo - 1], b->enable);
      lv_vec_t lv_in = lv_d[lo - 1];
      lv_vec_t held_q = lv_vec_wire_q(b);
      rtlil_sig_t pend_q = lv_wire_q(b, 1, 0);
      rtlil_sig_t clear_pend = s_or(m, reset_en, b->slot_start);
      rtlil_sig_t active_now = s_and(m, s_and(m, pend_q, s_not(m, clear_pend)),
                                     b->enable);

      lv_seq_t r2 = synth_seq(b, s2, active_now, held_q);
      rtlil_sig_t any_match = c0(m);
      for (int k = 0; k < r2.ns; k++) {
         seq_add_stream(out, r2.s[k].match, r2.s[k].lv, r2.s[k].empty,
                        where);
         any_match = s_or(m, any_match, r2.s[k].match);
      }
      rtlil_sig_t wait_now = b->retire_on_match
         ? s_and(m, active_now, s_not(m, any_match))
         : active_now;
      rtlil_sig_t pend_d = s_or(m, en_in, wait_now);
      lv_vec_t held_d = lv_vec_mux(b, en_in, lv_in,
                                   lv_vec_mux(b, wait_now, held_q, zero_lv));
      lv_vec_ff_update(b, held_q, held_d);
      out->alive = s_or(m, out->alive, wait_now);
      out->alive = s_or(m, out->alive, r2.alive);
      lv_ff_update(b, pend_q, pend_d);
      return;
   }

   if (hi > MAX_LV_UNROLL)
      fatal_at(where != NULL ? vlog_loc(where) : b->loc,
               "sorry, SVA delay upper bound too large for formal synthesis "
               "with local variables");

   rtlil_sig_t en_d[MAX_LV_UNROLL + 1];
   lv_vec_t lv_d[MAX_LV_UNROLL + 1];
   en_d[0] = en0;
   lv_d[0] = lv0;
   lv_vec_t zero_lv = lv_vec_zero(b);
   for (int64_t d = 1; d <= hi; d++) {
      rtlil_sig_t step_en = s_and(m, en_d[d - 1], b->enable);
      en_d[d] = lv_reg(b, step_en);
      en_d[d] = s_and(m, s_and(m, en_d[d], b->enable),
                      s_not(m, b->slot_start));
      lv_d[d] = lv_vec_reg(b, lv_vec_mux(b, step_en, lv_d[d - 1], zero_lv));
   }

   for (int64_t d = 0; d < hi; d++)
      out->alive = s_or(m, out->alive, s_and(m, en_d[d], b->enable));

   if (lo == hi) {
      lv_seq_t r2 = synth_seq(b, s2, en_d[lo], lv_d[lo]);
      for (int k = 0; k < r2.ns; k++)
         seq_add_stream(out, r2.s[k].match, r2.s[k].lv, r2.s[k].empty, where);
      out->alive = s_or(m, out->alive, r2.alive);
   }
   else if (single_src && vlog_kind(s2) != V_SVA_OP) {
      rtlil_sig_t comb_en = c0(m);
      lv_vec_t comb_lv = lv_d[hi];
      for (int64_t d = hi; d >= lo; d--) {
         comb_en = s_or(m, comb_en, en_d[d]);
         if (d < hi)
            comb_lv = lv_vec_mux(b, en_d[d], lv_d[d], comb_lv);
      }
      lv_seq_t r2 = synth_seq(b, s2, comb_en, comb_lv);
      for (int k = 0; k < r2.ns; k++)
         seq_add_stream(out, r2.s[k].match, r2.s[k].lv, r2.s[k].empty, where);
      out->alive = s_or(m, out->alive, r2.alive);
   }
   else {
      for (int64_t d = lo; d <= hi; d++) {
         lv_seq_t r2 = synth_seq(b, s2, en_d[d], lv_d[d]);
         for (int k = 0; k < r2.ns; k++)
            seq_add_stream(out, r2.s[k].match, r2.s[k].lv, r2.s[k].empty,
                           where);
         out->alive = s_or(m, out->alive, r2.alive);
      }
   }
}

static lv_seq_t synth_seq(lv_builder_t *b, vlog_node_t v,
                          rtlil_sig_t start_en, lv_vec_t in_lv)
{
   rtlil_mod_t *m = b->m;
   lv_seq_t out = {};
   out.alive = c0(m);

   start_en = s_and(m, start_en, b->enable);

   if (vlog_kind(v) != V_SVA_OP) {
      rtlil_sig_t cond = synth_bool_lv(b, v, &in_lv);
      seq_add_stream(&out, s_and(m, start_en, cond), in_lv, false, v);
      return out;
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   switch (op) {
   case V_SVA_CLOCKED:
      return synth_seq(b, vlog_param(v, 0), start_en, in_lv);

   case V_SVA_MATCH:
      {
         lv_seq_t inner = synth_seq(b, vlog_param(v, 0), start_en, in_lv);
         out.alive = inner.alive;
         for (int i = 0; i < inner.ns; i++) {
            lv_vec_t lv = inner.s[i].lv;
            apply_match_items(b, v, &lv);
            seq_add_stream(&out, inner.s[i].match, lv, inner.s[i].empty, v);
         }
         return out;
      }

   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (np == 2) {
            vlog_node_t s1 = vlog_param(v, 0);
            vlog_node_t s2 = vlog_param(v, 1);
            bool saved_ret = b->retire_on_match;
            b->retire_on_match = false;
            lv_seq_t r1 = synth_seq(b, s1, start_en, in_lv);
            b->retire_on_match = saved_ret;
            out.alive = s_or(m, out.alive, r1.alive);
            bool single_src = seq_is_single_match(s1);
            for (int i = 0; i < r1.ns; i++) {
               if (r1.s[i].empty) {
                  if (hi == 0) {
                     lv_seq_t r2 = synth_seq(b, s2, r1.s[i].match, r1.s[i].lv);
                     for (int k = 0; k < r2.ns; k++)
                        if (r2.s[k].empty)
                           seq_add_stream(&out, r2.s[k].match, r2.s[k].lv,
                                          true, v);
                     continue;
                  }
                  int64_t dlo = lo > 0 ? lo - 1 : 0;
                  int64_t dhi = hi < 0 ? -1 : hi - 1;
                  emit_delay_chain(b, s2, r1.s[i].match, r1.s[i].lv,
                                   dlo, dhi, single_src, start_en, &out, v);
               }
               else {
                  emit_delay_chain(b, s2, r1.s[i].match, r1.s[i].lv,
                                   lo, hi, single_src, start_en, &out, v);
               }
            }
            return out;
         }
         else if (np == 1) {
            emit_delay_chain(b, vlog_param(v, 0), start_en, in_lv,
                             lo, hi, true, start_en, &out, v);
            return out;
         }
         fatal_lv(v, "malformed SVA delay with local variables");
      }

   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         vlog_node_t body = vlog_param(v, 0);

         if (lo == 0)
            seq_add_stream(&out, start_en, in_lv, true, v);
         if (hi == 0)
            return out;

         if (hi < 0) {
            if (lo > MAX_LV_UNROLL)
               fatal_at(vlog_loc(v), "sorry, SVA repetition lower bound too "
                        "large for formal synthesis with local variables");
            if (!seq_is_single_match(body))
               fatal_lv(v, "unbounded SVA repetition of multi-match sequence "
                        "with local variables");

            rtlil_sig_t clear = s_or(m, start_en, b->slot_start);
            rtlil_sig_t iter_q = lv_wire_q(b, 1, 0);
            rtlil_sig_t prev_iter = s_and(m, iter_q, s_not(m, clear));
            rtlil_sig_t iter_en = s_and(m, s_or(m, start_en, prev_iter),
                                        b->enable);
            int cw = 1;
            while ((1LL << cw) <= lo && cw < 8)
               cw++;
            rtlil_sig_t cnt_q = lo > 1 ? lv_wire_q(b, cw, 0)
                                       : c0(m);
            rtlil_sig_t base_cnt = lo > 1
               ? s_mux(m, clear, rtlil_sig_const(m, cw, 0), cnt_q)
               : c0(m);
            lv_vec_t loop_lv_q = lv_vec_wire_q(b);
            lv_vec_t lv_body = lv_vec_mux(b, start_en, in_lv, loop_lv_q);

            bool saved_ret = b->retire_on_match;
            b->retire_on_match = false;
            lv_seq_t rb = synth_seq(b, body, iter_en, lv_body);
            b->retire_on_match = saved_ret;
            if (rb.ns > 1)
               fatal_lv(v, "unbounded SVA repetition with branching "
                        "local-variable updates");
            rtlil_sig_t bmatch = rb.ns == 1 ? rb.s[0].match : c0(m);
            lv_vec_t blv = rb.ns == 1 ? rb.s[0].lv : lv_body;

            rtlil_sig_t do_emit = bmatch;
            rtlil_sig_t next_cnt;
            if (lo <= 1) {
               next_cnt = c0(m);
            }
            else {
               rtlil_sig_t one = rtlil_sig_const(m, cw, 1);
               rtlil_sig_t lim = rtlil_sig_const(m, cw, lo);
               rtlil_sig_t sum = rtlil_binop(m, "$add", base_cnt, one, cw,
                                             false, false);
               rtlil_sig_t reached = rtlil_binop(m, "$ge", sum, lim, 1,
                                                 false, false);
               do_emit = s_and(m, bmatch, reached);
               next_cnt = s_mux(m, reached, lim, sum);
               next_cnt = s_mux(m, bmatch, next_cnt, base_cnt);
               next_cnt = s_mux(m, b->enable, next_cnt,
                                rtlil_sig_const(m, cw, 0));
            }
            if (rb.ns == 1)
               seq_add_stream(&out, do_emit, blv, rb.s[0].empty, v);
            rtlil_sig_t iter_next = s_and(m, bmatch, b->enable);
            out.alive = s_or(m, out.alive, iter_next);
            out.alive = s_or(m, out.alive, rb.alive);

            lv_vec_t loop_d = lv_vec_mux(b, bmatch, blv, loop_lv_q);
            lv_vec_ff_update(b, loop_lv_q, loop_d);
            lv_ff_update(b, iter_q, iter_next);
            if (lo > 1)
               lv_ff_update(b, cnt_q, next_cnt);
            return out;
         }

         if (hi > MAX_LV_UNROLL)
            fatal_at(vlog_loc(v),
                     "sorry, SVA repetition upper bound too large for formal "
                     "synthesis with local variables");

         lv_seq_t prev = {};
         seq_add_stream(&prev, start_en, in_lv, false, v);
         for (int64_t k = 1; k <= hi; k++) {
            lv_seq_t next = {};
            next.alive = c0(m);
            for (int i = 0; i < prev.ns; i++) {
               rtlil_sig_t en_k = prev.s[i].match;
               lv_vec_t lv_k = prev.s[i].lv;
               if (k > 1) {
                  out.alive = s_or(m, out.alive, s_and(m, en_k, b->enable));
                  en_k = s_and(m,
                               s_and(m, lv_reg(b, s_and(m, en_k, b->enable)),
                                     b->enable),
                               s_not(m, b->slot_start));
                  lv_k = lv_vec_reg(b, lv_k);
               }
               lv_seq_t rk = synth_seq(b, body, en_k, lv_k);
               out.alive = s_or(m, out.alive, rk.alive);
               for (int j = 0; j < rk.ns; j++) {
                  seq_add_stream(&next, rk.s[j].match, rk.s[j].lv,
                                 rk.s[j].empty, v);
                  if (k >= lo)
                     seq_add_stream(&out, rk.s[j].match, rk.s[j].lv,
                                    rk.s[j].empty, v);
               }
            }
            prev = next;
         }
         return out;
      }

   case V_SVA_OR:
      {
         lv_seq_t r1 = synth_seq(b, vlog_param(v, 0), start_en, in_lv);
         lv_seq_t r2 = synth_seq(b, vlog_param(v, 1), start_en, in_lv);
         out.alive = s_or(m, r1.alive, r2.alive);
         for (int i = 0; i < r1.ns; i++)
            seq_add_stream(&out, r1.s[i].match, r1.s[i].lv, r1.s[i].empty, v);
         for (int i = 0; i < r2.ns; i++)
            seq_add_stream(&out, r2.s[i].match, r2.s[i].lv, r2.s[i].empty, v);
         return out;
      }

   case V_SVA_AND:
   case V_SVA_INTERSECT:
      {
         vlog_node_t s1 = vlog_param(v, 0);
         vlog_node_t s2 = vlog_param(v, 1);
         const bool isect = op == V_SVA_INTERSECT;
         uint32_t w1 = seq_assigned_mask(b, s1);
         uint32_t w2 = seq_assigned_mask(b, s2);
         lv_vec_t held_in = lv_vec_hold(b, start_en, in_lv);

         bool saved_ret = b->retire_on_match;
         b->retire_on_match = false;
         lv_seq_t r1 = synth_seq(b, s1, start_en, in_lv);
         lv_seq_t r2 = synth_seq(b, s2, start_en, in_lv);
         b->retire_on_match = saved_ret;

         if (isect) {
            out.alive = s_and(m, r1.alive, r2.alive);
            for (int i = 0; i < r1.ns; i++) {
               for (int j = 0; j < r2.ns; j++) {
                  if (r1.s[i].empty != r2.s[j].empty)
                     continue;
                  rtlil_sig_t mm = s_and(m, r1.s[i].match, r2.s[j].match);
                  lv_vec_t merged = {};
                  for (int k = 0; k < b->nlocals; k++) {
                     if ((w1 >> k) & 1)
                        merged.v[k] = r1.s[i].lv.v[k];
                     else if ((w2 >> k) & 1)
                        merged.v[k] = r2.s[j].lv.v[k];
                     else
                        merged.v[k] = held_in.v[k];
                  }
                  seq_add_stream(&out, mm, merged, r1.s[i].empty, v);
               }
            }
            return out;
         }

         rtlil_sig_t any_done1 = c0(m), any_done2 = c0(m);
         for (int i = 0; i < r1.ns; i++) {
            for (int j = 0; j < r2.ns; j++) {
               rtlil_wire_t *d1w = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
               rtlil_wire_set_init(d1w, c0(m));
               rtlil_sig_t d1q = rtlil_sig_from_wire(m, d1w);
               rtlil_sig_t d1prev = s_and(m,
                                          s_mux(m, s_or(m, start_en,
                                                        b->slot_start),
                                                c0(m), d1q),
                                          b->enable);
               rtlil_sig_t d1 = s_or(m, d1prev, r1.s[i].match);

               rtlil_wire_t *d2w = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
               rtlil_wire_set_init(d2w, c0(m));
               rtlil_sig_t d2q = rtlil_sig_from_wire(m, d2w);
               rtlil_sig_t d2prev = s_and(m,
                                          s_mux(m, s_or(m, start_en,
                                                        b->slot_start),
                                                c0(m), d2q),
                                          b->enable);
               rtlil_sig_t d2 = s_or(m, d2prev, r2.s[j].match);

               if (b->multiclock) {
                  rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
                  rtlil_cell_param_int(c, "WIDTH", 1);
                  rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, d1, d1q));
                  rtlil_cell_connect(c, "Q", d1q);
                  c = rtlil_add_cell(m, "$ff", NULL);
                  rtlil_cell_param_int(c, "WIDTH", 1);
                  rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, d2, d2q));
                  rtlil_cell_connect(c, "Q", d2q);
               }
               else {
                  rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
                  rtlil_cell_param_int(c, "WIDTH", 1);
                  rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                                        b->clk_rising ? 1 : 0);
                  rtlil_cell_connect(c, "CLK", b->clk);
                  rtlil_cell_connect(c, "D", d1);
                  rtlil_cell_connect(c, "Q", d1q);
                  c = rtlil_add_cell(m, "$dff", NULL);
                  rtlil_cell_param_int(c, "WIDTH", 1);
                  rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                                        b->clk_rising ? 1 : 0);
                  rtlil_cell_connect(c, "CLK", b->clk);
                  rtlil_cell_connect(c, "D", d2);
                  rtlil_cell_connect(c, "Q", d2q);
               }

               lv_vec_t d1_lv = lv_vec_hold(b, r1.s[i].match, r1.s[i].lv);
               lv_vec_t d2_lv = lv_vec_hold(b, r2.s[j].match, r2.s[j].lv);

               rtlil_sig_t mm = s_or(m, s_and(m, r1.s[i].match, d2),
                                     s_and(m, r2.s[j].match, d1));
               lv_vec_t merged = {};
               for (int k = 0; k < b->nlocals; k++) {
                  if ((w1 >> k) & 1)
                     merged.v[k] = d1_lv.v[k];
                  else if ((w2 >> k) & 1)
                     merged.v[k] = d2_lv.v[k];
                  else
                     merged.v[k] = held_in.v[k];
               }
               seq_add_stream(&out, mm, merged,
                              r1.s[i].empty && r2.s[j].empty, v);
               any_done1 = s_or(m, any_done1, d1);
               any_done2 = s_or(m, any_done2, d2);
            }
         }
         out.alive = s_or(m,
            s_and(m, r1.alive, s_or(m, any_done2, r2.alive)),
            s_and(m, r2.alive, s_or(m, any_done1, r1.alive)));
         return out;
      }

   case V_SVA_THROUGHOUT:
      {
         lv_vec_t held_in = lv_vec_hold(b, start_en, in_lv);
         rtlil_sig_t cond = synth_bool_lv(b, vlog_param(v, 0), &held_in);

         rtlil_wire_t *tw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(tw, c0(m));
         rtlil_sig_t tq = rtlil_sig_from_wire(m, tw);
         rtlil_sig_t prev_ok = s_mux(m, start_en, c1(m),
                                     s_and(m, tq, s_not(m, b->slot_start)));
         rtlil_sig_t ok_now = s_and(m, s_and(m, prev_ok, cond), b->enable);
         if (b->multiclock) {
            rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, ok_now, tq));
            rtlil_cell_connect(c, "Q", tq);
         }
         else {
            rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", b->clk);
            rtlil_cell_connect(c, "D", ok_now);
            rtlil_cell_connect(c, "Q", tq);
         }

         lv_seq_t inner = synth_seq(b, vlog_param(v, 1), start_en, in_lv);
         out.alive = s_and(m, inner.alive, ok_now);
         for (int i = 0; i < inner.ns; i++)
            seq_add_stream(&out, s_and(m, inner.s[i].match, ok_now),
                           inner.s[i].lv, inner.s[i].empty, v);
         return out;
      }

   case V_SVA_FIRST_MATCH:
      {
         bool saved_ret = b->retire_on_match;
         b->retire_on_match = true;
         lv_seq_t inner = synth_seq(b, vlog_param(v, 0), start_en, in_lv);
         b->retire_on_match = saved_ret;
         rtlil_wire_t *fw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(fw, c0(m));
         rtlil_sig_t fq = rtlil_sig_from_wire(m, fw);
         rtlil_sig_t seen_prev = s_and(m,
                                       s_mux(m, s_or(m, start_en,
                                                     b->slot_start),
                                             c0(m), fq),
                                       b->enable);
         rtlil_sig_t not_seen = s_not(m, seen_prev);

         rtlil_sig_t any_m = c0(m);
         for (int i = 0; i < inner.ns; i++) {
            rtlil_sig_t fm = s_and(m, inner.s[i].match, not_seen);
            any_m = s_or(m, any_m, fm);
            seq_add_stream(&out, fm, inner.s[i].lv, inner.s[i].empty, v);
         }
         rtlil_sig_t seen_now = s_and(m, s_or(m, seen_prev, any_m), b->enable);
         if (b->multiclock) {
            rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, seen_now, fq));
            rtlil_cell_connect(c, "Q", fq);
         }
         else {
            rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", b->clk);
            rtlil_cell_connect(c, "D", seen_now);
            rtlil_cell_connect(c, "Q", fq);
         }
         out.alive = s_and(m, inner.alive, s_not(m, seen_now));
         return out;
      }

   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      {
         vlog_node_t operand = vlog_param(v, 0);
         if (vlog_kind(operand) == V_SVA_OP)
            fatal_lv(v, "non-Boolean goto/non-consecutive repetition with "
                     "local variables");
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (lo < 1)
            fatal_lv(v, "goto/non-consecutive repetition with lower bound 0 "
                     "and local variables");
         if (hi < 0 || lo != hi)
            fatal_lv(v, "range goto/non-consecutive repetition with "
                     "local variables");
         if (lo > MAX_LV_UNROLL)
            fatal_lv(v, "goto/non-consecutive repetition bound too large with "
                     "local variables");

         rtlil_sig_t clear = s_or(m, start_en, b->slot_start);
         rtlil_sig_t act_q = lv_wire_q(b, 1, 0);
         int cw = 1;
         while ((1LL << cw) <= lo && cw < 8)
            cw++;
         rtlil_sig_t cnt_q = lo > 1 ? lv_wire_q(b, cw, 0) : c0(m);
         lv_vec_t held_q = lv_vec_wire_q(b);
         lv_vec_t lv_used = lv_vec_mux(b, start_en, in_lv, held_q);

         rtlil_sig_t prev_act = s_and(m, act_q, s_not(m, clear));
         rtlil_sig_t active_now = s_and(m, s_or(m, start_en, prev_act),
                                        b->enable);
         rtlil_sig_t cond = synth_bool_lv(b, operand, &lv_used);
         rtlil_sig_t base_cnt = lo > 1
            ? s_mux(m, clear, rtlil_sig_const(m, cw, 0), cnt_q)
            : c0(m);
         rtlil_sig_t reached;
         rtlil_sig_t next_cnt;
         if (lo <= 1) {
            reached = c1(m);
            next_cnt = c0(m);
         }
         else {
            rtlil_sig_t lim1 = rtlil_sig_const(m, cw, lo - 1);
            reached = rtlil_binop(m, "$eq", base_cnt, lim1, 1, false, false);
            rtlil_sig_t one = rtlil_sig_const(m, cw, 1);
            rtlil_sig_t sum = rtlil_binop(m, "$add", base_cnt, one, cw,
                                          false, false);
            next_cnt = s_mux(m, cond, s_mux(m, reached,
                                            rtlil_sig_const(m, cw, lo), sum),
                             base_cnt);
            next_cnt = s_mux(m, b->enable, next_cnt,
                             rtlil_sig_const(m, cw, 0));
         }
         rtlil_sig_t goto_match = s_and(m, active_now,
                                        s_and(m, cond, reached));
         rtlil_sig_t act_next = s_and(m, active_now, s_not(m, goto_match));
         rtlil_sig_t match = goto_match;
         rtlil_sig_t alive_here = act_next;
         if (op == V_SVA_NONCONS) {
            rtlil_sig_t tail_q = lv_wire_q(b, 1, 0);
            rtlil_sig_t tail_now = s_and(m, s_and(m, tail_q, s_not(m, clear)),
                                         b->enable);
            rtlil_sig_t tail_match = s_and(m, tail_now, s_not(m, cond));
            rtlil_sig_t tail_next = s_and(m, s_or(m, goto_match, tail_match),
                                          b->enable);
            lv_ff_update(b, tail_q, tail_next);
            match = s_or(m, goto_match, tail_match);
            alive_here = s_or(m, act_next, tail_next);
         }
         lv_vec_t held_d = lv_vec_mux(b, alive_here, lv_used, lv_vec_zero(b));
         lv_vec_ff_update(b, held_q, held_d);
         seq_add_stream(&out, match, lv_used, false, v);
         out.alive = s_or(m, out.alive, alive_here);
         lv_ff_update(b, act_q, act_next);
         if (lo > 1)
            lv_ff_update(b, cnt_q, next_cnt);
         return out;
      }

   default:
      fatal_lv(v, "unsupported SVA sequence operator with local variables");
   }
}

static lv_prop_t synth_seq_as_prop(lv_builder_t *b, vlog_node_t v,
                                   rtlil_sig_t start_en, lv_vec_t in_lv)
{
   rtlil_mod_t *m = b->m;
   bool saved_ret = b->retire_on_match;
   b->retire_on_match = true;
   lv_seq_t seq = synth_seq(b, v, start_en, in_lv);
   b->retire_on_match = saved_ret;

   rtlil_wire_t *aw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
   rtlil_wire_set_init(aw, c0(m));
   rtlil_sig_t aq = rtlil_sig_from_wire(m, aw);

   rtlil_sig_t active = s_and(m, s_or(m, start_en,
                                      s_and(m, aq, s_not(m, b->slot_start))),
                              b->enable);
   rtlil_sig_t any_match = c0(m);
   for (int i = 0; i < seq.ns; i++)
      any_match = s_or(m, any_match, seq.s[i].match);

   rtlil_sig_t succ = s_and(m, active, any_match);
   rtlil_sig_t cont = s_and(m, active, s_and(m, s_not(m, any_match), seq.alive));
   rtlil_sig_t fail = s_and(m, active,
                            s_and(m, s_not(m, any_match), s_not(m, seq.alive)));

   if (b->multiclock) {
      rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
      rtlil_cell_param_int(c, "WIDTH", 1);
      rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, cont, aq));
      rtlil_cell_connect(c, "Q", aq);
   }
   else {
      rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
      rtlil_cell_param_int(c, "WIDTH", 1);
      rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
      rtlil_cell_connect(c, "CLK", b->clk);
      rtlil_cell_connect(c, "D", cont);
      rtlil_cell_connect(c, "Q", aq);
   }

   return (lv_prop_t){
      .fail = fail,
      .succ_nv = succ,
      .succ_vac = c0(m),
      .alive = cont,
   };
}

static lv_prop_t synth_prop(lv_builder_t *b, vlog_node_t v,
                            rtlil_sig_t start_en, lv_vec_t in_lv)
{
   rtlil_mod_t *m = b->m;
   start_en = s_and(m, start_en, b->enable);

   if (vlog_kind(v) != V_SVA_OP) {
      rtlil_sig_t cond = synth_bool_lv(b, v, &in_lv);
      return (lv_prop_t){
         .fail = s_and(m, start_en, s_not(m, cond)),
         .succ_nv = s_and(m, start_en, cond),
         .succ_vac = c0(m),
         .alive = c0(m),
      };
   }

   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);

   if (op == V_SVA_CLOCKED)
      return synth_prop(b, vlog_param(v, 0), start_en, in_lv);

   if (lv_is_seq_expr(v))
      return synth_seq_as_prop(b, v, start_en, in_lv);

   switch (op) {
   case V_SVA_WEAK:
      return synth_seq_as_prop(b, vlog_param(v, 0), start_en, in_lv);

   case V_SVA_STRONG:
      fatal_lv(v, "strong sequence with local variables");

   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
      {
         const bool overlap = op == V_SVA_IMPL_OVER;
         vlog_node_t ante_node = vlog_param(v, 0);
         vlog_node_t cons_node = vlog_param(v, 1);

         if (seq_has_unbounded_multimatch(ante_node))
            fatal_at(vlog_loc(ante_node),
                     "sorry, unbounded local-variable sequence in implication "
                     "antecedent requires first_match");

         lv_seq_t ante = synth_seq(b, ante_node, start_en, in_lv);

         rtlil_sig_t fail = c0(m);
         rtlil_sig_t cons_alive = c0(m);
         rtlil_sig_t any_nv_now = c0(m);
         rtlil_sig_t delay_alive = c0(m);

         for (int i = 0; i < ante.ns; i++) {
            rtlil_sig_t pen = ante.s[i].match;
            lv_vec_t plv = ante.s[i].lv;
            if (!overlap) {
               delay_alive = s_or(m, delay_alive, s_and(m, pen, b->enable));
               pen = s_and(m,
                           s_and(m, lv_reg(b, s_and(m, pen, b->enable)),
                                 b->enable),
                           s_not(m, b->slot_start));
               plv = lv_vec_reg(b, plv);
            }

            lv_prop_t cp = synth_prop(b, cons_node, pen, plv);
            fail = s_or(m, fail, cp.fail);
            any_nv_now = s_or(m, any_nv_now, cp.succ_nv);
            cons_alive = s_or(m, cons_alive, cp.alive);
         }

         rtlil_sig_t still_alive = s_or(m, ante.alive,
                                        s_or(m, delay_alive, cons_alive));

         rtlil_wire_t *actw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(actw, c0(m));
         rtlil_sig_t actq = rtlil_sig_from_wire(m, actw);
         rtlil_sig_t active = s_and(m,
                                    s_or(m, start_en,
                                         s_and(m, actq,
                                               s_not(m, b->slot_start))),
                                    b->enable);

         rtlil_wire_t *nvw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(nvw, c0(m));
         rtlil_sig_t nvq = rtlil_sig_from_wire(m, nvw);
         rtlil_sig_t nv_prev = s_and(m,
                                     s_mux(m, s_or(m, start_en,
                                                   b->slot_start),
                                           c0(m), nvq),
                                     b->enable);
         rtlil_sig_t nv_seen = s_or(m, nv_prev, any_nv_now);

         rtlil_sig_t fail_out = s_and(m, active, fail);
         rtlil_sig_t cont = s_and(m, active,
                                  s_and(m, s_not(m, fail), still_alive));
         rtlil_sig_t done = s_and(m, active,
                                  s_and(m, s_not(m, fail),
                                        s_not(m, still_alive)));
         rtlil_sig_t succ_nv = s_and(m, done, nv_seen);
         rtlil_sig_t succ_vac = s_and(m, done, s_not(m, nv_seen));

         rtlil_sig_t nv_next = s_and(m, cont, nv_seen);
         if (b->multiclock) {
            rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, cont, actq));
            rtlil_cell_connect(c, "Q", actq);
            c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, nv_next, nvq));
            rtlil_cell_connect(c, "Q", nvq);
         }
         else {
            rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", b->clk);
            rtlil_cell_connect(c, "D", cont);
            rtlil_cell_connect(c, "Q", actq);
            c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", b->clk);
            rtlil_cell_connect(c, "D", nv_next);
            rtlil_cell_connect(c, "Q", nvq);
         }

         return (lv_prop_t){
            .fail = fail_out,
            .succ_nv = succ_nv,
            .succ_vac = succ_vac,
            .alive = cont,
         };
      }

   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
      {
         const bool overlap = op == V_SVA_FOLLOW_OVER;
         vlog_node_t ante_node = vlog_param(v, 0);
         vlog_node_t cons_node = vlog_param(v, 1);

         if (seq_has_unbounded_multimatch(ante_node))
            fatal_at(vlog_loc(ante_node),
                     "sorry, unbounded local-variable sequence in implication "
                     "antecedent requires first_match");

         lv_seq_t ante = synth_seq(b, ante_node, start_en, in_lv);
         rtlil_sig_t any_succ = c0(m);
         rtlil_sig_t cons_alive = c0(m);
         rtlil_sig_t delay_alive = c0(m);

         for (int i = 0; i < ante.ns; i++) {
            rtlil_sig_t pen = ante.s[i].match;
            lv_vec_t plv = ante.s[i].lv;
            if (!overlap) {
               delay_alive = s_or(m, delay_alive, s_and(m, pen, b->enable));
               pen = s_and(m,
                           s_and(m, lv_reg(b, s_and(m, pen, b->enable)),
                                 b->enable),
                           s_not(m, b->slot_start));
               plv = lv_vec_reg(b, plv);
            }
            lv_prop_t cp = synth_prop(b, cons_node, pen, plv);
            any_succ = s_or(m, any_succ, s_or(m, cp.succ_nv, cp.succ_vac));
            cons_alive = s_or(m, cons_alive, cp.alive);
         }

         rtlil_sig_t still_alive = s_or(m, ante.alive,
                                        s_or(m, delay_alive, cons_alive));

         rtlil_wire_t *actw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(actw, c0(m));
         rtlil_sig_t actq = rtlil_sig_from_wire(m, actw);
         rtlil_sig_t active = s_and(m,
                                    s_or(m, start_en,
                                         s_and(m, actq,
                                               s_not(m, b->slot_start))),
                                    b->enable);

         rtlil_sig_t succ_out = s_and(m, active, any_succ);
         rtlil_sig_t cont = s_and(m, active,
                                  s_and(m, s_not(m, any_succ), still_alive));
         rtlil_sig_t fail_out = s_and(m, active,
                                      s_and(m, s_not(m, any_succ),
                                            s_not(m, still_alive)));

         if (b->multiclock) {
            rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, cont, actq));
            rtlil_cell_connect(c, "Q", actq);
         }
         else {
            rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", b->clk);
            rtlil_cell_connect(c, "D", cont);
            rtlil_cell_connect(c, "Q", actq);
         }

         return (lv_prop_t){
            .fail = fail_out,
            .succ_nv = succ_out,
            .succ_vac = c0(m),
            .alive = cont,
         };
      }

   case V_SVA_IF:
      {
         rtlil_sig_t cond = synth_bool_lv(b, vlog_value(v), &in_lv);
         rtlil_sig_t en_t = s_and(m, start_en, cond);
         rtlil_sig_t en_f = s_and(m, start_en, s_not(m, cond));

         lv_prop_t pt = synth_prop(b, vlog_param(v, 0), en_t, in_lv);
         if (np > 1) {
            lv_prop_t pf = synth_prop(b, vlog_param(v, 1), en_f, in_lv);
            return (lv_prop_t){
               .fail = s_or(m, pt.fail, pf.fail),
               .succ_nv = s_or(m, pt.succ_nv, pf.succ_nv),
               .succ_vac = s_or(m, pt.succ_vac, pf.succ_vac),
               .alive = s_or(m, pt.alive, pf.alive),
            };
         }
         return (lv_prop_t){
            .fail = pt.fail,
            .succ_nv = pt.succ_nv,
            .succ_vac = s_or(m, pt.succ_vac, en_f),
            .alive = pt.alive,
         };
      }

   case V_SVA_NOT:
      {
         lv_prop_t p = synth_prop(b, vlog_param(v, 0), start_en, in_lv);
         return (lv_prop_t){
            .fail = s_or(m, p.succ_nv, p.succ_vac),
            .succ_nv = p.fail,
            .succ_vac = c0(m),
            .alive = p.alive,
         };
      }

   case V_SVA_AND:
   case V_SVA_OR:
      {
         const bool is_and = op == V_SVA_AND;
         lv_prop_t p1 = synth_prop(b, vlog_param(v, 0), start_en, in_lv);
         lv_prop_t p2 = synth_prop(b, vlog_param(v, 1), start_en, in_lv);

         rtlil_wire_t *w1 = rtlil_add_wire(m, NULL, 2, RTLIL_PORT_NONE);
         rtlil_wire_set_init(w1, rtlil_sig_zero(m, 2));
         rtlil_sig_t q1 = rtlil_sig_from_wire(m, w1);
         rtlil_wire_t *w2 = rtlil_add_wire(m, NULL, 2, RTLIL_PORT_NONE);
         rtlil_wire_set_init(w2, rtlil_sig_zero(m, 2));
         rtlil_sig_t q2 = rtlil_sig_from_wire(m, w2);

         rtlil_sig_t clr = s_or(m, start_en, b->slot_start);
         rtlil_sig_t s1_prev = s_and(m, s_mux(m, clr, c0(m),
                                              rtlil_sig_bit(m, q1, 0)),
                                     b->enable);
         rtlil_sig_t n1_prev = s_and(m, s_mux(m, clr, c0(m),
                                              rtlil_sig_bit(m, q1, 1)),
                                     b->enable);
         rtlil_sig_t s2_prev = s_and(m, s_mux(m, clr, c0(m),
                                              rtlil_sig_bit(m, q2, 0)),
                                     b->enable);
         rtlil_sig_t n2_prev = s_and(m, s_mux(m, clr, c0(m),
                                              rtlil_sig_bit(m, q2, 1)),
                                     b->enable);

         rtlil_wire_t *fw1 = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(fw1, c0(m));
         rtlil_sig_t fq1 = rtlil_sig_from_wire(m, fw1);
         rtlil_wire_t *fw2 = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(fw2, c0(m));
         rtlil_sig_t fq2 = rtlil_sig_from_wire(m, fw2);
         rtlil_sig_t f1_prev = s_and(m, s_mux(m, clr, c0(m), fq1),
                                     b->enable);
         rtlil_sig_t f2_prev = s_and(m, s_mux(m, clr, c0(m), fq2),
                                     b->enable);

         rtlil_sig_t t1 = s_or(m, s1_prev, s_or(m, p1.succ_nv, p1.succ_vac));
         rtlil_sig_t t2 = s_or(m, s2_prev, s_or(m, p2.succ_nv, p2.succ_vac));
         rtlil_sig_t nv1 = s_or(m, n1_prev, p1.succ_nv);
         rtlil_sig_t nv2 = s_or(m, n2_prev, p2.succ_nv);
         rtlil_sig_t f1 = s_or(m, f1_prev, p1.fail);
         rtlil_sig_t f2 = s_or(m, f2_prev, p2.fail);

         rtlil_wire_t *actw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(actw, c0(m));
         rtlil_sig_t actq = rtlil_sig_from_wire(m, actw);
         rtlil_sig_t active = s_and(m,
                                    s_or(m, start_en,
                                         s_and(m, actq,
                                               s_not(m, b->slot_start))),
                                    b->enable);

         rtlil_sig_t fail, succ, nv_any;
         nv_any = s_or(m, nv1, nv2);
         if (is_and) {
            fail = s_and(m, active, s_or(m, f1, f2));
            succ = s_and(m, active, s_and(m, t1, t2));
         }
         else {
            succ = s_and(m, active, s_or(m, t1, t2));
            fail = s_and(m, active, s_and(m, f1, f2));
         }
         rtlil_sig_t cont = s_and(m, active,
                                  s_and(m, s_not(m, fail), s_not(m, succ)));

         rtlil_sig_t parts1[2] = { s_and(m, cont, nv1), s_and(m, cont, t1) };
         rtlil_sig_t parts2[2] = { s_and(m, cont, nv2), s_and(m, cont, t2) };
         rtlil_sig_t d1 = rtlil_sig_concat(m, parts1, 2);
         rtlil_sig_t d2 = rtlil_sig_concat(m, parts2, 2);
         rtlil_sig_t df1 = s_and(m, cont, f1);
         rtlil_sig_t df2 = s_and(m, cont, f2);

         rtlil_sig_t d_list[5] = { d1, d2, df1, df2, cont };
         rtlil_sig_t q_list[5] = { q1, q2, fq1, fq2, actq };
         for (int i = 0; i < 5; i++) {
            if (b->multiclock) {
               rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
               rtlil_cell_param_int(c, "WIDTH", d_list[i].width);
               rtlil_cell_connect(c, "D",
                                  rtlil_mux(m, b->mc_edge, d_list[i],
                                            q_list[i]));
               rtlil_cell_connect(c, "Q", q_list[i]);
            }
            else {
               rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
               rtlil_cell_param_int(c, "WIDTH", d_list[i].width);
               rtlil_cell_param_bits(c, "CLK_POLARITY", 1,
                                     b->clk_rising ? 1 : 0);
               rtlil_cell_connect(c, "CLK", b->clk);
               rtlil_cell_connect(c, "D", d_list[i]);
               rtlil_cell_connect(c, "Q", q_list[i]);
            }
         }

         return (lv_prop_t){
            .fail = fail,
            .succ_nv = s_and(m, succ, nv_any),
            .succ_vac = s_and(m, succ, s_not(m, nv_any)),
            .alive = cont,
         };
      }

   case V_SVA_NEXTTIME:
      {
         int64_t lo = 1, hi = 1;
         if (vlog_has_left(v))
            lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi || hi > MAX_LV_UNROLL)
            fatal_lv(v, "SVA nexttime range with local variables");
         rtlil_sig_t en = start_en;
         lv_vec_t lv = in_lv;
         rtlil_sig_t dalive = c0(m);
         for (int64_t k = 0; k < hi; k++) {
            dalive = s_or(m, dalive, s_and(m, en, b->enable));
            en = s_and(m,
                       s_and(m, lv_reg(b, s_and(m, en, b->enable)), b->enable),
                       s_not(m, b->slot_start));
            lv = lv_vec_reg(b, lv);
         }
         lv_prop_t p = synth_prop(b, vlog_param(v, 0), en, lv);
         p.alive = s_or(m, p.alive, dalive);
         return p;
      }

   case V_SVA_DISABLE:
      {
         vlog_node_t dexpr = strip_disable_helper(vlog_value(v));
         rtlil_sig_t dis = dexpr != NULL ? synth_bool_lv(b, dexpr, &in_lv)
                                         : c0(m);
         if (b->multiclock)
            dis = lv_reg_global_ff(m, dis, 0);
         rtlil_sig_t saved_en = b->enable;
         b->enable = s_and(m, saved_en, s_not(m, dis));
         lv_prop_t r = synth_prop(b, vlog_param(v, 0), start_en, in_lv);
         b->enable = saved_en;
         return r;
      }

   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      {
         bool accept = op == V_SVA_ACCEPT_ON || op == V_SVA_SYNC_ACCEPT_ON;
         rtlil_sig_t acond = synth_bool_lv(b, vlog_value(v), &in_lv);
         lv_prop_t p = synth_prop(b, vlog_param(v, 0), start_en, in_lv);

         rtlil_wire_t *actw = rtlil_add_wire(m, NULL, 1, RTLIL_PORT_NONE);
         rtlil_wire_set_init(actw, c0(m));
         rtlil_sig_t actq = rtlil_sig_from_wire(m, actw);
         rtlil_sig_t active = s_and(m,
                                    s_or(m, start_en,
                                         s_and(m, actq,
                                               s_not(m, b->slot_start))),
                                    b->enable);

         rtlil_sig_t hit = s_and(m, active, acond);
         rtlil_sig_t nohit = s_not(m, hit);

         rtlil_sig_t fail = accept
            ? s_and(m, s_and(m, active, p.fail), nohit)
            : s_or(m, hit, s_and(m, active, p.fail));
         rtlil_sig_t succ_nv = accept
            ? s_or(m, hit, s_and(m, active, p.succ_nv))
            : s_and(m, s_and(m, active, p.succ_nv), nohit);
         rtlil_sig_t succ_vac = s_and(m, s_and(m, active, p.succ_vac), nohit);
         rtlil_sig_t cont = s_and(m, s_and(m, active, p.alive), nohit);

         if (b->multiclock) {
            rtlil_cell_t *c = rtlil_add_cell(m, "$ff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_connect(c, "D", rtlil_mux(m, b->mc_edge, cont, actq));
            rtlil_cell_connect(c, "Q", actq);
         }
         else {
            rtlil_cell_t *c = rtlil_add_cell(m, "$dff", NULL);
            rtlil_cell_param_int(c, "WIDTH", 1);
            rtlil_cell_param_bits(c, "CLK_POLARITY", 1, b->clk_rising ? 1 : 0);
            rtlil_cell_connect(c, "CLK", b->clk);
            rtlil_cell_connect(c, "D", cont);
            rtlil_cell_connect(c, "Q", actq);
         }
         return (lv_prop_t){
            .fail = fail,
            .succ_nv = succ_nv,
            .succ_vac = succ_vac,
            .alive = cont,
         };
      }

   default:
      fatal_lv(v, "unsupported SVA property operator with local variables");
   }
}

// ---------------------------------------------------------------------------
// Public entry point: static bounded K-slot duplication

static char *lv_loc_attr(const loc_t *loc)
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


typedef struct lv_slot_ctx lv_slot_ctx_t;
typedef lv_prop_t (*lv_slot_fn_t)(lv_slot_ctx_t *sc, rtlil_sig_t start_en);

struct lv_slot_ctx {
   lv_builder_t *b;
   vlog_node_t   node;
   lv_slot_fn_t  fn;
   void         *extra;
};

static lv_prop_t lv_slot_prop_fn(lv_slot_ctx_t *sc, rtlil_sig_t start_en)
{
   lv_vec_t init_lv = lv_vec_zero(sc->b);
   return synth_prop(sc->b, sc->node, start_en, init_lv);
}

static lv_prop_t lv_slot_seq_fn(lv_slot_ctx_t *sc, rtlil_sig_t start_en)
{
   lv_builder_t *b = sc->b;
   lv_vec_t init_lv = lv_vec_zero(b);
   lv_seq_t seq = synth_seq(b, sc->node, start_en, init_lv);
   rtlil_sig_t match = c0(b->m);
   for (int i = 0; i < seq.ns; i++)
      match = s_or(b->m, match, seq.s[i].match);
   return (lv_prop_t){
      .fail = c0(b->m),
      .succ_nv = match,
      .succ_vac = c0(b->m),
      .alive = seq.alive,
   };
}

static lv_prop_t lv_slot_cover_seq_fn(lv_slot_ctx_t *sc, rtlil_sig_t start_en)
{
   lv_prop_t p = synth_seq_as_prop(sc->b, sc->node, start_en,
                                   lv_vec_zero(sc->b));
   p.fail = c0(sc->b->m);
   return p;
}

static rtlil_sig_t lv_rot_onehot(rtlil_mod_t *m, rtlil_sig_t sig, int width)
{
   rtlil_sig_t parts[MAX_LV_SLOTS];
   for (int j = 0; j < width; j++) {
      int src = (j + width - 1) % width;
      parts[width - 1 - j] = rtlil_sig_bit(m, sig, src);
   }
   return rtlil_sig_concat(m, parts, width);
}

static void lv_emit_overflow_assert(lv_builder_t *b, rtlil_sig_t overflow,
                                    int didx)
{
   rtlil_sig_t ev = overflow;
   if (b->multiclock)
      ev = s_and(b->m, ev, b->mc_edge);
   char name[64];
   snprintf(name, sizeof(name), "lv_pool_overflow_%d", didx);
   rtlil_cell_t *c = rtlil_assert(b->m, name, s_not(b->m, ev), c1(b->m));
   char *src = lv_loc_attr(b->loc);
   rtlil_cell_set_src(c, src);
   free(src);
}

static lv_prop_t lv_pool_emit(lv_builder_t *b, lv_slot_ctx_t *sc,
                              rtlil_sig_t start_in, int max_life,
                              bool fixed_delay, bool in_order, int didx)
{
   rtlil_mod_t *m = b->m;
   const int M = opt_get_int(OPT_FORMAL_LV_SLOTS);
   const int K = max_life > 0 ? max_life : 1;
   const bool use_v0 = max_life > 0
      && (K <= MIN(4, M) || (fixed_delay && K <= M));
   const bool use_v3 = !use_v0 && in_order;

   rtlil_sig_t start_sig = s_and(m, start_in, b->enable);
   lv_prop_t out = { .fail = c0(m), .succ_nv = c0(m), .succ_vac = c0(m),
                     .alive = c0(m) };

   if (use_v0) {
      if (K > MAX_LV_SLOTS)
         fatal_at(b->loc, "sorry, too many local-variable slots");
      rtlil_sig_t slot_start[MAX_LV_SLOTS];
      if (K == 1)
         slot_start[0] = start_sig;
      else {
         rtlil_sig_t rq[MAX_LV_SLOTS];
         for (int k = 0; k < K; k++) {
            char rname[64];
            snprintf(rname, sizeof(rname), "sva_lv_%d_turn%d", didx, k);
            rtlil_wire_t *w = rtlil_add_wire(m, rname, 1, RTLIL_PORT_NONE);
            rtlil_wire_set_init(w, k == 0 ? c1(m) : c0(m));
            rq[k] = rtlil_sig_from_wire(m, w);
            slot_start[k] = s_and(m, rq[k], start_sig);
         }
         for (int k = 0; k < K; k++) {
            int prev_k = (k + K - 1) % K;
            lv_ff_update(b, rq[k], rq[prev_k]);
         }
      }
      rtlil_sig_t saved_ss = b->slot_start;
      for (int k = 0; k < K; k++) {
         b->slot_start = slot_start[k];
         lv_prop_t p = sc->fn(sc, slot_start[k]);
         out.fail = s_or(m, out.fail, p.fail);
         out.succ_nv = s_or(m, out.succ_nv, p.succ_nv);
         out.succ_vac = s_or(m, out.succ_vac, p.succ_vac);
         out.alive = s_or(m, out.alive, p.alive);
      }
      b->slot_start = saved_ss;
      return out;
   }

   if (M < 2 || M > MAX_LV_SLOTS)
      fatal_at(b->loc, "sorry, invalid formal local-variable slot count");

   if (use_v3) {
      int cw = 1;
      while ((1 << cw) <= M && cw < 8)
         cw++;
      rtlil_sig_t head_q = lv_wire_q(b, M, 1);
      rtlil_sig_t tail_q = lv_wire_q(b, M, 1);
      rtlil_sig_t count_q = lv_wire_q(b, cw, 0);
      rtlil_sig_t count_full = rtlil_binop(m, "$eq", count_q,
                                          rtlil_sig_const(m, cw, M), 1,
                                          false, false);
      rtlil_sig_t count_nz = rtlil_binop(m, "$ne", count_q,
                                        rtlil_sig_const(m, cw, 0), 1,
                                        false, false);
      rtlil_sig_t alloc_ok = s_and(m, start_sig, s_not(m, count_full));
      rtlil_sig_t overflow = s_and(m, start_sig, count_full);

      lv_prop_t p[MAX_LV_SLOTS];
      rtlil_sig_t saved_ss = b->slot_start;
      for (int k = 0; k < M; k++) {
         rtlil_sig_t st = s_and(m, alloc_ok, rtlil_sig_bit(m, tail_q, k));
         b->slot_start = st;
         p[k] = sc->fn(sc, st);
         out.fail = s_or(m, out.fail, p[k].fail);
         out.succ_nv = s_or(m, out.succ_nv, p[k].succ_nv);
         out.succ_vac = s_or(m, out.succ_vac, p[k].succ_vac);
         out.alive = s_or(m, out.alive, p[k].alive);
      }
      b->slot_start = saved_ss;

      rtlil_sig_t alive_head = c0(m);
      rtlil_sig_t alive_tail = c0(m);
      for (int k = 0; k < M; k++) {
         alive_head = s_or(m, alive_head,
                           s_and(m, rtlil_sig_bit(m, head_q, k), p[k].alive));
         alive_tail = s_or(m, alive_tail,
                           s_and(m, rtlil_sig_bit(m, tail_q, k), p[k].alive));
      }
      rtlil_sig_t retire = s_and(m, count_nz, s_not(m, alive_head));
      rtlil_sig_t commit = s_and(m, alloc_ok, alive_tail);
      rtlil_sig_t head_next = s_mux(m, retire, lv_rot_onehot(m, head_q, M),
                                    head_q);
      rtlil_sig_t tail_next = s_mux(m, commit, lv_rot_onehot(m, tail_q, M),
                                    tail_q);
      rtlil_sig_t alloc_w = rtlil_sig_resize(m, commit, cw, false);
      rtlil_sig_t retire_w = rtlil_sig_resize(m, retire, cw, false);
      rtlil_sig_t count_sum = rtlil_binop(m, "$add", count_q, alloc_w, cw,
                                          false, false);
      rtlil_sig_t count_next = rtlil_binop(m, "$sub", count_sum, retire_w, cw,
                                           false, false);
      rtlil_sig_t head_d = s_mux(m, b->enable, head_next,
                                 rtlil_sig_const(m, M, 1));
      rtlil_sig_t tail_d = s_mux(m, b->enable, tail_next,
                                 rtlil_sig_const(m, M, 1));
      rtlil_sig_t count_d = s_mux(m, b->enable, count_next,
                                  rtlil_sig_const(m, cw, 0));
      lv_ff_update(b, head_q, head_d);
      lv_ff_update(b, tail_q, tail_d);
      lv_ff_update(b, count_q, count_d);
      lv_emit_overflow_assert(b, overflow, didx);
      return out;
   }

   // V1: lowest-free-slot in-place pool
   rtlil_sig_t busy_q[MAX_LV_SLOTS];
   for (int k = 0; k < M; k++)
      busy_q[k] = lv_wire_q(b, 1, 0);
   rtlil_sig_t free_seen = c0(m);
   rtlil_sig_t alloc[MAX_LV_SLOTS];
   for (int k = 0; k < M; k++) {
      rtlil_sig_t free_k = s_not(m, busy_q[k]);
      alloc[k] = s_and(m, start_sig,
                       s_and(m, free_k, s_not(m, free_seen)));
      free_seen = s_or(m, free_seen, free_k);
   }
   rtlil_sig_t overflow = s_and(m, start_sig, s_not(m, free_seen));
   lv_prop_t p[MAX_LV_SLOTS];
   rtlil_sig_t saved_ss = b->slot_start;
   for (int k = 0; k < M; k++) {
      b->slot_start = alloc[k];
      p[k] = sc->fn(sc, alloc[k]);
      out.fail = s_or(m, out.fail, p[k].fail);
      out.succ_nv = s_or(m, out.succ_nv, p[k].succ_nv);
      out.succ_vac = s_or(m, out.succ_vac, p[k].succ_vac);
      out.alive = s_or(m, out.alive, p[k].alive);
   }
   b->slot_start = saved_ss;
   for (int k = 0; k < M; k++)
      lv_ff_update(b, busy_q[k], p[k].alive);
   lv_emit_overflow_assert(b, overflow, didx);
   return out;
}


static int lv_m4_serial = 0;

static bool lv_node_fixed_delay(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return true;
   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   switch (op) {
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi)
            return false;
         for (int i = 0; i < np; i++)
            if (!lv_node_fixed_delay(vlog_param(v, i)))
               return false;
         return true;
      }
   case V_SVA_REPEAT:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi)
            return false;
         return np > 0 && lv_node_fixed_delay(vlog_param(v, 0));
      }
   case V_SVA_GOTO:
   case V_SVA_NONCONS:
      return false;
   case V_SVA_MATCH:
      return np > 0 && lv_node_fixed_delay(vlog_param(v, 0));
   case V_SVA_CLOCKED:
   case V_SVA_NOT:
   case V_SVA_WEAK:
   case V_SVA_STRONG:
   case V_SVA_FIRST_MATCH:
   case V_SVA_DISABLE:
   case V_SVA_ACCEPT_ON:
   case V_SVA_REJECT_ON:
   case V_SVA_SYNC_ACCEPT_ON:
   case V_SVA_SYNC_REJECT_ON:
      return np > 0 && lv_node_fixed_delay(vlog_param(v, 0));
   case V_SVA_IF:
      if (!lv_node_fixed_delay(vlog_param(v, 0)))
         return false;
      return np < 2 || lv_node_fixed_delay(vlog_param(v, 1));
   case V_SVA_AND:
   case V_SVA_OR:
   case V_SVA_INTERSECT:
   case V_SVA_WITHIN:
   case V_SVA_THROUGHOUT:
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
   case V_SVA_FOLLOW_OVER:
   case V_SVA_FOLLOW_NON:
   case V_SVA_IMPLIES:
   case V_SVA_IFF:
      for (int i = 0; i < np; i++)
         if (!lv_node_fixed_delay(vlog_param(v, i)))
            return false;
      return true;
   default:
      return false;
   }
}

// Strictly true only when every committed attempt lives for the exact same
// constant number of cycles (no early retirement, no variable latency, no
// simultaneous multi-slot retirement, no out-of-order retirement).
static bool lv_cons_exact_delay(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return true;
   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   switch (op) {
   case V_SVA_CLOCKED:
   case V_SVA_WEAK:
   case V_SVA_NOT:
      return np > 0 && lv_cons_exact_delay(vlog_param(v, 0));
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi)
            return false;
         return np == 1 && lv_cons_exact_delay(vlog_param(v, 0));
      }
   case V_SVA_NEXTTIME:
      {
         int64_t lo = 1, hi = 1;
         if (vlog_has_left(v))
            lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi)
            return false;
         return np > 0 && lv_cons_exact_delay(vlog_param(v, 0));
      }
   default:
      return false;
   }
}

static bool lv_node_in_order(vlog_node_t v)
{
   if (v == NULL || vlog_kind(v) != V_SVA_OP)
      return true;
   const vlog_sva_op_t op = vlog_subkind(v);
   const int np = vlog_params(v);
   switch (op) {
   case V_SVA_CLOCKED:
   case V_SVA_DISABLE:
      return np > 0 && lv_node_in_order(vlog_param(v, 0));
   case V_SVA_IMPL_OVER:
   case V_SVA_IMPL_NON:
      return np == 2
         && sva_lvar_max_lifetime(vlog_param(v, 0)) == 1
         && lv_cons_exact_delay(vlog_param(v, 1));
   case V_SVA_DELAY:
      {
         int64_t lo, hi;
         lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi)
            return false;
         if (np == 1)
            return lv_cons_exact_delay(vlog_param(v, 0));
         if (np == 2)
            return sva_lvar_max_lifetime(vlog_param(v, 0)) == 1
               && lv_cons_exact_delay(vlog_param(v, 1));
         return false;
      }
   case V_SVA_NEXTTIME:
      {
         int64_t lo = 1, hi = 1;
         if (vlog_has_left(v))
            lv_delay_bounds(v, &lo, &hi);
         if (hi < 0 || lo != hi)
            return false;
         return np > 0 && lv_cons_exact_delay(vlog_param(v, 0));
      }
   default:
      return false;
   }
}

typedef struct {
   bool        has_prefix;
   vlog_node_t prefix_seq;
   bool        has_suffix;
   vlog_node_t suffix_seq;
   vlog_node_t core;
} lv_split_t;

static vlog_node_t lv_build_range_chain(lv_chain_t *c, int lo, int hi,
                                        bool replace_first, vlog_node_t where)
{
   if (lo > hi)
      return NULL;
   lv_chain_t cc = {};
   for (int i = lo; i <= hi; i++) {
      vlog_node_t comp = c->comps[i];
      if (i == lo && replace_first)
         comp = lv_make_match(comp, lv_make_true(comp));
      lv_chain_append(&cc, comp, i > lo ? c->bounds[i] : NULL);
   }
   vlog_node_t res = lv_build_chain(&cc, 0, cc.n - 1, where);
   free(cc.comps);
   free(cc.bounds);
   return res;
}

static void lv_split_sequence(vlog_node_t body, lv_split_t *sp, bool prop_sem)
{
   sp->core = body;
   if (body == NULL || !lv_node_has_any_local(body))
      return;

   lv_chain_t c = { .root = body };
   lv_flatten_chain(body, &c);
   int first = -1;
   for (int i = 0; i < c.n; i++) {
      if (lv_node_has_any_local(c.comps[i])) {
         first = i;
         break;
      }
   }
   if (first < 0) {
      free(c.comps);
      free(c.bounds);
      return;
   }

   bool split_inner = false;
   if (vlog_kind(c.comps[first]) == V_SVA_OP
       && vlog_subkind(c.comps[first]) == V_SVA_MATCH
       && vlog_params(c.comps[first]) > 0
       && !lv_node_has_any_local(vlog_param(c.comps[first], 0)))
      split_inner = true;

   int core_lo = 0;
   if (first > 0 || split_inner) {
      lv_chain_t pfx = {};
      for (int i = 0; i < first; i++)
         lv_chain_append(&pfx, c.comps[i], i > 0 ? c.bounds[i] : NULL);
      if (split_inner) {
         vlog_node_t inner = vlog_param(c.comps[first], 0);
         lv_chain_append(&pfx, inner, first > 0 ? c.bounds[first] : NULL);
      }
      else {
         vlog_node_t tr = lv_make_true(c.comps[first]);
         lv_chain_append(&pfx, tr, c.bounds[first]);
      }
      vlog_node_t pfx_node = lv_build_chain(&pfx, 0, pfx.n - 1, body);
      free(pfx.comps);
      free(pfx.bounds);
      if (!prop_sem || seq_is_single_match(pfx_node)) {
         sp->prefix_seq = pfx_node;
         sp->has_prefix = true;
         core_lo = first;
      }
      else {
         split_inner = false;
      }
   }

   int core_hi = c.n - 1;
   int last_read = -1;
   for (int i = core_hi; i >= core_lo; i--) {
      if (lv_node_has_read(c.comps[i])) {
         last_read = i;
         break;
      }
   }
   if (last_read >= core_lo && last_read < c.n - 1) {
      bool rest_free = true;
      for (int i = last_read + 1; i < c.n; i++) {
         if (lv_node_has_any_local(c.comps[i])) {
            rest_free = false;
            break;
         }
      }
      if (rest_free) {
         vlog_node_t cand_core = lv_build_range_chain(&c, core_lo, last_read,
                                                      split_inner, body);
         if (!prop_sem || seq_is_single_match(cand_core)) {
            vlog_node_t cur = lv_make_delay_un(c.bounds[last_read + 1],
                                               c.comps[last_read + 1],
                                               c.bounds[last_read + 1]);
            for (int i = last_read + 2; i < c.n; i++)
               cur = lv_make_delay_bin(c.bounds[i], cur, c.comps[i],
                                       c.bounds[i]);
            sp->suffix_seq = cur;
            sp->has_suffix = true;
            core_hi = last_read;
         }
      }
   }

   if (!sp->has_prefix && !sp->has_suffix && !split_inner) {
      free(c.comps);
      free(c.bounds);
      return;
   }

   sp->core = lv_build_range_chain(&c, core_lo, core_hi, split_inner, body);
   free(c.comps);
   free(c.bounds);
}

static rtlil_sig_t lv_delay_pulse(lv_builder_t *b, rtlil_sig_t sig)
{
   rtlil_sig_t d = s_and(b->m, sig, b->enable);
   rtlil_sig_t q = lv_reg(b, d);
   return s_and(b->m, q, b->enable);
}

static lv_prop_t lv_compile_seq(lv_builder_t *b, vlog_node_t body,
                                rtlil_sig_t start_in, bool prop_sem,
                                bool cover_sem, int didx)
{
   rtlil_mod_t *m = b->m;
   lv_split_t sp = { .core = body };
   lv_split_sequence(body, &sp, prop_sem);

   rtlil_sig_t prefix_fail = c0(m);
   rtlil_sig_t core_start = start_in;
   if (sp.has_prefix) {
      synth_ctx_clear_lvars(b->ctx);
      sva_m4_t pm = sva_emit_lvfree_seq(m, b->ctx, b->mod, sp.prefix_seq,
                                        b->clk_expr, b->clk_rising,
                                        start_in, b->enable, b->multiclock,
                                        b->mc_edge, ++lv_m4_serial);
      core_start = pm.match;
      if (prop_sem)
         prefix_fail = pm.fail;
   }

   lv_slot_ctx_t sc = {
      .b = b,
      .node = sp.core,
      .fn = prop_sem ? lv_slot_prop_fn
                     : (cover_sem ? lv_slot_cover_seq_fn : lv_slot_seq_fn),
   };
   int max_life = sva_lvar_max_lifetime(sp.core);
   lv_prop_t cp = lv_pool_emit(b, &sc, core_start, max_life,
                               lv_node_fixed_delay(sp.core),
                               lv_node_in_order(sp.core), didx);

   rtlil_sig_t fail = s_or(m, prefix_fail, prop_sem ? cp.fail : c0(m));
   rtlil_sig_t match = cp.succ_nv;
   rtlil_sig_t alive = cp.alive;
   if (sp.has_suffix) {
      synth_ctx_clear_lvars(b->ctx);
      sva_m4_t sm = prop_sem
         ? sva_emit_lvfree_prop(m, b->ctx, b->mod, sp.suffix_seq,
                                b->clk_expr, b->clk_rising,
                                cp.succ_nv, b->enable, b->multiclock,
                                b->mc_edge, ++lv_m4_serial)
         : sva_emit_lvfree_seq(m, b->ctx, b->mod, sp.suffix_seq,
                               b->clk_expr, b->clk_rising,
                               cp.succ_nv, b->enable, b->multiclock,
                               b->mc_edge, ++lv_m4_serial);
      match = sm.match;
      if (prop_sem)
         fail = s_or(m, fail, sm.fail);
      alive = s_or(m, alive, sm.alive);
   }
   return (lv_prop_t){
      .fail = fail,
      .succ_nv = match,
      .succ_vac = c0(m),
      .alive = alive,
   };
}

static lv_prop_t lv_compile_prop_local(lv_builder_t *b, vlog_node_t body,
                                       rtlil_sig_t start_in, int didx)
{
   if (lv_is_seq_expr(body))
      return lv_compile_seq(b, body, start_in, true, false, didx);
   lv_slot_ctx_t sc = { .b = b, .node = body, .fn = lv_slot_prop_fn };
   return lv_pool_emit(b, &sc, start_in, sva_lvar_max_lifetime(body),
                       lv_node_fixed_delay(body), lv_node_in_order(body),
                       didx);
}

static lv_prop_t lv_compile_body(lv_builder_t *b, vlog_node_t body,
                                 rtlil_sig_t start_in, temp_directive_t dir,
                                 int didx)
{
   rtlil_mod_t *m = b->m;
   if (vlog_kind(body) == V_SVA_OP) {
      const vlog_sva_op_t op = vlog_subkind(body);
      if (op == V_SVA_CLOCKED && vlog_params(body) > 0)
         return lv_compile_body(b, vlog_param(body, 0), start_in, dir, didx);
      if (op == V_SVA_DISABLE && vlog_params(body) > 0) {
         lv_vec_t zero_lv = lv_vec_zero(b);
         vlog_node_t dexpr = strip_disable_helper(vlog_value(body));
         rtlil_sig_t dis = dexpr != NULL ? synth_bool_lv(b, dexpr, &zero_lv)
                                         : c0(m);
         if (b->multiclock)
            dis = lv_reg_global_ff(m, dis, 0);
         rtlil_sig_t saved_en = b->enable;
         b->enable = s_and(m, saved_en, s_not(m, dis));
         lv_prop_t r = lv_compile_body(b, vlog_param(body, 0),
                                       s_and(m, start_in, b->enable),
                                       dir, didx);
         b->enable = saved_en;
         return r;
      }
      if (op == V_SVA_IMPL_OVER || op == V_SVA_IMPL_NON) {
         const bool overlap = op == V_SVA_IMPL_OVER;
         vlog_node_t ante = vlog_param(body, 0);
         vlog_node_t cons = vlog_param(body, 1);
         bool ante_lv = lv_node_has_any_local(ante);
         bool cons_lv = lv_node_has_any_local(cons);
         if (!cons_lv && ante_lv) {
            lv_split_t asp = { .core = ante };
            lv_split_sequence(ante, &asp, false);
            if (seq_has_unbounded_multimatch(asp.core))
               fatal_at(vlog_loc(ante),
                        "sorry, unbounded local-variable sequence in "
                        "implication antecedent requires first_match");
            lv_prop_t ac = lv_compile_seq(b, ante, start_in, false, false,
                                          didx);
            rtlil_sig_t trig = ac.succ_nv;
            if (!overlap)
               trig = lv_delay_pulse(b, trig);
            synth_ctx_clear_lvars(b->ctx);
            sva_m4_t cp = sva_emit_lvfree_prop(m, b->ctx, b->mod, cons,
                                               b->clk_expr, b->clk_rising,
                                               trig, b->enable,
                                               b->multiclock, b->mc_edge,
                                               ++lv_m4_serial);
            return (lv_prop_t){
               .fail = cp.fail,
               .succ_nv = cp.match,
               .succ_vac = cp.succ_vac,
               .alive = s_or(m, cp.alive, ac.alive),
            };
         }
         if (!ante_lv && cons_lv) {
            synth_ctx_clear_lvars(b->ctx);
            sva_m4_t am = sva_emit_lvfree_seq(m, b->ctx, b->mod, ante,
                                              b->clk_expr, b->clk_rising,
                                              start_in, b->enable,
                                              b->multiclock, b->mc_edge,
                                              ++lv_m4_serial);
            rtlil_sig_t trig = am.match;
            if (!overlap)
               trig = lv_delay_pulse(b, trig);
            return lv_compile_prop_local(b, cons, trig, didx);
         }
         vlog_node_t work = body;
         rtlil_sig_t pool_start = start_in;
         if (ante_lv) {
            lv_split_t asp = { .core = ante };
            lv_split_sequence(ante, &asp, false);
            if (seq_has_unbounded_multimatch(asp.core))
               fatal_at(vlog_loc(ante),
                        "sorry, unbounded local-variable sequence in "
                        "implication antecedent requires first_match");
            if (asp.has_prefix) {
               synth_ctx_clear_lvars(b->ctx);
               sva_m4_t pm = sva_emit_lvfree_seq(m, b->ctx, b->mod,
                                                 asp.prefix_seq, b->clk_expr,
                                                 b->clk_rising, start_in,
                                                 b->enable, b->multiclock,
                                                 b->mc_edge, ++lv_m4_serial);
               pool_start = pm.match;
               vlog_node_t nb = vlog_new(V_SVA_OP);
               vlog_set_subkind(nb, op);
               vlog_set_loc(nb, vlog_loc(body));
               vlog_add_param(nb, asp.core);
               vlog_add_param(nb, cons);
               work = nb;
            }
         }
         lv_slot_ctx_t sc = { .b = b, .node = work,
                              .fn = lv_slot_prop_fn };
         return lv_pool_emit(b, &sc, pool_start,
                             sva_lvar_max_lifetime(work),
                             lv_node_fixed_delay(work),
                             lv_node_in_order(work), didx);
      }
   }
   if (dir == TEMP_COVER_SEQ)
      return lv_compile_seq(b, body, start_in, false, true, didx);
   if (lv_is_seq_expr(body))
      return lv_compile_seq(b, body, start_in, true, false, didx);
   return lv_compile_prop_local(b, body, start_in, didx);
}

bool sva_lvar_emit(rtlil_mod_t *m, synth_ctx_t *ctx, vlog_node_t mod,
                   vlog_node_t directive, vlog_node_t body,
                   vlog_node_t clk_expr, bool clk_rising,
                   vlog_node_t disable, temp_directive_t dir,
                   int didx, bool mod_multiclock)
{
   lv_builder_t b = {
      .m = m,
      .ctx = ctx,
      .mod = mod,
      .loc = vlog_loc(directive),
      .dir = dir,
      .didx = didx,
      .multiclock = mod_multiclock,
      .clk_expr = clk_expr,
      .clk_rising = clk_rising,
   };

   vlog_visit(body, collect_lvars_cb, &b);

   rtlil_sig_t clk_raw = synth_vlog_expr(m, clk_expr, ctx);
   if (clk_raw.width != 1)
      fatal_at(vlog_loc(clk_expr), "formal synthesis: SVA clock must be one bit");
   b.clk = clk_raw;
   if (b.multiclock) {
      rtlil_sig_t prev = lv_reg_global_ff(m, clk_raw, clk_rising ? 1 : 0);
      b.mc_edge = clk_rising
         ? s_and(m, clk_raw, s_not(m, prev))
         : s_and(m, s_not(m, clk_raw), prev);
   }

   b.enable = c1(m);
   b.slot_start = c0(m);
   if (disable != NULL) {
      rtlil_sig_t dis = synth_vlog_expr(m, disable, ctx);
      if (dis.width != 1)
         dis = rtlil_sig_bool(m, dis);
      if (b.multiclock)
         dis = lv_reg_global_ff(m, dis, 0);
      b.enable = s_not(m, dis);
   }

   lv_prop_t res = lv_compile_body(&b, body, b.enable, dir, didx);
   rtlil_sig_t fail = res.fail;
   rtlil_sig_t succ_nv = res.succ_nv;

   synth_ctx_clear_lvars(ctx);

   if (b.multiclock) {
      fail = s_and(m, fail, b.mc_edge);
      succ_nv = s_and(m, succ_nv, b.mc_edge);
   }

   char cname[64], oname[64];
   char *src = lv_loc_attr(vlog_loc(directive));
   switch (dir) {
   case TEMP_ASSERT:
      snprintf(cname, sizeof(cname), "sva_%d_assert", didx);
      snprintf(oname, sizeof(oname), "formal_fail_%d", didx);
      {
         rtlil_cell_t *fc = rtlil_assert(m, cname, s_not(m, fail), c1(m));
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
         rtlil_cell_t *fc = rtlil_assume(m, cname, s_not(m, fail), c1(m));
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
         rtlil_cell_t *fc = rtlil_cover(m, cname, succ_nv, c1(m));
         rtlil_cell_set_src(fc, src);
         rtlil_wire_t *ow = rtlil_add_wire(m, oname, 1, RTLIL_PORT_OUTPUT);
         rtlil_cell_t *bc = rtlil_add_cell(m, "$buf", NULL);
         rtlil_cell_param_int(bc, "WIDTH", 1);
         rtlil_cell_set_src(bc, src);
         rtlil_cell_connect(bc, "A", succ_nv);
         rtlil_cell_connect(bc, "Y", rtlil_sig_from_wire(m, ow));
      }
      break;
   default:
      fatal_lv(directive, "unsupported directive with SVA local variables");
   }
   free(src);
   return true;
}
