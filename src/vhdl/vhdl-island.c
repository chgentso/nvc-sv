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
#include "access.h"
#include "array.h"
#include "common.h"
#include "hash.h"
#include "ident.h"
#include "option.h"
#include "psl/psl-fsm.h"
#include "psl/psl-node.h"
#include "rt/island.h"
#include "svcore/core-ir.h"
#include "thread.h"
#include "tree.h"
#include "type.h"
#include "vhdl/vhdl-island.h"
#include "vhdl/vhdl-core-lower.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef A(uint32_t) u32_list_t;
typedef A(vhdl_isig_t) sig_list_t;
typedef A(vhdl_iproc_t) proc_list_t;
typedef A(vhdl_ipsl_t) psl_list_t;
typedef A(vhdl_ipsl_prev_t) psl_prev_list_t;
typedef A(vhdl_island_t) island_list_t;

static void push_unique_u32(u32_list_t *list, uint32_t val)
{
   for (unsigned i = 0; i < list->count; i++) {
      if (list->items[i] == val)
         return;
   }
   APUSH(*list, val);
}

static bool ident_pkg_match(ident_t fn_name, const char *pkg_prefix,
                            const char *op_name)
{
   const char *s = istr(fn_name);
   const size_t plen = strlen(pkg_prefix);
   if (strncmp(s, pkg_prefix, plen) != 0)
      return false;
   const char *rest = s + plen;
   const size_t olen = strlen(op_name);
   return strncmp(rest, op_name, olen) == 0
      && (rest[olen] == '(' || rest[olen] == '\0');
}

static bool ident_has_std_pkg_fn(tree_t decl, const char **pkg_out,
                                 const char **fn_out)
{
   ident_t m = tree_ident2(decl);
   const char *s = istr(m);
   static const char *const pkgs[] = {
      "IEEE.STD_LOGIC_1164.",
      "IEEE.NUMERIC_STD.",
      "IEEE.NUMERIC_STD_UNSIGNED.",
      "IEEE.STD_LOGIC_UNSIGNED.",
      "IEEE.STD_LOGIC_SIGNED.",
      "IEEE.STD_LOGIC_ARITH.",
   };
   for (size_t i = 0; i < ARRAY_LEN(pkgs); i++) {
      const size_t plen = strlen(pkgs[i]);
      if (strncmp(s, pkgs[i], plen) == 0) {
         *pkg_out = pkgs[i];
         *fn_out = s + plen;
         return true;
      }
   }
   return false;
}

static bool fn_name_is(const char *rest, const char *target)
{
   const size_t len = strlen(target);
   return strncmp(rest, target, len) == 0
      && (rest[len] == '(' || rest[len] == '[' || rest[len] == '\0');
}

// Value of generic number GI of block GB: the actual in its generic map,
// or the default of the generic when the map leaves it open (elab adds an
// open actual for a generic without one)
tree_t vhdl_island_generic_value(tree_t gb, int gi)
{
   tree_t g = tree_generic(gb, gi);
   if (gi < tree_genmaps(gb)) {
      tree_t v = tree_value(tree_genmap(gb, gi));
      if (tree_kind(v) != T_OPEN)
         return v;
   }
   return tree_has_value(g) ? tree_value(g) : NULL;
}

static bool eval_const_int_blocks(tree_t block, const tree_t *ancestors,
                                  int n_ancestors, tree_t expr, int64_t *out,
                                  int depth)
{
   if (expr == NULL || depth > 16)
      return false;

   int64_t fval;
   if (folded_int(expr, &fval)) {
      *out = fval;
      return true;
   }

   switch (tree_kind(expr)) {
   case T_LITERAL:
      if (tree_subkind(expr) == L_INT) {
         *out = tree_ival(expr);
         return true;
      }
      return false;

   case T_REF:
      {
         tree_t decl = tree_ref(expr);
         if (decl == NULL)
            return false;
         switch (tree_kind(decl)) {
         case T_ENUM_LIT:
            *out = tree_pos(decl);
            return true;
         case T_CONST_DECL:
            if (tree_has_value(decl))
               return eval_const_int_blocks(block, ancestors, n_ancestors,
                                            tree_value(decl), out, depth + 1);
            return false;
         case T_GENERIC_DECL:
            for (int ai = -1; ai < n_ancestors; ai++) {
               tree_t gb = (ai < 0) ? block : ancestors[ai];
               if (gb == NULL)
                  continue;
               const int ng = tree_generics(gb);
               for (int i = 0; i < ng; i++) {
                  if (tree_generic(gb, i) == decl) {
                     tree_t v = vhdl_island_generic_value(gb, i);
                     return v != NULL
                        && eval_const_int_blocks(block, ancestors,
                                                 n_ancestors, v, out,
                                                 depth + 1);
                  }
               }
            }
            return false;
         default:
            return false;
         }
      }

   case T_QUALIFIED:
   case T_TYPE_CONV:
      return eval_const_int_blocks(block, ancestors, n_ancestors,
                                   tree_value(expr), out, depth + 1);

   case T_ATTR_REF:
      {
         const attr_kind_t ak = tree_subkind(expr);
         type_t t = tree_type(tree_name(expr));
         if (t != NULL && type_is_array(t) && !type_is_unconstrained(t)
             && dimension_of(t) >= 1) {
            int64_t dim = 1;
            if (tree_params(expr) > 0) {
               if (tree_params(expr) != 1
                   || !eval_const_int_blocks(block, ancestors, n_ancestors,
                                             tree_value(tree_param(expr, 0)),
                                             &dim, depth + 1))
                  return false;
            }
            if (dim < 1 || dim > dimension_of(t))
               return false;
            tree_t rg = range_of(t, (unsigned)(dim - 1));
            if (rg == NULL || tree_kind(rg) != T_RANGE)
               return false;
            const range_kind_t dir = tree_subkind(rg);
            if (dir != RANGE_TO && dir != RANGE_DOWNTO)
               return false;
            int64_t l, r, len;
            if (!eval_const_int_blocks(block, ancestors, n_ancestors,
                                       tree_left(rg), &l, depth + 1)
                || !eval_const_int_blocks(block, ancestors, n_ancestors,
                                          tree_right(rg), &r, depth + 1))
               return false;
            if (dir == RANGE_TO)
               len = (r >= l) ? (r - l + 1) : 0;
            else
               len = (l >= r) ? (l - r + 1) : 0;
            switch (ak) {
            case ATTR_LENGTH: *out = len; return true;
            case ATTR_LEFT:   *out = l; return true;
            case ATTR_RIGHT:  *out = r; return true;
            case ATTR_LOW:    *out = (dir == RANGE_TO) ? l : r; return true;
            case ATTR_HIGH:   *out = (dir == RANGE_TO) ? r : l; return true;
            default: break;
            }
         }
         return false;
      }

   case T_FCALL:
      {
         tree_t decl = tree_ref(expr);
         const subprogram_kind_t sk = tree_subkind(decl);
         if (tree_params(expr) == 1) {
            int64_t a;
            if (!eval_const_int_blocks(block, ancestors, n_ancestors,
                                       tree_value(tree_param(expr, 0)),
                                       &a, depth + 1))
               return false;
            switch (sk) {
            case S_IDENTITY: *out = a; return true;
            case S_NEGATE:   *out = (a != INT64_MIN) ? -a : 0; return a != INT64_MIN;
            case S_ABS:      *out = (a < 0) ? -a : a; return a != INT64_MIN;
            default: return false;
            }
         }
         else if (tree_params(expr) == 2) {
            int64_t a, b;
            if (!eval_const_int_blocks(block, ancestors, n_ancestors,
                                       tree_value(tree_param(expr, 0)),
                                       &a, depth + 1)
                || !eval_const_int_blocks(block, ancestors, n_ancestors,
                                          tree_value(tree_param(expr, 1)),
                                          &b, depth + 1))
               return false;
            switch (sk) {
            case S_ADD: *out = a + b; return true;
            case S_SUB: *out = a - b; return true;
            case S_MUL: *out = a * b; return true;
            case S_DIV: if (b == 0) return false; *out = a / b; return true;
            case S_REM: if (b == 0) return false; *out = a % b; return true;
            case S_MOD:
               if (b == 0) return false;
               {
                  int64_t r = a % b;
                  if (r != 0 && ((r < 0) != (b < 0)))
                     r += b;
                  *out = r;
               }
               return true;
            default: return false;
            }
         }
         return false;
      }

   default:
      return false;
   }
}

bool vhdl_island_eval_const_int(tree_t block, tree_t expr, int64_t *out)
{
   return eval_const_int_blocks(block, NULL, 0, expr, out, 0);
}

bool vhdl_island_eval_const_int_ctx(const vhdl_island_ctx_t *ctx, tree_t expr,
                                    int64_t *out)
{
   if (ctx == NULL)
      return eval_const_int_blocks(NULL, NULL, 0, expr, out, 0);
   tree_t blk = ctx->eval_block != NULL ? ctx->eval_block : ctx->block;
   const tree_t *ancs = ctx->eval_block != NULL ? ctx->eval_ancestors : ctx->ancestors;
   const int n_ancs = ctx->eval_block != NULL ? ctx->n_eval_ancestors : ctx->n_ancestors;
   return eval_const_int_blocks(blk, ancs, n_ancs, expr, out, 0);
}

static bool trees_int_expr_eq(tree_t a, tree_t b, int depth)
{
   if (a == b)
      return true;
   if (a == NULL || b == NULL || depth > 16)
      return false;
   if (tree_kind(a) != tree_kind(b))
      return false;
   switch (tree_kind(a)) {
   case T_LITERAL:
      return tree_subkind(a) == tree_subkind(b) && tree_ival(a) == tree_ival(b);
   case T_REF:
      return tree_ref(a) == tree_ref(b);
   case T_QUALIFIED:
   case T_TYPE_CONV:
      return trees_int_expr_eq(tree_value(a), tree_value(b), depth + 1);
   case T_FCALL:
      if (tree_ref(a) != tree_ref(b) || tree_params(a) != tree_params(b))
         return false;
      for (int i = 0; i < tree_params(a); i++) {
         if (!trees_int_expr_eq(tree_value(tree_param(a, i)),
                                tree_value(tree_param(b, i)), depth + 1))
            return false;
      }
      return true;
   case T_RECORD_REF:
      return tree_ref(a) == tree_ref(b)
         && trees_int_expr_eq(tree_value(a), tree_value(b), depth + 1);
   case T_ARRAY_REF:
      if (tree_params(a) != tree_params(b)
          || !trees_int_expr_eq(tree_value(a), tree_value(b), depth + 1))
         return false;
      for (int i = 0; i < tree_params(a); i++) {
         if (!trees_int_expr_eq(tree_value(tree_param(a, i)),
                                tree_value(tree_param(b, i)), depth + 1))
            return false;
      }
      return true;
   default:
      return false;
   }
}

static bool expr_refs_decl(tree_t expr, tree_t decl, int depth)
{
   if (expr == NULL || depth > 16)
      return false;
   switch (tree_kind(expr)) {
   case T_REF:
      return tree_ref(expr) == decl;
   case T_QUALIFIED:
   case T_TYPE_CONV:
      return expr_refs_decl(tree_value(expr), decl, depth + 1);
   case T_FCALL:
      for (int i = 0; i < tree_params(expr); i++) {
         if (expr_refs_decl(tree_value(tree_param(expr, i)), decl, depth + 1))
            return true;
      }
      return false;
   default:
      return false;
   }
}

void vhdl_island_var_def_set(vhdl_island_ctx_t *ctx, tree_t decl, tree_t expr)
{
   if (ctx == NULL || decl == NULL)
      return;
   // Invalidate any existing definition that depends on decl
   for (uint32_t i = 0; i < ctx->n_var_defs; i++) {
      if (ctx->var_defs[i].decl != decl
          && expr_refs_decl(ctx->var_defs[i].expr, decl, 0))
         ctx->var_defs[i].expr = NULL;
   }
   for (uint32_t i = 0; i < ctx->n_var_defs; i++) {
      if (ctx->var_defs[i].decl == decl) {
         ctx->var_defs[i].expr = expr;
         return;
      }
   }
   if (ctx->n_var_defs == ctx->cap_var_defs) {
      ctx->cap_var_defs = MAX(ctx->cap_var_defs * 2u, 16u);
      ctx->var_defs = xrealloc_array(ctx->var_defs, ctx->cap_var_defs,
                                     sizeof(vhdl_var_def_t));
   }
   ctx->var_defs[ctx->n_var_defs++] = (vhdl_var_def_t){
      .decl = decl, .expr = expr,
   };
}

void vhdl_island_var_defs_clear(vhdl_island_ctx_t *ctx)
{
   if (ctx != NULL)
      ctx->n_var_defs = 0;
}

// Decompose an integer expression into scale * base + offset (base == NULL for const)
static void decompose_int_linear(const vhdl_island_ctx_t *ctx, tree_t expr,
                                 tree_t *base_out, int64_t *scale_out,
                                 int64_t *off_out, int depth)
{
   if (expr == NULL || depth > 16) {
      *base_out = expr; *scale_out = 1; *off_out = 0;
      return;
   }
   int64_t cv = 0;
   if (vhdl_island_eval_const_int_ctx(ctx, expr, &cv)) {
      *base_out = NULL; *scale_out = 0; *off_out = cv;
      return;
   }
   switch (tree_kind(expr)) {
   case T_REF:
      if (ctx != NULL && ctx->n_var_defs > 0
          && tree_kind(tree_ref(expr)) == T_VAR_DECL) {
         tree_t vd = tree_ref(expr);
         for (uint32_t i = 0; i < ctx->n_var_defs; i++) {
            if (ctx->var_defs[i].decl == vd && ctx->var_defs[i].expr != NULL) {
               decompose_int_linear(ctx, ctx->var_defs[i].expr, base_out,
                                    scale_out, off_out, depth + 1);
               return;
            }
         }
      }
      break;
   case T_QUALIFIED:
   case T_TYPE_CONV:
      decompose_int_linear(ctx, tree_value(expr), base_out, scale_out,
                           off_out, depth + 1);
      return;
   case T_FCALL:
      {
         const subprogram_kind_t sk = tree_subkind(tree_ref(expr));
         if (tree_params(expr) == 1 && sk == S_IDENTITY) {
            decompose_int_linear(ctx, tree_value(tree_param(expr, 0)),
                                 base_out, scale_out, off_out, depth + 1);
            return;
         }
         if (tree_params(expr) == 2) {
            tree_t e0 = tree_value(tree_param(expr, 0));
            tree_t e1 = tree_value(tree_param(expr, 1));
            int64_t k = 0;
            if (sk == S_ADD) {
               if (vhdl_island_eval_const_int_ctx(ctx, e1, &k)) {
                  decompose_int_linear(ctx, e0, base_out, scale_out,
                                       off_out, depth + 1);
                  *off_out += k;
                  return;
               }
               if (vhdl_island_eval_const_int_ctx(ctx, e0, &k)) {
                  decompose_int_linear(ctx, e1, base_out, scale_out,
                                       off_out, depth + 1);
                  *off_out += k;
                  return;
               }
            }
            else if (sk == S_SUB) {
               if (vhdl_island_eval_const_int_ctx(ctx, e1, &k)) {
                  decompose_int_linear(ctx, e0, base_out, scale_out,
                                       off_out, depth + 1);
                  *off_out -= k;
                  return;
               }
            }
            else if (sk == S_MUL) {
               if (vhdl_island_eval_const_int_ctx(ctx, e1, &k)) {
                  decompose_int_linear(ctx, e0, base_out, scale_out,
                                       off_out, depth + 1);
                  *scale_out *= k;
                  *off_out *= k;
                  return;
               }
               if (vhdl_island_eval_const_int_ctx(ctx, e0, &k)) {
                  decompose_int_linear(ctx, e1, base_out, scale_out,
                                       off_out, depth + 1);
                  *scale_out *= k;
                  *off_out *= k;
                  return;
               }
            }
         }
         break;
      }
   default:
      break;
   }
   *base_out = expr; *scale_out = 1; *off_out = 0;
}

bool vhdl_island_const_slice_width(const vhdl_island_ctx_t *ctx, tree_t rg,
                                   uint32_t *width_out)
{
   if (rg == NULL || tree_kind(rg) != T_RANGE)
      return false;
   const range_kind_t dir = tree_subkind(rg);
   if (dir != RANGE_TO && dir != RANGE_DOWNTO)
      return false;

   tree_t bl = NULL, br = NULL;
   int64_t sl = 0, sr = 0, ol = 0, or_ = 0;
   decompose_int_linear(ctx, tree_left(rg), &bl, &sl, &ol, 0);
   decompose_int_linear(ctx, tree_right(rg), &br, &sr, &or_, 0);
   if (sl != sr)
      return false;
   if (sl != 0 && !trees_int_expr_eq(bl, br, 0))
      return false;

   int64_t sw = (dir == RANGE_TO) ? (or_ - ol + 1) : (ol - or_ + 1);
   if (sw <= 0 || sw > VHDL_ISLAND_MAX_WIDTH)
      return false;
   *width_out = (uint32_t)sw;
   return true;
}

static bool eval_array_bounds_blocks(tree_t block, const tree_t *ancestors,
                                     int n_ancestors, type_t t, int dim,
                                     range_kind_t *dir_out, int64_t *left_out,
                                     int64_t *right_out, uint32_t *len_out)
{
   if (type_is_unconstrained(t))
      return false;
   if (dim >= dimension_of(t))
      return false;

   tree_t r = range_of(t, dim);
   if (r == NULL || tree_kind(r) != T_RANGE)
      return false;

   const range_kind_t rk = tree_subkind(r);
   if (rk != RANGE_TO && rk != RANGE_DOWNTO)
      return false;

   int64_t l, rr;
   if (!eval_const_int_blocks(block, ancestors, n_ancestors, tree_left(r), &l, 0)
       || !eval_const_int_blocks(block, ancestors, n_ancestors, tree_right(r), &rr, 0))
      return false;

   int64_t len = (rk == RANGE_TO) ? (rr - l + 1) : (l - rr + 1);
   if (len <= 0 || len > VHDL_ISLAND_MAX_ELEMS)
      return false;

   *dir_out = rk;
   *left_out = l;
   *right_out = rr;
   *len_out = (uint32_t)len;
   return true;
}

static bool type_has_disallowed_resolution(type_t t)
{
   for (type_t cur = t; cur != NULL; ) {
      if (type_kind(cur) == T_SUBTYPE && type_has_resolution(cur)) {
         tree_t r = type_resolution(cur);
         if (tree_kind(r) == T_REF) {
            tree_t fn = tree_ref(r);
            if (!ident_pkg_match(tree_ident2(fn), "IEEE.STD_LOGIC_1164.",
                                 "RESOLVED"))
               return true;
         }
         else if (tree_kind(r) == T_ELEM_RESOLUTION) {
            for (int i = 0; i < tree_assocs(r); i++) {
               tree_t val = tree_value(tree_assoc(r, i));
               if (tree_kind(val) != T_REF)
                  return true;
               tree_t fn = tree_ref(val);
               if (!ident_pkg_match(tree_ident2(fn), "IEEE.STD_LOGIC_1164.",
                                    "RESOLVED"))
                  return true;
            }
         }
         else
            return true;
      }
      if (type_kind(cur) == T_SUBTYPE)
         cur = type_base(cur);
      else
         break;
   }
   return false;
}

static bool classify_scalar_elem_ex(type_t scalar, vhdl_isig_elem_t *kind_out,
                                    uint8_t *bytes_out, bool *signed_out)
{
   if (type_has_disallowed_resolution(scalar))
      return false;

   type_t base = type_base_recur(scalar);
   well_known_t wk = is_well_known(type_ident(base));
   switch (wk) {
   case W_IEEE_ULOGIC:
   case W_IEEE_LOGIC:
      *kind_out = VISIG_STD_LOGIC;
      if (bytes_out != NULL) *bytes_out = 1;
      if (signed_out != NULL) *signed_out = false;
      return true;
   case W_STD_BIT:
      *kind_out = VISIG_BIT;
      if (bytes_out != NULL) *bytes_out = 1;
      if (signed_out != NULL) *signed_out = false;
      return true;
   case W_STD_BOOL:
      *kind_out = VISIG_BOOL;
      if (bytes_out != NULL) *bytes_out = 1;
      if (signed_out != NULL) *signed_out = false;
      return true;
   default:
      break;
   }

   if (type_kind(base) == T_ENUM) {
      const unsigned nlits = type_enum_literals(base);
      if (nlits == 0)
         return false;
      const unsigned bits = bits_for_range(0, (int64_t)nlits - 1);
      uint8_t bsz = (bits <= 8) ? 1 : (uint8_t)(bits / 8);
      if (bsz != 1 && bsz != 2 && bsz != 4 && bsz != 8)
         return false;
      *kind_out = VISIG_ENUM;
      if (bytes_out != NULL) *bytes_out = bsz;
      if (signed_out != NULL) *signed_out = false;
      return true;
   }

   if (type_kind(base) == T_INTEGER) {
      int64_t low = INT64_MIN, high = INT64_MAX;
      uint8_t bsz = 8;
      bool sgn = true;
      if (type_dims(base) > 0 && folded_bounds(type_dim(base, 0), &low, &high)) {
         const unsigned bits = bits_for_range(low, high);
         if (bits > 0) {
            bsz = (bits <= 8) ? 1 : (uint8_t)(bits / 8);
            sgn = (low < 0);
         }
      }
      if (bsz != 1 && bsz != 2 && bsz != 4 && bsz != 8)
         return false;
      *kind_out = VISIG_INT;
      if (bytes_out != NULL) *bytes_out = bsz;
      if (signed_out != NULL) *signed_out = sgn;
      return true;
   }

   return false;
}

static bool classify_scalar_elem(type_t scalar, vhdl_isig_elem_t *kind_out)
{
   return classify_scalar_elem_ex(scalar, kind_out, NULL, NULL);
}

static bool classify_vector_type_blocks(tree_t block, const tree_t *ancestors,
                                        int n_ancestors, type_t t,
                                        vhdl_isig_elem_t *elem_out,
                                        bool *signed_out,
                                        range_kind_t *dir_out, int64_t *left_out,
                                        int64_t *right_out, uint32_t *width_out)
{
   if (!type_is_array(t) || dimension_of(t) != 1)
      return false;
   if (type_has_disallowed_resolution(t))
      return false;

   type_t elem = type_elem(t);
   if (type_is_array(elem) || type_is_record(elem))
      return false;
   if (!classify_scalar_elem(elem, elem_out))
      return false;
   if (*elem_out != VISIG_STD_LOGIC && *elem_out != VISIG_BIT
       && *elem_out != VISIG_BOOL)
      return false;

   type_t base = type_base_recur(t);
   const char *bname = istr(type_ident(base));
   *signed_out = (strcmp(bname, "IEEE.NUMERIC_STD.SIGNED") == 0
                  || strcmp(bname, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0);

   uint32_t len = 0;
   if (!eval_array_bounds_blocks(block, ancestors, n_ancestors, t, 0,
                                 dir_out, left_out, right_out, &len))
      return false;
   if (len == 0 || len > VHDL_ISLAND_MAX_WIDTH)
      return false;

   *width_out = len;
   return true;
}

static void collect_decl_leaves(tree_t block, const tree_t *ancestors,
                                int n_ancestors, tree_t decl, type_t type,
                                int *path, uint8_t depth, bool two_state,
                                sig_list_t *sigs)
{
   if (type_has_disallowed_resolution(type))
      return;

   if (type_is_record(type)) {
      if (depth >= VHDL_ISIG_MAX_DEPTH)
         return;
      type_t base = type_base_recur(type);
      const int nfields = type_fields(base);
      for (int i = 0; i < nfields; i++) {
         tree_t f = type_field(base, i);
         path[depth] = i;
         collect_decl_leaves(block, ancestors, n_ancestors, decl, tree_type(f),
                             path, (uint8_t)(depth + 1), two_state, sigs);
      }
      return;
   }

   vhdl_isig_t s = {
      .id          = sigs->count,
      .decl        = decl,
      .type        = type,
      .path_len    = depth,
      .byte_size   = 1,
      .is_port     = (tree_kind(decl) == T_PORT_DECL),
      .port_mode   = (tree_kind(decl) == T_PORT_DECL)
         ? (port_mode_t)tree_subkind(decl) : PORT_INVALID,
      .two_state   = two_state,
      .driver_proc = -1,
   };
   if (depth > 0)
      memcpy(s.field_path, path, depth * sizeof(int));

   if (s.is_port && s.port_mode != PORT_IN && s.port_mode != PORT_OUT
       && s.port_mode != PORT_BUFFER)
      return;

   if (!type_is_array(type)) {
      if (!classify_scalar_elem_ex(type, &s.elem_kind, &s.byte_size, &s.is_signed))
         return;
      if (s.elem_kind == VISIG_ENUM || s.elem_kind == VISIG_INT)
         s.two_state = false;
      s.width = 1;
      s.nelems = 1;
      APUSH(*sigs, s);
      return;
   }

   if (dimension_of(type) != 1)
      return;

   type_t elem = type_elem(type);
   if (!type_is_array(elem) && !type_is_record(elem)) {
      if (!classify_vector_type_blocks(block, ancestors, n_ancestors, type,
                                       &s.elem_kind, &s.is_signed,
                                       &s.dir, &s.left, &s.right, &s.width))
         return;
      s.is_vector = true;
      s.nelems = 1;
      APUSH(*sigs, s);
      return;
   }

   if (type_is_record(elem)) {
      if (depth >= VHDL_ISIG_MAX_DEPTH)
         return;
      range_kind_t adir;
      int64_t aleft, aright;
      uint32_t nelems;
      if (!eval_array_bounds_blocks(block, ancestors, n_ancestors, type, 0,
                                    &adir, &aleft, &aright, &nelems)
          || nelems == 0 || nelems > 64)
         return;
      for (uint32_t e = 0; e < nelems; e++) {
         path[depth] = -(int)(e + 1);
         collect_decl_leaves(block, ancestors, n_ancestors, decl, elem, path,
                             (uint8_t)(depth + 1), two_state, sigs);
      }
      return;
   }

   if (type_is_array(elem) && !type_is_record(elem) && dimension_of(elem) == 1) {
      if (!classify_vector_type_blocks(block, ancestors, n_ancestors, elem,
                                       &s.elem_kind, &s.is_signed,
                                       &s.dir, &s.left, &s.right, &s.width))
         return;
      if (!eval_array_bounds_blocks(block, ancestors, n_ancestors, type, 0,
                                    &s.outer_dir, &s.outer_left,
                                    &s.outer_right, &s.nelems))
         return;
      const uint64_t total_bits = (uint64_t)s.width * s.nelems;
      if (total_bits > VHDL_ISLAND_MAX_ARRAY2D_BITS) {
         if (two_state || s.byte_size != 1 || s.is_port
             || total_bits > VHDL_ISLAND_MAX_SPARSE_RAM_BITS)
            return;
         s.is_sparse_ram = true;
         s.base_is_sparse_ram = true;
      }
      s.is_vector = true;
      s.is_array2d = true;
      APUSH(*sigs, s);
   }
}

static bool extract_path_blocks(tree_t block, const tree_t *ancestors,
                                int n_ancestors, tree_t expr, tree_t *decl_out,
                                int *path_out, uint8_t *len_out)
{
   int rev_path[VHDL_ISIG_MAX_DEPTH];
   uint8_t n = 0;
   tree_t cur = expr;

   while (cur != NULL) {
      switch (tree_kind(cur)) {
      case T_RECORD_REF:
         {
            if (n >= VHDL_ISIG_MAX_DEPTH)
               return false;
            tree_t field = tree_ref(cur);
            if (tree_kind(field) != T_FIELD_DECL)
               return false;
            rev_path[n++] = tree_pos(field);
            cur = tree_value(cur);
         }
         break;
      case T_ARRAY_REF:
         {
            if (n >= VHDL_ISIG_MAX_DEPTH || tree_params(cur) != 1
                || !type_is_record(tree_type(cur)))
               return false;
            tree_t arr_e = tree_value(cur);
            type_t arr_t = tree_type(arr_e);
            if (!type_is_array(arr_t) || dimension_of(arr_t) != 1)
               return false;
            range_kind_t adir;
            int64_t aleft, aright, idx;
            uint32_t nelems;
            if (!eval_array_bounds_blocks(block, ancestors, n_ancestors,
                                          arr_t, 0, &adir, &aleft, &aright,
                                          &nelems)
                || nelems == 0 || nelems > 64
                || !eval_const_int_blocks(block, ancestors, n_ancestors,
                                          tree_value(tree_param(cur, 0)),
                                          &idx, 0))
               return false;
            int64_t elem = (adir == RANGE_TO) ? (idx - aleft) : (aleft - idx);
            if (elem < 0 || elem >= (int64_t)nelems)
               return false;
            rev_path[n++] = -(int)(elem + 1);
            cur = arr_e;
         }
         break;
      case T_REF:
         {
            tree_t decl = tree_ref(cur);
            if (decl == NULL
                || (tree_kind(decl) != T_PORT_DECL
                    && tree_kind(decl) != T_SIGNAL_DECL))
               return false;
            *decl_out = decl;
            for (uint8_t i = 0; i < n; i++)
               path_out[i] = rev_path[n - 1 - i];
            *len_out = n;
            return true;
         }
      default:
         return false;
      }
   }
   return false;
}

bool vhdl_island_extract_path(tree_t block, tree_t expr, tree_t *decl_out,
                              int *path_out, uint8_t *len_out)
{
   return extract_path_blocks(block, NULL, 0, expr, decl_out, path_out, len_out);
}

bool vhdl_island_extract_path_ctx(const vhdl_island_ctx_t *ctx, tree_t expr,
                                  tree_t *decl_out, int *path_out,
                                  uint8_t *len_out)
{
   if (ctx == NULL)
      return extract_path_blocks(NULL, NULL, 0, expr, decl_out, path_out, len_out);
   tree_t blk = ctx->eval_block != NULL ? ctx->eval_block : ctx->block;
   const tree_t *ancs = ctx->eval_block != NULL ? ctx->eval_ancestors : ctx->ancestors;
   const int n_ancs = ctx->eval_block != NULL ? ctx->n_eval_ancestors : ctx->n_ancestors;
   return extract_path_blocks(blk, ancs, n_ancs, expr, decl_out, path_out, len_out);
}

bool vhdl_island_sig_in_eval_scope(const vhdl_island_ctx_t *ctx,
                                   const vhdl_isig_t *s)
{
   if (s->owner_block == NULL)
      return true;
   tree_t cur = ctx->eval_block != NULL ? ctx->eval_block : ctx->block;
   if (s->owner_block == cur)
      return true;
   const tree_t *ancs = ctx->eval_block != NULL
      ? ctx->eval_ancestors : ctx->ancestors;
   const int n_ancs = ctx->eval_block != NULL
      ? ctx->n_eval_ancestors : ctx->n_ancestors;
   for (int i = 0; i < n_ancs; i++) {
      if (ancs[i] == s->owner_block)
         return true;
   }
   return false;
}

const vhdl_port_alias_t *vhdl_island_find_port_alias(const vhdl_island_ctx_t *ctx,
                                                     tree_t decl)
{
   if (ctx == NULL || ctx->n_port_aliases == 0 || decl == NULL
       || tree_kind(decl) != T_PORT_DECL)
      return NULL;

   tree_t cur = ctx->eval_block != NULL ? ctx->eval_block : ctx->block;
   const tree_t *ancs = ctx->eval_block != NULL
      ? ctx->eval_ancestors : ctx->ancestors;
   const int n_ancs = ctx->eval_block != NULL
      ? ctx->n_eval_ancestors : ctx->n_ancestors;

   for (uint32_t i = 0; i < ctx->n_port_aliases; i++) {
      const vhdl_port_alias_t *pa = &(ctx->port_aliases[i]);
      if (pa->formal_decl != decl)
         continue;
      if (pa->child_block == cur)
         return pa;
      for (int a = 0; a < n_ancs; a++) {
         if (ancs[a] == pa->child_block)
            return pa;
      }
   }
   return NULL;
}

int vhdl_island_lookup_leaf(const vhdl_island_ctx_t *ctx, tree_t decl,
                            const int *path, uint8_t path_len)
{
   if (path_len == 0 && ctx->n_port_aliases > 0) {
      const vhdl_port_alias_t *pa = vhdl_island_find_port_alias(ctx, decl);
      if (pa != NULL) {
         if (ctx->sigs[pa->parent_sig_id].ineligible)
            return -1;
         return (int)pa->parent_sig_id;
      }
   }
   for (uint32_t i = 0; i < ctx->n_sigs; i++) {
      const vhdl_isig_t *s = &(ctx->sigs[i]);
      if (s->ineligible || s->decl != decl || s->path_len != path_len)
         continue;
      if (!vhdl_island_sig_in_eval_scope(ctx, s))
         continue;
      if (path_len == 0 || memcmp(s->field_path, path, path_len * sizeof(int)) == 0)
         return (int)i;
   }
   return -1;
}

static bool collect_matching_prefix_leaves(const vhdl_island_ctx_t *ctx,
                                           tree_t decl, const int *path,
                                           uint8_t path_len,
                                           u32_list_t *out)
{
   if (path_len == 0 && ctx->n_port_aliases > 0) {
      const vhdl_port_alias_t *pa = vhdl_island_find_port_alias(ctx, decl);
      if (pa != NULL) {
         if (ctx->sigs[pa->parent_sig_id].ineligible)
            return false;
         APUSH(*out, pa->parent_sig_id);
         return true;
      }
   }
   bool found = false;
   for (uint32_t i = 0; i < ctx->n_sigs; i++) {
      const vhdl_isig_t *s = &(ctx->sigs[i]);
      if (s->decl != decl || s->path_len < path_len)
         continue;
      if (!vhdl_island_sig_in_eval_scope(ctx, s))
         continue;
      if (path_len > 0 && memcmp(s->field_path, path, path_len * sizeof(int)) != 0)
         continue;
      if (s->ineligible)
         return false;
      push_unique_u32(out, i);
      found = true;
   }
   return found;
}

static bool type_all_leaves_eligible(const vhdl_island_ctx_t *ctx, type_t type,
                                     uint8_t depth)
{
   if (type_has_disallowed_resolution(type))
      return false;

   if (type_is_record(type)) {
      if (depth >= VHDL_ISIG_MAX_DEPTH)
         return false;
      type_t base = type_base_recur(type);
      const int nfields = type_fields(base);
      if (nfields <= 0)
         return false;
      for (int i = 0; i < nfields; i++) {
         tree_t f = type_field(base, i);
         if (!type_all_leaves_eligible(ctx, tree_type(f),
                                       (uint8_t)(depth + 1)))
            return false;
      }
      return true;
   }

   vhdl_isig_elem_t ek;
   if (!type_is_array(type))
      return classify_scalar_elem(type, &ek);

   if (dimension_of(type) != 1)
      return false;

   type_t elem = type_elem(type);
   bool is_signed = false;
   range_kind_t dir = RANGE_TO;
   int64_t left = 0, right = 0;
   uint32_t width = 0, nelems = 0;
   if (!type_is_array(elem) && !type_is_record(elem))
      return classify_vector_type_blocks(ctx->block, ctx->ancestors,
                                         ctx->n_ancestors, type, &ek,
                                         &is_signed, &dir, &left, &right,
                                         &width);

   if (type_is_record(elem)) {
      if (depth >= VHDL_ISIG_MAX_DEPTH)
         return false;
      if (!eval_array_bounds_blocks(ctx->block, ctx->ancestors,
                                    ctx->n_ancestors, type, 0, &dir, &left,
                                    &right, &nelems)
          || nelems == 0 || nelems > 64)
         return false;
      return type_all_leaves_eligible(ctx, elem, (uint8_t)(depth + 1));
   }

   if (type_is_array(elem) && !type_is_record(elem) && dimension_of(elem) == 1) {
      if (!classify_vector_type_blocks(ctx->block, ctx->ancestors,
                                       ctx->n_ancestors, elem, &ek, &is_signed,
                                       &dir, &left, &right, &width))
         return false;
      if (!eval_array_bounds_blocks(ctx->block, ctx->ancestors,
                                    ctx->n_ancestors, type, 0, &dir, &left,
                                    &right, &nelems))
         return false;
      return (uint64_t)width * nelems <= VHDL_ISLAND_MAX_ARRAY2D_BITS;
   }

   return false;
}

bool vhdl_island_collect_expr_leaves(const vhdl_island_ctx_t *ctx, tree_t expr,
                                     uint32_t **out_ids, uint32_t *out_n)
{
   tree_t cur = expr;
   while (cur != NULL && ((tree_kind(cur) == T_ARRAY_REF
                           && !type_is_record(tree_type(cur)))
                          || tree_kind(cur) == T_ARRAY_SLICE
                          || tree_kind(cur) == T_QUALIFIED
                          || tree_kind(cur) == T_TYPE_CONV))
      cur = tree_value(cur);

   tree_t decl = NULL;
   int path[VHDL_ISIG_MAX_DEPTH];
   uint8_t len = 0;
   if (!vhdl_island_extract_path_ctx(ctx, cur, &decl, path, &len))
      return false;
   if (type_is_record(tree_type(cur))
       && !type_all_leaves_eligible(ctx, tree_type(cur), len))
      return false;

   u32_list_t tmp = AINIT;
   for (uint32_t i = 0; i < *out_n; i++)
      APUSH(tmp, (*out_ids)[i]);
   free(*out_ids);

   const bool ok = collect_matching_prefix_leaves(ctx, decl, path, len, &tmp);
   *out_ids = tmp.items;
   *out_n = tmp.count;
   return ok;
}

static tree_t unwrap_signal_base(tree_t expr)
{
   tree_t cur = expr;
   while (cur != NULL) {
      switch (tree_kind(cur)) {
      case T_ARRAY_REF:
         if (type_is_record(tree_type(cur)))
            return cur;
         cur = tree_value(cur);
         break;
      case T_ARRAY_SLICE:
      case T_QUALIFIED:
      case T_TYPE_CONV:
         cur = tree_value(cur);
         break;
      default:
         return cur;
      }
   }
   return NULL;
}

static bool has_ineligible_signal_ref(const vhdl_island_ctx_t *ctx, tree_t expr)
{
   tree_t base = unwrap_signal_base(expr);
   tree_t decl = NULL;
   int path[VHDL_ISIG_MAX_DEPTH];
   uint8_t len = 0;
   if (!vhdl_island_extract_path_ctx(ctx, base, &decl, path, &len))
      return true;
   if (type_is_record(tree_type(base))
       && !type_all_leaves_eligible(ctx, tree_type(base), len))
      return true;
   u32_list_t tmp = AINIT;
   bool ok = collect_matching_prefix_leaves(ctx, decl, path, len, &tmp);
   ACLEAR(tmp);
   return !ok;
}

bool vhdl_island_is_sig_root(tree_t expr)
{
   tree_t base = unwrap_signal_base(expr);
   if (base == NULL)
      return false;
   while (tree_kind(base) == T_RECORD_REF || tree_kind(base) == T_ARRAY_REF)
      base = tree_value(base);
   if (tree_kind(base) != T_REF)
      return false;
   tree_t decl = tree_ref(base);
   return decl != NULL
      && (tree_kind(decl) == T_PORT_DECL || tree_kind(decl) == T_SIGNAL_DECL);
}

static bool enum_lit_disallowed_in_2state(tree_t lit)
{
   type_t base = type_base_recur(tree_type(lit));
   if (is_well_known(type_ident(base)) != W_IEEE_ULOGIC)
      return false;
   // 0='U',1='X',2='0',3='1',4='Z',5='W',6='L',7='H',8='-'
   const unsigned pos = tree_pos(lit);
   return pos == 4 || pos == 5 || pos == 6 || pos == 7 || pos == 8;
}

typedef struct {
   const vhdl_island_ctx_t *ctx;
   bool                     two_state;
   bool                     allow_signals;
   bool                     allow_report;
   bool                     report_in_body;  // not in subprograms
   uint32_t                 n_reports;
   uint32_t                 n_warns;   // Calls that may report a warning
   uint32_t                 n_xwarns;  // Of those, not only IEEE warnings
   bool                     in_func;
   bool                     allow_sig_attr_event;
   int                      call_depth;
   u32_list_t               reads;
   u32_list_t               writes;
   A(vhdl_write_range_t)    read_ranges;
   A(vhdl_write_range_t)    write_ranges;
   A(tree_t)                var_decls;
   // Definite assignment of process variables, one entry per position
   // (record leaf or array element, see var_type_npos) starting at
   // var_base[vi] for var_npos[vi] entries
   A(bool)                  var_assigned;
   A(uint32_t)              var_base;
   A(uint32_t)              var_npos;
   tree_t                   var_ok_ref;   // Base of a read checked by range
   tree_t                   loop_param[4];   // Unrolled loops: parameter
   int64_t                  loop_value[4];   // and value of this pass
   unsigned                 n_unrolled;
   A(tree_t)                loop_vars;
   A(tree_t)                active_funcs;
   int                      loop_depth;
   ident_t                  cur_loop_label;
   tree_t                   clk_sig_ref;
   psl_prev_list_t         *psl_prevs;
   bool                     in_psl_prev;
   bool                     rejected;
   const char              *reason;     // first reason the check failed
} check_ctx_t;

// A construct that Mode A (--2state=islands) does not support: the check
// fails in Mode A (returns true) and is unaffected in Mode B.
static bool chk_note(check_ctx_t *c, const char *code)
{
   if (!c->two_state)
      return false;
   if (c->reason == NULL)
      c->reason = code;
   return true;
}

static bool check_expr(check_ctx_t *c, tree_t expr, bool is_target);

// NVC_DUMP_ISLANDS: a process variable that may keep a value between runs
static void chk_var_reason(check_ctx_t *c, const char *what, tree_t decl)
{
   if (c->reason == NULL && opt_get_int(OPT_DUMP_ISLANDS))
      c->reason = istr(ident_sprintf("var: %s %s", what,
                                     istr(tree_ident(decl))));
}

static int find_var_idx(check_ctx_t *c, tree_t decl);

// A process variable keeps its value between runs, so a fused process may
// only read what it assigned earlier in the same run.  The check tracks
// positions: each leaf of a record and each element of a one-dimensional
// array with constant bounds, so assigning every field or every element
// one by one also counts as assigning the whole variable.
#define VAR_MAX_POS 1024

static bool var_array_bounds(type_t t, int64_t *left, range_kind_t *dir,
                             int64_t *len)
{
   if (!type_is_array(t) || type_is_unconstrained(t) || dimension_of(t) != 1)
      return false;
   tree_t r = range_of(t, 0);
   if (tree_kind(r) != T_RANGE)
      return false;
   const range_kind_t rk = tree_subkind(r);
   int64_t lo, hi, l;
   if ((rk != RANGE_TO && rk != RANGE_DOWNTO) || !folded_bounds(r, &lo, &hi)
       || hi < lo || !folded_int(tree_left(r), &l))
      return false;
   *left = l;
   *dir = rk;
   *len = hi - lo + 1;
   return true;
}

static uint32_t var_type_npos(type_t t, int depth)
{
   if (depth > 8)
      return 1;
   if (type_is_record(t)) {
      uint32_t n = 0;
      const int nf = type_fields(t);
      for (int i = 0; i < nf; i++)
         n += var_type_npos(tree_type(type_field(t, i)), depth + 1);
      return MAX(n, 1u);
   }
   int64_t left, len;
   range_kind_t dir;
   if (var_array_bounds(t, &left, &dir, &len) && len <= VAR_MAX_POS)
      return (uint32_t)len;
   return 1;
}

// Integer value of EXPR, with the parameter of an unrolled loop known
static bool var_eval_int(check_ctx_t *c, tree_t expr, int64_t *out, int depth)
{
   if (depth > 16)
      return false;
   switch (tree_kind(expr)) {
   case T_REF:
      for (unsigned i = 0; i < c->n_unrolled; i++) {
         if (tree_ref(expr) == c->loop_param[i]) {
            *out = c->loop_value[i];
            return true;
         }
      }
      break;
   case T_QUALIFIED:
   case T_TYPE_CONV:
      return var_eval_int(c, tree_value(expr), out, depth + 1);
   case T_FCALL:
      if (c->n_unrolled > 0 && tree_params(expr) == 2) {
         const subprogram_kind_t sk = tree_subkind(tree_ref(expr));
         int64_t a, b;
         if ((sk == S_ADD || sk == S_SUB || sk == S_MUL)
             && var_eval_int(c, tree_value(tree_param(expr, 0)), &a, depth + 1)
             && var_eval_int(c, tree_value(tree_param(expr, 1)), &b, depth + 1)) {
            *out = sk == S_ADD ? a + b : sk == S_SUB ? a - b : a * b;
            return true;
         }
      }
      break;
   default:
      break;
   }
   return vhdl_island_eval_const_int_ctx(c->ctx, expr, out);
}

// The positions of process variable VI that name EXPR covers, rooted at the
// variable reference *BASE_OUT.  *EXACT is false when EXPR is part of a
// position (a dynamic index, a field of an array element...), which an
// assignment does not fully overwrite.
static bool var_name_range(check_ctx_t *c, tree_t expr, tree_t *base_out,
                           int *vi_out, uint32_t *lo_out, uint32_t *n_out,
                           bool *exact)
{
   tree_t chain[16];
   int depth = 0;
   tree_t t = expr;
   for (;;) {
      const tree_kind_t k = tree_kind(t);
      if (k == T_REF)
         break;
      if ((k != T_RECORD_REF && k != T_ARRAY_REF && k != T_ARRAY_SLICE)
          || depth == ARRAY_LEN(chain))
         return false;
      chain[depth++] = t;
      t = tree_value(t);
   }
   if (!tree_has_ref(t) || tree_kind(tree_ref(t)) != T_VAR_DECL)
      return false;
   const int vi = find_var_idx(c, tree_ref(t));
   if (vi < 0)
      return false;

   type_t type = tree_type(tree_ref(t));
   uint32_t lo = 0, n = c->var_npos.items[vi], arr_lo = 0;
   bool in_elem = false;
   *exact = true;
   for (int d = depth - 1; d >= 0; d--) {
      tree_t e = chain[d];
      if (in_elem) {
         *exact = false;    // Part of one position
         continue;
      }
      switch (tree_kind(e)) {
      case T_RECORD_REF:
         {
            if (!type_is_record(type))
               return false;
            tree_t f = tree_ref(e);
            const int nf = type_fields(type);
            uint32_t off = 0;
            int fi = 0;
            for (; fi < nf && type_field(type, fi) != f; fi++)
               off += var_type_npos(tree_type(type_field(type, fi)), 0);
            if (fi == nf)
               return false;
            if (n != var_type_npos(type, 0))
               return false;
            lo += off;
            type = tree_type(f);
            n = var_type_npos(type, 0);
         }
         break;
      case T_ARRAY_REF:
      case T_ARRAY_SLICE:
         {
            int64_t left, len;
            range_kind_t dir;
            const bool elems = var_array_bounds(type, &left, &dir, &len)
               && len <= VAR_MAX_POS;
            // A slice keeps the index space of the array it is part of
            if (d + 1 == depth || tree_kind(chain[d + 1]) != T_ARRAY_SLICE)
               arr_lo = lo;
            int64_t il, ir;
            bool known = false;
            uint32_t plo = 0, pn = 0;
            if (!elems)
               ;
            else if (tree_kind(e) == T_ARRAY_REF) {
               if (tree_params(e) == 1
                   && var_eval_int(c, tree_value(tree_param(e, 0)), &il, 0)) {
                  const int64_t pos = dir == RANGE_TO ? il - left : left - il;
                  if (pos >= 0 && pos < len) {
                     plo = arr_lo + (uint32_t)pos;
                     pn = 1;
                     known = true;
                  }
               }
            }
            else {
               tree_t rg = tree_range(e, 0);
               if (tree_kind(rg) == T_RANGE && tree_subkind(rg) == dir
                   && var_eval_int(c, tree_left(rg), &il, 0)
                   && var_eval_int(c, tree_right(rg), &ir, 0)) {
                  const int64_t p0 = dir == RANGE_TO ? il - left : left - il;
                  const int64_t p1 = dir == RANGE_TO ? ir - left : left - ir;
                  if (p0 >= 0 && p1 >= p0 && p1 < len) {
                     plo = arr_lo + (uint32_t)p0;
                     pn = (uint32_t)(p1 - p0 + 1);
                     known = true;
                  }
               }
            }
            if (known && plo >= lo && plo + pn <= lo + n) {
               lo = plo;
               n = pn;
            }
            else
               *exact = false;
            if (tree_kind(e) == T_ARRAY_REF) {
               // Anything selected from an element is part of a position
               type = type_elem(type);
               in_elem = true;
            }
         }
         break;
      default:
         return false;
      }
   }

   *base_out = t;
   *vi_out = vi;
   *lo_out = lo;
   *n_out = n;
   return true;
}

static bool var_range_assigned(check_ctx_t *c, int vi, uint32_t lo, uint32_t n)
{
   const bool *a = c->var_assigned.items + c->var_base.items[vi];
   for (uint32_t i = lo; i < lo + n; i++) {
      if (!a[i])
         return false;
   }
   return true;
}

static void var_range_assign(check_ctx_t *c, int vi, uint32_t lo, uint32_t n)
{
   bool *a = c->var_assigned.items + c->var_base.items[vi];
   for (uint32_t i = lo; i < lo + n; i++)
      a[i] = true;
}

// Assignment to process variable VI through TARGET (BASE when the whole
// variable): marks the positions it covers or, for part of a position,
// requires that position assigned already
static bool var_assign_target(check_ctx_t *c, int vi, tree_t target,
                              tree_t base)
{
   if (target == base) {
      var_range_assign(c, vi, 0, c->var_npos.items[vi]);
      return true;
   }
   tree_t b;
   int bvi;
   uint32_t lo, n;
   bool exact;
   if (!var_name_range(c, target, &b, &bvi, &lo, &n, &exact)
       || bvi != vi) {
      lo = 0;
      n = c->var_npos.items[vi];
      exact = false;
   }
   if (exact)
      var_range_assign(c, vi, lo, n);
   else if (!var_range_assigned(c, vi, lo, n)) {
      chk_var_reason(c, "partial assignment before a full one of",
                     tree_ref(base));
      return false;
   }
   return true;
}
static bool check_stmt(check_ctx_t *c, tree_t stmt, bool is_func);
static bool check_stmt_list(check_ctx_t *c, tree_t owner, int start, int end,
                            bool is_func);

tree_t vhdl_island_resolve_func_body(tree_t decl)
{
   if (decl == NULL)
      return NULL;
   if (tree_kind(decl) == T_FUNC_BODY)
      return decl;
   if (tree_kind(decl) != T_FUNC_DECL)
      return NULL;

   tree_t owner = tree_container(decl);
   if (owner == NULL)
      return NULL;
   if (tree_kind(owner) == T_PACKAGE) {
      owner = body_of(owner);
      if (owner == NULL)
         return NULL;
   }
   const tree_kind_t ok = tree_kind(owner);
   if (ok != T_PACK_BODY && ok != T_ARCH && ok != T_BLOCK && ok != T_FUNC_BODY)
      return NULL;

   ident_t target_id = tree_ident2(decl);
   const int nd = tree_decls(owner);
   for (int i = 0; i < nd; i++) {
      tree_t d = tree_decl(owner, i);
      if (tree_kind(d) == T_FUNC_BODY && tree_ident2(d) == target_id)
         return d;
   }
   return NULL;
}

static bool is_supported_std_fn(check_ctx_t *c, const char *pkg, const char *fn)
{
   if (strcmp(pkg, "IEEE.STD_LOGIC_1164.") == 0) {
      // Mode A has no metavalues: IS_X is false, matching is equality and
      // the matching operators compare like their non-matching relatives
      if (c->two_state
          && (fn_name_is(fn, "STD_MATCH") || fn_name_is(fn, "\"?=\"")
              || fn_name_is(fn, "\"?/=\"") || fn_name_is(fn, "\"?<\"")
              || fn_name_is(fn, "\"?<=\"") || fn_name_is(fn, "\"?>\"")
              || fn_name_is(fn, "\"?>=\"")))
         return true;
      return fn_name_is(fn, "\"and\"") || fn_name_is(fn, "\"or\"")
         || fn_name_is(fn, "\"nand\"") || fn_name_is(fn, "\"nor\"")
         || fn_name_is(fn, "\"xor\"") || fn_name_is(fn, "\"xnor\"")
         || fn_name_is(fn, "\"not\"")
         || fn_name_is(fn, "\"??\"")
         || fn_name_is(fn, "IS_X")
         || fn_name_is(fn, "TO_STDLOGICVECTOR")
         || fn_name_is(fn, "TO_STDULOGICVECTOR")
         || fn_name_is(fn, "TO_BITVECTOR")
         || fn_name_is(fn, "TO_BIT")
         || fn_name_is(fn, "TO_X01")
         || fn_name_is(fn, "TO_01");
   }
   if (strcmp(pkg, "IEEE.NUMERIC_STD.") == 0
       || strcmp(pkg, "IEEE.NUMERIC_STD_UNSIGNED.") == 0
       || strcmp(pkg, "IEEE.STD_LOGIC_UNSIGNED.") == 0
       || strcmp(pkg, "IEEE.STD_LOGIC_SIGNED.") == 0
       || strcmp(pkg, "IEEE.STD_LOGIC_ARITH.") == 0) {
      if (c->two_state && fn_name_is(fn, "STD_MATCH"))
         return true;
      return fn_name_is(fn, "\"+\"") || fn_name_is(fn, "\"-\"")
         || fn_name_is(fn, "\"*\"")
         || fn_name_is(fn, "\"=\"") || fn_name_is(fn, "\"/=\"")
         || fn_name_is(fn, "\"<\"") || fn_name_is(fn, "\"<=\"")
         || fn_name_is(fn, "\">\"") || fn_name_is(fn, "\">=\"")
         || fn_name_is(fn, "\"and\"") || fn_name_is(fn, "\"or\"")
         || fn_name_is(fn, "\"nand\"") || fn_name_is(fn, "\"nor\"")
         || fn_name_is(fn, "\"xor\"") || fn_name_is(fn, "\"xnor\"")
         || fn_name_is(fn, "\"not\"")
         || fn_name_is(fn, "\"sll\"") || fn_name_is(fn, "\"srl\"")
         || fn_name_is(fn, "\"sla\"") || fn_name_is(fn, "\"sra\"")
         || fn_name_is(fn, "\"rol\"") || fn_name_is(fn, "\"ror\"")
         || fn_name_is(fn, "SHIFT_LEFT") || fn_name_is(fn, "SHIFT_RIGHT")
         || fn_name_is(fn, "ROTATE_LEFT") || fn_name_is(fn, "ROTATE_RIGHT")
         || fn_name_is(fn, "RESIZE")
         || fn_name_is(fn, "TO_UNSIGNED") || fn_name_is(fn, "TO_SIGNED")
         || fn_name_is(fn, "TO_INTEGER")
         || fn_name_is(fn, "CONV_INTEGER") || fn_name_is(fn, "CONV_STD_LOGIC_VECTOR")
         || fn_name_is(fn, "CONV_UNSIGNED") || fn_name_is(fn, "CONV_SIGNED")
         || fn_name_is(fn, "UNSIGNED") || fn_name_is(fn, "SIGNED")
         || fn_name_is(fn, "TO_01") || fn_name_is(fn, "IS_X")
         || fn_name_is(fn, "MINIMUM") || fn_name_is(fn, "MAXIMUM");
   }
   return false;
}

// A function of the IEEE (or Synopsys) packages that may report a warning
// with valid arguments of the right length, such as the metavalue warnings
// of the numeric_std relational operators and TO_INTEGER: a process that
// calls one must run exactly when it would run unfused (see
// comb_report_events), as an extra run repeats the warning.  Mode A has no
// metavalues (the truncation warning of TO_UNSIGNED and TO_SIGNED is not
// kept exact there).
static bool std_fn_may_warn(check_ctx_t *c, const char *pkg, const char *fn)
{
   if (c->two_state)
      return false;
   if (strcmp(pkg, "IEEE.NUMERIC_STD.") == 0
       || strcmp(pkg, "IEEE.NUMERIC_STD_UNSIGNED.") == 0) {
      return fn_name_is(fn, "\"=\"") || fn_name_is(fn, "\"/=\"")
         || fn_name_is(fn, "\"<\"") || fn_name_is(fn, "\"<=\"")
         || fn_name_is(fn, "\">\"") || fn_name_is(fn, "\">=\"")
         || fn_name_is(fn, "TO_INTEGER") || fn_name_is(fn, "TO_UNSIGNED")
         || fn_name_is(fn, "TO_SIGNED") || fn_name_is(fn, "MINIMUM")
         || fn_name_is(fn, "MAXIMUM") || fn_name_is(fn, "STD_MATCH");
   }
   if (strcmp(pkg, "IEEE.STD_LOGIC_UNSIGNED.") == 0
       || strcmp(pkg, "IEEE.STD_LOGIC_SIGNED.") == 0
       || strcmp(pkg, "IEEE.STD_LOGIC_ARITH.") == 0)
      return true;
   return false;
}

static bool type_ok_for_local(type_t t)
{
   if (type_is_record(t)) {
      type_t base = type_base_recur(t);
      const int nf = type_fields(base);
      for (int i = 0; i < nf; i++) {
         if (!type_ok_for_local(tree_type(type_field(base, i))))
            return false;
      }
      return true;
   }
   if (!type_is_array(t)) {
      if (type_is_integer(t) || type_is_enum(t))
         return true;
      return false;
   }
   if (dimension_of(t) != 1)
      return false;
   type_t elem = type_elem(t);
   if (type_is_record(elem))
      return type_ok_for_local(elem);
   if (type_is_array(elem))
      return !type_is_array(type_elem(elem)) && !type_is_record(type_elem(elem))
         && (type_is_enum(type_elem(elem)) || type_is_integer(type_elem(elem)));
   return type_is_enum(elem) || type_is_integer(elem);
}

// A subprogram with a FOREIGN attribute specification has an empty VHDL
// body: the real implementation (std.env.stop, say) is native code with
// effects on the kernel that an island cannot reproduce
static bool island_subprogram_foreign(tree_t sub)
{
   tree_t owner = tree_container(sub);
   if (owner == NULL)
      return false;

   tree_t scopes[2] = { owner, NULL };
   if (tree_kind(owner) == T_PACKAGE)
      scopes[1] = body_of(owner);

   ident_t id2 = tree_ident2(sub);
   for (int s = 0; s < 2; s++) {
      if (scopes[s] == NULL)
         continue;
      const int nd = tree_decls(scopes[s]);
      for (int i = 0; i < nd; i++) {
         tree_t d = tree_decl(scopes[s], i);
         if (tree_kind(d) != T_ATTR_SPEC
             || !ident_casecmp(tree_ident(d), well_known(W_FOREIGN)))
            continue;
         if (tree_has_ref(d) && tree_ident2(tree_ref(d)) == id2)
            return true;
      }
   }
   return false;
}

static bool check_pure_func_body(check_ctx_t *outer, tree_t func_decl)
{
   if (outer->call_depth >= VHDL_ISLAND_MAX_CALL_DEPTH)
      return false;
   func_decl = vhdl_island_resolve_func_body(func_decl);
   if (func_decl == NULL)
      return false;
   if (tree_flags(func_decl) & TREE_F_IMPURE)
      return false;
   if (island_subprogram_foreign(func_decl))
      return false;

   for (unsigned i = 0; i < outer->active_funcs.count; i++) {
      if (outer->active_funcs.items[i] == func_decl)
         return false;
   }

   for (int i = 0; i < tree_ports(func_decl); i++) {
      tree_t p = tree_port(func_decl, i);
      if (tree_class(p) == C_SIGNAL || tree_class(p) == C_FILE)
         return false;
   }

   for (int i = 0; i < tree_decls(func_decl); i++) {
      tree_t d = tree_decl(func_decl, i);
      switch (tree_kind(d)) {
      case T_VAR_DECL:
         if (tree_flags(d) & TREE_F_SHARED)
            return false;
         if (!type_ok_for_local(tree_type(d)))
            return false;
         if (tree_has_value(d) && !check_expr(outer, tree_value(d), false))
            return false;
         break;
      case T_CONST_DECL:
         if (!type_ok_for_local(tree_type(d)))
            return false;
         if (tree_has_value(d) && !check_expr(outer, tree_value(d), false))
            return false;
         break;
      case T_TYPE_DECL:
      case T_SUBTYPE_DECL:
         break;
      default:
         return false;
      }
   }

   check_ctx_t fc = {
      .ctx           = outer->ctx,
      .two_state     = outer->two_state,
      .allow_signals = false,
      // An inlined subprogram has no frame of its own in a report
      .allow_report  = outer->allow_report && !outer->report_in_body,
      .in_func       = true,
      .call_depth    = outer->call_depth + 1,
      .active_funcs  = outer->active_funcs,
   };
   APUSH(fc.active_funcs, func_decl);

   const bool ok = check_stmt_list(&fc, func_decl, 0,
                                   tree_stmts(func_decl), true);
   if (outer->reason == NULL)
      outer->reason = fc.reason;
   outer->n_warns += fc.n_warns;
   outer->n_xwarns += fc.n_xwarns;
   ACLEAR(fc.reads);
   ACLEAR(fc.writes);
   ACLEAR(fc.read_ranges);
   ACLEAR(fc.write_ranges);
   ACLEAR(fc.var_decls);
   ACLEAR(fc.var_assigned);
   ACLEAR(fc.var_base);
   ACLEAR(fc.var_npos);
   ACLEAR(fc.loop_vars);
   // fc.active_funcs aliases outer->active_funcs only on items pushed? Wait: APUSH reallocates!
   // So don't share buffer blindly; clean if reallocated or keep separate copy.
   if (fc.active_funcs.items != outer->active_funcs.items)
      free(fc.active_funcs.items);
   return ok;
}

tree_t vhdl_island_resolve_proc_body(tree_t decl)
{
   if (decl == NULL)
      return NULL;
   if (tree_kind(decl) == T_PROC_BODY)
      return decl;
   if (tree_kind(decl) != T_PROC_DECL)
      return NULL;

   tree_t owner = tree_container(decl);
   if (owner == NULL)
      return NULL;
   if (tree_kind(owner) == T_PACKAGE) {
      owner = body_of(owner);
      if (owner == NULL)
         return NULL;
   }
   const tree_kind_t ok = tree_kind(owner);
   if (ok != T_PACK_BODY && ok != T_ARCH && ok != T_BLOCK
       && ok != T_PROCESS && ok != T_FUNC_BODY && ok != T_PROC_BODY)
      return NULL;

   ident_t target_id = tree_ident2(decl);
   const int nd = tree_decls(owner);
   for (int i = 0; i < nd; i++) {
      tree_t d = tree_decl(owner, i);
      if (tree_kind(d) == T_PROC_BODY && tree_ident2(d) == target_id)
         return d;
   }
   return NULL;
}

static bool check_pure_proc_body(check_ctx_t *outer, tree_t proc_decl)
{
   if (outer->call_depth >= VHDL_ISLAND_MAX_CALL_DEPTH)
      return false;
   proc_decl = vhdl_island_resolve_proc_body(proc_decl);
   if (proc_decl == NULL || island_subprogram_foreign(proc_decl))
      return false;

   for (unsigned i = 0; i < outer->active_funcs.count; i++) {
      if (outer->active_funcs.items[i] == proc_decl)
         return false;
   }

   for (int i = 0; i < tree_ports(proc_decl); i++) {
      tree_t p = tree_port(proc_decl, i);
      if (tree_class(p) == C_SIGNAL || tree_class(p) == C_FILE)
         return false;
      const port_mode_t mode = tree_subkind(p);
      if (mode != PORT_IN && mode != PORT_OUT && mode != PORT_INOUT)
         return false;
      if (!type_ok_for_local(tree_type(p)))
         return false;
   }

   for (int i = 0; i < tree_decls(proc_decl); i++) {
      tree_t d = tree_decl(proc_decl, i);
      switch (tree_kind(d)) {
      case T_VAR_DECL:
         if (tree_flags(d) & TREE_F_SHARED)
            return false;
         if (!type_ok_for_local(tree_type(d)))
            return false;
         if (tree_has_value(d) && !check_expr(outer, tree_value(d), false))
            return false;
         break;
      case T_CONST_DECL:
         if (!type_ok_for_local(tree_type(d)))
            return false;
         if (tree_has_value(d) && !check_expr(outer, tree_value(d), false))
            return false;
         break;
      case T_TYPE_DECL:
      case T_SUBTYPE_DECL:
         break;
      default:
         return false;
      }
   }

   check_ctx_t fc = {
      .ctx           = outer->ctx,
      .two_state     = outer->two_state,
      .allow_signals = false,
      // An inlined subprogram has no frame of its own in a report
      .allow_report  = outer->allow_report && !outer->report_in_body,
      .in_func       = true,
      .call_depth    = outer->call_depth + 1,
      .active_funcs  = outer->active_funcs,
   };
   APUSH(fc.active_funcs, proc_decl);

   const bool ok = check_stmt_list(&fc, proc_decl, 0,
                                   tree_stmts(proc_decl), true);
   outer->n_warns += fc.n_warns;
   outer->n_xwarns += fc.n_xwarns;
   ACLEAR(fc.reads);
   ACLEAR(fc.writes);
   ACLEAR(fc.read_ranges);
   ACLEAR(fc.write_ranges);
   ACLEAR(fc.var_decls);
   ACLEAR(fc.var_assigned);
   ACLEAR(fc.var_base);
   ACLEAR(fc.var_npos);
   ACLEAR(fc.loop_vars);
   if (fc.active_funcs.items != outer->active_funcs.items)
      free(fc.active_funcs.items);
   return ok;
}

static bool is_sig_root_expr(tree_t expr)
{
   tree_t base = unwrap_signal_base(expr);
   if (base == NULL)
      return false;
   while (tree_kind(base) == T_RECORD_REF || tree_kind(base) == T_ARRAY_REF)
      base = tree_value(base);
   if (tree_kind(base) != T_REF)
      return false;
   tree_t decl = tree_ref(base);
   return decl != NULL
      && (tree_kind(decl) == T_PORT_DECL || tree_kind(decl) == T_SIGNAL_DECL);
}

static int find_var_idx(check_ctx_t *c, tree_t decl)
{
   for (unsigned i = 0; i < c->var_decls.count; i++) {
      if (c->var_decls.items[i] == decl)
         return (int)i;
   }
   return -1;
}

static void record_full_read_range(check_ctx_t *c, uint32_t sid)
{
   const vhdl_isig_t *s = &(c->ctx->sigs[sid]);
   const uint32_t total = s->width * s->nelems;
   vhdl_write_range_t rr = {
      .sig_id = sid,
      .pos_lo = 0,
      .pos_hi = total > 0 ? total - 1 : 0,
   };
   APUSH(c->read_ranges, rr);
}

static bool vhdl_island_const_sig_range(const vhdl_island_ctx_t *ctx,
                                        tree_t expr, uint32_t *sid_out,
                                        uint32_t *lo_out, uint32_t *hi_out)
{
   if (expr == NULL)
      return false;

   if (ctx->n_port_aliases > 0 && tree_kind(expr) == T_REF
       && tree_has_ref(expr)) {
      const vhdl_port_alias_t *pa = vhdl_island_find_port_alias(ctx, tree_ref(expr));
      if (pa != NULL && pa->kind != VPORT_WHOLE) {
         if (ctx->sigs[pa->parent_sig_id].ineligible)
            return false;
         *sid_out = pa->parent_sig_id;
         if (pa->kind == VPORT_ELEM_1D) {
            *lo_out = pa->elem_off;
            *hi_out = pa->elem_off;
         }
         else if (pa->kind == VPORT_SLICE_1D) {
            *lo_out = pa->elem_off;
            *hi_out = pa->elem_off + pa->width - 1;
         }
         else {   // VPORT_ROW_2D
            *lo_out = pa->elem_off * pa->width;
            *hi_out = (pa->elem_off + 1) * pa->width - 1;
         }
         return true;
      }
   }

   tree_t decl = NULL;
   int path[VHDL_ISIG_MAX_DEPTH];
   uint8_t plen = 0;

   if (tree_kind(expr) == T_ARRAY_SLICE) {
      tree_t rg = tree_range(expr, 0);
      const range_kind_t rk = tree_subkind(rg);
      if (rk != RANGE_TO && rk != RANGE_DOWNTO)
         return false;
      int64_t sl, sr;
      if (!vhdl_island_eval_const_int_ctx(ctx, tree_left(rg), &sl)
          || !vhdl_island_eval_const_int_ctx(ctx, tree_right(rg), &sr))
         return false;
      tree_t base = tree_value(expr);
      range_kind_t sdir = tree_subkind(rg);
      int64_t sw = (sdir == RANGE_TO) ? (sr - sl + 1) : (sl - sr + 1);
      if (sw <= 0)
         return false;

      if (ctx->n_port_aliases > 0 && tree_kind(base) == T_REF
          && tree_has_ref(base)) {
         const vhdl_port_alias_t *pa =
            vhdl_island_find_port_alias(ctx, tree_ref(base));
         if (pa != NULL && pa->kind != VPORT_ELEM_1D) {
            if (ctx->sigs[pa->parent_sig_id].ineligible)
               return false;
            int64_t pos = (pa->formal_dir == RANGE_TO)
               ? (sl - pa->formal_left) : (pa->formal_left - sl);
            if (sdir == pa->formal_dir && pos >= 0 && pos + sw <= pa->width) {
               uint32_t base_off = (pa->kind == VPORT_ROW_2D)
                  ? (pa->elem_off * pa->width) : pa->elem_off;
               *sid_out = pa->parent_sig_id;
               *lo_out = base_off + (uint32_t)pos;
               *hi_out = base_off + (uint32_t)(pos + sw - 1);
               return true;
            }
            return false;
         }
      }

      if (vhdl_island_extract_path_ctx(ctx, base, &decl, path, &plen)) {
         int sid = vhdl_island_lookup_leaf(ctx, decl, path, plen);
         if (sid >= 0) {
            const vhdl_isig_t *s = &(ctx->sigs[sid]);
            int64_t pos = (s->dir == RANGE_TO) ? (sl - s->left) : (s->left - sl);
            if (s->is_vector && !s->is_array2d && sdir == s->dir
                && pos >= 0 && pos + sw <= s->width) {
               *sid_out = (uint32_t)sid;
               *lo_out = (uint32_t)pos;
               *hi_out = (uint32_t)(pos + sw - 1);
               return true;
            }
         }
      }
      else if (tree_kind(base) == T_ARRAY_REF && tree_params(base) == 1) {
         int64_t eidx;
         if (vhdl_island_eval_const_int_ctx(ctx,
                                        tree_value(tree_param(base, 0)), &eidx)
             && vhdl_island_extract_path_ctx(ctx, tree_value(base),
                                         &decl, path, &plen)) {
            int sid = vhdl_island_lookup_leaf(ctx, decl, path, plen);
            if (sid >= 0) {
               const vhdl_isig_t *s = &(ctx->sigs[sid]);
               int64_t elem = (s->outer_dir == RANGE_TO)
                  ? (eidx - s->outer_left) : (s->outer_left - eidx);
               int64_t pos = (s->dir == RANGE_TO) ? (sl - s->left) : (s->left - sl);
               if (s->is_array2d && sdir == s->dir
                   && elem >= 0 && elem < s->nelems
                   && pos >= 0 && pos + sw <= s->width) {
                  uint32_t base_off = (uint32_t)elem * s->width;
                  *sid_out = (uint32_t)sid;
                  *lo_out = base_off + (uint32_t)pos;
                  *hi_out = base_off + (uint32_t)(pos + sw - 1);
                  return true;
               }
            }
         }
      }
      return false;
   }

   if (tree_kind(expr) == T_ARRAY_REF && tree_params(expr) == 1) {
      int64_t idx;
      if (!vhdl_island_eval_const_int_ctx(ctx,
                                      tree_value(tree_param(expr, 0)), &idx))
         return false;
      tree_t base = tree_value(expr);
      if (ctx->n_port_aliases > 0 && tree_kind(base) == T_REF
          && tree_has_ref(base)) {
         const vhdl_port_alias_t *pa =
            vhdl_island_find_port_alias(ctx, tree_ref(base));
         if (pa != NULL && pa->kind != VPORT_ELEM_1D) {
            if (ctx->sigs[pa->parent_sig_id].ineligible)
               return false;
            int64_t pos = (pa->formal_dir == RANGE_TO)
               ? (idx - pa->formal_left) : (pa->formal_left - idx);
            if (pos >= 0 && pos < pa->width) {
               uint32_t base_off = (pa->kind == VPORT_ROW_2D)
                  ? (pa->elem_off * pa->width) : pa->elem_off;
               *sid_out = pa->parent_sig_id;
               *lo_out = base_off + (uint32_t)pos;
               *hi_out = base_off + (uint32_t)pos;
               return true;
            }
            return false;
         }
      }
      if (vhdl_island_extract_path_ctx(ctx, base, &decl, path, &plen)) {
         int sid = vhdl_island_lookup_leaf(ctx, decl, path, plen);
         if (sid >= 0) {
            const vhdl_isig_t *s = &(ctx->sigs[sid]);
            if (s->is_array2d) {
               int64_t elem = (s->outer_dir == RANGE_TO)
                  ? (idx - s->outer_left) : (s->outer_left - idx);
               if (elem >= 0 && elem < s->nelems && s->width > 0) {
                  *sid_out = (uint32_t)sid;
                  *lo_out = (uint32_t)elem * s->width;
                  *hi_out = (uint32_t)(elem + 1) * s->width - 1;
                  return true;
               }
            }
            else if (s->is_vector) {
               int64_t pos = (s->dir == RANGE_TO) ? (idx - s->left) : (s->left - idx);
               if (pos >= 0 && pos < s->width) {
                  *sid_out = (uint32_t)sid;
                  *lo_out = (uint32_t)pos;
                  *hi_out = (uint32_t)pos;
                  return true;
               }
            }
         }
      }
      else if (tree_kind(base) == T_ARRAY_REF && tree_params(base) == 1) {
         int64_t eidx;
         if (vhdl_island_eval_const_int_ctx(ctx,
                                        tree_value(tree_param(base, 0)), &eidx)
             && vhdl_island_extract_path_ctx(ctx, tree_value(base),
                                         &decl, path, &plen)) {
            int sid = vhdl_island_lookup_leaf(ctx, decl, path, plen);
            if (sid >= 0) {
               const vhdl_isig_t *s = &(ctx->sigs[sid]);
               int64_t elem = (s->outer_dir == RANGE_TO)
                  ? (eidx - s->outer_left) : (s->outer_left - eidx);
               int64_t pos = (s->dir == RANGE_TO) ? (idx - s->left) : (s->left - idx);
               if (s->is_array2d && elem >= 0 && elem < s->nelems
                   && pos >= 0 && pos < s->width) {
                  uint32_t p = (uint32_t)elem * s->width + (uint32_t)pos;
                  *sid_out = (uint32_t)sid;
                  *lo_out = p;
                  *hi_out = p;
                  return true;
               }
            }
         }
      }
   }

   return false;
}

static bool check_expr_inner(check_ctx_t *c, tree_t expr, bool is_target)
{
   if (expr == NULL || c->rejected)
      return false;

   switch (tree_kind(expr)) {
   case T_LITERAL:
      switch (tree_subkind(expr)) {
      case L_INT:
         return true;
      default:
         return false;
      }

   case T_STRING:
      {
         const int n = tree_chars(expr);
         for (int i = 0; i < n; i++) {
            tree_t ch = tree_char(expr, i);
            if (tree_kind(ch) != T_REF || tree_kind(tree_ref(ch)) != T_ENUM_LIT)
               return false;
            if (enum_lit_disallowed_in_2state(tree_ref(ch))
                && chk_note(c, "A3 non-01 literal"))
               return false;
         }
         return true;
      }

   case T_REF:
      {
         tree_t decl = tree_ref(expr);
         if (decl == NULL)
            return false;
         switch (tree_kind(decl)) {
         case T_ENUM_LIT:
            if (enum_lit_disallowed_in_2state(decl)
                && chk_note(c, "A3 non-01 literal"))
               return false;
            return true;
         case T_PORT_DECL:
         case T_SIGNAL_DECL:
            {
               if (!c->allow_signals)
                  return false;
               if (!is_target && c->ctx->n_port_aliases > 0
                   && tree_kind(decl) == T_PORT_DECL) {
                  uint32_t rsid = 0, rlo = 0, rhi = 0;
                  if (vhdl_island_const_sig_range(c->ctx, expr,
                                                  &rsid, &rlo, &rhi)) {
                     push_unique_u32(&c->reads, rsid);
                     APUSH(c->read_ranges, ((vhdl_write_range_t){
                        .sig_id = rsid, .pos_lo = rlo, .pos_hi = rhi,
                     }));
                     return true;
                  }
               }
               u32_list_t *dst = is_target ? &c->writes : &c->reads;
               uint32_t *ids = NULL;
               uint32_t n = 0;
               if (!vhdl_island_collect_expr_leaves(c->ctx, expr, &ids, &n)) {
                  free(ids);
                  return false;
               }
               for (uint32_t i = 0; i < n; i++) {
                  push_unique_u32(dst, ids[i]);
                  if (!is_target)
                     record_full_read_range(c, ids[i]);
               }
               free(ids);
               return true;
            }
         case T_VAR_DECL:
            {
               if (tree_flags(decl) & TREE_F_SHARED)
                  return false;
               if (!c->in_func) {
                  const int vi = find_var_idx(c, decl);
                  if (vi < 0)
                     return false;
                  if (!is_target && expr != c->var_ok_ref
                      && !var_range_assigned(c, vi, 0,
                                             c->var_npos.items[vi])) {
                     chk_var_reason(c, "read before assignment of", decl);
                     return false;
                  }
               }
               return true;
            }
         case T_PARAM_DECL:
         case T_GENERIC_DECL:
         case T_CONST_DECL:
            return true;
         default:
            return false;
         }
      }

   case T_RECORD_REF:
      if (is_sig_root_expr(expr)) {
         if (!c->allow_signals)
            return false;
         u32_list_t *dst = is_target ? &c->writes : &c->reads;
         uint32_t *ids = NULL;
         uint32_t n = 0;
         if (!vhdl_island_collect_expr_leaves(c->ctx, expr, &ids, &n)) {
            free(ids);
            return false;
         }
         for (uint32_t i = 0; i < n; i++) {
            push_unique_u32(dst, ids[i]);
            if (!is_target)
               record_full_read_range(c, ids[i]);
         }
         free(ids);
         return true;
      }
      return check_expr(c, tree_value(expr), is_target);

   case T_ARRAY_REF:
      {
         for (int i = 0; i < tree_params(expr); i++) {
            if (!check_expr(c, tree_value(tree_param(expr, i)), false))
               return false;
         }
         if (type_is_record(tree_type(expr)) && is_sig_root_expr(expr)) {
            if (!c->allow_signals)
               return false;
            u32_list_t *dst = is_target ? &c->writes : &c->reads;
            uint32_t *ids = NULL;
            uint32_t n = 0;
            if (!vhdl_island_collect_expr_leaves(c->ctx, expr, &ids, &n)) {
               free(ids);
               return false;
            }
            for (uint32_t i = 0; i < n; i++) {
               push_unique_u32(dst, ids[i]);
               if (!is_target)
                  record_full_read_range(c, ids[i]);
            }
            free(ids);
            return true;
         }
         if (!is_target) {
            uint32_t rsid = 0, rlo = 0, rhi = 0;
            if (vhdl_island_const_sig_range(c->ctx, expr, &rsid, &rlo, &rhi)) {
               if (!c->allow_signals)
                  return false;
               push_unique_u32(&c->reads, rsid);
               APUSH(c->read_ranges, ((vhdl_write_range_t){
                  .sig_id = rsid, .pos_lo = rlo, .pos_hi = rhi,
               }));
               return true;
            }
         }
         return check_expr(c, tree_value(expr), is_target);
      }

   case T_ARRAY_SLICE:
      {
         tree_t rg = tree_range(expr, 0);
         const range_kind_t rk = tree_subkind(rg);
         if (rk != RANGE_TO && rk != RANGE_DOWNTO)
            return false;
         int64_t l, r;
         if (!vhdl_island_eval_const_int_ctx(c->ctx, tree_left(rg), &l)
             || !vhdl_island_eval_const_int_ctx(c->ctx, tree_right(rg), &r)) {
            if (c->in_func
                && check_expr(c, tree_left(rg), false)
                && check_expr(c, tree_right(rg), false))
               return check_expr(c, tree_value(expr), is_target);
            uint32_t sw = 0;
            if (vhdl_island_const_slice_width(c->ctx, rg, &sw)
                && check_expr(c, tree_left(rg), false)
                && check_expr(c, tree_right(rg), false)) {
               return check_expr(c, tree_value(expr), is_target);
            }
            return false;
         }
         if (!is_target) {
            uint32_t rsid = 0, rlo = 0, rhi = 0;
            if (vhdl_island_const_sig_range(c->ctx, expr, &rsid, &rlo, &rhi)) {
               if (!c->allow_signals)
                  return false;
               push_unique_u32(&c->reads, rsid);
               APUSH(c->read_ranges, ((vhdl_write_range_t){
                  .sig_id = rsid, .pos_lo = rlo, .pos_hi = rhi,
               }));
               return true;
            }
         }
         return check_expr(c, tree_value(expr), is_target);
      }

   case T_QUALIFIED:
   case T_TYPE_CONV:
      return check_expr(c, tree_value(expr), is_target);

   case T_COND_EXPR:
      for (int i = 0; i < tree_conds(expr); i++) {
         tree_t ce = tree_cond(expr, i);
         if (tree_has_value(ce) && !check_expr(c, tree_value(ce), false))
            return false;
         if (tree_stmts(ce) != 1 || tree_kind(tree_stmt(ce, 0)) != T_RETURN)
            return false;
         if (!check_expr(c, tree_value(tree_stmt(ce, 0)), false))
            return false;
      }
      return true;

   case T_AGGREGATE:
      for (int i = 0; i < tree_assocs(expr); i++) {
         tree_t a = tree_assoc(expr, i);
         switch (tree_subkind(a)) {
         case A_NAMED:
            if (!(tree_kind(tree_name(a)) == T_REF
                  && tree_kind(tree_ref(tree_name(a))) == T_FIELD_DECL)
                && !check_expr(c, tree_name(a), false))
               return false;
            break;
         case A_RANGE:
            {
               tree_t rg = tree_range(a, 0);
               const range_kind_t rk = tree_subkind(rg);
               if (rk != RANGE_TO && rk != RANGE_DOWNTO)
                  return false;
               int64_t l, r;
               if (!vhdl_island_eval_const_int_ctx(c->ctx, tree_left(rg), &l)
                   || !vhdl_island_eval_const_int_ctx(c->ctx,
                                                  tree_right(rg), &r)) {
                  if (!c->in_func
                      || !check_expr(c, tree_left(rg), false)
                      || !check_expr(c, tree_right(rg), false))
                     return false;
               }
            }
            break;
         case A_POS:
         case A_OTHERS:
         case A_CONCAT:
            break;
         default:
            return false;
         }
         if (!check_expr(c, tree_value(a), is_target))
            return false;
      }
      return true;

   case T_ATTR_REF:
      {
         const attr_kind_t ak = tree_subkind(expr);
         switch (ak) {
         case ATTR_LENGTH:
         case ATTR_LEFT:
         case ATTR_RIGHT:
         case ATTR_LOW:
         case ATTR_HIGH:
         case ATTR_ASCENDING:
         case ATTR_POS:
         case ATTR_VAL:
            for (int i = 0; i < tree_params(expr); i++) {
               if (!check_expr(c, tree_value(tree_param(expr, i)), false))
                  return false;
            }
            return !is_sig_root_expr(tree_name(expr))
               || !has_ineligible_signal_ref(c->ctx, tree_name(expr));
         case ATTR_EVENT:
            return false;
         default:
            return false;
         }
      }

   case T_FCALL:
      {
         if (is_target)
            return false;
         tree_t decl = tree_ref(expr);
         const subprogram_kind_t sk = tree_subkind(decl);
         if (sk == S_RISING_EDGE || sk == S_FALLING_EDGE)
            return false;

         for (int i = 0; i < tree_params(expr); i++) {
            tree_t p = tree_param(expr, i);
            if (tree_subkind(p) != P_POS)
               return false;
            if (!check_expr(c, tree_value(p), false))
               return false;
         }

         if (sk != S_USER && sk != S_IEEE_MISC && sk != S_IEEE_LOGICAL) {
            if (sk == S_DIV || sk == S_MOD || sk == S_REM || sk == S_EXP) {
               type_t rt = tree_type(expr);
               if (!type_is_integer(rt))
                  return false;
            }
            return true;
         }

         const char *pkg = NULL, *fn = NULL;
         if (ident_has_std_pkg_fn(decl, &pkg, &fn)) {
            if (!is_supported_std_fn(c, pkg, fn))
               return false;
            if (std_fn_may_warn(c, pkg, fn)) {
               c->n_warns++;
               // The NUMERIC_STD warnings are all metavalue, null and
               // truncation warnings, which --ieee-warnings controls
               if (strncmp(pkg, "IEEE.NUMERIC_STD", 16) != 0)
                  c->n_xwarns++;
            }
            return true;
         }

         // Allow pure user VHDL functions (either in same arch or package body!)
         return check_pure_func_body(c, decl);
      }

   case T_PSL_FCALL:
      {
         if (c->psl_prevs == NULL || is_target || c->in_psl_prev)
            return false;

         psl_node_t call = tree_psl(expr);
         if (call == NULL || psl_kind(call) != P_BUILTIN_FCALL)
            return false;

         const psl_builtin_kind_t bk = psl_subkind(call);
         if (bk != PSL_BUILTIN_PREV && bk != PSL_BUILTIN_ROSE
             && bk != PSL_BUILTIN_FELL)
            return false;

         const int nops = psl_operands(call);
         if (nops < 1)
            return false;
         if (psl_kind(psl_operand(call, nops - 1)) == P_CLOCK_DECL)
            return false;   // Explicit clock on prev/rose/fell

         int64_t cycles = 1;
         if (bk == PSL_BUILTIN_PREV && nops > 1) {
            if (nops > 2 || psl_kind(psl_operand(call, 1)) != P_HDL_EXPR)
               return false;
            if (!vhdl_island_eval_const_int_ctx(
                   c->ctx, psl_tree(psl_operand(call, 1)), &cycles)
                || cycles < 1 || cycles > 512)
               return false;
         }
         else if (bk != PSL_BUILTIN_PREV && nops > 1)
            return false;

         psl_node_t op0 = psl_operand(call, 0);
         if (psl_kind(op0) != P_HDL_EXPR)
            return false;
         tree_t op0_expr = psl_tree(op0);
         type_t ot = tree_type(op0_expr);

         vhdl_ipsl_prev_t pv = {
            .call      = call,
            .expr      = op0_expr,
            .type      = ot,
            .byte_size = 1,
            .width     = 1,
            .cycles    = (uint32_t)cycles,
         };

         if (!type_is_array(ot)) {
            if (!classify_scalar_elem_ex(ot, &pv.elem_kind, &pv.byte_size,
                                         &pv.is_signed))
               return false;
            if ((bk == PSL_BUILTIN_ROSE || bk == PSL_BUILTIN_FELL)
                && pv.elem_kind != VISIG_STD_LOGIC
                && pv.elem_kind != VISIG_BIT)
               return false;
         }
         else {
            if (bk != PSL_BUILTIN_PREV || dimension_of(ot) != 1)
               return false;
            type_t et = type_elem(ot);
            if (type_is_array(et) || type_is_record(et))
               return false;
            if (!classify_vector_type_blocks(c->ctx->eval_block,
                                             c->ctx->eval_ancestors,
                                             c->ctx->n_eval_ancestors, ot,
                                             &pv.elem_kind, &pv.is_signed,
                                             &pv.dir, &pv.left, &pv.right,
                                             &pv.width))
               return false;
            if (pv.width == 0 || pv.width > VHDL_ISLAND_MAX_WIDTH)
               return false;
            pv.is_vector = true;
            pv.byte_size = 1;
         }

         c->in_psl_prev = true;
         const bool ok = check_expr(c, op0_expr, false);
         c->in_psl_prev = false;
         if (!ok)
            return false;

         bool dup = false;
         for (unsigned i = 0; i < c->psl_prevs->count; i++) {
            if (c->psl_prevs->items[i].call == call) {
               dup = true;
               break;
            }
         }
         if (!dup)
            APUSH(*c->psl_prevs, pv);
         return true;
      }

   default:
      return false;
   }
}

static void chk_generic(check_ctx_t *c, const char *what, tree_t t)
{
   if (c->reason != NULL || t == NULL)
      return;
   if (!opt_get_int(OPT_DUMP_ISLANDS))
      return;
   const tree_kind_t k = tree_kind(t);
   if (k == T_REF && c->two_state && tree_has_ref(t)
       && (tree_kind(tree_ref(t)) == T_SIGNAL_DECL
           || tree_kind(tree_ref(t)) == T_PORT_DECL)) {
      type_t ty = tree_type(tree_ref(t));
      if (type_is_array(ty) && type_is_array(type_elem(ty))) {
         c->reason = "A1 2D signal not collected in Mode A";
         return;
      }
   }
   if (k == T_FCALL || k == T_PCALL) {
      ident_t id = tree_has_ident(t) ? tree_ident(t)
         : (tree_has_ref(t) && tree_ref(t) != NULL
            && tree_has_ident(tree_ref(t)) ? tree_ident(tree_ref(t)) : NULL);
      if (id != NULL)
         c->reason = istr(ident_sprintf("%s %s %s", what, tree_kind_str(k),
                                        istr(id)));
      else
         c->reason = istr(ident_sprintf("%s %s", what, tree_kind_str(k)));
   }
   else if (k == T_REF && tree_has_ref(t) && tree_ref(t) != NULL
            && tree_has_ident(t))
      c->reason = istr(ident_sprintf("%s T_REF %s %s", what,
                                     tree_kind_str(tree_kind(tree_ref(t))),
                                     istr(tree_ident(t))));
   else
      c->reason = istr(ident_sprintf("%s %s", what, tree_kind_str(k)));
}

static bool check_expr(check_ctx_t *c, tree_t expr, bool is_target)
{
   const tree_kind_t k = tree_kind(expr);
   if (!is_target && !c->in_func
       && (k == T_RECORD_REF || k == T_ARRAY_REF || k == T_ARRAY_SLICE)) {
      // A read of part of a variable needs only those positions assigned
      tree_t base;
      int vi;
      uint32_t lo, n;
      bool exact;
      if (var_name_range(c, expr, &base, &vi, &lo, &n, &exact)
          && base != c->var_ok_ref && var_range_assigned(c, vi, lo, n)) {
         tree_t saved = c->var_ok_ref;
         c->var_ok_ref = base;
         const bool ok = check_expr_inner(c, expr, is_target);
         c->var_ok_ref = saved;
         if (!ok)
            chk_generic(c, "expr", expr);
         return ok;
      }
   }

   const bool ok = check_expr_inner(c, expr, is_target);
   if (!ok)
      chk_generic(c, "expr", expr);
   return ok;
}

static bool check_str_expr(check_ctx_t *c, tree_t expr, int depth)
{
   if (expr == NULL || depth > 32)
      return false;

   switch (tree_kind(expr)) {
   case T_STRING:
      return true;
   case T_AGGREGATE:
      {
         const int na = tree_assocs(expr);
         if (na < 1)
            return false;
         for (int i = 0; i < na; i++) {
            tree_t a = tree_assoc(expr, i);
            const assoc_kind_t ak = tree_subkind(a);
            if (ak == A_CONCAT) {
               if (!check_str_expr(c, tree_value(a), depth + 1))
                  return false;
            }
            else if (ak == A_POS) {
               tree_t v = tree_value(a);
               type_t vt = tree_type(v);
               if (vt != NULL && type_is_array(vt)) {
                  if (!check_str_expr(c, v, depth + 1))
                     return false;
               }
               else if (!check_expr(c, v, false))
                  return false;
            }
            else
               return false;
         }
         return true;
      }
   case T_QUALIFIED:
   case T_TYPE_CONV:
      return check_str_expr(c, tree_value(expr), depth + 1);
   case T_REF:
      {
         tree_t d = tree_ref(expr);
         if (d == NULL)
            return false;
         if (tree_kind(d) == T_CONST_DECL && tree_has_value(d))
            return check_str_expr(c, tree_value(d), depth + 1);
         if (tree_kind(d) == T_GENERIC_DECL && c->ctx != NULL) {
            tree_t eblk = c->ctx->eval_block != NULL
               ? c->ctx->eval_block : c->ctx->block;
            const tree_t *eancs = c->ctx->eval_block != NULL
               ? c->ctx->eval_ancestors : c->ctx->ancestors;
            const int n_eancs = c->ctx->eval_block != NULL
               ? c->ctx->n_eval_ancestors : c->ctx->n_ancestors;
            for (int ai = -1; ai < n_eancs; ai++) {
               tree_t gb = (ai < 0) ? eblk : eancs[ai];
               if (gb == NULL)
                  continue;
               const int ng = tree_generics(gb);
               for (int gi = 0; gi < ng; gi++) {
                  if (tree_generic(gb, gi) == d) {
                     tree_t v = vhdl_island_generic_value(gb, gi);
                     return v != NULL && check_str_expr(c, v, depth + 1);
                  }
               }
            }
         }
         return false;
      }
   case T_ATTR_REF:
      if (tree_subkind(expr) == ATTR_IMAGE && tree_params(expr) == 1) {
         tree_t val = tree_value(tree_param(expr, 0));
         type_t vt = tree_type(val);
         if (vt == NULL || type_is_array(vt) || type_is_record(vt))
            return false;
         if (!type_is_enum(vt) && !type_is_integer(vt))
            return false;
         return check_expr(c, val, false);
      }
      return false;
   case T_FCALL:
      {
         tree_t decl = tree_ref(expr);
         const subprogram_kind_t sk = tree_subkind(decl);
         if (sk == S_CONCAT && tree_params(expr) >= 1) {
            const int np = tree_params(expr);
            for (int i = 0; i < np; i++) {
               tree_t arg = tree_value(tree_param(expr, i));
               type_t at = tree_type(arg);
               if (at != NULL && type_is_array(at)) {
                  if (!check_str_expr(c, arg, depth + 1))
                     return false;
               }
               else if (!check_expr(c, arg, false))
                  return false;
            }
            return true;
         }
         if (sk == S_TO_STRING && tree_params(expr) == 1) {
            tree_t arg = tree_value(tree_param(expr, 0));
            type_t vt = tree_type(arg);
            if (vt != NULL && !type_is_array(vt) && !type_is_record(vt)
                && (type_is_enum(vt) || type_is_integer(vt)))
               return check_expr(c, arg, false);
         }
         const char *pkg = NULL, *fn = NULL;
         if (ident_has_std_pkg_fn(decl, &pkg, &fn)
             && tree_params(expr) == 1
             && (fn_name_is(fn, "TO_HSTRING") || fn_name_is(fn, "TO_STRING")
                 || fn_name_is(fn, "TO_OSTRING") || fn_name_is(fn, "TO_BSTRING"))) {
            return check_expr(c, tree_value(tree_param(expr, 0)), false);
         }
         return false;
      }
   default:
      return false;
   }
}

// Iterations of a loop with constant bounds whose body assigns parts of a
// variable, which only counts as a definite assignment when the indices of
// every pass are known (for i in 0 to 7 loop v(i) := ...)
#define VAR_MAX_UNROLL 64

static bool loop_needs_unroll(tree_t stmt, int depth)
{
   if (depth > 16)
      return false;
   bool partial = false;
   const int ns = tree_stmts(stmt);
   for (int i = 0; i < ns; i++) {
      tree_t s = tree_stmt(stmt, i);
      switch (tree_kind(s)) {
      case T_EXIT:
      case T_NEXT:
         return false;   // A pass may end early
      case T_VAR_ASSIGN:
         partial |= tree_kind(tree_target(s)) != T_REF;
         break;
      case T_IF:
         for (int j = 0; j < tree_conds(s); j++) {
            tree_t br = tree_cond(s, j);
            for (int k = 0; k < tree_stmts(br); k++) {
               if (tree_kind(tree_stmt(br, k)) == T_EXIT
                   || tree_kind(tree_stmt(br, k)) == T_NEXT)
                  return false;
            }
            partial |= loop_needs_unroll(br, depth + 1);
         }
         break;
      case T_CASE:
         for (int j = 0; j < tree_stmts(s); j++)
            partial |= loop_needs_unroll(tree_stmt(s, j), depth + 1);
         break;
      case T_FOR:
      case T_SEQUENCE:
         partial |= loop_needs_unroll(s, depth + 1);
         break;
      default:
         break;
      }
   }
   return partial;
}

static bool check_unrolled_loop(check_ctx_t *c, tree_t stmt, int64_t first,
                                int64_t step, int64_t niters)
{
   const unsigned slot = c->n_unrolled++;
   c->loop_param[slot] = tree_decl(stmt, 0);
   ident_t saved_label = c->cur_loop_label;
   c->cur_loop_label = tree_has_ident(stmt) ? tree_ident(stmt) : NULL;
   c->loop_depth++;
   bool ok = true;
   for (int64_t i = 0; i < niters && ok; i++) {
      c->loop_value[slot] = first + i * step;
      vhdl_island_var_defs_clear((vhdl_island_ctx_t *)c->ctx);
      ok = check_stmt_list(c, stmt, 0, tree_stmts(stmt), false);
   }
   vhdl_island_var_defs_clear((vhdl_island_ctx_t *)c->ctx);
   c->loop_depth--;
   c->cur_loop_label = saved_label;
   c->n_unrolled--;
   return ok;
}

static bool check_stmt_inner(check_ctx_t *c, tree_t stmt, bool is_func)
{
   if (stmt == NULL || c->rejected)
      return false;

   switch (tree_kind(stmt)) {
   case T_NULL:
   case T_DUMMY_DRIVER:
      return true;

   case T_RETURN:
      if (!is_func)
         return false;
      return !tree_has_value(stmt) || check_expr(c, tree_value(stmt), false);

   case T_SIGNAL_ASSIGN:
      {
         if (is_func || !c->allow_signals)
            return false;
         if (tree_waveforms(stmt) != 1)
            return false;
         tree_t wf = tree_waveform(stmt, 0);
         if (tree_has_delay(wf) || !tree_has_value(wf))
            return false;
         if (!check_expr(c, tree_value(wf), false))
            return false;
         tree_t target = tree_target(stmt);
         if (!check_expr(c, target, true))
            return false;

         // Track whole-array assignments to 2D arrays (cannot use sparse row writes)
         {
            tree_t wdecl = NULL;
            int wpath[VHDL_ISIG_MAX_DEPTH];
            uint8_t wplen = 0;
            if (vhdl_island_extract_path_ctx(c->ctx, target, &wdecl, wpath,
                                             &wplen)) {
               for (uint32_t k = 0; k < c->ctx->n_sigs; k++) {
                  vhdl_isig_t *ws = &(c->ctx->sigs[k]);
                  if (ws->is_array2d && ws->decl == wdecl
                      && vhdl_island_sig_in_eval_scope(c->ctx, ws)
                      && ws->path_len >= wplen
                      && (wplen == 0
                          || memcmp(ws->field_path, wpath,
                                    wplen * sizeof(int)) == 0))
                     ws->has_whole_write = true;
               }
            }
         }

         // Record exact constant bit/slice/element range for disjoint multi-driver support
         uint32_t wsid = 0, wlo = 0, whi = 0;
         if (vhdl_island_const_sig_range(c->ctx, target, &wsid, &wlo, &whi)) {
            APUSH(c->write_ranges, ((vhdl_write_range_t){
               .sig_id = wsid, .pos_lo = wlo, .pos_hi = whi,
            }));
         }
         else {
            uint32_t *ids = NULL;
            uint32_t n = 0;
            if (vhdl_island_collect_expr_leaves(c->ctx, target, &ids, &n)) {
               for (uint32_t k = 0; k < n; k++) {
                  const vhdl_isig_t *s = &(c->ctx->sigs[ids[k]]);
                  const uint32_t total = s->width * s->nelems;
                  APUSH(c->write_ranges, ((vhdl_write_range_t){
                     .sig_id = ids[k],
                     .pos_lo = 0,
                     .pos_hi = total > 0 ? total - 1 : 0,
                  }));
               }
            }
            free(ids);
         }
         return true;
      }

   case T_VAR_ASSIGN:
      {
         if (!check_expr(c, tree_value(stmt), false))
            return false;
         tree_t target = tree_target(stmt);
         tree_t base = target;
         while (tree_kind(base) == T_ARRAY_REF || tree_kind(base) == T_ARRAY_SLICE
                || tree_kind(base) == T_RECORD_REF)
            base = tree_value(base);
         if (tree_kind(base) != T_REF)
            return false;
         tree_t vdecl = tree_ref(base);
         if (tree_kind(vdecl) != T_VAR_DECL
             && !(is_func && tree_kind(vdecl) == T_PARAM_DECL))
            return false;
         if (!is_func) {
            int vi = find_var_idx(c, vdecl);
            if (vi < 0)
               return false;
            if (!check_expr(c, target, true)
                || !var_assign_target(c, vi, target, base))
               return false;
            if (target == base && type_is_integer(tree_type(vdecl)))
               vhdl_island_var_def_set((vhdl_island_ctx_t *)c->ctx, vdecl,
                                       tree_value(stmt));
            return true;
         }
         return check_expr(c, target, true);
      }

   case T_IF:
      {
         bool *saved = NULL;
         if (!is_func && c->var_assigned.count > 0) {
            saved = xmalloc_array(c->var_assigned.count, sizeof(bool));
            memcpy(saved, c->var_assigned.items,
                   c->var_assigned.count * sizeof(bool));
         }
         bool has_else = false;
         bool *all_assigned = NULL;
         if (saved != NULL) {
            all_assigned = xmalloc_array(c->var_assigned.count, sizeof(bool));
            memset(all_assigned, 1, c->var_assigned.count * sizeof(bool));
         }

         const int nconds = tree_conds(stmt);
         for (int i = 0; i < nconds; i++) {
            tree_t br = tree_cond(stmt, i);
            int64_t cval = 0;
            bool const_cond = false;
            if (tree_has_value(br)) {
               if (vhdl_island_eval_const_int_ctx(c->ctx, tree_value(br), &cval)) {
                  const_cond = true;
                  if (cval == 0)
                     continue;
               }
               else if (!check_expr(c, tree_value(br), false)) {
                  free(saved);
                  free(all_assigned);
                  return false;
               }
            }
            else
               has_else = true;

            if (saved != NULL)
               memcpy(c->var_assigned.items, saved,
                      c->var_assigned.count * sizeof(bool));

            if (!check_stmt_list(c, br, 0, tree_stmts(br), is_func)) {
               free(saved);
               free(all_assigned);
               return false;
            }

            if (all_assigned != NULL) {
               for (unsigned v = 0; v < c->var_assigned.count; v++)
                  all_assigned[v] = all_assigned[v] && c->var_assigned.items[v];
            }

            if (const_cond && cval != 0) {
               has_else = true;
               break;
            }
         }
         vhdl_island_var_defs_clear((vhdl_island_ctx_t *)c->ctx);

         if (saved != NULL) {
            for (unsigned v = 0; v < c->var_assigned.count; v++)
               c->var_assigned.items[v] = saved[v] || (has_else && all_assigned[v]);
            free(saved);
            free(all_assigned);
         }
         return true;
      }

   case T_CASE:
      {
         if (!check_expr(c, tree_value(stmt), false))
            return false;

         bool *saved = NULL;
         if (!is_func && c->var_assigned.count > 0) {
            saved = xmalloc_array(c->var_assigned.count, sizeof(bool));
            memcpy(saved, c->var_assigned.items,
                   c->var_assigned.count * sizeof(bool));
         }
         bool *all_assigned = NULL;
         if (saved != NULL) {
            all_assigned = xmalloc_array(c->var_assigned.count, sizeof(bool));
            memset(all_assigned, 1, c->var_assigned.count * sizeof(bool));
         }

         const int nalts = tree_stmts(stmt);
         for (int i = 0; i < nalts; i++) {
            tree_t alt = tree_stmt(stmt, i);
            const int nch = tree_choices(alt);
            for (int j = 0; j < nch; j++) {
               tree_t ch = tree_choice(alt, j);
               if (tree_ranges(ch) > 0) {
                  tree_t rg = tree_range(ch, 0);
                  const range_kind_t rk = tree_subkind(rg);
                  if (rk != RANGE_TO && rk != RANGE_DOWNTO)
                     return false;
                  int64_t l, r;
                  if (!vhdl_island_eval_const_int_ctx(c->ctx,
                                                 tree_left(rg), &l)
                      || !vhdl_island_eval_const_int_ctx(c->ctx,
                                                     tree_right(rg), &r)) {
                     free(saved);
                     free(all_assigned);
                     return false;
                  }
               }
               else if (tree_has_name(ch)) {
                  if (!check_expr(c, tree_name(ch), false)) {
                     free(saved);
                     free(all_assigned);
                     return false;
                  }
               }
            }

            if (saved != NULL)
               memcpy(c->var_assigned.items, saved,
                      c->var_assigned.count * sizeof(bool));

            if (!check_stmt_list(c, alt, 0, tree_stmts(alt), is_func)) {
               free(saved);
               free(all_assigned);
               return false;
            }

            if (all_assigned != NULL) {
               for (unsigned v = 0; v < c->var_assigned.count; v++)
                  all_assigned[v] = all_assigned[v] && c->var_assigned.items[v];
            }
         }

         if (saved != NULL) {
            // VHDL case statements are exhaustive
            for (unsigned v = 0; v < c->var_assigned.count; v++)
               c->var_assigned.items[v] = saved[v] || all_assigned[v];
            free(saved);
            free(all_assigned);
         }
         return true;
      }

   case T_SEQUENCE:
      return check_stmt_list(c, stmt, 0, tree_stmts(stmt), is_func);

   case T_ASSERT:
      if (!c->allow_report)
         return false;
      c->n_reports++;
      if (!tree_has_value(stmt) || !check_expr(c, tree_value(stmt), false))
         return false;
      if (tree_has_severity(stmt) && !check_expr(c, tree_severity(stmt), false))
         return false;
      if (tree_has_message(stmt) && !check_str_expr(c, tree_message(stmt), 0))
         return false;
      return true;

   case T_REPORT:
      if (!c->allow_report)
         return false;
      c->n_reports++;
      if (tree_has_severity(stmt) && !check_expr(c, tree_severity(stmt), false))
         return false;
      if (tree_has_message(stmt) && !check_str_expr(c, tree_message(stmt), 0))
         return false;
      return true;

   case T_EXIT:
   case T_NEXT:
      if (c->loop_depth <= 0)
         return false;
      if (tree_has_ident2(stmt) && tree_ident2(stmt) != c->cur_loop_label)
         return false;
      if (tree_has_value(stmt) && !check_expr(c, tree_value(stmt), false))
         return false;
      return true;

   case T_FOR:
      {
         tree_t rg = tree_range(stmt, 0);
         if (tree_kind(rg) != T_RANGE)
            return false;
         const range_kind_t rk = tree_subkind(rg);
         if (rk == RANGE_EXPR) {
            // Allow `for i in param'range` / `v'reverse_range` inside pure functions
            if (!is_func || !tree_has_value(rg))
               return false;
            tree_t re = tree_value(rg);
            if (tree_kind(re) != T_ATTR_REF)
               return false;
            const attr_kind_t ak = tree_subkind(re);
            if ((ak != ATTR_RANGE && ak != ATTR_REVERSE_RANGE) || tree_params(re) > 0)
               return false;
            tree_t nm = tree_name(re);
            if (tree_kind(nm) != T_REF)
               return false;
            tree_kind_t nk = tree_kind(tree_ref(nm));
            if (nk != T_PARAM_DECL && nk != T_VAR_DECL && nk != T_CONST_DECL)
               return false;
         }
         else if (rk == RANGE_TO || rk == RANGE_DOWNTO) {
            int64_t l, r;
            if (!vhdl_island_eval_const_int_ctx(c->ctx, tree_left(rg), &l)
                || !vhdl_island_eval_const_int_ctx(c->ctx, tree_right(rg), &r)) {
               if (!is_func
                   || !check_expr(c, tree_left(rg), false)
                   || !check_expr(c, tree_right(rg), false))
                  return false;
            }
            else {
               const int64_t niters = (rk == RANGE_TO) ? (r - l + 1) : (l - r + 1);
               if (niters < 0 || niters > VHDL_ISLAND_MAX_LOOP_ITERS)
                  return false;
            }
         }
         else
            return false;

         int64_t ul, ur;
         if (!is_func && c->n_unrolled < ARRAY_LEN(c->loop_param)
             && tree_decls(stmt) == 1 && (rk == RANGE_TO || rk == RANGE_DOWNTO)
             && var_eval_int(c, tree_left(rg), &ul, 0)
             && var_eval_int(c, tree_right(rg), &ur, 0)
             && loop_needs_unroll(stmt, 0)) {
            const int64_t step = rk == RANGE_TO ? 1 : -1;
            const int64_t niters = (ur - ul) * step + 1;
            if (niters >= 1 && niters <= VAR_MAX_UNROLL)
               return check_unrolled_loop(c, stmt, ul, step, niters);
         }

         bool *saved = NULL;
         if (!is_func && c->var_assigned.count > 0) {
            saved = xmalloc_array(c->var_assigned.count, sizeof(bool));
            memcpy(saved, c->var_assigned.items,
                   c->var_assigned.count * sizeof(bool));
         }
         ident_t saved_label = c->cur_loop_label;
         c->cur_loop_label = tree_has_ident(stmt) ? tree_ident(stmt) : NULL;
         c->loop_depth++;
         vhdl_island_var_defs_clear((vhdl_island_ctx_t *)c->ctx);
         const bool ok = check_stmt_list(c, stmt, 0, tree_stmts(stmt), is_func);
         vhdl_island_var_defs_clear((vhdl_island_ctx_t *)c->ctx);
         c->loop_depth--;
         c->cur_loop_label = saved_label;
         if (saved != NULL) {
            memcpy(c->var_assigned.items, saved,
                   c->var_assigned.count * sizeof(bool));
            free(saved);
         }
         return ok;
      }

   case T_PCALL:
      {
         if (!tree_has_ref(stmt))
            return false;
         tree_t pbody = vhdl_island_resolve_proc_body(tree_ref(stmt));
         if (pbody == NULL)
            return false;
         const int np = tree_params(stmt);
         if (np != tree_ports(pbody))
            return false;
         for (int i = 0; i < np; i++) {
            tree_t pm = tree_param(stmt, i);
            if (tree_subkind(pm) != P_POS)
               return false;
            tree_t fp = tree_port(pbody, i);
            const port_mode_t mode = tree_subkind(fp);
            tree_t actual = tree_value(pm);
            if (mode == PORT_IN) {
               if (!check_expr(c, actual, false))
                  return false;
            }
            else if (mode == PORT_OUT || mode == PORT_INOUT) {
               tree_t base = actual;
               while (tree_kind(base) == T_RECORD_REF)
                  base = tree_value(base);
               if (tree_kind(base) != T_REF)
                  return false;
               tree_t bdecl = tree_ref(base);
               if (tree_kind(bdecl) != T_VAR_DECL
                   && !(is_func && tree_kind(bdecl) == T_PARAM_DECL))
                  return false;
               if (!is_func && tree_kind(bdecl) == T_VAR_DECL) {
                  int vi = find_var_idx(c, bdecl);
                  if (vi < 0)
                     return false;
                  if (mode == PORT_OUT) {
                     if (!var_assign_target(c, vi, actual, base))
                        return false;
                  }
                  else if (!var_range_assigned(c, vi, 0,
                                               c->var_npos.items[vi]))
                     return false;
               }
               if (!check_expr(c, actual, true))
                  return false;
            }
            else
               return false;
         }
         return check_pure_proc_body(c, pbody);
      }

   default:
      return false;
   }
}

static bool check_stmt(check_ctx_t *c, tree_t stmt, bool is_func)
{
   const bool ok = check_stmt_inner(c, stmt, is_func);
   if (!ok)
      chk_generic(c, "stmt", stmt);
   return ok;
}

static bool check_stmt_list(check_ctx_t *c, tree_t owner, int start, int end,
                            bool is_func)
{
   for (int i = start; i < end; i++) {
      if (!check_stmt(c, tree_stmt(owner, i), is_func))
         return false;
   }
   return true;
}

static bool extract_clk_edge(const vhdl_island_ctx_t *ctx, tree_t cond,
                             uint32_t *clk_sig_out, bool *posedge_out,
                             uint8_t *edge_flags_out)
{
   if (cond == NULL)
      return false;

   if (tree_kind(cond) == T_FCALL) {
      tree_t decl = tree_ref(cond);
      const subprogram_kind_t sk = tree_subkind(decl);
      if ((sk == S_RISING_EDGE || sk == S_FALLING_EDGE
           || ident_pkg_match(tree_ident2(decl), "IEEE.STD_LOGIC_1164.", "RISING_EDGE")
           || ident_pkg_match(tree_ident2(decl), "IEEE.STD_LOGIC_1164.", "FALLING_EDGE"))
          && tree_params(cond) == 1) {
         tree_t arg = tree_value(tree_param(cond, 0));
         tree_t rdecl = NULL;
         int path[VHDL_ISIG_MAX_DEPTH];
         uint8_t len = 0;
         if (!vhdl_island_extract_path_ctx(ctx, arg, &rdecl, path, &len))
            return false;
         int id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
         if (id < 0 || ctx->sigs[id].is_vector || ctx->sigs[id].width != 1
             || (ctx->sigs[id].elem_kind != VISIG_STD_LOGIC
                 && ctx->sigs[id].elem_kind != VISIG_BIT
                 && ctx->sigs[id].elem_kind != VISIG_BOOL))
            return false;
         const bool pos = (sk == S_RISING_EDGE
                           || ident_pkg_match(tree_ident2(decl),
                                              "IEEE.STD_LOGIC_1164.", "RISING_EDGE"));
         *clk_sig_out = (uint32_t)id;
         *posedge_out = pos;
         *edge_flags_out = RT_IEDGE_VHDL | (pos ? RT_IEDGE_CLK_POSEDGE : 0u);
         return true;
      }

      // Recognize clk'event and clk = '1' (in either order)
      if (sk == S_SCALAR_AND && tree_params(cond) == 2) {
         tree_t p0 = tree_value(tree_param(cond, 0));
         tree_t p1 = tree_value(tree_param(cond, 1));
         tree_t ev_expr = NULL, val_expr = NULL;
         if (tree_kind(p0) == T_ATTR_REF && tree_subkind(p0) == ATTR_EVENT) {
            ev_expr = p0;
            val_expr = p1;
         }
         else if (tree_kind(p1) == T_ATTR_REF && tree_subkind(p1) == ATTR_EVENT) {
            ev_expr = p1;
            val_expr = p0;
         }
         if (ev_expr != NULL) {
            tree_t clk_e = tree_name(ev_expr);
            tree_t rdecl = NULL;
            int path[VHDL_ISIG_MAX_DEPTH];
            uint8_t len = 0;
            if (!vhdl_island_extract_path_ctx(ctx, clk_e, &rdecl, path, &len))
               return false;
            int id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
            if (id < 0 || ctx->sigs[id].is_vector || ctx->sigs[id].width != 1
                || (ctx->sigs[id].elem_kind != VISIG_STD_LOGIC
                    && ctx->sigs[id].elem_kind != VISIG_BIT
                    && ctx->sigs[id].elem_kind != VISIG_BOOL))
               return false;

            bool pos = false;
            bool matched_val = false;
            if (tree_kind(val_expr) == T_FCALL
                && tree_subkind(tree_ref(val_expr)) == S_SCALAR_EQ
                && tree_params(val_expr) == 2) {
               tree_t lhs = tree_value(tree_param(val_expr, 0));
               tree_t rhs = tree_value(tree_param(val_expr, 1));
               tree_t lit_e = NULL;
               tree_t sig_e = NULL;
               tree_t ld = NULL, rd = NULL;
               int lp[VHDL_ISIG_MAX_DEPTH], rp[VHDL_ISIG_MAX_DEPTH];
               uint8_t ll = 0, rl = 0;
               if (vhdl_island_extract_path_ctx(ctx, lhs, &ld, lp, &ll)
                   && vhdl_island_lookup_leaf(ctx, ld, lp, ll) == id) {
                  sig_e = lhs;
                  lit_e = rhs;
               }
               else if (vhdl_island_extract_path_ctx(ctx, rhs, &rd, rp, &rl)
                        && vhdl_island_lookup_leaf(ctx, rd, rp, rl) == id) {
                  sig_e = rhs;
                  lit_e = lhs;
               }
               if (sig_e != NULL && tree_kind(lit_e) == T_REF
                   && tree_kind(tree_ref(lit_e)) == T_ENUM_LIT) {
                  unsigned p = tree_pos(tree_ref(lit_e));
                  if (ctx->sigs[id].elem_kind == VISIG_STD_LOGIC) {
                     if (p == 3 || p == 2) { // '1' or '0'
                        pos = (p == 3);
                        matched_val = true;
                     }
                  }
                  else {
                     pos = (p == 1);
                     matched_val = true;
                  }
               }
            }
            if (matched_val) {
               *clk_sig_out = (uint32_t)id;
               *posedge_out = pos;
               *edge_flags_out = RT_IEDGE_VHDL_EVENT
                  | (pos ? RT_IEDGE_CLK_POSEDGE : 0u);
               return true;
            }
         }
      }
   }

   return false;
}

static bool extract_rst_cond(const vhdl_island_ctx_t *ctx, tree_t cond,
                             uint32_t *rst_sig_out, bool *posedge_out)
{
   if (cond == NULL)
      return false;

   // Boolean reset: rst or not(rst)
   if (tree_kind(cond) == T_REF || tree_kind(cond) == T_RECORD_REF) {
      tree_t rdecl = NULL;
      int path[VHDL_ISIG_MAX_DEPTH];
      uint8_t len = 0;
      if (vhdl_island_extract_path_ctx(ctx, cond, &rdecl, path, &len)) {
         int id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
         if (id >= 0 && !ctx->sigs[id].is_vector
             && ctx->sigs[id].elem_kind == VISIG_BOOL) {
            *rst_sig_out = (uint32_t)id;
            *posedge_out = true;
            return true;
         }
      }
   }

   if (tree_kind(cond) == T_FCALL && tree_subkind(tree_ref(cond)) == S_SCALAR_NOT
       && tree_params(cond) == 1) {
      tree_t arg = tree_value(tree_param(cond, 0));
      tree_t rdecl = NULL;
      int path[VHDL_ISIG_MAX_DEPTH];
      uint8_t len = 0;
      if (vhdl_island_extract_path_ctx(ctx, arg, &rdecl, path, &len)) {
         int id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
         if (id >= 0 && !ctx->sigs[id].is_vector
             && ctx->sigs[id].elem_kind == VISIG_BOOL) {
            *rst_sig_out = (uint32_t)id;
            *posedge_out = false;
            return true;
         }
      }
   }

   if (tree_kind(cond) == T_FCALL && tree_subkind(tree_ref(cond)) == S_SCALAR_EQ
       && tree_params(cond) == 2) {
      tree_t lhs = tree_value(tree_param(cond, 0));
      tree_t rhs = tree_value(tree_param(cond, 1));
      tree_t rdecl = NULL;
      int path[VHDL_ISIG_MAX_DEPTH];
      uint8_t len = 0;
      tree_t lit_e = NULL;
      int id = -1;
      if (vhdl_island_extract_path_ctx(ctx, lhs, &rdecl, path, &len)) {
         id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
         lit_e = rhs;
      }
      else if (vhdl_island_extract_path_ctx(ctx, rhs, &rdecl, path, &len)) {
         id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
         lit_e = lhs;
      }
      if (id >= 0 && !ctx->sigs[id].is_vector && ctx->sigs[id].width == 1
          && (ctx->sigs[id].elem_kind == VISIG_STD_LOGIC
              || ctx->sigs[id].elem_kind == VISIG_BIT
              || ctx->sigs[id].elem_kind == VISIG_BOOL)
          && tree_kind(lit_e) == T_REF
          && tree_kind(tree_ref(lit_e)) == T_ENUM_LIT) {
         unsigned p = tree_pos(tree_ref(lit_e));
         if (ctx->sigs[id].elem_kind == VISIG_STD_LOGIC) {
            if (p == 3 || p == 2) {
               *rst_sig_out = (uint32_t)id;
               *posedge_out = (p == 3);
               return true;
            }
         }
         else {
            *rst_sig_out = (uint32_t)id;
            *posedge_out = (p == 1);
            return true;
         }
      }
   }

   return false;
}

static bool wait_covers_sig(const vhdl_island_ctx_t *ctx, tree_t wait_stmt,
                            uint32_t sig_id)
{
   const vhdl_isig_t *target = &(ctx->sigs[sig_id]);
   const int ntrig = tree_triggers(wait_stmt);
   for (int i = 0; i < ntrig; i++) {
      tree_t t = tree_trigger(wait_stmt, i);
      tree_t decl = NULL;
      int path[VHDL_ISIG_MAX_DEPTH];
      uint8_t len = 0;
      if (!vhdl_island_extract_path_ctx(ctx, t, &decl, path, &len))
         continue;
      if (len == 0 && ctx->n_port_aliases > 0) {
         const vhdl_port_alias_t *pa = vhdl_island_find_port_alias(ctx, decl);
         if (pa != NULL) {
            if (pa->kind == VPORT_WHOLE && pa->parent_sig_id == sig_id)
               return true;
            continue;
         }
      }
      if (decl == target->decl && target->path_len >= len
          && (len == 0 || memcmp(target->field_path, path,
                                 len * sizeof(int)) == 0))
         return true;
   }
   return false;
}

static bool wait_covers_sig_reads(const vhdl_island_ctx_t *ctx, tree_t wait_stmt,
                                  uint32_t sig_id,
                                  const vhdl_write_range_t *read_ranges,
                                  unsigned n_read_ranges)
{
   if (wait_covers_sig(ctx, wait_stmt, sig_id))
      return true;

   const vhdl_isig_t *target = &(ctx->sigs[sig_id]);
   const uint32_t total = target->width * target->nelems;
   if (!target->is_vector || total == 0 || total > VHDL_ISLAND_MAX_TOTAL_BITS)
      return false;

   typedef struct { uint32_t lo, hi; } trig_rng_t;
   A(trig_rng_t) trigs = AINIT;
   const int ntrig = tree_triggers(wait_stmt);
   for (int i = 0; i < ntrig; i++) {
      uint32_t tsid = 0, tlo = 0, thi = 0;
      if (vhdl_island_const_sig_range(ctx, tree_trigger(wait_stmt, i),
                                      &tsid, &tlo, &thi)
          && tsid == sig_id) {
         APUSH(trigs, ((trig_rng_t){ .lo = tlo, .hi = thi }));
      }
   }

   if (trigs.count == 0) {
      ACLEAR(trigs);
      return false;
   }

   bool has_read = false;
   bool all_ok = true;
   for (unsigned i = 0; i < n_read_ranges && all_ok; i++) {
      if (read_ranges[i].sig_id != sig_id)
         continue;
      has_read = true;
      uint32_t lo = read_ranges[i].pos_lo;
      const uint32_t hi = read_ranges[i].pos_hi;
      if (hi >= total) {
         all_ok = false;
         break;
      }
      // Check [lo, hi] is fully covered by union of trigger ranges
      while (lo <= hi) {
         uint32_t best = 0;
         bool found = false;
         for (unsigned k = 0; k < trigs.count; k++) {
            if (trigs.items[k].lo <= lo && trigs.items[k].hi >= lo) {
               if (!found || trigs.items[k].hi > best) {
                  best = trigs.items[k].hi;
                  found = true;
               }
            }
         }
         if (!found) {
            all_ok = false;
            break;
         }
         if (best >= hi)
            break;
         lo = best + 1;
      }
   }
   ACLEAR(trigs);
   return has_read && all_ok;
}

// The island signals of the sensitivity list of a combinational process
// with report or assert statements: its run flag compares their values with
// the ones of its last run.  An element or slice with constant bounds is
// compared on its own, which needs one byte per element (Mode B).  Returns a
// reason when the process cannot be fused.
static const char *comb_report_events(vhdl_iproc_t *p,
                                      const vhdl_island_ctx_t *ctx,
                                      tree_t wait_stmt)
{
   u32_list_t ids = AINIT, part_off = AINIT, part_bytes = AINIT;
   const char *reason = NULL;
   const int ntrig = tree_triggers(wait_stmt);
   for (int i = 0; i < ntrig && reason == NULL; i++) {
      tree_t t = tree_trigger(wait_stmt, i);
      tree_t base = t;
      bool partial = false;
      for (;;) {
         const tree_kind_t k = tree_kind(base);
         if (k == T_ARRAY_REF || k == T_ARRAY_SLICE)
            partial = true;
         else if (k != T_RECORD_REF)
            break;
         base = tree_value(base);
      }
      if (tree_kind(base) != T_REF || !tree_has_ref(base)
          || (tree_kind(tree_ref(base)) != T_SIGNAL_DECL
              && tree_kind(tree_ref(base)) != T_PORT_DECL)) {
         reason = "comb: report process sensitivity list not supported";
         break;
      }

      if (partial) {
         uint32_t sid = 0, lo = 0, hi = 0;
         if (!vhdl_island_const_sig_range(ctx, t, &sid, &lo, &hi)) {
            reason = "comb: report process sensitive to a dynamic element";
            break;
         }
         const vhdl_isig_t *s = &(ctx->sigs[sid]);
         if (s->two_state) {
            reason = "comb: report process sensitive to a packed element";
            break;
         }
         APUSH(ids, sid);
         APUSH(part_off, lo * s->byte_size);
         APUSH(part_bytes, (hi - lo + 1) * s->byte_size);
         continue;
      }

      tree_t decl = NULL;
      int path[VHDL_ISIG_MAX_DEPTH];
      uint8_t len = 0;
      if (!vhdl_island_extract_path_ctx(ctx, t, &decl, path, &len)) {
         reason = "comb: report process sensitivity list not supported";
         break;
      }
      if (len == 0 && ctx->n_port_aliases > 0) {
         const vhdl_port_alias_t *pa = vhdl_island_find_port_alias(ctx, decl);
         if (pa != NULL) {
            const vhdl_isig_t *s = &(ctx->sigs[pa->parent_sig_id]);
            if (s->ineligible) {
               reason = "comb: report process sensitivity list not supported";
               break;
            }
            if (pa->kind == VPORT_WHOLE) {
               APUSH(ids, pa->parent_sig_id);
               APUSH(part_off, 0);
               APUSH(part_bytes, 0);
            }
            else {
               if (s->two_state) {
                  reason = "comb: report process sensitive to a packed element";
                  break;
               }
               uint32_t lo = (pa->kind == VPORT_ROW_2D)
                  ? (pa->elem_off * pa->width) : pa->elem_off;
               uint32_t cnt = (pa->kind == VPORT_ELEM_1D) ? 1u : pa->width;
               APUSH(ids, pa->parent_sig_id);
               APUSH(part_off, lo * s->byte_size);
               APUSH(part_bytes, cnt * s->byte_size);
            }
            continue;
         }
      }
      bool found = false;
      for (uint32_t k = 0; k < ctx->n_sigs; k++) {
         const vhdl_isig_t *s = &(ctx->sigs[k]);
         if (s->decl == decl && vhdl_island_sig_in_eval_scope(ctx, s)
             && s->path_len >= len
             && (len == 0
                 || memcmp(s->field_path, path, len * sizeof(int)) == 0)) {
            APUSH(ids, k);
            APUSH(part_off, 0);
            APUSH(part_bytes, 0);
            found = true;
         }
      }
      if (!found)
         reason = "comb: report process sensitivity list not supported";
   }

   if (reason != NULL) {
      ACLEAR(ids);
      ACLEAR(part_off);
      ACLEAR(part_bytes);
      return reason;
   }

   p->evt_sigs = ids.items;
   p->evt_part_off = part_off.items;
   p->evt_part_bytes = part_bytes.items;
   p->n_evt_sigs = ids.count;
   return NULL;
}

static bool check_process_decls(check_ctx_t *c, tree_t proc)
{
   const int nd = tree_decls(proc);
   for (int i = 0; i < nd; i++) {
      tree_t d = tree_decl(proc, i);
      switch (tree_kind(d)) {
      case T_VAR_DECL:
         if (tree_flags(d) & TREE_F_SHARED)
            return false;
         if (!type_ok_for_local(tree_type(d)))
            return false;
         APUSH(c->var_decls, d);
         {
            // In VHDL, process variables have static storage duration: their
            // initializer runs once at t=0, not on every process activation.
            // A variable is only safe as a stack-local island temporary if it
            // is definitely assigned before any read on every activation path.
            if (tree_has_value(d) && !check_expr(c, tree_value(d), false))
               return false;
            const uint32_t npos = var_type_npos(tree_type(d), 0);
            APUSH(c->var_base, c->var_assigned.count);
            APUSH(c->var_npos, npos);
            for (uint32_t k = 0; k < npos; k++)
               APUSH(c->var_assigned, false);
         }
         break;
      case T_CONST_DECL:
         if (!type_ok_for_local(tree_type(d)))
            return false;
         if (tree_has_value(d) && !check_expr(c, tree_value(d), false))
            return false;
         break;
      case T_TYPE_DECL:
      case T_SUBTYPE_DECL:
         break;
      default:
         return false;
      }
   }
   return true;
}

static void note_ejected(vhdl_island_ctx_t *ctx, ident_t key,
                         const char *reason)
{
   if (!opt_get_int(OPT_DUMP_ISLANDS))
      return;
   if (ctx->n_notes == ctx->cap_notes) {
      ctx->cap_notes = MAX(16u, ctx->cap_notes * 2);
      ctx->notes = xrealloc_array(ctx->notes, ctx->cap_notes,
                                  sizeof(vhdl_rej_note_t));
   }
   ctx->notes[ctx->n_notes++] = (vhdl_rej_note_t){
      .key = key, .reason = reason ? reason : "unknown",
   };
}

static int count_waits_in_tree(tree_t t, int depth)
{
   if (t == NULL || depth > 32)
      return 0;
   switch (tree_kind(t)) {
   case T_WAIT:
      return 1;
   case T_PROCESS:
   case T_LOOP:
   case T_FOR:
   case T_WHILE:
   case T_COND_STMT:
   case T_ALTERNATIVE:
   case T_CASE:
   case T_MATCH_CASE:
      {
         int n = 0;
         for (int i = 0; i < tree_stmts(t); i++)
            n += count_waits_in_tree(tree_stmt(t, i), depth + 1);
         return n;
      }
   case T_IF:
      {
         int n = 0;
         for (int i = 0; i < tree_conds(t); i++)
            n += count_waits_in_tree(tree_cond(t, i), depth + 1);
         return n;
      }
   default:
      return 0;
   }
}

static const char *classify_wait_shape(tree_t proc)
{
   const int nstmts = tree_stmts(proc);
   const int nwaits = count_waits_in_tree(proc, 0);
   if (nwaits == 0)
      return "shape: no wait";
   if (nwaits > 1)
      return "shape: multi-wait";

   tree_t last = nstmts > 0 ? tree_stmt(proc, nstmts - 1) : NULL;
   if (last != NULL && tree_kind(last) == T_WAIT) {
      if (tree_has_delay(last))
         return "shape: wait for";
      if (tree_has_value(last))
         return "shape: wait until";
      if (tree_triggers(last) == 0)
         return "shape: constant";
      return "shape: wait";
   }

   for (int i = 0; i < nstmts; i++) {
      tree_t st = tree_stmt(proc, i);
      if (tree_kind(st) == T_DUMMY_DRIVER)
         continue;
      if (tree_kind(st) == T_WAIT) {
         if (tree_has_delay(st))
            return "shape: wait for";
         if (tree_has_value(st))
            return "shape: wait until";
      }
      break;
   }

   return "shape: wait";
}

static void analyze_process(vhdl_island_ctx_t *ctx, tree_t proc, int stmt_idx,
                            tree_t owner_block, const tree_t *owner_ancs,
                            int n_owner_ancs, ident_t owner_prefix,
                            bool two_state, proc_list_t *procs,
                            u32_list_t *ext_reads)
{
   vhdl_island_var_defs_clear(ctx);
   const int nstmts = tree_stmts(proc);
   const char *reason = "shape: no wait";
   const char *ff_reason = NULL;
   ident_t key = NULL;
   if (opt_get_int(OPT_DUMP_ISLANDS))
      key = ident_prefix(owner_prefix, tree_ident(proc), '.');
   if (nstmts < 2) {
      reason = classify_wait_shape(proc);
      goto eject_scan_reads;
   }

   tree_t wait = tree_stmt(proc, nstmts - 1);
   if (tree_kind(wait) != T_WAIT || tree_has_delay(wait)
       || tree_has_value(wait) || tree_triggers(wait) == 0) {
      // B1: constant/init-only process (e.g. `s <= C; wait;`): unconditional
      // final `wait;` with no triggers, value, or delay.  Accepted as an
      // init-only VIPROC_COMB process that runs only on the first island
      // evaluation (time 0, delta 0), taking effect at delta 1 and freeing
      // its target signals from `has_ext_driver`.
      if (tree_kind(wait) == T_WAIT && !tree_has_delay(wait)
          && !tree_has_value(wait) && tree_triggers(wait) == 0) {
         check_ctx_t c = {
            .ctx           = ctx,
            .two_state     = two_state,
            .allow_signals = true,
            .allow_report  = false,
            .in_func       = false,
         };
         bool ok = check_process_decls(&c, proc)
            && check_stmt_list(&c, proc, 0, nstmts - 1, false);
         if (ok && c.writes.count > 0 && c.n_reports == 0 && c.n_warns == 0) {
            vhdl_iproc_t p = {
               .stmt              = proc,
               .block_stmt_idx    = stmt_idx,
               .owner_block       = owner_block,
               .n_owner_ancestors = n_owner_ancs,
               .fused_key         = ident_prefix(owner_prefix, tree_ident(proc), '.'),
               .kind              = VIPROC_COMB,
               .is_init_only      = true,
               .rst_sig           = -1,
               .reads             = c.reads.items,
               .n_reads           = c.reads.count,
               .writes            = c.writes.items,
               .n_writes          = c.writes.count,
               .read_ranges       = c.read_ranges.items,
               .n_read_ranges     = c.read_ranges.count,
               .write_ranges      = c.write_ranges.items,
               .n_write_ranges    = c.write_ranges.count,
               .island_idx        = -1,
               .dom_idx           = -1,
            };
            if (n_owner_ancs > 0)
               memcpy(p.owner_ancestors, owner_ancs,
                      n_owner_ancs * sizeof(tree_t));
            ACLEAR(c.var_decls);
            ACLEAR(c.var_assigned);
            ACLEAR(c.var_base);
            ACLEAR(c.var_npos);
            ACLEAR(c.loop_vars);
            ACLEAR(c.active_funcs);
            APUSH(*procs, p);
            return;
         }
         ACLEAR(c.reads);
         ACLEAR(c.writes);
         ACLEAR(c.read_ranges);
         ACLEAR(c.write_ranges);
         ACLEAR(c.var_decls);
         ACLEAR(c.var_assigned);
         ACLEAR(c.var_base);
         ACLEAR(c.var_npos);
         ACLEAR(c.loop_vars);
         ACLEAR(c.active_funcs);
      }
      // B2: `wait until <edge>; <stmts>` as the first non-dummy statement of
      // an endless process is semantically identical to a clock-only FF
      // process (`if <edge> then <stmts> end if; wait on clk;`): at time 0
      // both execute nothing and suspend until the first clock edge.
      int first_idx = -1;
      for (int i = 0; i < nstmts; i++) {
         if (tree_kind(tree_stmt(proc, i)) != T_DUMMY_DRIVER) {
            first_idx = i;
            break;
         }
      }
      if (first_idx >= 0 && first_idx + 1 < nstmts) {
         tree_t w0 = tree_stmt(proc, first_idx);
         uint32_t clk_sig = 0;
         bool clk_pos = false;
         uint8_t edge_flags = 0;
         if (tree_kind(w0) == T_WAIT && !tree_has_delay(w0)
             && tree_has_value(w0)
             && extract_clk_edge(ctx, tree_value(w0), &clk_sig, &clk_pos,
                                 &edge_flags)
             && wait_covers_sig(ctx, w0, clk_sig)) {
            check_ctx_t c = {
               .ctx           = ctx,
               .two_state     = two_state,
               .allow_signals = true,
               .allow_report  = true,
               .in_func       = false,
            };
            bool ok = check_process_decls(&c, proc)
               && check_stmt_list(&c, proc, first_idx + 1, nstmts, false);
            if (ok) {
               for (unsigned i = 0; i < c.writes.count; i++) {
                  if (c.writes.items[i] == clk_sig)
                     ok = false;
               }
            }
            if (ok && c.writes.count > 0) {
               const uint32_t n_body_reads = c.reads.count;
               push_unique_u32(&c.reads, clk_sig);

               vhdl_iproc_t p = {
                  .stmt              = proc,
                  .block_stmt_idx    = stmt_idx,
                  .owner_block       = owner_block,
                  .n_owner_ancestors = n_owner_ancs,
                  .fused_key         = ident_prefix(owner_prefix,
                                                    tree_ident(proc), '.'),
                  .kind              = VIPROC_FF,
                  .clk_sig           = clk_sig,
                  .rst_sig           = -1,
                  .clk_posedge       = clk_pos,
                  .rst_posedge       = false,
                  .edge_flags        = edge_flags,
                  .clk_branch        = proc,
                  .clk_stmt_start    = first_idx + 1,
                  .reads             = c.reads.items,
                  .n_reads           = c.reads.count,
                  .n_body_reads      = n_body_reads,
                  .writes            = c.writes.items,
                  .n_writes          = c.writes.count,
                  .read_ranges       = c.read_ranges.items,
                  .n_read_ranges     = c.read_ranges.count,
                  .write_ranges      = c.write_ranges.items,
                  .n_write_ranges    = c.write_ranges.count,
                  .island_idx        = -1,
                  .dom_idx           = -1,
               };
               if (n_owner_ancs > 0)
                  memcpy(p.owner_ancestors, owner_ancs,
                         n_owner_ancs * sizeof(tree_t));
               ACLEAR(c.var_decls);
               ACLEAR(c.var_assigned);
               ACLEAR(c.var_base);
               ACLEAR(c.var_npos);
               ACLEAR(c.loop_vars);
               ACLEAR(c.active_funcs);
               APUSH(*procs, p);
               return;
            }
            ACLEAR(c.reads);
            ACLEAR(c.writes);
            ACLEAR(c.read_ranges);
            ACLEAR(c.write_ranges);
            ACLEAR(c.var_decls);
            ACLEAR(c.var_assigned);
            ACLEAR(c.var_base);
            ACLEAR(c.var_npos);
            ACLEAR(c.loop_vars);
            ACLEAR(c.active_funcs);
         }
      }
      reason = classify_wait_shape(proc);
      goto eject_scan_reads;
   }

   // Try FF classification first: single T_IF statement (ignoring T_DUMMY_DRIVER) + final T_WAIT
   tree_t ff_if = NULL;
   int non_dummy = 0;
   for (int i = 0; i < nstmts - 1; i++) {
      tree_t st = tree_stmt(proc, i);
      if (tree_kind(st) == T_DUMMY_DRIVER)
         continue;
      non_dummy++;
      if (non_dummy == 1 && tree_kind(st) == T_IF)
         ff_if = st;
      else
         ff_if = NULL;
   }
   if (non_dummy == 1 && ff_if != NULL) {
      tree_t if_stmt = ff_if;
      const int nconds = tree_conds(if_stmt);
      uint32_t clk_sig = 0;
      int32_t rst_sig = -1;
      bool clk_pos = false, rst_pos = false;
      uint8_t edge_flags = 0;
      tree_t clk_br = NULL, rst_br = NULL;

      if (nconds == 1) {
         tree_t b0 = tree_cond(if_stmt, 0);
         if (tree_has_value(b0)
             && extract_clk_edge(ctx, tree_value(b0), &clk_sig, &clk_pos,
                                 &edge_flags))
            clk_br = b0;
      }
      else if (nconds == 2) {
         tree_t b0 = tree_cond(if_stmt, 0);
         tree_t b1 = tree_cond(if_stmt, 1);
         uint32_t rsig = 0;
         bool rpos = false;
         if (tree_has_value(b0) && tree_has_value(b1)
             && extract_rst_cond(ctx, tree_value(b0), &rsig, &rpos)
             && extract_clk_edge(ctx, tree_value(b1), &clk_sig, &clk_pos,
                                 &edge_flags)
             && rsig != clk_sig) {
            rst_sig = (int32_t)rsig;
            rst_pos = rpos;
            rst_br = b0;
            clk_br = b1;
            edge_flags |= RT_IEDGE_RST_LEVEL
               | (rst_pos ? RT_IEDGE_RST_POSEDGE : 0u);
         }
      }

      if (clk_br != NULL
          && wait_covers_sig(ctx, wait, clk_sig)
          && (rst_sig < 0 || wait_covers_sig(ctx, wait, (uint32_t)rst_sig))) {
         check_ctx_t c = {
            .ctx           = ctx,
            .two_state     = two_state,
            .allow_signals = true,
            .allow_report  = true,
            .in_func       = false,
         };
         bool ok = check_process_decls(&c, proc);
         if (ok && rst_br != NULL)
            ok = check_stmt_list(&c, rst_br, 0, tree_stmts(rst_br), false);
         if (ok) {
            // Reset per-branch var assignment before checking clk_br
            for (unsigned i = 0; i < c.var_assigned.count; i++)
               c.var_assigned.items[i] = false;
            ok = check_stmt_list(&c, clk_br, 0, tree_stmts(clk_br), false);
         }
         // FF must not write its own clk or rst signal
         if (ok) {
            for (unsigned i = 0; i < c.writes.count; i++) {
               if (c.writes.items[i] == clk_sig
                   || (rst_sig >= 0 && c.writes.items[i] == (uint32_t)rst_sig))
                  ok = false;
            }
         }
         if (ok && c.writes.count > 0) {
            const uint32_t n_body_reads = c.reads.count;
            push_unique_u32(&c.reads, clk_sig);
            if (rst_sig >= 0)
               push_unique_u32(&c.reads, (uint32_t)rst_sig);

            vhdl_iproc_t p = {
               .stmt              = proc,
               .block_stmt_idx    = stmt_idx,
               .owner_block       = owner_block,
               .n_owner_ancestors = n_owner_ancs,
               .fused_key         = ident_prefix(owner_prefix, tree_ident(proc), '.'),
               .kind              = VIPROC_FF,
               .clk_sig        = clk_sig,
               .rst_sig        = rst_sig,
               .clk_posedge    = clk_pos,
               .rst_posedge    = rst_pos,
               .edge_flags     = edge_flags,
               .if_stmt        = if_stmt,
               .clk_branch     = clk_br,
               .rst_branch     = rst_br,
               .reads          = c.reads.items,
               .n_reads        = c.reads.count,
               .n_body_reads   = n_body_reads,
               .writes         = c.writes.items,
               .n_writes       = c.writes.count,
               .read_ranges    = c.read_ranges.items,
               .n_read_ranges  = c.read_ranges.count,
               .write_ranges   = c.write_ranges.items,
               .n_write_ranges = c.write_ranges.count,
               .island_idx     = -1,
               .dom_idx        = -1,
            };
            if (n_owner_ancs > 0)
               memcpy(p.owner_ancestors, owner_ancs,
                      n_owner_ancs * sizeof(tree_t));
            ACLEAR(c.var_decls);
            ACLEAR(c.var_assigned);
            ACLEAR(c.var_base);
            ACLEAR(c.var_npos);
            ACLEAR(c.loop_vars);
            ACLEAR(c.active_funcs);
            APUSH(*procs, p);
            return;
         }
         if (c.reason != NULL)
            ff_reason = c.reason;
         else if (!ok)
            ff_reason = "ff: clock/reset branch writes its own clock or reset";
         else
            ff_reason = "ff: no signal writes";
         ACLEAR(c.reads);
         ACLEAR(c.writes);
         ACLEAR(c.read_ranges);
         ACLEAR(c.write_ranges);
         ACLEAR(c.var_decls);
         ACLEAR(c.var_assigned);
         ACLEAR(c.var_base);
         ACLEAR(c.var_npos);
         ACLEAR(c.loop_vars);
         ACLEAR(c.active_funcs);
      }
   }

   // Try COMB classification.  Report and assert statements are allowed in
   // the process body (an inlined subprogram would lose its frame in the
   // message): such a process runs only when a signal of its sensitivity
   // list changed since its last run (see comb_report_events), so the
   // statements fire in the same delta cycles as with the process unfused.
   {
      check_ctx_t c = {
         .ctx            = ctx,
         .two_state      = two_state,
         .allow_signals  = true,
         .allow_report   = true,
         .report_in_body = true,
         .in_func        = false,
      };
      bool ok = check_process_decls(&c, proc)
         && check_stmt_list(&c, proc, 0, nstmts - 1, false);
      if (!ok)
         reason = c.reason ? c.reason : "comb: unsupported declaration";
      else if (c.writes.count == 0)
         reason = "comb: no signal writes";
      if (ok && c.writes.count > 0) {
         // Verify all read signals covered by sensitivity list
         for (unsigned i = 0; i < c.reads.count && ok; i++) {
            if (!wait_covers_sig_reads(ctx, wait, c.reads.items[i],
                                       c.read_ranges.items, c.read_ranges.count))
               ok = false;
         }
         if (!ok)
            reason = "comb: sensitivity list does not cover reads";
         // A process that reads a signal it also writes sees the value of
         // the current delta cycle: the lowering reads such signals from a
         // copy taken when the process starts (see vi_build_comb_unit) and
         // the island runs again in the next delta when they changed.
         vhdl_iproc_t evt = { .n_evt_sigs = 0 };
         if (ok && (c.n_reports > 0 || c.n_warns > 0)) {
            const char *er = comb_report_events(&evt, ctx, wait);
            if (er != NULL) {
               ok = false;
               reason = er;
            }
            // A signal of the sensitivity list of a process that only
            // calls functions that may warn, read only by a branch that is
            // never taken, does not count as read: the island takes it in
            // only if another process reads it (see vi_emit_report_guard)
            for (uint32_t i = 0; ok && c.n_reports > 0
                    && i < evt.n_evt_sigs; i++) {
               const unsigned before = c.reads.count;
               push_unique_u32(&c.reads, evt.evt_sigs[i]);
               if (c.reads.count > before)
                  record_full_read_range(&c, evt.evt_sigs[i]);
            }
         }
         if (ok) {
            vhdl_iproc_t p = {
               .stmt              = proc,
               .block_stmt_idx    = stmt_idx,
               .owner_block       = owner_block,
               .n_owner_ancestors = n_owner_ancs,
               .fused_key         = ident_prefix(owner_prefix, tree_ident(proc), '.'),
               .kind              = VIPROC_COMB,
               .rst_sig        = -1,
               .has_report     = c.n_reports > 0,
               .has_warn       = c.n_warns > 0,
               .warn_ieee_only = c.n_warns > 0 && c.n_xwarns == 0,
               .evt_sigs       = evt.evt_sigs,
               .evt_part_off   = evt.evt_part_off,
               .evt_part_bytes = evt.evt_part_bytes,
               .n_evt_sigs     = evt.n_evt_sigs,
               .reads          = c.reads.items,
               .n_reads        = c.reads.count,
               .writes         = c.writes.items,
               .n_writes       = c.writes.count,
               .read_ranges    = c.read_ranges.items,
               .n_read_ranges  = c.read_ranges.count,
               .write_ranges   = c.write_ranges.items,
               .n_write_ranges = c.write_ranges.count,
               .island_idx     = -1,
               .dom_idx        = -1,
            };
            if (n_owner_ancs > 0)
               memcpy(p.owner_ancestors, owner_ancs,
                      n_owner_ancs * sizeof(tree_t));
            ACLEAR(c.var_decls);
            ACLEAR(c.var_assigned);
            ACLEAR(c.var_base);
            ACLEAR(c.var_npos);
            ACLEAR(c.loop_vars);
            ACLEAR(c.active_funcs);
            APUSH(*procs, p);
            return;
         }
      }
      ACLEAR(c.reads);
      ACLEAR(c.writes);
      ACLEAR(c.read_ranges);
      ACLEAR(c.write_ranges);
      ACLEAR(c.var_decls);
      ACLEAR(c.var_assigned);
      ACLEAR(c.var_base);
      ACLEAR(c.var_npos);
      ACLEAR(c.loop_vars);
      ACLEAR(c.active_funcs);
   }

   if (ff_reason != NULL)
      reason = ff_reason;

eject_scan_reads:
   note_ejected(ctx, key, reason);
   // Walk conservatively to collect any signal references by unfused process
   // Note: below walk is done cleanly by scan_unfused_tree
   (void)ext_reads;
}

static void scan_unfused_refs(const vhdl_island_ctx_t *ctx, tree_t t,
                              bool is_target, u32_list_t *ext_reads,
                              bool mark_ext_drivers, sig_list_t *sigs_mut,
                              int depth);

static void scan_psl_refs(const vhdl_island_ctx_t *ctx, psl_node_t p,
                          u32_list_t *ext_reads, sig_list_t *sigs_mut,
                          int depth)
{
   if (p == NULL || depth > 64)
      return;

   switch (psl_kind(p)) {
   case P_HDL_EXPR:
   case P_CLOCK_DECL:
      if (psl_has_tree(p))
         scan_unfused_refs(ctx, psl_tree(p), false, ext_reads, false,
                           sigs_mut, 0);
      return;

   case P_PARAM_DECL:
      if (psl_has_tree(p))
         scan_unfused_refs(ctx, psl_tree(p), false, ext_reads, false,
                           sigs_mut, 0);
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      return;

   case P_PROC_BLOCK:
      if (psl_has_tree(p))
         scan_unfused_refs(ctx, psl_tree(p), false, ext_reads, true,
                           sigs_mut, 0);
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      return;

   case P_CLOCKED:
      if (psl_has_tree(p))
         scan_unfused_refs(ctx, psl_tree(p), false, ext_reads, false,
                           sigs_mut, 0);
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      if (psl_has_ref(p))
         scan_psl_refs(ctx, psl_ref(p), ext_reads, sigs_mut, depth + 1);
      return;

   case P_ASSERT:
   case P_ASSUME:
   case P_RESTRICT:
   case P_COVER:
      if (psl_has_message(p))
         scan_unfused_refs(ctx, psl_message(p), false, ext_reads, false,
                           sigs_mut, 0);
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      return;

   case P_FAIRNESS:
      if (psl_has_message(p))
         scan_unfused_refs(ctx, psl_message(p), false, ext_reads, false,
                           sigs_mut, 0);
      for (unsigned i = 0; i < psl_operands(p); i++)
         scan_psl_refs(ctx, psl_operand(p, i), ext_reads, sigs_mut, depth + 1);
      return;

   case P_ALWAYS:
   case P_NEVER:
   case P_EVENTUALLY:
   case P_PROPERTY_DECL:
   case P_SEQUENCE_DECL:
   case P_ENDPOINT_DECL:
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      return;

   case P_NEXT:
   case P_NEXT_A:
   case P_NEXT_E:
   case P_REPEAT:
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      if (psl_has_delay(p))
         scan_psl_refs(ctx, psl_delay(p), ext_reads, sigs_mut, depth + 1);
      return;

   case P_NEXT_EVENT:
   case P_NEXT_EVENT_A:
   case P_NEXT_EVENT_E:
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      if (psl_has_delay(p))
         scan_psl_refs(ctx, psl_delay(p), ext_reads, sigs_mut, depth + 1);
      for (unsigned i = 0; i < psl_operands(p); i++)
         scan_psl_refs(ctx, psl_operand(p, i), ext_reads, sigs_mut, depth + 1);
      return;

   case P_PROPERTY_INST:
   case P_SEQUENCE_INST:
      if (psl_has_ref(p))
         scan_psl_refs(ctx, psl_ref(p), ext_reads, sigs_mut, depth + 1);
      for (unsigned i = 0; i < psl_operands(p); i++)
         scan_psl_refs(ctx, psl_operand(p, i), ext_reads, sigs_mut, depth + 1);
      return;

   case P_PARAM_SERE:
   case P_PARAM_PROP:
      if (psl_has_value(p))
         scan_psl_refs(ctx, psl_value(p), ext_reads, sigs_mut, depth + 1);
      for (unsigned i = 0; i < psl_operands(p); i++)
         scan_psl_refs(ctx, psl_operand(p, i), ext_reads, sigs_mut, depth + 1);
      return;

   case P_SERE:
   case P_UNION:
   case P_BUILTIN_FCALL:
   case P_VALUE_SET:
   case P_UNTIL:
   case P_ABORT:
   case P_BEFORE:
   case P_SUFFIX_IMPL:
   case P_LOGICAL:
      for (unsigned i = 0; i < psl_operands(p); i++)
         scan_psl_refs(ctx, psl_operand(p, i), ext_reads, sigs_mut, depth + 1);
      return;

   case P_RANGE:
      scan_psl_refs(ctx, psl_left(p), ext_reads, sigs_mut, depth + 1);
      scan_psl_refs(ctx, psl_right(p), ext_reads, sigs_mut, depth + 1);
      return;

   default:
      return;
   }
}

static void scan_unfused_refs(const vhdl_island_ctx_t *ctx, tree_t t,
                              bool is_target, u32_list_t *ext_reads,
                              bool mark_ext_drivers, sig_list_t *sigs_mut,
                              int depth)
{
   if (t == NULL || depth > 64)
      return;

   switch (tree_kind(t)) {
   case T_REF:
   case T_RECORD_REF:
      {
         tree_t base = t;
         while (tree_kind(base) == T_RECORD_REF)
            base = tree_value(base);
         if (tree_kind(base) == T_REF) {
            tree_t d = tree_ref(base);
            if (d != NULL && (tree_kind(d) == T_PORT_DECL
                              || tree_kind(d) == T_SIGNAL_DECL)) {
               uint32_t *ids = NULL;
               uint32_t n = 0, cap = 0;
               tree_t decl = NULL;
               int path[VHDL_ISIG_MAX_DEPTH];
               uint8_t plen = 0;
               if (vhdl_island_extract_path_ctx(ctx, t, &decl, path, &plen)) {
                  if (plen == 0 && ctx->n_port_aliases > 0) {
                     const vhdl_port_alias_t *pa =
                        vhdl_island_find_port_alias(ctx, decl);
                     if (pa != NULL) {
                        uint32_t i = pa->parent_sig_id;
                        if (is_target && mark_ext_drivers && sigs_mut != NULL)
                           sigs_mut->items[i].has_ext_driver = true;
                        else {
                           push_unique_u32(ext_reads, i);
                           if (sigs_mut != NULL)
                              sigs_mut->items[i].ext_read = true;
                        }
                        free(ids);
                        return;
                     }
                  }
                  for (uint32_t i = 0; i < ctx->n_sigs; i++) {
                     const vhdl_isig_t *s = &(ctx->sigs[i]);
                     if (s->decl == decl && vhdl_island_sig_in_eval_scope(ctx, s)
                         && s->path_len >= plen
                         && (plen == 0
                             || memcmp(s->field_path, path,
                                       plen * sizeof(int)) == 0)) {
                        if (is_target && mark_ext_drivers && sigs_mut != NULL)
                           sigs_mut->items[i].has_ext_driver = true;
                        else {
                           push_unique_u32(ext_reads, i);
                           if (sigs_mut != NULL)
                              sigs_mut->items[i].ext_read = true;
                        }
                     }
                  }
               }
               free(ids);
               (void)n;
               (void)cap;
               return;
            }
         }
         if (tree_kind(t) == T_RECORD_REF)
            scan_unfused_refs(ctx, tree_value(t), is_target, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_SIGNAL_ASSIGN:
      scan_unfused_refs(ctx, tree_target(t), true, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      if (tree_has_reject(t))
         scan_unfused_refs(ctx, tree_reject(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_waveforms(t); i++) {
         tree_t w = tree_waveform(t, i);
         if (tree_has_value(w))
            scan_unfused_refs(ctx, tree_value(w), false, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
         if (tree_has_delay(w))
            scan_unfused_refs(ctx, tree_delay(w), false, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_VAR_ASSIGN:
      scan_unfused_refs(ctx, tree_target(t), false, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_ARRAY_REF:
      scan_unfused_refs(ctx, tree_value(t), is_target, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_params(t); i++)
         scan_unfused_refs(ctx, tree_value(tree_param(t, i)), false,
                           ext_reads, mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_ARRAY_SLICE:
      scan_unfused_refs(ctx, tree_value(t), is_target, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      if (tree_ranges(t) > 0)
         scan_unfused_refs(ctx, tree_range(t, 0), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_RANGE:
      if (tree_subkind(t) == RANGE_TO || tree_subkind(t) == RANGE_DOWNTO) {
         scan_unfused_refs(ctx, tree_left(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
         scan_unfused_refs(ctx, tree_right(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      }
      else if (tree_has_value(t)) {
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_QUALIFIED:
   case T_TYPE_CONV:
   case T_CONV_FUNC:
      scan_unfused_refs(ctx, tree_value(t), is_target, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_ATTR_REF:
      scan_unfused_refs(ctx, tree_name(t), false, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_params(t); i++)
         scan_unfused_refs(ctx, tree_value(tree_param(t, i)), false,
                           ext_reads, mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_AGGREGATE:
      for (int i = 0; i < tree_assocs(t); i++) {
         tree_t a = tree_assoc(t, i);
         if (tree_subkind(a) == A_NAMED)
            scan_unfused_refs(ctx, tree_name(a), false, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
         scan_unfused_refs(ctx, tree_value(a), is_target, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_FCALL:
      for (int i = 0; i < tree_params(t); i++)
         scan_unfused_refs(ctx, tree_value(tree_param(t, i)), false,
                           ext_reads, mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_IF:
   case T_COND_EXPR:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t c = tree_cond(t, i);
         if (tree_has_value(c))
            scan_unfused_refs(ctx, tree_value(c), false, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
         for (int j = 0; j < tree_stmts(c); j++)
            scan_unfused_refs(ctx, tree_stmt(c, j), false, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_CASE:
   case T_MATCH_CASE:
      scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_stmts(t); i++) {
         tree_t alt = tree_stmt(t, i);
         for (int j = 0; j < tree_stmts(alt); j++)
            scan_unfused_refs(ctx, tree_stmt(alt, j), false, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_PROCESS:
   case T_PROC_BODY:
   case T_FUNC_BODY:
      for (int i = 0; i < tree_decls(t); i++)
         scan_unfused_refs(ctx, tree_decl(t, i), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_stmts(t); i++)
         scan_unfused_refs(ctx, tree_stmt(t, i), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_VAR_DECL:
   case T_CONST_DECL:
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_ALIAS:
      if (tree_has_value(t)) {
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
         if (mark_ext_drivers)
            scan_unfused_refs(ctx, tree_value(t), true, ext_reads,
                              mark_ext_drivers, sigs_mut, depth + 1);
      }
      return;

   case T_FOR:
      if (tree_ranges(t) > 0)
         scan_unfused_refs(ctx, tree_range(t, 0), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_stmts(t); i++)
         scan_unfused_refs(ctx, tree_stmt(t, i), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_WHILE:
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_stmts(t); i++)
         scan_unfused_refs(ctx, tree_stmt(t, i), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_LOOP:
   case T_SEQUENCE:
      for (int i = 0; i < tree_stmts(t); i++)
         scan_unfused_refs(ctx, tree_stmt(t, i), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_EXIT:
   case T_NEXT:
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_WAIT:
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      if (tree_has_delay(t))
         scan_unfused_refs(ctx, tree_delay(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      for (int i = 0; i < tree_triggers(t); i++)
         scan_unfused_refs(ctx, tree_trigger(t, i), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_ASSERT:
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      // Fallthrough
   case T_REPORT:
      if (tree_has_message(t))
         scan_unfused_refs(ctx, tree_message(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      if (tree_has_severity(t))
         scan_unfused_refs(ctx, tree_severity(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_FORCE:
      scan_unfused_refs(ctx, tree_target(t), true, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_RELEASE:
      scan_unfused_refs(ctx, tree_target(t), true, ext_reads,
                        mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_PCALL:
      {
         tree_t decl = tree_has_ref(t) ? tree_ref(t) : NULL;
         const int nports = (decl != NULL && (tree_kind(decl) == T_PROC_DECL
                                              || tree_kind(decl) == T_PROC_BODY))
            ? tree_ports(decl) : 0;
         for (int i = 0; i < tree_params(t); i++) {
            tree_t p = tree_param(t, i);
            tree_t actual = tree_value(p);
            port_mode_t mode = PORT_INOUT;
            if (tree_subkind(p) == P_POS) {
               const unsigned pos = tree_pos(p);
               if (pos < (unsigned)nports)
                  mode = tree_subkind(tree_port(decl, pos));
            }
            else if (tree_subkind(p) == P_NAMED
                     && tree_kind(tree_name(p)) == T_REF) {
               tree_t fp = tree_ref(tree_name(p));
               if (fp != NULL && tree_kind(fp) == T_PORT_DECL)
                  mode = tree_subkind(fp);
            }
            const bool writes = (mode == PORT_OUT || mode == PORT_INOUT
                                 || mode == PORT_BUFFER);
            const bool reads = (mode == PORT_IN || mode == PORT_INOUT
                                || mode == PORT_BUFFER);
            if (writes)
               scan_unfused_refs(ctx, actual, true, ext_reads,
                                 mark_ext_drivers, sigs_mut, depth + 1);
            if (reads)
               scan_unfused_refs(ctx, actual, false, ext_reads,
                                 mark_ext_drivers, sigs_mut, depth + 1);
         }
      }
      return;

   case T_PROT_PCALL:
   case T_PROT_FCALL:
      for (int i = 0; i < tree_params(t); i++)
         scan_unfused_refs(ctx, tree_value(tree_param(t, i)), false,
                           ext_reads, mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_RETURN:
      if (tree_has_value(t))
         scan_unfused_refs(ctx, tree_value(t), false, ext_reads,
                           mark_ext_drivers, sigs_mut, depth + 1);
      return;

   case T_PSL_DIRECT:
   case T_PSL_DECL:
   case T_PSL_FCALL:
   case T_PSL_UNION:
      scan_psl_refs(ctx, tree_psl(t), ext_reads, sigs_mut, 0);
      return;

   default:
      return;
   }
}

static bool enum_lit_nonbinary_ulogic(tree_t lit)
{
   type_t base = type_base_recur(tree_type(lit));
   if (is_well_known(type_ident(base)) != W_IEEE_ULOGIC)
      return false;
   const unsigned pos = tree_pos(lit);
   return pos != 2 && pos != 3; // Anything outside '0'/'1'
}

static bool expr_has_9state_lit(tree_t t, int depth)
{
   if (t == NULL || depth > 48)
      return false;

   switch (tree_kind(t)) {
   case T_REF:
      {
         tree_t d = tree_ref(t);
         return d != NULL && tree_kind(d) == T_ENUM_LIT
            && enum_lit_nonbinary_ulogic(d);
      }
   case T_STRING:
      for (int i = 0; i < tree_chars(t); i++) {
         tree_t ch = tree_char(t, i);
         if (tree_kind(ch) == T_REF && tree_kind(tree_ref(ch)) == T_ENUM_LIT
             && enum_lit_nonbinary_ulogic(tree_ref(ch)))
            return true;
      }
      return false;
   case T_AGGREGATE:
      for (int i = 0; i < tree_assocs(t); i++) {
         if (expr_has_9state_lit(tree_value(tree_assoc(t, i)), depth + 1))
            return true;
      }
      return false;
   case T_QUALIFIED:
   case T_TYPE_CONV:
   case T_ARRAY_SLICE:
   case T_ARRAY_REF:
      return expr_has_9state_lit(tree_value(t), depth + 1);
   case T_FCALL:
      for (int i = 0; i < tree_params(t); i++) {
         if (expr_has_9state_lit(tree_value(tree_param(t, i)), depth + 1))
            return true;
      }
      return false;
   case T_COND_EXPR:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t c = tree_cond(t, i);
         if (tree_has_value(c) && expr_has_9state_lit(tree_value(c), depth + 1))
            return true;
         for (int j = 0; j < tree_stmts(c); j++) {
            if (expr_has_9state_lit(tree_stmt(c, j), depth + 1))
               return true;
         }
      }
      return false;
   default:
      return false;
   }
}

static void mark_9state_drivers(const vhdl_island_ctx_t *ctx, sig_list_t *sigs,
                                tree_t t, int depth)
{
   if (t == NULL || depth > 48)
      return;

   switch (tree_kind(t)) {
   case T_SIGNAL_ASSIGN:
      {
         bool has9 = false;
         for (int i = 0; i < tree_waveforms(t) && !has9; i++) {
            tree_t w = tree_waveform(t, i);
            if (tree_has_value(w) && expr_has_9state_lit(tree_value(w), 0))
               has9 = true;
         }
         if (has9) {
            tree_t decl = NULL;
            int path[VHDL_ISIG_MAX_DEPTH];
            uint8_t plen = 0;
            if (vhdl_island_extract_path_ctx(ctx, tree_target(t), &decl, path, &plen)) {
               if (plen == 0 && ctx->n_port_aliases > 0) {
                  const vhdl_port_alias_t *pa =
                     vhdl_island_find_port_alias(ctx, decl);
                  if (pa != NULL) {
                     sigs->items[pa->parent_sig_id].has_9state_driver = true;
                     return;
                  }
               }
               for (uint32_t i = 0; i < ctx->n_sigs; i++) {
                  const vhdl_isig_t *s = &(ctx->sigs[i]);
                  if (s->decl == decl && vhdl_island_sig_in_eval_scope(ctx, s)
                      && s->path_len >= plen
                      && (plen == 0
                          || memcmp(s->field_path, path,
                                    plen * sizeof(int)) == 0))
                     sigs->items[i].has_9state_driver = true;
               }
            }
         }
      }
      return;
   case T_PROCESS:
   case T_FOR:
   case T_WHILE:
   case T_LOOP:
   case T_SEQUENCE:
      for (int i = 0; i < tree_stmts(t); i++)
         mark_9state_drivers(ctx, sigs, tree_stmt(t, i), depth + 1);
      return;
   case T_IF:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t c = tree_cond(t, i);
         for (int j = 0; j < tree_stmts(c); j++)
            mark_9state_drivers(ctx, sigs, tree_stmt(c, j), depth + 1);
      }
      return;
   case T_CASE:
   case T_MATCH_CASE:
      for (int i = 0; i < tree_stmts(t); i++) {
         tree_t alt = tree_stmt(t, i);
         for (int j = 0; j < tree_stmts(alt); j++)
            mark_9state_drivers(ctx, sigs, tree_stmt(alt, j), depth + 1);
      }
      return;
   default:
      return;
   }
}

static void scan_child_block_uses(const vhdl_island_ctx_t *ctx, tree_t blk,
                                  u32_list_t *ext_reads, sig_list_t *sigs,
                                  int depth)
{
   if (blk == NULL || depth > 16)
      return;

   const int cp = tree_ports(blk);
   const int cpm = tree_params(blk);
   for (int j = 0; j < cp && j < cpm; j++) {
      tree_t fp = tree_port(blk, j);
      tree_t actual = tree_value(tree_param(blk, j));
      const port_mode_t pm = tree_subkind(fp);
      const bool writes_parent = (pm == PORT_OUT || pm == PORT_INOUT
                                  || pm == PORT_BUFFER);
      const bool reads_parent = (pm == PORT_IN || pm == PORT_INOUT
                                 || pm == PORT_BUFFER);
      if (writes_parent)
         scan_unfused_refs(ctx, actual, true, ext_reads, true, sigs, 0);
      if (reads_parent) {
         u32_list_t dummy = AINIT;
         scan_unfused_refs(ctx, actual, false, &dummy, false, NULL, 0);
         for (unsigned k = 0; k < dummy.count; k++)
            sigs->items[dummy.items[k]].child_read = true;
         ACLEAR(dummy);
      }
   }

   bool is_entity_inst = false;
   if (tree_decls(blk) > 0 && tree_kind(tree_decl(blk, 0)) == T_HIER) {
      tree_t unit = tree_ref(tree_decl(blk, 0));
      if (unit != NULL && (is_design_unit(unit)
                           || tree_kind(unit) == T_COMPONENT))
         is_entity_inst = true;
   }
   if (!is_entity_inst) {
      const int nd = tree_decls(blk);
      for (int i = 0; i < nd; i++) {
         tree_t cd = tree_decl(blk, i);
         if (tree_kind(cd) == T_PSL_DECL)
            scan_psl_refs(ctx, tree_psl(cd), ext_reads, sigs, 0);
         else if (tree_kind(cd) == T_PROC_BODY)
            scan_unfused_refs(ctx, cd, false, ext_reads, true, sigs, 0);
         else if (tree_kind(cd) == T_FUNC_BODY)
            scan_unfused_refs(ctx, cd, false, ext_reads, false, sigs, 0);
      }
      const int n = tree_stmts(blk);
      for (int i = 0; i < n; i++) {
         tree_t cs = tree_stmt(blk, i);
         if (tree_kind(cs) == T_BLOCK)
            scan_child_block_uses(ctx, cs, ext_reads, sigs, depth + 1);
         else if (tree_kind(cs) == T_PROCESS || tree_kind(cs) == T_PSL_DIRECT)
            scan_unfused_refs(ctx, cs, false, ext_reads, true, sigs, 0);
      }
   }
}

static void mark_target_sig_flag(sig_list_t *sigs, tree_t target,
                                 bool set_ineligible, bool set_ext_driver)
{
   if (target == NULL)
      return;
   if (tree_kind(target) == T_AGGREGATE) {
      for (int i = 0; i < tree_assocs(target); i++)
         mark_target_sig_flag(sigs, tree_value(tree_assoc(target, i)),
                              set_ineligible, set_ext_driver);
      return;
   }
   tree_t base = unwrap_signal_base(target);
   tree_t decl = NULL;
   int path[VHDL_ISIG_MAX_DEPTH];
   uint8_t plen = 0;
   if (vhdl_island_extract_path(NULL, base, &decl, path, &plen)) {
      for (uint32_t i = 0; i < sigs->count; i++) {
         if (sigs->items[i].decl == decl
             && (plen == 0
                 || (sigs->items[i].path_len >= plen
                     && memcmp(sigs->items[i].field_path, path,
                               plen * sizeof(int)) == 0))) {
            if (set_ineligible)
               sigs->items[i].ineligible = true;
            if (set_ext_driver)
               sigs->items[i].has_ext_driver = true;
         }
      }
   }
}

static void mark_ineligible_attr_expr(vhdl_island_ctx_t *ctx, sig_list_t *sigs,
                                      tree_t t, int depth)
{
   if (t == NULL || depth > 48)
      return;
   switch (tree_kind(t)) {
   case T_ATTR_REF:
      {
         const attr_kind_t ak = tree_subkind(t);
         if (ak == ATTR_DELAYED || ak == ATTR_STABLE
             || ak == ATTR_QUIET || ak == ATTR_TRANSACTION
             || ak == ATTR_ACTIVE || ak == ATTR_LAST_ACTIVE
             || ak == ATTR_DRIVING || ak == ATTR_DRIVING_VALUE) {
            mark_target_sig_flag(sigs, tree_name(t), true, false);
         }
         else if (ak == ATTR_LAST_EVENT || ak == ATTR_LAST_VALUE) {
            mark_target_sig_flag(sigs, tree_name(t), false, true);
         }
         mark_ineligible_attr_expr(ctx, sigs, tree_name(t), depth + 1);
         for (int i = 0; i < tree_params(t); i++)
            mark_ineligible_attr_expr(ctx, sigs, tree_value(tree_param(t, i)),
                                      depth + 1);
      }
      break;
   case T_FORCE:
      mark_target_sig_flag(sigs, tree_target(t), true, true);
      if (tree_has_value(t))
         mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      break;
   case T_RELEASE:
      mark_target_sig_flag(sigs, tree_target(t), true, true);
      break;
   case T_IF:
   case T_COND_EXPR:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t c = tree_cond(t, i);
         if (tree_has_value(c))
            mark_ineligible_attr_expr(ctx, sigs, tree_value(c), depth + 1);
         for (int j = 0; j < tree_stmts(c); j++)
            mark_ineligible_attr_expr(ctx, sigs, tree_stmt(c, j), depth + 1);
      }
      break;
   case T_CASE:
   case T_MATCH_CASE:
      mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      for (int i = 0; i < tree_stmts(t); i++) {
         tree_t a = tree_stmt(t, i);
         for (int j = 0; j < tree_stmts(a); j++)
            mark_ineligible_attr_expr(ctx, sigs, tree_stmt(a, j), depth + 1);
      }
      break;
   case T_SIGNAL_ASSIGN:
      for (int i = 0; i < tree_waveforms(t); i++) {
         tree_t w = tree_waveform(t, i);
         if (tree_has_value(w))
            mark_ineligible_attr_expr(ctx, sigs, tree_value(w), depth + 1);
      }
      break;
   case T_VAR_ASSIGN:
      mark_ineligible_attr_expr(ctx, sigs, tree_target(t), depth + 1);
      mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      break;
   case T_ARRAY_REF:
      mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      for (int i = 0; i < tree_params(t); i++)
         mark_ineligible_attr_expr(ctx, sigs, tree_value(tree_param(t, i)),
                                   depth + 1);
      break;
   case T_ARRAY_SLICE:
   case T_RECORD_REF:
   case T_QUALIFIED:
   case T_TYPE_CONV:
      mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      break;
   case T_AGGREGATE:
      for (int i = 0; i < tree_assocs(t); i++) {
         tree_t a = tree_assoc(t, i);
         if (tree_subkind(a) == A_NAMED)
            mark_ineligible_attr_expr(ctx, sigs, tree_name(a), depth + 1);
         mark_ineligible_attr_expr(ctx, sigs, tree_value(a), depth + 1);
      }
      break;
   case T_RETURN:
      if (tree_has_value(t))
         mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      break;
   case T_BLOCK:
      {
         bool is_entity_inst = false;
         if (tree_decls(t) > 0 && tree_kind(tree_decl(t, 0)) == T_HIER) {
            tree_t unit = tree_ref(tree_decl(t, 0));
            if (unit != NULL && (is_design_unit(unit)
                                 || tree_kind(unit) == T_COMPONENT))
               is_entity_inst = true;
         }
         if (!is_entity_inst) {
            for (int i = 0; i < tree_stmts(t); i++)
               mark_ineligible_attr_expr(ctx, sigs, tree_stmt(t, i), depth + 1);
         }
      }
      break;
   case T_PROCESS:
   case T_FOR:
   case T_WHILE:
   case T_LOOP:
   case T_SEQUENCE:
      for (int i = 0; i < tree_stmts(t); i++)
         mark_ineligible_attr_expr(ctx, sigs, tree_stmt(t, i), depth + 1);
      break;
   case T_WAIT:
      if (tree_has_value(t))
         mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      for (int i = 0; i < tree_triggers(t); i++)
         mark_ineligible_attr_expr(ctx, sigs, tree_trigger(t, i), depth + 1);
      break;
   case T_ASSERT:
      if (tree_has_value(t))
         mark_ineligible_attr_expr(ctx, sigs, tree_value(t), depth + 1);
      // Fallthrough
   case T_REPORT:
      if (tree_has_message(t))
         mark_ineligible_attr_expr(ctx, sigs, tree_message(t), depth + 1);
      if (tree_has_severity(t))
         mark_ineligible_attr_expr(ctx, sigs, tree_severity(t), depth + 1);
      break;
   case T_FCALL:
   case T_PCALL:
   case T_PROT_PCALL:
   case T_PROT_FCALL:
      for (int i = 0; i < tree_params(t); i++)
         mark_ineligible_attr_expr(ctx, sigs, tree_value(tree_param(t, i)),
                                   depth + 1);
      break;
   default:
      break;
   }
}

typedef struct {
   uint32_t *index;
   uint32_t *lowlink;
   bool     *on_stack;
   uint32_t *stack;
   uint32_t  sp;
   uint32_t  next_idx;
   bool    **adj;
   uint32_t  n;
   bool     *in_cycle;
   uint32_t *topo;
   uint32_t  topo_n;
} scc_state_t;

static void tarjan_dfs(scc_state_t *st, uint32_t v)
{
   st->index[v] = st->lowlink[v] = ++st->next_idx;
   st->stack[st->sp++] = v;
   st->on_stack[v] = true;

   for (uint32_t w = 0; w < st->n; w++) {
      if (!st->adj[v][w])
         continue;
      if (st->index[w] == 0) {
         tarjan_dfs(st, w);
         if (st->lowlink[w] < st->lowlink[v])
            st->lowlink[v] = st->lowlink[w];
      }
      else if (st->on_stack[w] && st->index[w] < st->lowlink[v])
         st->lowlink[v] = st->index[w];
   }

   if (st->lowlink[v] == st->index[v]) {
      uint32_t count = 0;
      uint32_t start = st->sp;
      for (;;) {
         uint32_t w = st->stack[--st->sp];
         st->on_stack[w] = false;
         count++;
         if (w == v)
            break;
      }
      if (count > 1 || (count == 1 && st->adj[v][v])) {
         for (uint32_t k = st->sp; k < start; k++) {
            st->in_cycle[st->stack[k]] = true;
            st->topo[st->topo_n++] = st->stack[k];
         }
      }
      else
         st->topo[st->topo_n++] = v;
   }
}

static bool proc_reads_overlap_writes(const vhdl_iproc_t *reader,
                                      const vhdl_iproc_t *writer, uint32_t sid)
{
   bool r_has = false, w_has = false;
   for (uint32_t i = 0; i < reader->n_read_ranges; i++) {
      if (reader->read_ranges[i].sig_id != sid)
         continue;
      r_has = true;
      for (uint32_t j = 0; j < writer->n_write_ranges; j++) {
         if (writer->write_ranges[j].sig_id != sid)
            continue;
         w_has = true;
         if (reader->read_ranges[i].pos_lo <= writer->write_ranges[j].pos_hi
             && writer->write_ranges[j].pos_lo <= reader->read_ranges[i].pos_hi)
            return true;
      }
   }
   return !r_has || !w_has;
}

static bool procs_have_write_conflict(const vhdl_iproc_t *a,
                                      const vhdl_iproc_t *b, uint32_t sid)
{
   if (a->kind != b->kind)
      return true;
   if (a->kind == VIPROC_FF) {
      if (a->clk_sig != b->clk_sig || a->rst_sig != b->rst_sig
          || a->clk_posedge != b->clk_posedge
          || a->rst_posedge != b->rst_posedge
          || a->edge_flags != b->edge_flags)
         return true;
   }
   bool a_has = false, b_has = false;
   for (uint32_t i = 0; i < a->n_write_ranges; i++) {
      if (a->write_ranges[i].sig_id != sid)
         continue;
      a_has = true;
      for (uint32_t j = 0; j < b->n_write_ranges; j++) {
         if (b->write_ranges[j].sig_id != sid)
            continue;
         b_has = true;
         if (a->write_ranges[i].pos_lo <= b->write_ranges[j].pos_hi
             && b->write_ranges[j].pos_lo <= a->write_ranges[i].pos_hi)
            return true;
      }
   }
   return !a_has || !b_has;
}

static uint32_t find_root(uint32_t *parent, uint32_t x)
{
   while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
   }
   return x;
}

static void union_nodes(uint32_t *parent, uint32_t a, uint32_t b)
{
   uint32_t ra = find_root(parent, a);
   uint32_t rb = find_root(parent, b);
   if (ra != rb)
      parent[rb] = ra;
}

bool vhdl_island_can_inline_gen_block(tree_t gb)
{
   if (gb == NULL || tree_kind(gb) != T_BLOCK)
      return false;
   if (tree_ports(gb) > 0 || tree_decls(gb) == 0
       || tree_kind(tree_decl(gb, 0)) != T_HIER)
      return false;

   tree_t hier = tree_decl(gb, 0);
   if (tree_subkind(hier) == T_VERILOG)
      return false;
   tree_t unit = tree_ref(hier);
   if (unit == NULL || is_design_unit(unit) || tree_kind(unit) == T_COMPONENT)
      return false;

   const int nd = tree_decls(gb);
   for (int i = 1; i < nd; i++) {
      tree_t d = tree_decl(gb, i);
      switch (tree_kind(d)) {
      case T_SIGNAL_DECL:
         {
            type_t st = tree_type(d);
            if (type_is_record(st)
                || (type_is_array(st) && type_is_record(type_elem_recur(st))))
               return false;
            break;
         }
      case T_PORT_DECL:
      case T_IMPLICIT_SIGNAL:
      case T_VAR_DECL:
      case T_FILE_DECL:
      case T_ALIAS:
      case T_PROT_DECL:
      case T_PROT_BODY:
      case T_PSL_DECL:
         return false;
      default:
         break;
      }
   }
   return true;
}

bool vhdl_island_gen_block_eligible(tree_t block)
{
   if (vhdl_island_can_inline_gen_block(block))
      return false;
   if (block == NULL || tree_kind(block) != T_BLOCK)
      return false;
   if (tree_ports(block) > 0 || tree_decls(block) == 0
       || tree_kind(tree_decl(block, 0)) != T_HIER)
      return false;

   tree_t hier = tree_decl(block, 0);
   if (tree_subkind(hier) == T_VERILOG)
      return false;
   tree_t unit = tree_ref(hier);
   if (unit == NULL || is_design_unit(unit) || tree_kind(unit) == T_COMPONENT)
      return false;

   bool has_sig_decl = false;
   const int nd = tree_decls(block);
   for (int i = 1; i < nd; i++) {
      switch (tree_kind(tree_decl(block, i))) {
      case T_SIGNAL_DECL:
         has_sig_decl = true;
         break;
      case T_PORT_DECL:
      case T_FILE_DECL:
      case T_ALIAS:
      case T_PROT_DECL:
      case T_PROT_BODY:
         return false;
      default:
         break;
      }
   }
   if (!has_sig_decl)
      return false;

   const int ns = tree_stmts(block);
   for (int i = 0; i < ns; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_PROCESS)
         return true;
      if (tree_kind(s) == T_BLOCK && vhdl_island_can_inline_gen_block(s))
         return true;
   }
   return false;
}

#define VHDL_ISLAND_INLINE_MAX_PROCS 8u

static bool vi_inline_child_enabled(void)
{
   if (opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_HIER)
      return false;
   static int cached = -1;
   if (cached < 0) {
      const char *e = getenv("NVC_VHDL_INLINE_CHILD");
      cached = (e == NULL || *e == '\0' || atoi(e) != 0) ? 1 : 0;
   }
   return cached != 0;
}

static bool vi_is_const_port_actual(tree_t e, int depth)
{
   if (e == NULL || depth > 8)
      return false;
   switch (tree_kind(e)) {
   case T_LITERAL:
   case T_STRING:
   case T_OPEN:
      return true;
   case T_REF:
      if (!tree_has_ref(e))
         return false;
      {
         tree_kind_t rk = tree_kind(tree_ref(e));
         return rk == T_ENUM_LIT || rk == T_CONST_DECL || rk == T_GENERIC_DECL;
      }
   case T_AGGREGATE:
      for (int i = 0; i < tree_assocs(e); i++) {
         if (!vi_is_const_port_actual(tree_value(tree_assoc(e, i)), depth + 1))
            return false;
      }
      return true;
   case T_QUALIFIED:
      return vi_is_const_port_actual(tree_value(e), depth + 1);
   default:
      return false;
   }
}

static bool vi_unwrap_child_inst(tree_t child_blk, tree_t *ent_blk_out,
                                 bool *is_comp_out)
{
   if (child_blk == NULL || tree_kind(child_blk) != T_BLOCK)
      return false;
   if (tree_decls(child_blk) == 0
       || tree_kind(tree_decl(child_blk, 0)) != T_HIER)
      return false;
   tree_t hier = tree_decl(child_blk, 0);
   if (tree_subkind(hier) == T_VERILOG)
      return false;
   tree_t unit = tree_ref(hier);
   if (unit == NULL)
      return false;

   if (tree_kind(unit) == T_COMPONENT) {
      if (tree_stmts(child_blk) != 1
          || tree_kind(tree_stmt(child_blk, 0)) != T_BLOCK)
         return false;
      for (int i = 1; i < tree_decls(child_blk); i++) {
         tree_kind_t dk = tree_kind(tree_decl(child_blk, i));
         if (dk == T_SIGNAL_DECL || dk == T_VAR_DECL || dk == T_IMPLICIT_SIGNAL
             || dk == T_FILE_DECL || dk == T_PROT_DECL || dk == T_PROT_BODY
             || dk == T_PSL_DECL)
            return false;
      }
      tree_t inner = tree_stmt(child_blk, 0);
      if (tree_decls(inner) == 0 || tree_kind(tree_decl(inner, 0)) != T_HIER)
         return false;
      tree_t ih = tree_decl(inner, 0);
      if (tree_subkind(ih) == T_VERILOG)
         return false;
      tree_t iu = tree_ref(ih);
      if (iu == NULL || !is_design_unit(iu))
         return false;
      *ent_blk_out = inner;
      *is_comp_out = true;
      return true;
   }

   if (!is_design_unit(unit))
      return false;

   *ent_blk_out = child_blk;
   *is_comp_out = false;
   return true;
}

static bool vi_classify_port_type(tree_t blk, type_t type,
                                  vhdl_isig_elem_t *elem_out,
                                  bool *is_vec_out, uint32_t *width_out,
                                  uint8_t *bytes_out, bool *signed_out,
                                  range_kind_t *dir_out, int64_t *left_out,
                                  int64_t *right_out)
{
   if (type_has_disallowed_resolution(type) || type_is_record(type))
      return false;
   if (!type_is_array(type)) {
      if (!classify_scalar_elem_ex(type, elem_out, bytes_out, signed_out))
         return false;
      *is_vec_out = false;
      *width_out = 1;
      *dir_out = RANGE_TO;
      *left_out = 0;
      *right_out = 0;
      return true;
   }
   if (dimension_of(type) != 1 || type_is_array(type_elem(type))
       || type_is_record(type_elem(type)))
      return false;
   if (!classify_vector_type_blocks(blk, NULL, 0, type, elem_out, signed_out,
                                    dir_out, left_out, right_out, width_out))
      return false;
   *is_vec_out = true;
   *bytes_out = 1;
   return true;
}

static bool vi_check_block_port_map_shape(tree_t blk)
{
   const int cp = tree_ports(blk);
   const int cpm = tree_params(blk);
   if (cp <= 0 || cpm != cp)
      return false;

   for (int i = 0; i < cp; i++) {
      tree_t p = tree_port(blk, i);
      if (tree_class(p) != C_SIGNAL)
         return false;
      port_mode_t pm = tree_subkind(p);
      if (pm != PORT_IN && pm != PORT_OUT)
         return false;
      vhdl_isig_elem_t ek;
      bool is_vec, is_signed;
      uint32_t w;
      uint8_t bs;
      range_kind_t dir;
      int64_t l, r;
      if (!vi_classify_port_type(blk, tree_type(p), &ek, &is_vec, &w, &bs,
                                 &is_signed, &dir, &l, &r))
         return false;
   }

   for (int j = 0; j < cpm; j++) {
      tree_t m = tree_param(blk, j);
      if (tree_subkind(m) == P_NAMED) {
         tree_t nm = tree_name(m);
         if (tree_kind(nm) != T_REF)
            return false;
      }
      tree_t act = tree_value(m);
      tree_kind_t ak = tree_kind(act);
      if (ak == T_TYPE_CONV || ak == T_CONV_FUNC || ak == T_PROT_FCALL)
         return false;
   }
   return true;
}

static tree_t vi_find_param_for_port(tree_t blk, int port_idx)
{
   tree_t fp = tree_port(blk, port_idx);
   const int cpm = tree_params(blk);
   for (int j = 0; j < cpm; j++) {
      tree_t m = tree_param(blk, j);
      if (tree_subkind(m) == P_POS) {
         if (tree_pos(m) == port_idx)
            return tree_value(m);
      }
      else if (tree_subkind(m) == P_NAMED) {
         tree_t nm = tree_name(m);
         if (tree_kind(nm) == T_REF && tree_ref(nm) == fp)
            return tree_value(m);
      }
   }
   return NULL;
}

static bool vi_check_child_body_ast(tree_t t, tree_t *clk_decls,
                                    bool *clk_falling, int *n_clks,
                                    int depth)
{
   if (t == NULL || depth > 64)
      return true;

   switch (tree_kind(t)) {
   case T_EXTERNAL_NAME:
      return false;

   case T_ATTR_REF:
      {
         attr_kind_t ak = tree_subkind(t);
         tree_t nm = tree_name(t);
         bool is_port = (nm != NULL && tree_kind(nm) == T_REF
                         && tree_has_ref(nm)
                         && tree_kind(tree_ref(nm)) == T_PORT_DECL);
         if (is_port) {
            if (ak == ATTR_ACTIVE || ak == ATTR_LAST_EVENT
                || ak == ATTR_LAST_ACTIVE || ak == ATTR_LAST_VALUE
                || ak == ATTR_DELAYED || ak == ATTR_STABLE
                || ak == ATTR_QUIET || ak == ATTR_TRANSACTION)
               return false;
            if (ak == ATTR_EVENT) {
               tree_t d = tree_ref(nm);
               if (type_is_array(tree_type(d)))
                  return false;
               bool seen = false;
               for (int k = 0; k < *n_clks; k++) {
                  if (clk_decls[k] == d)
                     seen = true;
               }
               if (!seen) {
                  if (*n_clks >= 1)
                     return false;
                  clk_decls[*n_clks] = d;
                  clk_falling[*n_clks] = false;
                  (*n_clks)++;
               }
            }
         }
         return vi_check_child_body_ast(nm, clk_decls, clk_falling, n_clks,
                                        depth + 1);
      }

   case T_FCALL:
      if (tree_has_ref(t) && tree_params(t) == 1) {
         ident_t fn = tree_ident2(tree_ref(t));
         bool is_rise = ident_pkg_match(fn, "IEEE.STD_LOGIC_1164.", "RISING_EDGE")
            || ident_pkg_match(fn, "STD.STANDARD.", "RISING_EDGE");
         bool is_fall = ident_pkg_match(fn, "IEEE.STD_LOGIC_1164.", "FALLING_EDGE")
            || ident_pkg_match(fn, "STD.STANDARD.", "FALLING_EDGE");
         if (is_rise || is_fall) {
            tree_t arg = tree_value(tree_param(t, 0));
            if (tree_kind(arg) == T_REF && tree_has_ref(arg)) {
               tree_t d = tree_ref(arg);
               bool seen = false;
               for (int k = 0; k < *n_clks; k++) {
                  if (clk_decls[k] == d && clk_falling[k] == is_fall)
                     seen = true;
               }
               if (!seen) {
                  if (*n_clks >= 1)
                     return false;
                  clk_decls[*n_clks] = d;
                  clk_falling[*n_clks] = is_fall;
                  (*n_clks)++;
               }
            }
         }
      }
      for (int i = 0; i < tree_params(t); i++) {
         if (!vi_check_child_body_ast(tree_value(tree_param(t, i)),
                                      clk_decls, clk_falling, n_clks,
                                      depth + 1))
            return false;
      }
      return true;

   case T_PROCESS:
   case T_BLOCK:
      for (int i = 0; i < tree_stmts(t); i++) {
         if (!vi_check_child_body_ast(tree_stmt(t, i), clk_decls, clk_falling,
                                      n_clks, depth + 1))
            return false;
      }
      return true;

   case T_IF:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t c = tree_cond(t, i);
         if (tree_has_value(c)
             && !vi_check_child_body_ast(tree_value(c), clk_decls, clk_falling,
                                         n_clks, depth + 1))
            return false;
         for (int j = 0; j < tree_stmts(c); j++) {
            if (!vi_check_child_body_ast(tree_stmt(c, j), clk_decls, clk_falling,
                                         n_clks, depth + 1))
               return false;
         }
      }
      return true;

   case T_CASE:
   case T_MATCH_CASE:
      if (!vi_check_child_body_ast(tree_value(t), clk_decls, clk_falling,
                                   n_clks, depth + 1))
         return false;
      for (int i = 0; i < tree_stmts(t); i++) {
         tree_t alt = tree_stmt(t, i);
         for (int j = 0; j < tree_stmts(alt); j++) {
            if (!vi_check_child_body_ast(tree_stmt(alt, j), clk_decls,
                                         clk_falling, n_clks, depth + 1))
               return false;
         }
      }
      return true;

   case T_FOR:
   case T_WHILE:
   case T_LOOP:
      for (int i = 0; i < tree_stmts(t); i++) {
         if (!vi_check_child_body_ast(tree_stmt(t, i), clk_decls, clk_falling,
                                      n_clks, depth + 1))
            return false;
      }
      return true;

   case T_WAIT:
      if (tree_has_value(t)
          && !vi_check_child_body_ast(tree_value(t), clk_decls, clk_falling,
                                      n_clks, depth + 1))
         return false;
      return true;

   case T_SIGNAL_ASSIGN:
      if (!vi_check_child_body_ast(tree_target(t), clk_decls, clk_falling,
                                   n_clks, depth + 1))
         return false;
      for (int i = 0; i < tree_waveforms(t); i++) {
         tree_t w = tree_waveform(t, i);
         if (tree_has_value(w)
             && !vi_check_child_body_ast(tree_value(w), clk_decls, clk_falling,
                                         n_clks, depth + 1))
            return false;
      }
      return true;

   case T_VAR_ASSIGN:
      return vi_check_child_body_ast(tree_target(t), clk_decls, clk_falling,
                                     n_clks, depth + 1)
         && vi_check_child_body_ast(tree_value(t), clk_decls, clk_falling,
                                    n_clks, depth + 1);

   case T_ARRAY_REF:
   case T_ARRAY_SLICE:
   case T_RECORD_REF:
   case T_QUALIFIED:
   case T_TYPE_CONV:
      return vi_check_child_body_ast(tree_value(t), clk_decls, clk_falling,
                                     n_clks, depth + 1);

   default:
      return true;
   }
}

static bool vi_check_child_body_struct(tree_t blk, uint32_t *n_procs,
                                       tree_t *clk_decls, bool *clk_falling,
                                       int *n_clks, int depth)
{
   if (depth > 8)
      return false;

   const int nd = tree_decls(blk);
   for (int i = 0; i < nd; i++) {
      tree_kind_t dk = tree_kind(tree_decl(blk, i));
      switch (dk) {
      case T_IMPLICIT_SIGNAL:
      case T_FILE_DECL:
      case T_PROT_DECL:
      case T_PROT_BODY:
      case T_VAR_DECL:
      case T_ALIAS:
      case T_PSL_DECL:
         return false;
      default:
         break;
      }
   }

   const int ns = tree_stmts(blk);
   for (int i = 0; i < ns; i++) {
      tree_t s = tree_stmt(blk, i);
      switch (tree_kind(s)) {
      case T_PROCESS:
         (*n_procs)++;
         if (*n_procs > VHDL_ISLAND_INLINE_MAX_PROCS)
            return false;
         if (!vi_check_child_body_ast(s, clk_decls, clk_falling, n_clks, 0))
            return false;
         break;
      case T_PSL_DIRECT:
         return false;
      case T_BLOCK:
         if (!vhdl_island_can_inline_gen_block(s))
            return false;   // Non-leaf child
         if (!vi_check_child_body_struct(s, n_procs, clk_decls, clk_falling,
                                         n_clks, depth + 1))
            return false;
         break;
      default:
         break;
      }
   }
   return true;
}

static bool vi_decl_in_parent_scope(tree_t decl, tree_t cur_blk,
                                    const tree_t *ancs, int n_ancs,
                                    tree_t *owner_blk_out)
{
   tree_t chain[VHDL_ISLAND_MAX_ANCESTORS + 1];
   int nchain = 0;
   chain[nchain++] = cur_blk;
   for (int a = 0; a < n_ancs && nchain < VHDL_ISLAND_MAX_ANCESTORS + 1; a++) {
      if (ancs[a] == NULL || tree_kind(ancs[a]) != T_BLOCK)
         break;
      chain[nchain++] = ancs[a];
      if (!vhdl_island_can_inline_gen_block(ancs[a]))
         break;
   }

   for (int c = 0; c < nchain; c++) {
      tree_t b = chain[c];
      bool found = false;
      if (tree_kind(decl) == T_PORT_DECL) {
         for (int i = 0; i < tree_ports(b); i++) {
            if (tree_port(b, i) == decl) {
               found = true;
               break;
            }
         }
      }
      else if (tree_kind(decl) == T_SIGNAL_DECL) {
         for (int i = 0; i < tree_decls(b); i++) {
            if (tree_decl(b, i) == decl) {
               found = true;
               break;
            }
         }
      }
      if (found) {
         for (int i = 0; i < tree_decls(b); i++) {
            tree_t d = tree_decl(b, i);
            if (tree_kind(d) == T_IMPLICIT_SIGNAL && tree_ident(decl) != NULL
                && ident_starts_with(tree_ident(d), tree_ident(decl)))
               return false;
         }
         if (owner_blk_out != NULL)
            *owner_blk_out = b;
         return true;
      }
   }
   return false;
}

static bool vi_resolve_parent_actual(tree_t cur_blk, const tree_t *ancs,
                                     int n_ancs, tree_t ent_blk, tree_t fp,
                                     tree_t act, bool is_clk_port,
                                     const vhdl_island_ctx_t *ctx,
                                     bool *is_bound_out,
                                     vhdl_port_alias_t *alias_out)
{
   *is_bound_out = false;
   if (act == NULL)
      return false;

   if (tree_kind(act) == T_OPEN)
      return true;
   if (vi_is_const_port_actual(act, 0))
      return tree_subkind(fp) == PORT_IN;

   vhdl_isig_elem_t f_ek;
   bool f_vec, f_signed;
   uint32_t f_w;
   uint8_t f_bs;
   range_kind_t f_dir;
   int64_t f_l, f_r;
   if (!vi_classify_port_type(ent_blk, tree_type(fp), &f_ek, &f_vec, &f_w,
                              &f_bs, &f_signed, &f_dir, &f_l, &f_r))
      return false;

   tree_t pdecl = NULL;
   int ppath[VHDL_ISIG_MAX_DEPTH];
   uint8_t pplen = 0;
   vhdl_port_alias_kind_t akind = VPORT_WHOLE;
   uint32_t elem_off = 0;

   if (extract_path_blocks(cur_blk, ancs, n_ancs, act, &pdecl, ppath, &pplen)) {
      akind = VPORT_WHOLE;
      elem_off = 0;
   }
   else if (tree_kind(act) == T_ARRAY_REF && tree_params(act) == 1) {
      if (is_clk_port)
         return false;
      int64_t idx;
      if (!eval_const_int_blocks(cur_blk, ancs, n_ancs,
                                 tree_value(tree_param(act, 0)), &idx, 0))
         return false;
      if (!extract_path_blocks(cur_blk, ancs, n_ancs, tree_value(act),
                               &pdecl, ppath, &pplen))
         return false;
      type_t ptype = tree_type(pdecl);
      for (uint8_t k = 0; k < pplen; k++) {
         if (ppath[k] < 0)
            ptype = type_elem(ptype);
         else
            ptype = tree_type(type_field(type_base_recur(ptype), ppath[k]));
      }
      if (!type_is_array(ptype) || dimension_of(ptype) != 1)
         return false;
      range_kind_t pdir;
      int64_t pl, pr;
      uint32_t plen_a;
      if (!eval_array_bounds_blocks(cur_blk, ancs, n_ancs, ptype, 0,
                                    &pdir, &pl, &pr, &plen_a))
         return false;
      int64_t pos = (pdir == RANGE_TO) ? (idx - pl) : (pl - idx);
      if (pos < 0 || pos >= plen_a)
         return false;
      elem_off = (uint32_t)pos;
      if (type_is_array(type_elem(ptype)))
         akind = VPORT_ROW_2D;
      else
         akind = VPORT_ELEM_1D;
   }
   else if (tree_kind(act) == T_ARRAY_SLICE) {
      if (is_clk_port || !f_vec)
         return false;
      tree_t rg = tree_range(act, 0);
      range_kind_t sdir = tree_subkind(rg);
      if (sdir != RANGE_TO && sdir != RANGE_DOWNTO)
         return false;
      int64_t sl, sr;
      if (!eval_const_int_blocks(cur_blk, ancs, n_ancs, tree_left(rg), &sl, 0)
          || !eval_const_int_blocks(cur_blk, ancs, n_ancs, tree_right(rg), &sr, 0))
         return false;
      int64_t sw = (sdir == RANGE_TO) ? (sr - sl + 1) : (sl - sr + 1);
      if (sw != (int64_t)f_w)
         return false;
      if (!extract_path_blocks(cur_blk, ancs, n_ancs, tree_value(act),
                               &pdecl, ppath, &pplen))
         return false;
      type_t ptype = tree_type(pdecl);
      for (uint8_t k = 0; k < pplen; k++) {
         if (ppath[k] < 0)
            ptype = type_elem(ptype);
         else
            ptype = tree_type(type_field(type_base_recur(ptype), ppath[k]));
      }
      if (!type_is_array(ptype) || dimension_of(ptype) != 1
          || type_is_array(type_elem(ptype)))
         return false;
      range_kind_t pdir;
      int64_t pl, pr;
      uint32_t plen_a;
      if (!eval_array_bounds_blocks(cur_blk, ancs, n_ancs, ptype, 0,
                                    &pdir, &pl, &pr, &plen_a))
         return false;
      if (sdir != pdir)
         return false;
      int64_t pos = (pdir == RANGE_TO) ? (sl - pl) : (pl - sl);
      if (pos < 0 || pos + sw > plen_a)
         return false;
      akind = VPORT_SLICE_1D;
      elem_off = (uint32_t)pos;
   }
   else
      return false;

   if (pdecl == NULL
       || (tree_kind(pdecl) != T_SIGNAL_DECL && tree_kind(pdecl) != T_PORT_DECL))
      return false;

   if (tree_kind(pdecl) == T_PORT_DECL) {
      port_mode_t ppm = tree_subkind(pdecl);
      if (ppm != PORT_IN && ppm != PORT_OUT && ppm != PORT_BUFFER)
         return false;
   }

   if (!vi_decl_in_parent_scope(pdecl, cur_blk, ancs, n_ancs, NULL))
      return false;

   type_t ltype = tree_type(pdecl);
   for (uint8_t k = 0; k < pplen; k++) {
      if (ppath[k] < 0)
         ltype = type_elem(ltype);
      else
         ltype = tree_type(type_field(type_base_recur(ltype), ppath[k]));
   }
   if (type_has_disallowed_resolution(ltype) || type_is_record(ltype))
      return false;

   if (akind == VPORT_WHOLE) {
      vhdl_isig_elem_t p_ek;
      bool p_vec, p_signed;
      uint32_t p_w;
      uint8_t p_bs;
      range_kind_t p_dir;
      int64_t p_l, p_r;
      if (!vi_classify_port_type(cur_blk, ltype, &p_ek, &p_vec, &p_w, &p_bs,
                                 &p_signed, &p_dir, &p_l, &p_r))
         return false;
      if (p_ek != f_ek || p_vec != f_vec || p_w != f_w || p_bs != f_bs)
         return false;
   }
   else if (akind == VPORT_ELEM_1D) {
      if (f_vec)
         return false;
      vhdl_isig_elem_t p_ek;
      bool p_signed;
      uint32_t p_w;
      range_kind_t p_dir;
      int64_t p_l, p_r;
      if (!classify_vector_type_blocks(cur_blk, ancs, n_ancs, ltype, &p_ek,
                                       &p_signed, &p_dir, &p_l, &p_r, &p_w))
         return false;
      if (p_ek != f_ek || f_bs != 1)
         return false;
   }
   else if (akind == VPORT_SLICE_1D) {
      if (!f_vec)
         return false;
      vhdl_isig_elem_t p_ek;
      bool p_signed;
      uint32_t p_w;
      range_kind_t p_dir;
      int64_t p_l, p_r;
      if (!classify_vector_type_blocks(cur_blk, ancs, n_ancs, ltype, &p_ek,
                                       &p_signed, &p_dir, &p_l, &p_r, &p_w))
         return false;
      if (p_ek != f_ek)
         return false;
   }
   else if (akind == VPORT_ROW_2D) {
      if (!f_vec)
         return false;
      type_t inner_t = type_elem(ltype);
      vhdl_isig_elem_t p_ek;
      bool p_signed;
      uint32_t p_w, p_ne;
      range_kind_t p_odir, p_dir;
      int64_t p_ol, p_or, p_l, p_r;
      if (!eval_array_bounds_blocks(cur_blk, ancs, n_ancs, ltype, 0,
                                    &p_odir, &p_ol, &p_or, &p_ne))
         return false;
      if (!classify_vector_type_blocks(cur_blk, ancs, n_ancs, inner_t, &p_ek,
                                       &p_signed, &p_dir, &p_l, &p_r, &p_w))
         return false;
      if (p_ek != f_ek || p_w != f_w)
         return false;
      if ((uint64_t)p_w * p_ne > VHDL_ISLAND_MAX_ARRAY2D_BITS)
         return false;
   }

   uint32_t parent_sid = 0;
   if (ctx != NULL) {
      int sid = vhdl_island_lookup_leaf(ctx, pdecl, ppath, pplen);
      if (sid < 0)
         return false;
      const vhdl_isig_t *ps = &(ctx->sigs[sid]);
      if (ps->ineligible || ps->is_sparse_ram)
         return false;
      parent_sid = (uint32_t)sid;
   }

   *is_bound_out = true;
   if (alias_out != NULL) {
      *alias_out = (vhdl_port_alias_t){
         .child_block   = ent_blk,
         .formal_decl   = fp,
         .port_mode     = (port_mode_t)tree_subkind(fp),
         .kind          = akind,
         .parent_sig_id = parent_sid,
         .elem_off      = elem_off,
         .width         = f_w,
         .formal_dir    = f_dir,
         .formal_left   = f_l,
         .formal_right  = f_r,
      };
   }
   return true;
}

static bool vi_check_child_inline(tree_t child_blk, tree_t cur_blk,
                                  const tree_t *ancs, int n_ancs,
                                  const vhdl_island_ctx_t *ctx,
                                  tree_t *ent_blk_out, bool *is_comp_out,
                                  vhdl_port_alias_t *aliases_out,
                                  uint32_t *n_aliases_out,
                                  uint32_t max_aliases)
{
   if (!vi_inline_child_enabled())
      return false;

   tree_t ent_blk = NULL;
   bool is_comp = false;
   if (!vi_unwrap_child_inst(child_blk, &ent_blk, &is_comp))
      return false;

   if (!vi_check_block_port_map_shape(child_blk))
      return false;
   if (is_comp && !vi_check_block_port_map_shape(ent_blk))
      return false;

   uint32_t n_procs = 0;
   tree_t clk_decls[2];
   bool clk_falling[2];
   int n_clks = 0;
   if (!vi_check_child_body_struct(ent_blk, &n_procs, clk_decls, clk_falling,
                                   &n_clks, 0))
      return false;
   if (n_procs == 0 || n_procs > VHDL_ISLAND_INLINE_MAX_PROCS || n_clks > 1)
      return false;

   const int nports = tree_ports(ent_blk);
   if (nports > 64)
      return false;
   uint32_t n_bound = 0;
   for (int i = 0; i < nports; i++) {
      tree_t fp = tree_port(ent_blk, i);
      tree_t act = vi_find_param_for_port(ent_blk, i);
      if (is_comp) {
         if (act == NULL)
            return false;
         if (tree_kind(act) == T_REF && tree_has_ref(act)
             && tree_kind(tree_ref(act)) == T_PORT_DECL) {
            tree_t cp = tree_ref(act);
            int cidx = -1;
            for (int k = 0; k < tree_ports(child_blk); k++) {
               if (tree_port(child_blk, k) == cp) {
                  cidx = k;
                  break;
               }
            }
            if (cidx < 0)
               return false;
            act = vi_find_param_for_port(child_blk, cidx);
         }
         else if (tree_kind(act) != T_OPEN && !vi_is_const_port_actual(act, 0))
            return false;
      }

      bool is_clk = (n_clks == 1 && clk_decls[0] == fp);
      bool is_bound = false;
      vhdl_port_alias_t pa;
      if (!vi_resolve_parent_actual(cur_blk, ancs, n_ancs, ent_blk, fp, act,
                                    is_clk, ctx, &is_bound, &pa))
         return false;
      if (is_bound) {
         if (aliases_out != NULL) {
            if (n_bound >= max_aliases)
               return false;
            aliases_out[n_bound] = pa;
         }
         n_bound++;
      }
   }

   if (n_bound == 0)
      return false;

   if (ent_blk_out != NULL)
      *ent_blk_out = ent_blk;
   if (is_comp_out != NULL)
      *is_comp_out = is_comp;
   if (n_aliases_out != NULL)
      *n_aliases_out = n_bound;
   return true;
}

bool vhdl_island_can_inline_child_inst(tree_t child_blk, tree_t cur_blk,
                                       const tree_t *ancs, int n_ancs,
                                       tree_t *ent_blk_out)
{
   return vi_check_child_inline(child_blk, cur_blk, ancs, n_ancs, NULL,
                                ent_blk_out, NULL, NULL, NULL, 0);
}

static bool vi_stmt_has_report(tree_t t, int depth)
{
   if (t == NULL || depth > 32)
      return false;
   switch (tree_kind(t)) {
   case T_REPORT:
      return true;
   case T_PROCESS:
   case T_FOR:
   case T_WHILE:
   case T_LOOP:
   case T_SEQUENCE:
      for (int i = 0; i < tree_stmts(t); i++) {
         if (vi_stmt_has_report(tree_stmt(t, i), depth + 1))
            return true;
      }
      return false;
   case T_IF:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t c = tree_cond(t, i);
         for (int j = 0; j < tree_stmts(c); j++) {
            if (vi_stmt_has_report(tree_stmt(c, j), depth + 1))
               return true;
         }
      }
      return false;
   case T_CASE:
   case T_MATCH_CASE:
      for (int i = 0; i < tree_stmts(t); i++) {
         tree_t alt = tree_stmt(t, i);
         for (int j = 0; j < tree_stmts(alt); j++) {
            if (vi_stmt_has_report(tree_stmt(alt, j), depth + 1))
               return true;
         }
      }
      return false;
   default:
      return false;
   }
}

static void vi_scan_parent_worth(tree_t blk, uint32_t *n_procs,
                                 uint32_t *n_children, bool *has_comb_report,
                                 int depth)
{
   if (blk == NULL || depth > 16)
      return;
   const int ns = tree_stmts(blk);
   for (int i = 0; i < ns; i++) {
      tree_t s = tree_stmt(blk, i);
      switch (tree_kind(s)) {
      case T_PROCESS:
         (*n_procs)++;
         if (!*has_comb_report && vi_stmt_has_report(s, 0)) {
            // Only comb processes with T_REPORT pin the parent island to Mode B
            tree_t clk_d[2];
            bool clk_f[2];
            int n_c = 0;
            if (vi_check_child_body_ast(s, clk_d, clk_f, &n_c, 0) && n_c == 0)
               *has_comb_report = true;
         }
         break;
      case T_BLOCK:
         if (vhdl_island_can_inline_gen_block(s))
            vi_scan_parent_worth(s, n_procs, n_children, has_comb_report,
                                 depth + 1);
         else
            (*n_children)++;
         break;
      default:
         break;
      }
   }
}

static bool vi_parent_worth_inlining(tree_t root)
{
   if (root == NULL || tree_ports(root) == 0)
      return false;
   uint32_t n_procs = 0, n_children = 0;
   bool has_comb_report = false;
   vi_scan_parent_worth(root, &n_procs, &n_children, &has_comb_report, 0);
   if (has_comb_report)
      return false;
   return n_procs > 0 || n_children > 1;
}

static inline bool vi_block_excluded_from_inline(tree_t blk)
{
   return blk != NULL
      && (svcore_is_region_root(blk)
          || svcore_is_cutout_shell(blk)
          || svcore_is_cutout_root(blk)
          || vhdl_core_block_is_cutout(blk)
          || vhdl_core_block_is_dirty_cutout(blk));
}

bool vhdl_island_is_inlined_child(tree_t block, const tree_t *ancestors,
                                  int n_ancestors)
{
   if (!vi_inline_child_enabled() || block == NULL || n_ancestors <= 0)
      return false;
   if (tree_kind(block) != T_BLOCK || tree_decls(block) == 0
       || tree_kind(tree_decl(block, 0)) != T_HIER)
      return false;
   tree_t bh = tree_decl(block, 0);
   if (tree_subkind(bh) == T_VERILOG)
      return false;
   tree_t bu = tree_ref(bh);
   if (bu == NULL || !is_design_unit(bu))
      return false;
   if (vi_block_excluded_from_inline(block))
      return false;

   tree_t child_blk = block;
   int idx = 0;
   if (ancestors[0] != NULL && tree_kind(ancestors[0]) == T_BLOCK
       && tree_decls(ancestors[0]) > 0
       && tree_kind(tree_decl(ancestors[0], 0)) == T_HIER) {
      tree_t ah = tree_decl(ancestors[0], 0);
      if (tree_subkind(ah) != T_VERILOG && tree_ref(ah) != NULL
          && tree_kind(tree_ref(ah)) == T_COMPONENT) {
         child_blk = ancestors[0];
         idx = 1;
      }
   }
   if (child_blk != block && vi_block_excluded_from_inline(child_blk))
      return false;

   if (idx >= n_ancestors)
      return false;

   tree_t cur_blk = ancestors[idx];
   const tree_t *cur_ancs = (idx + 1 < n_ancestors) ? ancestors + idx + 1 : NULL;
   const int n_cur_ancs = n_ancestors - idx - 1;

   tree_t root = cur_blk;
   int r_idx = idx;
   while (root != NULL && vhdl_island_can_inline_gen_block(root)) {
      r_idx++;
      if (r_idx >= n_ancestors)
         return false;
      root = ancestors[r_idx];
   }
   if (root == NULL || tree_kind(root) != T_BLOCK
       || tree_decls(root) == 0 || tree_kind(tree_decl(root, 0)) != T_HIER)
      return false;
   tree_t rh = tree_decl(root, 0);
   if (tree_subkind(rh) == T_VERILOG)
      return false;
   tree_t ru = tree_ref(rh);
   if (ru == NULL || (!is_design_unit(ru) && !vhdl_island_gen_block_eligible(root)))
      return false;
   if (!vi_parent_worth_inlining(root))
      return false;

   if (is_design_unit(ru) && r_idx + 1 < n_ancestors) {
      if (vhdl_island_is_inlined_child(root, ancestors + r_idx + 1,
                                       n_ancestors - r_idx - 1))
         return false;
   }

   tree_t ent_chk = NULL;
   bool is_comp_chk = false;
   if (!vi_check_child_inline(child_blk, cur_blk, cur_ancs, n_cur_ancs,
                              NULL, &ent_chk, &is_comp_chk, NULL, NULL, 0))
      return false;
   if (ent_chk != NULL && ent_chk != child_blk
       && vi_block_excluded_from_inline(ent_chk))
      return false;
   return true;
}

static void scan_ancestor_outside(vhdl_island_ctx_t *ctx, tree_t cur_blk,
                                  const tree_t *ancs, int n_ancs,
                                  tree_t exclude_blk, u32_list_t *ext_reads,
                                  sig_list_t *sigs, bool two_state, int depth)
{
   if (cur_blk == NULL || cur_blk == exclude_blk || depth > 16)
      return;

   vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);

   const int ndecls = tree_decls(cur_blk);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(cur_blk, i);
      if (tree_kind(d) == T_PSL_DECL)
         scan_psl_refs(ctx, tree_psl(d), ext_reads, sigs, 0);
      else if (tree_kind(d) == T_PROC_BODY) {
         mark_ineligible_attr_expr(ctx, sigs, d, 0);
         scan_unfused_refs(ctx, d, false, ext_reads, true, sigs, 0);
      }
      else if (tree_kind(d) == T_FUNC_BODY)
         scan_unfused_refs(ctx, d, false, ext_reads, false, sigs, 0);
   }

   const int nstmts = tree_stmts(cur_blk);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(cur_blk, i);
      if (s == exclude_blk)
         continue;
      switch (tree_kind(s)) {
      case T_BLOCK:
         {
            bool is_entity_inst = false;
            if (tree_decls(s) > 0 && tree_kind(tree_decl(s, 0)) == T_HIER) {
               tree_t unit = tree_ref(tree_decl(s, 0));
               if (unit != NULL && (is_design_unit(unit)
                                    || tree_kind(unit) == T_COMPONENT))
                  is_entity_inst = true;
            }
            if (is_entity_inst) {
               vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
               scan_child_block_uses(ctx, s, ext_reads, sigs, 0);
            }
            else if (n_ancs + 1 < VHDL_ISLAND_MAX_ANCESTORS) {
               tree_t next_ancs[VHDL_ISLAND_MAX_ANCESTORS];
               next_ancs[0] = cur_blk;
               if (n_ancs > 0)
                  memcpy(next_ancs + 1, ancs, n_ancs * sizeof(tree_t));
               scan_ancestor_outside(ctx, s, next_ancs, n_ancs + 1,
                                     exclude_blk, ext_reads, sigs, two_state,
                                     depth + 1);
               vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
            }
            else {
               vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
               scan_child_block_uses(ctx, s, ext_reads, sigs, 0);
            }
         }
         break;
      case T_PROCESS:
      case T_PSL_DIRECT:
         mark_ineligible_attr_expr(ctx, sigs, s, 0);
         scan_unfused_refs(ctx, s, false, ext_reads, true, sigs, 0);
         if (two_state)
            mark_9state_drivers(ctx, sigs, s, 0);
         break;
      default:
         break;
      }
   }
}

bool vhdl_island_psl_allowed(void)
{
   if (opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_OFF
       || !opt_get_int(OPT_ISLAND_FAST)
       || opt_get_int(OPT_DEBUG_STMTS))
      return false;

   const char *env = getenv("NVC_PSL_ISLAND");
   if (env != NULL && *env != '\0' && atoi(env) == 0)
      return false;

   const char *why = NULL;
   if (access_is_full(&why) && why != NULL
       && (strcmp(why, "--load") == 0 || strcmp(why, "--debug-stmts") == 0
           || strcmp(why, "--do") == 0 || strcmp(why, "-i") == 0))
      return false;

   return true;
}

static psl_node_t vhdl_psl_outer_async_abort(psl_node_t p)
{
   switch (psl_kind(p)) {
   case P_ABORT:
      if (psl_subkind(p) == PSL_ABORT_ASYNC)
         return psl_operand(p, 1);
      else
         return NULL;

   case P_ALWAYS:
   case P_NEVER:
   case P_ASSUME:
   case P_COVER:
   case P_CLOCKED:
      return vhdl_psl_outer_async_abort(psl_value(p));

   default:
      return NULL;
   }
}

typedef struct {
   psl_node_t top;
   bool       found;
} psl_extra_clk_t;

static void psl_extra_clk_fcall_cb(psl_node_t p, void *ctx)
{
   psl_extra_clk_t *ec = ctx;
   const int nops = psl_operands(p);
   for (int i = 0; i < nops; i++) {
      if (psl_kind(psl_operand(p, i)) == P_CLOCK_DECL)
         ec->found = true;
   }
}

static void psl_extra_clk_clocked_cb(psl_node_t p, void *ctx)
{
   psl_extra_clk_t *ec = ctx;
   if (p != ec->top)
      ec->found = true;
}

static bool vhdl_psl_has_extra_clocks(psl_node_t p, psl_node_t top)
{
   psl_extra_clk_t ec = { .top = top, .found = false };
   psl_visit_only(p, psl_extra_clk_fcall_cb, &ec, P_BUILTIN_FCALL);
   if (!ec.found)
      psl_visit_only(p, psl_extra_clk_clocked_cb, &ec, P_CLOCKED);
   return ec.found;
}

static bool extract_psl_clk_edge(const vhdl_island_ctx_t *ctx,
                                 psl_node_t clk_node,
                                 uint32_t *clk_sig_out, bool *posedge_out,
                                 uint8_t *edge_flags_out)
{
   if (clk_node == NULL || !psl_has_tree(clk_node))
      return false;

   tree_t expr = psl_tree(clk_node);
   if (tree_kind(expr) == T_PSL_FCALL) {
      psl_node_t call = tree_psl(expr);
      if (call == NULL || psl_kind(call) != P_BUILTIN_FCALL
          || psl_operands(call) != 1)
         return false;
      const psl_builtin_kind_t bk = psl_subkind(call);
      if (bk != PSL_BUILTIN_ROSE && bk != PSL_BUILTIN_FELL)
         return false;
      psl_node_t op0 = psl_operand(call, 0);
      if (psl_kind(op0) != P_HDL_EXPR)
         return false;
      tree_t rdecl = NULL;
      int path[VHDL_ISIG_MAX_DEPTH];
      uint8_t len = 0;
      if (!vhdl_island_extract_path_ctx(ctx, psl_tree(op0), &rdecl, path, &len))
         return false;
      int id = vhdl_island_lookup_leaf(ctx, rdecl, path, len);
      if (id < 0 || ctx->sigs[id].ineligible || ctx->sigs[id].is_vector
          || ctx->sigs[id].width != 1
          || (ctx->sigs[id].elem_kind != VISIG_STD_LOGIC
              && ctx->sigs[id].elem_kind != VISIG_BIT))
         return false;
      const bool pos = (bk == PSL_BUILTIN_ROSE);
      *clk_sig_out = (uint32_t)id;
      *posedge_out = pos;
      *edge_flags_out = RT_IEDGE_VHDL_EVENT | (pos ? RT_IEDGE_CLK_POSEDGE : 0u);
      return true;
   }

   if (!extract_clk_edge(ctx, expr, clk_sig_out, posedge_out, edge_flags_out))
      return false;
   if (ctx->sigs[*clk_sig_out].ineligible)
      return false;
   return true;
}

static bool check_psl_guard(check_ctx_t *c, psl_guard_t g, int depth)
{
   if (g == NULL)
      return true;
   if (depth > 64) {
      if (c->reason == NULL)
         c->reason = "psl: guard too deep";
      return false;
   }

   switch (psl_guard_kind(g)) {
   case GUARD_FALSE:
      return true;

   case GUARD_EXPR:
   case GUARD_NOT:
      {
         psl_node_t expr = psl_guard_expr(g);
         if (psl_kind(expr) != P_HDL_EXPR) {
            if (c->reason == NULL)
               c->reason = "psl: non-HDL guard expression";
            return false;
         }
         return check_expr(c, psl_tree(expr), false);
      }

   case GUARD_BINOP:
      {
         const guard_binop_t *bop = psl_guard_binop(g);
         return check_psl_guard(c, bop->left, depth + 1)
            && check_psl_guard(c, bop->right, depth + 1);
      }

   case GUARD_BOUND:
   case GUARD_NOT_BOUND:
      if (c->reason == NULL)
         c->reason = "psl: parameterized SERE guard";
      return false;

   case GUARD_ACTION:
      if (c->reason == NULL)
         c->reason = "psl: procedural action block";
      return false;

   default:
      if (c->reason == NULL)
         c->reason = "psl: unsupported guard kind";
      return false;
   }
}

static void analyze_psl(vhdl_island_ctx_t *ctx, tree_t stmt, int stmt_idx,
                        tree_t owner_blk, const tree_t *ancs, int n_ancs,
                        ident_t scope_prefix, bool two_state, psl_list_t *psls)
{
   psl_node_t p = tree_psl(stmt);
   const psl_kind_t pk = psl_kind(p);
   if (pk != P_ASSERT && pk != P_ASSUME && pk != P_COVER)
      return;   // P_FAIRNESS / P_RESTRICT are simulation no-ops

   ident_t label = tree_ident(stmt);
   vhdl_ipsl_t ip = {
      .stmt              = stmt,
      .block_stmt_idx    = stmt_idx,
      .owner_block       = owner_blk,
      .n_owner_ancestors = MIN(n_ancs, VHDL_ISLAND_MAX_ANCESTORS),
      .fused_key         = ident_prefix(scope_prefix, label, '.'),
      .label             = label,
      .psl               = p,
      .island_idx        = -1,
      .dom_idx           = -1,
   };
   if (ip.n_owner_ancestors > 0)
      memcpy(ip.owner_ancestors, ancs, ip.n_owner_ancestors * sizeof(tree_t));

   if (!vhdl_island_psl_allowed()) {
      ip.rejected = true;
      ip.reason = "psl: fusion disabled";
      APUSH(*psls, ip);
      return;
   }

   // In VHDL-2019, reject 'SIGNAL attribute in an inlined child block
   if (owner_blk != ctx->block && standard() >= STD_19) {
      ident_t sig_id = ident_prefix(label, ident_new("SIGNAL"), '$');
      const int nd = tree_decls(owner_blk);
      for (int i = 0; i < nd; i++) {
         tree_t d = tree_decl(owner_blk, i);
         if (tree_kind(d) == T_SIGNAL_DECL && tree_ident(d) == sig_id) {
            ip.rejected = true;
            ip.reason = "psl: 'SIGNAL in inlined block";
            APUSH(*psls, ip);
            return;
         }
      }
   }

   psl_node_t top = psl_value(p);
   if (top == NULL || psl_kind(top) != P_CLOCKED) {
      ip.rejected = true;
      ip.reason = "psl: unclocked directive";
      APUSH(*psls, ip);
      return;
   }

   if (vhdl_psl_outer_async_abort(top) != NULL) {
      ip.rejected = true;
      ip.reason = "psl: async_abort";
      APUSH(*psls, ip);
      return;
   }

   if (vhdl_psl_has_extra_clocks(p, top)) {
      ip.rejected = true;
      ip.reason = "psl: multiclock";
      APUSH(*psls, ip);
      return;
   }

   psl_node_t clk_node = psl_has_ref(top) ? psl_ref(top) : top;
   if (!extract_psl_clk_edge(ctx, clk_node, &ip.clk_sig, &ip.clk_posedge,
                             &ip.edge_flags)) {
      ip.rejected = true;
      ip.reason = "psl: unsupported clock";
      APUSH(*psls, ip);
      return;
   }

   psl_fsm_t *fsm = psl_fsm_new(p, label);
   if (fsm->locals.count > 0) {
      psl_fsm_free(fsm);
      ip.rejected = true;
      ip.reason = "psl: local variables";
      APUSH(*psls, ip);
      return;
   }
   if (fsm->next_id == 0 || fsm->next_id > 64) {
      psl_fsm_free(fsm);
      ip.rejected = true;
      ip.reason = "psl: >64 FSM states";
      APUSH(*psls, ip);
      return;
   }

   bool found_init = false;
   uint32_t init_id = 0;
   uint64_t strong_mask = 0;
   psl_prev_list_t prevs = AINIT;
   check_ctx_t c = {
      .ctx           = ctx,
      .two_state     = two_state,
      .allow_signals = true,
      .psl_prevs     = &prevs,
   };

   bool ok = true;
   for (fsm_state_t *s = fsm->states; s && ok; s = s->next) {
      if (s->id >= 64) {
         ok = false;
         c.reason = "psl: state id >= 64";
         break;
      }
      if (s->initial) {
         if (found_init) {
            ok = false;
            c.reason = "psl: multiple initial states";
            break;
         }
         found_init = true;
         init_id = s->id;
      }
      if (s->strong)
         strong_mask |= (UINT64_C(1) << s->id);
      if (s->guard != NULL && !check_psl_guard(&c, s->guard, 0))
         ok = false;
      for (fsm_edge_t *e = s->edges; e && ok; e = e->next) {
         if (e->kind != EDGE_NEXT) {
            ok = false;
            c.reason = "psl: epsilon edge";
            break;
         }
         if (e->guard != NULL && !check_psl_guard(&c, e->guard, 0))
            ok = false;
      }
   }

   if (ok && !found_init) {
      ok = false;
      c.reason = "psl: no initial state";
   }

   if (ok && psl_has_message(p)) {
      tree_t msg = psl_message(p);
      if (tree_kind(msg) != T_STRING && !check_str_expr(&c, msg, 0)) {
         ok = false;
         if (c.reason == NULL)
            c.reason = "psl: unsupported message expression";
      }
   }

   if (!ok) {
      psl_fsm_free(fsm);
      ACLEAR(prevs);
      ACLEAR(c.reads);
      ACLEAR(c.writes);
      ACLEAR(c.read_ranges);
      ACLEAR(c.write_ranges);
      ACLEAR(c.var_decls);
      ACLEAR(c.var_assigned);
      ACLEAR(c.var_base);
      ACLEAR(c.var_npos);
      ACLEAR(c.loop_vars);
      ACLEAR(c.active_funcs);
      ip.rejected = true;
      ip.reason = c.reason ?: "psl: ineligible expression";
      APUSH(*psls, ip);
      return;
   }

   ip.fsm = fsm;
   ip.init_id = init_id;
   ip.strong_mask = strong_mask;
   ip.reads = c.reads.items;
   ip.n_reads = c.reads.count;
   ip.prevs = prevs.items;
   ip.n_prevs = prevs.count;

   ACLEAR(c.writes);
   ACLEAR(c.read_ranges);
   ACLEAR(c.write_ranges);
   ACLEAR(c.var_decls);
   ACLEAR(c.var_assigned);
   ACLEAR(c.var_base);
   ACLEAR(c.var_npos);
   ACLEAR(c.loop_vars);
   ACLEAR(c.active_funcs);

   APUSH(*psls, ip);
}

static void collect_block_contents(vhdl_island_ctx_t *ctx, tree_t cur_blk,
                                   const tree_t *ancs, int n_ancs,
                                   ident_t cur_prefix, bool is_root,
                                   bool two_state, sig_list_t *sigs,
                                   proc_list_t *procs, psl_list_t *psls,
                                   u32_list_t *ext_reads,
                                   uint32_t *total_procs,
                                   uint32_t *total_psls)
{
   const int ndecls = tree_decls(cur_blk);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(cur_blk, i);
      if (tree_kind(d) == T_PROC_BODY)
         scan_unfused_refs(ctx, d, false, ext_reads, true, sigs, 0);
      else if (tree_kind(d) == T_FUNC_BODY)
         scan_unfused_refs(ctx, d, false, ext_reads, false, sigs, 0);
   }

   const int nstmts = tree_stmts(cur_blk);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(cur_blk, i);
      switch (tree_kind(s)) {
      case T_BLOCK:
         if (n_ancs + 1 < VHDL_ISLAND_MAX_ANCESTORS
             && vhdl_island_can_inline_gen_block(s)) {
            tree_t next_ancs[VHDL_ISLAND_MAX_ANCESTORS];
            next_ancs[0] = cur_blk;
            if (n_ancs > 0)
               memcpy(next_ancs + 1, ancs, n_ancs * sizeof(tree_t));
            int lpath[VHDL_ISIG_MAX_DEPTH];
            const int lndecls = tree_decls(s);
            for (int d_i = 0; d_i < lndecls; d_i++) {
               tree_t ld = tree_decl(s, d_i);
               if (tree_kind(ld) == T_SIGNAL_DECL) {
                  const uint32_t before_cnt = sigs->count;
                  collect_decl_leaves(s, next_ancs, n_ancs + 1, ld,
                                      tree_type(ld), lpath, 0, two_state, sigs);
                  for (uint32_t k = before_cnt; k < sigs->count; k++)
                     sigs->items[k].owner_block = s;
               }
            }
            ctx->sigs = sigs->items;
            ctx->n_sigs = sigs->count;
            ident_t child_prefix = ident_prefix(cur_prefix, tree_ident(s), '.');
            collect_block_contents(ctx, s, next_ancs, n_ancs + 1, child_prefix,
                                   false, two_state, sigs, procs, psls,
                                   ext_reads, total_procs, total_psls);
         }
         else {
            vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
            tree_t ent_blk = NULL;
            bool is_comp = false;
            vhdl_port_alias_t stack_aliases[64];
            uint32_t n_aliases = 0;
            const bool can_inline =
               !vi_block_excluded_from_inline(s)
               && vi_parent_worth_inlining(ctx->block)
               && (cur_blk == ctx->block || vhdl_island_can_inline_gen_block(cur_blk))
               && vi_check_child_inline(s, cur_blk, ancs, n_ancs, ctx,
                                        &ent_blk, &is_comp,
                                        stack_aliases, &n_aliases,
                                        ARRAY_LEN(stack_aliases))
               && (ent_blk == NULL || !vi_block_excluded_from_inline(ent_blk));
            if (can_inline) {
               // Append port aliases for this inlined child instance
               if (ctx->n_port_aliases + n_aliases > ctx->cap_port_aliases) {
                  uint32_t ncap = MAX(ctx->cap_port_aliases * 2,
                                      ctx->n_port_aliases + n_aliases);
                  ctx->port_aliases = xrealloc_array(ctx->port_aliases, ncap,
                                                     sizeof(vhdl_port_alias_t));
                  ctx->cap_port_aliases = ncap;
               }
               memcpy(ctx->port_aliases + ctx->n_port_aliases, stack_aliases,
                      n_aliases * sizeof(vhdl_port_alias_t));
               ctx->n_port_aliases += n_aliases;

               // Add any open/constant ports of ent_blk as local child signals
               int lpath[VHDL_ISIG_MAX_DEPTH];
               const int enports = tree_ports(ent_blk);
               for (int pi = 0; pi < enports; pi++) {
                  tree_t fp = tree_port(ent_blk, pi);
                  bool aliased = false;
                  for (uint32_t ai = 0; ai < n_aliases; ai++) {
                     if (stack_aliases[ai].formal_decl == fp) {
                        aliased = true;
                        break;
                     }
                  }
                  if (!aliased) {
                     const uint32_t before_cnt = sigs->count;
                     collect_decl_leaves(ent_blk, NULL, 0, fp, tree_type(fp),
                                         lpath, 0, two_state, sigs);
                     for (uint32_t k = before_cnt; k < sigs->count; k++) {
                        sigs->items[k].owner_block = ent_blk;
                        if (tree_subkind(fp) == PORT_IN)
                           sigs->items[k].has_ext_driver = true;
                     }
                  }
               }

               // Add internal T_SIGNAL_DECLs of ent_blk with owner_block = ent_blk
               const int end = tree_decls(ent_blk);
               for (int d_i = 0; d_i < end; d_i++) {
                  tree_t ld = tree_decl(ent_blk, d_i);
                  if (tree_kind(ld) == T_SIGNAL_DECL) {
                     const uint32_t before_cnt = sigs->count;
                     collect_decl_leaves(ent_blk, NULL, 0, ld, tree_type(ld),
                                         lpath, 0, two_state, sigs);
                     for (uint32_t k = before_cnt; k < sigs->count; k++)
                        sigs->items[k].owner_block = ent_blk;
                  }
               }
               ctx->sigs = sigs->items;
               ctx->n_sigs = sigs->count;

               ident_t child_prefix = ident_prefix(cur_prefix, tree_ident(s), '.');
               if (is_comp)
                  child_prefix = ident_prefix(child_prefix, tree_ident(ent_blk), '.');

               collect_block_contents(ctx, ent_blk, NULL, 0, child_prefix,
                                      false, two_state, sigs, procs, psls,
                                      ext_reads, total_procs, total_psls);
               vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
            }
            else
               scan_child_block_uses(ctx, s, ext_reads, sigs, 0);
         }
         break;

      case T_PSL_DIRECT:
         // Handled in a second pass after child blocks so directive order
         // matches create_processes (children before parent).
         break;

      case T_PROCESS:
         {
            (*total_procs)++;
            vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
            mark_ineligible_attr_expr(ctx, sigs, s, 0);
            const unsigned before = procs->count;
            analyze_process(ctx, s, is_root ? i : -1, cur_blk, ancs, n_ancs,
                            cur_prefix, two_state, procs, ext_reads);
            if (procs->count == before) {
               scan_unfused_refs(ctx, s, false, ext_reads, true, sigs, 0);
               if (two_state)
                  mark_9state_drivers(ctx, sigs, s, 0);
            }
         }
         break;

      default:
         break;
      }
   }

   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(cur_blk, i);
      if (tree_kind(s) != T_PSL_DIRECT)
         continue;
      psl_kind_t pk = psl_kind(tree_psl(s));
      if (pk == P_ASSERT || pk == P_ASSUME || pk == P_COVER)
         (*total_psls)++;
      vhdl_island_set_eval_scope(ctx, cur_blk, ancs, n_ancs);
      mark_ineligible_attr_expr(ctx, sigs, s, 0);
      analyze_psl(ctx, s, is_root ? i : -1, cur_blk, ancs, n_ancs,
                  cur_prefix, two_state, psls);
   }
   vhdl_island_set_eval_scope(ctx, ctx->block, ctx->ancestors, ctx->n_ancestors);
}

// Speculative Mode A (NVC_ISLAND_SPEC): a copy of the Mode B island ISL
// with the layout of Mode A for its std_logic, bit and boolean signals
// (packed two-state words, as vhdl_island_rebuild lays them out with
// --2state=islands) and the same bytes as Mode B for the others.  The
// leading bytes before the first signal are kept.  The copy shares the
// process lists of ISL and names its functions with a "$a" suffix.  Returns
// NULL with *REASON set when the island must stay Mode B.
vhdl_island_t *vhdl_island_new_a_variant(const vhdl_island_ctx_t *ctx,
                                         const vhdl_island_t *isl,
                                         const char **reason)
{
   assert(!isl->two_state);
   for (uint32_t k = 0; k < isl->n_comb_procs; k++) {
      if (ctx->procs[isl->comb_procs[k]].has_report) {
         // Its run flag and signal copies follow the Mode B layout
         *reason = "A1 combinational process with report statements";
         return NULL;
      }
   }

   uint32_t hdr = isl->state_bytes;
   for (uint32_t j = 0; j < isl->n_sigs; j++) {
      if (!ctx->sigs[isl->sigs[j].sig_id].is_sparse_ram)
         hdr = MIN(hdr, isl->sigs[j].a_off);
   }

   vhdl_island_t *a = xmalloc(sizeof(vhdl_island_t));
   *a = *isl;
   a->two_state = true;
   a->a_variant = NULL;
   a->a_reason = NULL;
   a->hdr_bytes = hdr;
   if (isl->eval_name != NULL)
      a->eval_name = ident_sprintf("%s$a", istr(isl->eval_name));
   a->sigs = xmalloc_array(isl->n_sigs, sizeof(vhdl_isl_sig_t));
   memcpy(a->sigs, isl->sigs, isl->n_sigs * sizeof(vhdl_isl_sig_t));
   if (isl->n_doms > 0) {
      a->doms = xmalloc_array(isl->n_doms, sizeof(vhdl_idom_t));
      memcpy(a->doms, isl->doms, isl->n_doms * sizeof(vhdl_idom_t));
      for (uint32_t d = 0; d < isl->n_doms; d++)
         a->doms[d].fn_name = ident_sprintf("%s$a",
                                            istr(isl->doms[d].fn_name));
   }

   // Held and request bytes (RT_ISLAND_SPEC_HELD_OFF), then the signals:
   // packed words for std_logic, bit and boolean (and a row clean byte per
   // row after the rows of a 2D signal), Mode B bytes for the others, then
   // for each packed signal room for its Mode B bytes while it is held
   uint32_t off = RT_ISLAND_SPEC_REQ_OFF(hdr, a->n_sigs)
      + ALIGN_UP(a->n_sigs, 8u);
   for (uint32_t j = 0; j < a->n_sigs; j++) {
      vhdl_isl_sig_t *isig = &(a->sigs[j]);
      const vhdl_isig_t *s = &(ctx->sigs[isig->sig_id]);
      if (s->is_sparse_ram)
         continue;
      isig->a_off = off;
      isig->x_off = 0;
      if (s->elem_kind == VISIG_ENUM || s->elem_kind == VISIG_INT) {
         off += ALIGN_UP(s->width * s->nelems * s->byte_size, 8u);
         continue;
      }
      const uint32_t nwords = (s->width + 63u) / 64u;
      off += nwords * s->nelems * 8u;
      isig->rt_flags &= ~RT_ISIG_STD_LOGIC9;
      isig->rt_flags |= RT_ISIG_TWO_STATE;
      if (s->is_array2d) {
         isig->rt_flags |= RT_ISIG_SPEC_ROWF;
         off += RT_ISLAND_SPEC_ROWF_BYTES(s->nelems);
      }
   }
   for (uint32_t j = 0; j < a->n_sigs; j++) {
      vhdl_isl_sig_t *isig = &(a->sigs[j]);
      const vhdl_isig_t *s = &(ctx->sigs[isig->sig_id]);
      if (!(isig->rt_flags & RT_ISIG_TWO_STATE) || s->is_sparse_ram)
         continue;
      isig->x_off = off;
      off += ALIGN_UP(s->width * s->nelems * s->byte_size, 8u);
   }
   a->state_bytes = off;

   if (isl->sparse_log_off > 0) {
      // Sparse RAMs (one copy, written through the log at commit) after
      // both halves and after the whole Mode B state, which the runtime
      // keeps in the same buffer: packed rows, row clean bytes, Mode B
      // bytes of the held rows
      const uint32_t halves =
         (a->n_doms > 0 ? 2u : 1u) * RT_ISLAND_STRIDE(a->state_bytes);
      uint32_t soff = ALIGN_UP(MAX(halves, isl->total_state_bytes), 64u);
      a->sparse_log_off = soff;
      soff += ALIGN_UP((uint32_t)sizeof(rt_island_sparse_log_t), 64u);
      for (uint32_t j = 0; j < a->n_sigs; j++) {
         vhdl_isl_sig_t *isig = &(a->sigs[j]);
         const vhdl_isig_t *s = &(ctx->sigs[isig->sig_id]);
         if (!s->is_sparse_ram)
            continue;
         isig->a_off = soff;
         isig->x_off = 0;
         if (s->elem_kind == VISIG_ENUM || s->elem_kind == VISIG_INT) {
            soff += ALIGN_UP(s->width * s->nelems * s->byte_size, 64u);
            continue;
         }
         const uint32_t nwords = (s->width + 63u) / 64u;
         const uint32_t rows = nwords * s->nelems * 8u
            + RT_ISLAND_SPEC_ROWF_BYTES(s->nelems);
         isig->x_off = soff + rows;
         isig->rt_flags &= ~RT_ISIG_STD_LOGIC9;
         isig->rt_flags |= RT_ISIG_TWO_STATE | RT_ISIG_SPEC_ROWF;
         soff += ALIGN_UP(rows + s->width * s->nelems, 64u);
      }
      a->total_state_bytes = ALIGN_UP(soff, 64u);
   }
   return a;
}

void vhdl_island_free_a_variant(vhdl_island_t *a)
{
   if (a == NULL)
      return;
   free(a->sigs);
   free(a->doms);
   free(a);
}

static void free_ctx_islands(vhdl_island_ctx_t *ctx)
{
   for (uint32_t i = 0; i < ctx->n_islands; i++) {
      vhdl_island_t *isl = &(ctx->islands[i]);
      vhdl_island_free_a_variant(isl->a_variant);
      free(isl->sigs);
      free(isl->comb_procs);
      free(isl->psl_idxs);
      for (uint32_t d = 0; d < isl->n_doms; d++) {
         free(isl->doms[d].proc_idxs);
         free(isl->doms[d].write_isl_sigs);
         free(isl->doms[d].psl_idxs);
      }
      free(isl->doms);
   }
   free(ctx->islands);
   ctx->islands = NULL;
   ctx->n_islands = 0;
}

static void vi_add_reason(const char **why, unsigned *n, const char *r)
{
   if (r == NULL)
      return;
   for (unsigned i = 0; i < *n; i++) {
      if (why[i] == r || strcmp(why[i], r) == 0)
         return;
   }
   if (*n < 8)
      why[(*n)++] = r;
}

void vhdl_island_mark_a_blocks(vhdl_island_ctx_t *ctx,
                               const vhdl_island_ctx_t *trial)
{
   for (uint32_t i = 0; i < ctx->n_procs; i++) {
      vhdl_iproc_t *p = &(ctx->procs[i]);
      p->a_block = NULL;
      if (p->rejected || p->island_idx < 0)
         continue;

      const vhdl_iproc_t *q = NULL;
      for (uint32_t k = 0; trial != NULL && k < trial->n_procs; k++) {
         if (trial->procs[k].fused_key == p->fused_key) {
            q = &(trial->procs[k]);
            break;
         }
      }
      if (q != NULL) {
         if (q->rejected || q->island_idx < 0)
            p->a_block = q->reason ? q->reason : "unknown";
         continue;
      }

      p->a_block = trial == NULL
         ? "A1 no signal of the block is Mode A" : "not analysed in Mode A";
      for (uint32_t k = 0; trial != NULL && k < trial->n_notes; k++) {
         if (trial->notes[k].key == p->fused_key) {
            p->a_block = trial->notes[k].reason;
            break;
         }
      }
   }
}

void vhdl_island_dump_summary(const vhdl_island_ctx_t *ctx)
{
   if (ctx == NULL || !opt_get_int(OPT_DUMP_ISLANDS)
       || (ctx->total_procs == 0 && ctx->total_psls == 0))
      return;

   uint32_t n_live = 0;
   for (uint32_t i = 0; i < ctx->n_procs; i++) {
      if (!ctx->procs[i].rejected && ctx->procs[i].island_idx >= 0)
         n_live++;
   }

   uint32_t n_live_psl = 0;
   for (uint32_t i = 0; i < ctx->n_psls; i++) {
      if (!ctx->psls[i].rejected && ctx->psls[i].island_idx >= 0)
         n_live_psl++;
   }

   uint32_t total_state = 0, two_cnt = 0;
   for (uint32_t i = 0; i < ctx->n_islands; i++) {
      total_state += ctx->islands[i].state_bytes;
      for (uint32_t j = 0; j < ctx->islands[i].n_sigs; j++) {
         if (ctx->sigs[ctx->islands[i].sigs[j].sig_id].two_state)
            two_cnt++;
      }
   }
   printf("VHDL_ISLAND_ELAB: %s islands=%u fused_procs=%u/%u "
          "sigs=%u state_bytes=%u two_state=%u psl=%u/%u\n",
          istr(ctx->scope_prefix), ctx->n_islands, n_live, ctx->total_procs,
          ctx->n_sigs, total_state, two_cnt, n_live_psl, ctx->total_psls);
   // Per-process and per-island reasons.  REJECT lines give the first thing
   // that kept a process out of an island.  In Mode B the block is also
   // analysed and lowered as Mode A (vhdl_island_mark_a_blocks), and an
   // ABLOCK line gives the reason a fused process would not be fused in
   // Mode A; an island with such a process has no Mode A variant.  Codes
   // A1..A8 and L1..L7 are Mode A gaps, the rest applies to both modes.
   for (uint32_t i = 0; i < ctx->n_notes; i++)
      printf("VHDL_ISLAND_REJECT: %s reason=%s\n",
             ctx->notes[i].key ? istr(ctx->notes[i].key) : "?",
             ctx->notes[i].reason);
   for (uint32_t i = 0; i < ctx->n_procs; i++) {
      const vhdl_iproc_t *p = &(ctx->procs[i]);
      if (p->rejected || p->island_idx < 0)
         printf("VHDL_ISLAND_REJECT: %s reason=%s\n", istr(p->fused_key),
                p->reason ? p->reason : "unknown");
      else if (p->a_block != NULL)
         printf("VHDL_ISLAND_ABLOCK: %s block=%s\n", istr(p->fused_key),
                p->a_block);
   }
   for (uint32_t i = 0; i < ctx->n_psls; i++) {
      const vhdl_ipsl_t *p = &(ctx->psls[i]);
      if (p->rejected || p->island_idx < 0)
         printf("VHDL_ISLAND_PSL_REJECT: %s reason=%s\n", istr(p->fused_key),
                p->reason ? p->reason : "unknown");
   }
   for (uint32_t i = 0; i < ctx->n_islands; i++) {
      const vhdl_island_t *isl = &(ctx->islands[i]);
      const char *why[8];
      unsigned nwhy = 0;
      uint32_t np = isl->n_comb_procs;
      if (isl->sparse_log_off > 0)
         why[nwhy++] = "A1 sparse RAM";
      for (uint32_t k = 0; k < isl->n_comb_procs; k++)
         vi_add_reason(why, &nwhy, ctx->procs[isl->comb_procs[k]].a_block);
      for (uint32_t d = 0; d < isl->n_doms; d++) {
         np += isl->doms[d].n_procs;
         for (uint32_t k = 0; k < isl->doms[d].n_procs; k++)
            vi_add_reason(why, &nwhy,
                          ctx->procs[isl->doms[d].proc_idxs[k]].a_block);
      }
      if (opt_get_int(OPT_ISLAND_SPEC) && !isl->two_state) {
         // Speculative Mode A: the variant that was actually lowered
         nwhy = 0;
         if (isl->a_variant == NULL)
            why[nwhy++] = isl->a_reason ? isl->a_reason : "unknown";
      }
      printf("VHDL_ISLAND_INFO: %s island=%u procs=%u mode=%c a_variant=%s",
             istr(ctx->scope_prefix), isl->id, np,
             isl->two_state ? 'A' : 'B', nwhy == 0 ? "yes" : "no");
      if (isl->n_psl > 0)
         printf(" psl=%u", isl->n_psl);
      for (unsigned k = 0; k < nwhy; k++)
         printf("%s%s", k == 0 ? " reason=" : "; ", why[k]);
      printf("\n");
   }
}

void vhdl_island_rebuild(vhdl_island_ctx_t *ctx)
{
   if (ctx == NULL)
      return;

   free_ctx_islands(ctx);

   const bool two_state = ctx->two_state;
   sig_list_t sigs = {
      .items = ctx->sigs,
      .count = ctx->n_sigs,
      .limit = ctx->n_sigs,
   };
   proc_list_t procs = {
      .items = ctx->procs,
      .count = ctx->n_procs,
      .limit = ctx->n_procs,
   };

   for (uint32_t i = 0; i < ctx->n_sigs; i++) {
      ctx->sigs[i].has_ext_driver = ctx->sigs[i].base_has_ext_driver;
      ctx->sigs[i].has_9state_driver = ctx->sigs[i].base_has_9state_driver;
      ctx->sigs[i].ext_read = ctx->sigs[i].base_ext_read;
      ctx->sigs[i].is_sparse_ram = ctx->sigs[i].base_is_sparse_ram;
      ctx->sigs[i].driver_proc = -1;
   }

   for (uint32_t i = 0; i < ctx->n_procs; i++) {
      ctx->procs[i].island_idx = -1;
      ctx->procs[i].dom_idx = -1;
   }
   for (uint32_t i = 0; i < ctx->n_psls; i++) {
      ctx->psls[i].island_idx = -1;
      ctx->psls[i].dom_idx = -1;
      ctx->psls[i].psl_idx = 0;
      ctx->psls[i].mask_off = 0;
   }
   if (ctx->n_block_stmts > 0)
      memset(ctx->stmt_fused, 0, (size_t)ctx->n_block_stmts * sizeof(bool));

   u32_list_t ext_reads = AINIT;
   for (uint32_t i = 0; i < ctx->base_n_ext_read_sigs; i++)
      APUSH(ext_reads, ctx->ext_read_sigs[i]);
   free(ctx->ext_read_sigs);
   ctx->ext_read_sigs = NULL;
   ctx->n_ext_read_sigs = 0;

   // Pre-mark external drivers from any already-rejected processes (e.g.
   // processes rejected during MIR lowering) before conflict checks.
   for (unsigned i = 0; i < procs.count; i++) {
      if (!procs.items[i].rejected)
         continue;
      for (uint32_t j = 0; j < procs.items[i].n_writes; j++)
         sigs.items[procs.items[i].writes[j]].has_ext_driver = true;
   }

   // Iteratively resolve multi-driver conflicts (allowing pairwise-disjoint
   // constant-bit/slice writers of the same vector signal)
   int *driver_count LOCAL = xcalloc_array(MAX(1u, ctx->n_sigs), sizeof(int));
   bool changed = true;
   while (changed) {
      changed = false;
      memset(driver_count, 0, ctx->n_sigs * sizeof(int));
      for (unsigned i = 0; i < procs.count; i++) {
         if (procs.items[i].rejected)
            continue;
         for (uint32_t j = 0; j < procs.items[i].n_writes; j++)
            driver_count[procs.items[i].writes[j]]++;
      }
      for (unsigned i = 0; i < procs.count; i++) {
         vhdl_iproc_t *p = &(procs.items[i]);
         if (p->rejected)
            continue;
         bool conflict = false;
         const char *cr = "conflict";
         for (uint32_t j = 0; j < p->n_writes; j++) {
            const uint32_t sid = p->writes[j];
            if (sigs.items[sid].has_ext_driver || sigs.items[sid].ineligible) {
               conflict = true;
               cr = sigs.items[sid].ineligible
                  ? "conflict: written signal is ineligible (attribute use)"
                  : "conflict: written signal has an outside driver";
               break;
            }
            if (sigs.items[sid].is_sparse_ram
                && (p->kind != VIPROC_FF || driver_count[sid] > 1
                    || sigs.items[sid].is_ancestor_sig
                    || sigs.items[sid].has_whole_write)) {
               conflict = true;
               cr = "conflict: sparse RAM written outside a single FF process";
               break;
            }
            if (driver_count[sid] > 1) {
               if (!sigs.items[sid].is_vector) {
                  conflict = true;
                  cr = "conflict: scalar signal with several drivers";
                  break;
               }
               for (unsigned k = 0; k < procs.count; k++) {
                  if (k == i || procs.items[k].rejected)
                     continue;
                  bool k_writes = false;
                  for (uint32_t kw = 0; kw < procs.items[k].n_writes; kw++) {
                     if (procs.items[k].writes[kw] == sid) {
                        k_writes = true;
                        break;
                     }
                  }
                  if (k_writes
                      && procs_have_write_conflict(p, &(procs.items[k]), sid)) {
                     conflict = true;
                     cr = "conflict: overlapping writes of a vector signal";
                     break;
                  }
               }
               if (conflict)
                  break;
            }
         }
         bool read_9state = false;
         for (uint32_t j = 0; j < p->n_reads && !conflict; j++) {
            const uint32_t rsid = p->reads[j];
            if (sigs.items[rsid].ineligible) {
               conflict = true;
               cr = "conflict: read signal is ineligible (attribute use)";
            }
            else if (sigs.items[rsid].is_sparse_ram
                     && (sigs.items[rsid].has_ext_driver
                         || sigs.items[rsid].is_ancestor_sig
                         || driver_count[rsid] == 0)) {
               conflict = true;
               cr = "conflict: sparse RAM read without a unique FF writer";
            }
            else if (two_state && sigs.items[rsid].has_9state_driver) {
               conflict = true;
               read_9state = true;
               cr = "A4 reads a signal driven by a non-01 literal";
            }
         }
         if (conflict) {
            p->rejected = true;
            if (p->reason == NULL)
               p->reason = cr;
            changed = true;
            for (uint32_t j = 0; j < p->n_writes; j++)
               sigs.items[p->writes[j]].has_ext_driver = true;
            if (read_9state && p->kind == VIPROC_COMB) {
               for (uint32_t j = 0; j < p->n_writes; j++)
                  sigs.items[p->writes[j]].has_9state_driver = true;
            }
         }
      }
   }

   // Tarjan SCC on remaining comb processes to reject cycles & topo-sort DAG
   u32_list_t comb_idxs = AINIT;
   for (unsigned i = 0; i < procs.count; i++) {
      if (!procs.items[i].rejected && procs.items[i].kind == VIPROC_COMB)
         APUSH(comb_idxs, i);
   }

   u32_list_t topo_comb_procs = AINIT;
   if (comb_idxs.count > 0) {
      const uint32_t nc = comb_idxs.count;
      u32_list_t *writers_comb LOCAL = xcalloc_array(ctx->n_sigs,
                                                     sizeof(u32_list_t));
      for (uint32_t c = 0; c < nc; c++) {
         const vhdl_iproc_t *p = &(procs.items[comb_idxs.items[c]]);
         for (uint32_t j = 0; j < p->n_writes; j++)
            APUSH(writers_comb[p->writes[j]], c);
      }

      bool **adj LOCAL = xcalloc_array(nc, sizeof(bool *));
      for (uint32_t c = 0; c < nc; c++)
         adj[c] = xcalloc_array(nc, sizeof(bool));

      for (uint32_t c = 0; c < nc; c++) {
         const vhdl_iproc_t *p = &(procs.items[comb_idxs.items[c]]);
         for (uint32_t j = 0; j < p->n_reads; j++) {
            const uint32_t sid = p->reads[j];
            const u32_list_t *wl = &(writers_comb[sid]);
            for (unsigned wi = 0; wi < wl->count; wi++) {
               const uint32_t w = wl->items[wi];
               const vhdl_iproc_t *pw = &(procs.items[comb_idxs.items[w]]);
               // A process reading its own output is not a loop: it reads
               // the value of the current delta from a shadow copy
               if (w != c && proc_reads_overlap_writes(p, pw, sid))
                  adj[c][w] = true;  // c depends on w: visit w first
            }
         }
      }
      for (uint32_t s = 0; s < ctx->n_sigs; s++)
         ACLEAR(writers_comb[s]);

      scc_state_t st = {
         .index    = xcalloc_array(nc, sizeof(uint32_t)),
         .lowlink  = xcalloc_array(nc, sizeof(uint32_t)),
         .on_stack = xcalloc_array(nc, sizeof(bool)),
         .stack    = xmalloc_array(nc, sizeof(uint32_t)),
         .adj      = adj,
         .n        = nc,
         .in_cycle = xcalloc_array(nc, sizeof(bool)),
         .topo     = xmalloc_array(nc, sizeof(uint32_t)),
      };
      for (uint32_t c = 0; c < nc; c++) {
         if (st.index[c] == 0)
            tarjan_dfs(&st, c);
      }
      // The processes of a combinational loop stay in the island: a
      // process that runs after the writer of a signal it reads loads the
      // value of the current delta cycle from a copy taken when the island
      // function starts (see vi_emit_self_shadow)
      (void)st.in_cycle;
      for (uint32_t i = 0; i < st.topo_n; i++) {
         uint32_t c = st.topo[i];
         if (!procs.items[comb_idxs.items[c]].rejected)
            APUSH(topo_comb_procs, comb_idxs.items[c]);
      }

      for (uint32_t c = 0; c < nc; c++)
         free(adj[c]);
      free(st.index);
      free(st.lowlink);
      free(st.on_stack);
      free(st.stack);
      free(st.in_cycle);
      free(st.topo);
   }
   ACLEAR(comb_idxs);

   // If any rejected process wrote a signal also written by a surviving process
   // (e.g. disjoint slice writers where one half was ejected in SCC), eject
   // remaining writers of that signal so the island cannot partially clobber it.
   bool cascade = true;
   while (cascade) {
      cascade = false;
      for (unsigned i = 0; i < procs.count; i++) {
         if (!procs.items[i].rejected)
            continue;
         for (uint32_t j = 0; j < procs.items[i].n_writes; j++)
            sigs.items[procs.items[i].writes[j]].has_ext_driver = true;
      }
      for (unsigned i = 0; i < procs.count; i++) {
         vhdl_iproc_t *p = &(procs.items[i]);
         if (p->rejected)
            continue;
         for (uint32_t j = 0; j < p->n_writes; j++) {
            if (sigs.items[p->writes[j]].has_ext_driver) {
               p->rejected = true;
               p->reason = "cascade: shares a written signal with an ejected process";
               cascade = true;
               break;
            }
         }
         if (p->rejected)
            continue;
         for (uint32_t j = 0; j < p->n_reads; j++) {
            const uint32_t rsid = p->reads[j];
            if (sigs.items[rsid].is_sparse_ram
                && sigs.items[rsid].has_ext_driver) {
               p->rejected = true;
               p->reason = "cascade: reads a sparse RAM whose writer was ejected";
               cascade = true;
               break;
            }
         }
      }
   }

   // Prune init-only processes that do not co-write any signal with a live
   // non-init-only process: a sole-driver constant process runs once at delta 0
   // and never wakes again, so fusing it gives zero runtime benefit while
   // adding init_done checks, ext_out flushes, and state footprint.
   bool *has_active_writer LOCAL = xcalloc_array(MAX(1u, ctx->n_sigs),
                                                 sizeof(bool));
   for (unsigned i = 0; i < procs.count; i++) {
      const vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected || p->is_init_only)
         continue;
      for (uint32_t j = 0; j < p->n_writes; j++)
         has_active_writer[p->writes[j]] = true;
   }
   for (unsigned i = 0; i < procs.count; i++) {
      vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected || !p->is_init_only)
         continue;
      bool co_writes = false;
      for (uint32_t j = 0; j < p->n_writes; j++) {
         if (has_active_writer[p->writes[j]]) {
            co_writes = true;
            break;
         }
      }
      if (!co_writes) {
         p->rejected = true;
         p->reason = "prune: init-only sole driver";
         for (uint32_t j = 0; j < p->n_writes; j++)
            sigs.items[p->writes[j]].has_ext_driver = true;
      }
   }

   // Record reads of rejected processes as ext_reads so boundary signals stay visible
   for (unsigned i = 0; i < procs.count; i++) {
      if (procs.items[i].rejected) {
         const vhdl_iproc_t *rp = &(procs.items[i]);
         vhdl_island_set_eval_scope(ctx, rp->owner_block, rp->owner_ancestors,
                                    rp->n_owner_ancestors);
         scan_unfused_refs(ctx, rp->stmt, false, &ext_reads, false, &sigs, 0);
      }
   }
   vhdl_island_set_eval_scope(ctx, ctx->block, ctx->ancestors, ctx->n_ancestors);

   // Record unique driver for accepted processes
   memset(driver_count, 0, ctx->n_sigs * sizeof(int));
   for (unsigned i = 0; i < procs.count; i++) {
      const vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected)
         continue;
      for (uint32_t j = 0; j < p->n_writes; j++) {
         const uint32_t sid = p->writes[j];
         ctx->sigs[sid].driver_proc = (int)i;
         driver_count[sid]++;
      }
   }

   // Prune leaf combinational output muxes whose writes have no internal
   // consumers and whose reads pull >= 3 wide (>= 64 B total) private external
   // inputs into an island: fusing them inflates island state and wakes the
   // whole island on external RAM/bus reads for zero internal dataflow gain.
   uint32_t *sig_readers LOCAL = xcalloc_array(MAX(1u, ctx->n_sigs),
                                               sizeof(uint32_t));
   for (unsigned i = 0; i < procs.count; i++) {
      const vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected)
         continue;
      for (uint32_t j = 0; j < p->n_reads; j++)
         sig_readers[p->reads[j]]++;
   }
   for (uint32_t i = 0; i < ctx->n_psls; i++) {
      const vhdl_ipsl_t *psl = &(ctx->psls[i]);
      if (psl->rejected)
         continue;
      for (uint32_t j = 0; j < psl->n_reads; j++)
         sig_readers[psl->reads[j]]++;
   }
   for (unsigned i = 0; i < procs.count; i++) {
      vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected || p->kind != VIPROC_COMB || p->is_init_only
          || p->n_writes == 0 || p->n_writes >= VHDL_ISLAND_PRUNE_KEEP_WRITES)
         continue;
      bool leaf_out = true;
      for (uint32_t j = 0; j < p->n_writes; j++) {
         const uint32_t sid = p->writes[j];
         if (driver_count[sid] != 1 || sig_readers[sid] != 0) {
            leaf_out = false;
            break;
         }
      }
      if (!leaf_out)
         continue;
      uint32_t int_reads = 0;
      uint32_t priv_ext_cnt = 0;
      uint64_t priv_ext_bytes = 0;
      for (uint32_t j = 0; j < p->n_reads; j++) {
         const uint32_t rsid = p->reads[j];
         if (driver_count[rsid] > 0)
            int_reads++;
         else if (sig_readers[rsid] == 1) {
            const vhdl_isig_t *s = &(ctx->sigs[rsid]);
            priv_ext_cnt++;
            priv_ext_bytes += (uint64_t)s->width * s->nelems * s->byte_size;
         }
      }
      if (int_reads == 1u && priv_ext_cnt >= 3u && priv_ext_bytes >= 64u) {
         p->rejected = true;
         p->reason = "prune: leaf comb mux with wide private external inputs";
         for (uint32_t j = 0; j < p->n_writes; j++) {
            const uint32_t sid = p->writes[j];
            ctx->sigs[sid].driver_proc = -1;
            driver_count[sid] = 0;
            sigs.items[sid].has_ext_driver = true;
         }
         vhdl_island_set_eval_scope(ctx, p->owner_block, p->owner_ancestors,
                                    p->n_owner_ancestors);
         scan_unfused_refs(ctx, p->stmt, false, &ext_reads, false, &sigs, 0);
      }
   }
   vhdl_island_set_eval_scope(ctx, ctx->block, ctx->ancestors, ctx->n_ancestors);

   // Promote medium (>128-bit) local single-FF-writer 2D arrays without
   // whole-array writes to sparse-row RAMs to avoid double-buffering and
   // whole-array memcmp/memcpy at commit time.
   if (!two_state) {
      for (uint32_t sid = 0; sid < ctx->n_sigs; sid++) {
         vhdl_isig_t *s = &(ctx->sigs[sid]);
         if (s->is_array2d && !s->is_sparse_ram && !s->has_whole_write
             && s->byte_size == 1 && !s->is_port && !s->is_ancestor_sig
             && !s->has_ext_driver && !s->ineligible
             && driver_count[sid] == 1 && s->driver_proc >= 0
             && procs.items[s->driver_proc].kind == VIPROC_FF
             && (uint64_t)s->width * s->nelems > 128u) {
            s->is_sparse_ram = true;
         }
      }
   }

   // Validate surviving PSL directives against final signal flags
   uint32_t n_live_psl = 0;
   for (uint32_t i = 0; i < ctx->n_psls; i++) {
      vhdl_ipsl_t *psl = &(ctx->psls[i]);
      if (!psl->rejected) {
         if (sigs.items[psl->clk_sig].ineligible) {
            psl->rejected = true;
            psl->reason = "psl: clock signal ineligible";
         }
         else {
            for (uint32_t j = 0; j < psl->n_reads; j++) {
               const uint32_t rsid = psl->reads[j];
               if (sigs.items[rsid].ineligible) {
                  psl->rejected = true;
                  psl->reason = "psl: read signal ineligible";
                  break;
               }
               if (sigs.items[rsid].is_sparse_ram) {
                  psl->rejected = true;
                  psl->reason = "psl: reads sparse RAM";
                  break;
               }
               if (two_state && sigs.items[rsid].has_9state_driver) {
                  psl->rejected = true;
                  psl->reason = "psl: reads 9-state signal in Mode A";
                  break;
               }
            }
         }
      }
      if (psl->rejected) {
         vhdl_island_set_eval_scope(ctx, psl->owner_block, psl->owner_ancestors,
                                    psl->n_owner_ancestors);
         scan_psl_refs(ctx, psl->psl, &ext_reads, &sigs, 0);
      }
      else
         n_live_psl++;
   }
   vhdl_island_set_eval_scope(ctx, ctx->block, ctx->ancestors, ctx->n_ancestors);

   // Count surviving accepted processes
   uint32_t n_live = 0;
   for (unsigned i = 0; i < procs.count; i++) {
      if (!procs.items[i].rejected)
         n_live++;
   }

   if (n_live == 0 && n_live_psl == 0) {
      ACLEAR(topo_comb_procs);
      ctx->ext_read_sigs = ext_reads.items;
      ctx->n_ext_read_sigs = ext_reads.count;
      return;
   }

   // Union-Find over live processes and live PSL directives connected by
   // shared internal signals and clock domains
   const uint32_t uf_n = procs.count + ctx->n_psls;
   uint32_t *uf_parent LOCAL = xmalloc_array(MAX(1u, uf_n), sizeof(uint32_t));
   for (uint32_t i = 0; i < uf_n; i++)
      uf_parent[i] = i;

   int *sig_first_user LOCAL = xmalloc_array(ctx->n_sigs, sizeof(int));
   for (uint32_t i = 0; i < ctx->n_sigs; i++)
      sig_first_user[i] = -1;

   for (unsigned i = 0; i < procs.count; i++) {
      const vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected)
         continue;
      for (uint32_t j = 0; j < p->n_writes; j++) {
         const uint32_t sid = p->writes[j];
         if (sig_first_user[sid] < 0)
            sig_first_user[sid] = (int)i;
         else
            union_nodes(uf_parent, (uint32_t)sig_first_user[sid], i);
      }
      for (uint32_t j = 0; j < p->n_reads; j++) {
         const uint32_t sid = p->reads[j];
         if (ctx->sigs[sid].driver_proc >= 0) {
            if (sig_first_user[sid] < 0)
               sig_first_user[sid] = (int)i;
            else
               union_nodes(uf_parent, (uint32_t)sig_first_user[sid], i);
         }
      }
   }

   // Coalesce same-clock/reset-domain FF processes in this block into one island
   for (unsigned i = 0; i < procs.count; i++) {
      const vhdl_iproc_t *pi = &(procs.items[i]);
      if (pi->rejected || pi->kind != VIPROC_FF)
         continue;
      for (unsigned j = i + 1; j < procs.count; j++) {
         const vhdl_iproc_t *pj = &(procs.items[j]);
         if (pj->rejected || pj->kind != VIPROC_FF)
            continue;
         if (pi->clk_sig == pj->clk_sig && pi->rst_sig == pj->rst_sig
             && pi->clk_posedge == pj->clk_posedge
             && pi->rst_posedge == pj->rst_posedge
             && pi->edge_flags == pj->edge_flags) {
            union_nodes(uf_parent, i, j);
            break;
         }
      }
   }

   // Attach live PSL directives to islands driving signals they read, and
   // coalesce same-clock PSL directives with matching FF domains / each other
   for (uint32_t pi = 0; pi < ctx->n_psls; pi++) {
      const vhdl_ipsl_t *psl = &(ctx->psls[pi]);
      if (psl->rejected)
         continue;
      const uint32_t u = procs.count + pi;
      for (uint32_t j = 0; j < psl->n_reads; j++) {
         const uint32_t sid = psl->reads[j];
         if (ctx->sigs[sid].driver_proc >= 0)
            union_nodes(uf_parent, (uint32_t)ctx->sigs[sid].driver_proc, u);
      }
      for (unsigned i = 0; i < procs.count; i++) {
         const vhdl_iproc_t *p = &(procs.items[i]);
         if (p->rejected || p->kind != VIPROC_FF)
            continue;
         if (p->clk_sig == psl->clk_sig && p->rst_sig < 0
             && p->clk_posedge == psl->clk_posedge
             && p->edge_flags == psl->edge_flags) {
            union_nodes(uf_parent, i, u);
            break;
         }
      }
      for (uint32_t pj = pi + 1; pj < ctx->n_psls; pj++) {
         const vhdl_ipsl_t *psl2 = &(ctx->psls[pj]);
         if (psl2->rejected)
            continue;
         if (psl->clk_sig == psl2->clk_sig
             && psl->clk_posedge == psl2->clk_posedge
             && psl->edge_flags == psl2->edge_flags) {
            union_nodes(uf_parent, u, procs.count + pj);
            break;
         }
      }
   }

   // Prune unprofitable combinational-only islands with zero internal
   // producer->consumer dataflow edges: running such an island costs input
   // syncing and output commits on top of what the process did.  Keep one
   // that writes many signals (a process assigning every field of record
   // outputs on each run): the island commits only the outputs that
   // change, where the process schedules a transaction for each of them.
   uint32_t *root_comb_cnt LOCAL = xcalloc_array(MAX(1u, uf_n), sizeof(uint32_t));
   uint32_t *root_non_init_comb_cnt LOCAL = xcalloc_array(MAX(1u, uf_n), sizeof(uint32_t));
   uint32_t *root_ff_cnt LOCAL = xcalloc_array(MAX(1u, uf_n), sizeof(uint32_t));
   uint32_t *root_psl_cnt LOCAL = xcalloc_array(MAX(1u, uf_n), sizeof(uint32_t));
   uint32_t *root_writes LOCAL = xcalloc_array(MAX(1u, uf_n), sizeof(uint32_t));
   bool *root_has_comb_edge LOCAL = xcalloc_array(MAX(1u, uf_n), sizeof(bool));
   for (unsigned i = 0; i < procs.count; i++) {
      if (procs.items[i].rejected)
         continue;
      uint32_t r = find_root(uf_parent, i);
      if (procs.items[i].kind == VIPROC_FF)
         root_ff_cnt[r]++;
      else {
         root_comb_cnt[r]++;
         if (!procs.items[i].is_init_only)
            root_non_init_comb_cnt[r]++;
      }
      if (!procs.items[i].is_init_only)
         root_writes[r] += procs.items[i].n_writes;
   }
   for (uint32_t pi = 0; pi < ctx->n_psls; pi++) {
      if (ctx->psls[pi].rejected)
         continue;
      uint32_t r = find_root(uf_parent, procs.count + pi);
      root_psl_cnt[r]++;
   }
   for (unsigned i = 0; i < procs.count; i++) {
      const vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected || p->kind != VIPROC_COMB || p->is_init_only)
         continue;
      uint32_t r = find_root(uf_parent, i);
      if (root_ff_cnt[r] > 0 || root_psl_cnt[r] > 0 || root_has_comb_edge[r])
         continue;
      for (uint32_t j = 0; j < p->n_reads; j++) {
         int dp = ctx->sigs[p->reads[j]].driver_proc;
         if (dp >= 0 && (unsigned)dp != i && !procs.items[dp].rejected
             && !procs.items[dp].is_init_only
             && find_root(uf_parent, (uint32_t)dp) == r) {
            root_has_comb_edge[r] = true;
            break;
         }
      }
   }
   for (unsigned i = 0; i < procs.count; i++) {
      vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected)
         continue;
      uint32_t r = find_root(uf_parent, i);
      if (root_ff_cnt[r] == 0 && root_psl_cnt[r] == 0
          && (root_non_init_comb_cnt[r] == 0
              || ((root_non_init_comb_cnt[r] == 1 || !root_has_comb_edge[r])
                  && root_writes[r] < VHDL_ISLAND_PRUNE_KEEP_WRITES))) {
         p->rejected = true;
         p->reason = root_non_init_comb_cnt[r] == 0
            ? "prune: init-only island"
            : "prune: comb-only island without internal dataflow";

         n_live--;
         for (uint32_t j = 0; j < p->n_writes; j++) {
            ctx->sigs[p->writes[j]].driver_proc = -1;
            sigs.items[p->writes[j]].has_ext_driver = true;
         }
         vhdl_island_set_eval_scope(ctx, p->owner_block, p->owner_ancestors,
                                    p->n_owner_ancestors);
         scan_unfused_refs(ctx, p->stmt, false, &ext_reads, false, &sigs, 0);
      }
   }
   bool prune_cascade = true;
   while (prune_cascade) {
      prune_cascade = false;
      for (unsigned i = 0; i < procs.count; i++) {
         vhdl_iproc_t *p = &(procs.items[i]);
         if (p->rejected)
            continue;
         for (uint32_t j = 0; j < p->n_writes; j++) {
            if (sigs.items[p->writes[j]].has_ext_driver) {
               p->rejected = true;
               p->reason = "cascade: writes a signal of a pruned process";
               n_live--;
               prune_cascade = true;
               for (uint32_t k = 0; k < p->n_writes; k++) {
                  ctx->sigs[p->writes[k]].driver_proc = -1;
                  sigs.items[p->writes[k]].has_ext_driver = true;
               }
               vhdl_island_set_eval_scope(ctx, p->owner_block,
                                          p->owner_ancestors,
                                          p->n_owner_ancestors);
               scan_unfused_refs(ctx, p->stmt, false, &ext_reads, false, &sigs, 0);
               break;
            }
         }
      }
   }
   vhdl_island_set_eval_scope(ctx, ctx->block, ctx->ancestors, ctx->n_ancestors);

   if (n_live == 0 && n_live_psl == 0) {
      ACLEAR(topo_comb_procs);
      ctx->ext_read_sigs = ext_reads.items;
      ctx->n_ext_read_sigs = ext_reads.count;
      return;
   }

   // Map UF roots to island indices
   int *root_to_isl LOCAL = xmalloc_array(MAX(1u, uf_n), sizeof(int));
   for (uint32_t i = 0; i < uf_n; i++)
      root_to_isl[i] = -1;

   island_list_t islands = AINIT;
   for (unsigned i = 0; i < procs.count; i++) {
      vhdl_iproc_t *p = &(procs.items[i]);
      if (p->rejected)
         continue;
      uint32_t r = find_root(uf_parent, i);
      if (root_to_isl[r] < 0) {
         vhdl_island_t isl = {
            .id        = islands.count,
            .two_state = two_state,
         };
         root_to_isl[r] = (int)islands.count;
         APUSH(islands, isl);
      }
      p->island_idx = root_to_isl[r];
      if (p->block_stmt_idx >= 0)
         ctx->stmt_fused[p->block_stmt_idx] = true;
   }
   for (uint32_t pi = 0; pi < ctx->n_psls; pi++) {
      vhdl_ipsl_t *psl = &(ctx->psls[pi]);
      if (psl->rejected)
         continue;
      uint32_t r = find_root(uf_parent, procs.count + pi);
      if (root_to_isl[r] < 0) {
         vhdl_island_t isl = {
            .id        = islands.count,
            .two_state = two_state,
         };
         root_to_isl[r] = (int)islands.count;
         APUSH(islands, isl);
      }
      psl->island_idx = root_to_isl[r];
      if (psl->block_stmt_idx >= 0)
         ctx->stmt_fused[psl->block_stmt_idx] = true;
   }

   // Populate per-island signals, topo-sorted comb procs, and FF domains
   int32_t *gid_to_loc LOCAL = xmalloc_array(ctx->n_sigs, sizeof(int32_t));
   for (uint32_t i = 0; i < ctx->n_sigs; i++)
      gid_to_loc[i] = -1;

   enum {
      LOC_COMB_READ    = 1u << 0,
      LOC_COMB_WRITTEN = 1u << 1,
      LOC_FF_READ      = 1u << 2,
      LOC_FF_WRITTEN   = 1u << 3,
      LOC_USED_EDGE    = 1u << 4,
      LOC_USED_CLK     = 1u << 5,
      LOC_USED_RST     = 1u << 6,
      LOC_BODY_READ    = 1u << 7,
   };

   for (uint32_t ii = 0; ii < islands.count; ii++) {
      vhdl_island_t *isl = &(islands.items[ii]);
      u32_list_t isl_sig_ids = AINIT;
      u32_list_t isl_comb = AINIT;
      u32_list_t isl_psls = AINIT;
      A(vhdl_idom_t) doms = AINIT;

      for (unsigned k = 0; k < topo_comb_procs.count; k++) {
         uint32_t pi = topo_comb_procs.items[k];
         if (procs.items[pi].island_idx == (int)ii)
            APUSH(isl_comb, pi);
      }

      for (uint32_t pi = 0; pi < ctx->n_psls; pi++) {
         const vhdl_ipsl_t *psl = &(ctx->psls[pi]);
         if (psl->island_idx != (int)ii)
            continue;
         APUSH(isl_psls, pi);
         push_unique_u32(&isl_sig_ids, psl->clk_sig);
         for (uint32_t j = 0; j < psl->n_reads; j++)
            push_unique_u32(&isl_sig_ids, psl->reads[j]);
      }

      for (unsigned i = 0; i < procs.count; i++) {
         const vhdl_iproc_t *p = &(procs.items[i]);
         if (p->island_idx != (int)ii)
            continue;
         for (uint32_t j = 0; j < p->n_reads; j++)
            push_unique_u32(&isl_sig_ids, p->reads[j]);
         for (uint32_t j = 0; j < p->n_writes; j++)
            push_unique_u32(&isl_sig_ids, p->writes[j]);
         if (p->kind == VIPROC_FF) {
            push_unique_u32(&isl_sig_ids, p->clk_sig);
            if (p->rst_sig >= 0)
               push_unique_u32(&isl_sig_ids, (uint32_t)p->rst_sig);
         }
      }

      vhdl_isl_sig_t *isl_sigs = xcalloc_array(isl_sig_ids.count,
                                               sizeof(vhdl_isl_sig_t));
      uint8_t *loc_flags LOCAL = xcalloc_array(isl_sig_ids.count,
                                               sizeof(uint8_t));

      for (unsigned j = 0; j < isl_sig_ids.count; j++) {
         const uint32_t gid = isl_sig_ids.items[j];
         gid_to_loc[gid] = (int32_t)j;
         isl_sigs[j].sig_id = gid;
         isl_sigs[j].b_off = UINT32_MAX;
      }

      for (unsigned i = 0; i < procs.count; i++) {
         vhdl_iproc_t *p = &(procs.items[i]);
         if (p->island_idx != (int)ii)
            continue;
         for (uint32_t j = 0; j < p->n_reads; j++) {
            const int32_t loc = gid_to_loc[p->reads[j]];
            assert(loc >= 0);
            loc_flags[loc] |= (p->kind == VIPROC_COMB)
               ? LOC_COMB_READ : LOC_FF_READ;
            if (p->kind == VIPROC_FF && j < p->n_body_reads)
               loc_flags[loc] |= LOC_BODY_READ;
         }
         // A combinational process that may warn runs on every event on
         // its sensitivity list, also on a signal it does not read
         // (vi_emit_report_guard): the island must wake for it like for a
         // signal a combinational process reads, and the change byte lets
         // the guard skip it when it did not change
         for (uint32_t j = 0; p->kind == VIPROC_COMB
                 && (p->has_report || p->has_warn) && j < p->n_evt_sigs; j++) {
            const int32_t loc = gid_to_loc[p->evt_sigs[j]];
            if (loc >= 0)
               loc_flags[loc] |= LOC_COMB_READ;
         }
         for (uint32_t j = 0; j < p->n_writes; j++) {
            const int32_t loc = gid_to_loc[p->writes[j]];
            assert(loc >= 0);
            loc_flags[loc] |= (p->kind == VIPROC_COMB)
               ? LOC_COMB_WRITTEN : LOC_FF_WRITTEN;
         }

         if (p->kind == VIPROC_FF) {
            const int32_t clk_l = gid_to_loc[p->clk_sig];
            const int32_t rst_l = (p->rst_sig >= 0)
               ? gid_to_loc[p->rst_sig] : -1;
            assert(clk_l >= 0);
            loc_flags[clk_l] |= LOC_USED_EDGE | LOC_USED_CLK;
            if (rst_l >= 0)
               loc_flags[rst_l] |= LOC_USED_EDGE | LOC_USED_RST;

            int found = -1;
            for (unsigned d = 0; d < doms.count; d++) {
               const vhdl_idom_t *dm = &(doms.items[d]);
               if (dm->clk_isl_sig == (uint32_t)clk_l
                   && dm->rst_isl_sig == rst_l
                   && dm->clk_posedge == p->clk_posedge
                   && dm->rst_posedge == p->rst_posedge
                   && dm->edge_flags == p->edge_flags) {
                  found = (int)d;
                  break;
               }
            }
            if (found < 0) {
               vhdl_idom_t dm = {
                  .clk_isl_sig = (uint32_t)clk_l,
                  .rst_isl_sig = rst_l,
                  .clk_posedge = p->clk_posedge,
                  .rst_posedge = p->rst_posedge,
                  .edge_flags  = p->edge_flags,
                  .fn_name     = ident_sprintf("%s.$vhdl_island_ff_%u_%u",
                                               istr(ctx->scope_prefix), ii,
                                               (unsigned)doms.count),
               };
               found = (int)doms.count;
               APUSH(doms, dm);
            }
            p->dom_idx = found;
            vhdl_idom_t *dm = &(doms.items[found]);

            dm->proc_idxs = xrealloc_array(dm->proc_idxs, dm->n_procs + 1,
                                           sizeof(uint32_t));
            dm->proc_idxs[dm->n_procs++] = i;

            for (uint32_t j = 0; j < p->n_writes; j++) {
               const uint32_t w_isl = (uint32_t)gid_to_loc[p->writes[j]];
               bool seen = false;
               for (uint32_t k = 0; k < dm->n_write_sigs; k++) {
                  if (dm->write_isl_sigs[k] == w_isl) {
                     seen = true;
                     break;
                  }
               }
               if (!seen) {
                  dm->write_isl_sigs = xrealloc_array(dm->write_isl_sigs,
                                                      dm->n_write_sigs + 1,
                                                      sizeof(uint32_t));
                  dm->write_isl_sigs[dm->n_write_sigs++] = w_isl;
               }
            }
         }
      }

      for (unsigned k = 0; k < isl_psls.count; k++) {
         const uint32_t pi = isl_psls.items[k];
         vhdl_ipsl_t *psl = &(ctx->psls[pi]);
         const int32_t clk_l = gid_to_loc[psl->clk_sig];
         assert(clk_l >= 0);
         loc_flags[clk_l] |= LOC_USED_EDGE | LOC_USED_CLK;
         for (uint32_t j = 0; j < psl->n_reads; j++) {
            const int32_t loc = gid_to_loc[psl->reads[j]];
            assert(loc >= 0);
            loc_flags[loc] |= LOC_FF_READ | LOC_BODY_READ;
         }

         int found = -1;
         for (unsigned d = 0; d < doms.count; d++) {
            const vhdl_idom_t *dm = &(doms.items[d]);
            if (dm->clk_isl_sig == (uint32_t)clk_l
                && dm->rst_isl_sig < 0
                && dm->clk_posedge == psl->clk_posedge
                && dm->edge_flags == psl->edge_flags) {
               found = (int)d;
               break;
            }
         }
         if (found < 0) {
            vhdl_idom_t dm = {
               .clk_isl_sig = (uint32_t)clk_l,
               .rst_isl_sig = -1,
               .clk_posedge = psl->clk_posedge,
               .rst_posedge = false,
               .edge_flags  = psl->edge_flags,
               .fn_name     = ident_sprintf("%s.$vhdl_island_ff_%u_%u",
                                            istr(ctx->scope_prefix), ii,
                                            (unsigned)doms.count),
            };
            found = (int)doms.count;
            APUSH(doms, dm);
         }
         psl->dom_idx = found;
         vhdl_idom_t *dm = &(doms.items[found]);
         dm->psl_idxs = xrealloc_array(dm->psl_idxs, dm->n_psl + 1,
                                       sizeof(uint32_t));
         dm->psl_idxs[dm->n_psl++] = pi;
      }

      // Combinational processes of a VHDL island only run when a signal
      // they read changed (see RT_ISLAND_ACT_BYTES in rt/island.h)
      isl->has_act = isl_comb.count > 0;
      uint32_t off = isl->has_act ? RT_ISLAND_ACT_BYTES(isl_sig_ids.count) : 0;
      for (unsigned k = 0; k < isl_comb.count; k++) {
         if (procs.items[isl_comb.items[k]].is_init_only) {
            isl->has_init_only = true;
            isl->init_done_off = off;
            off += 8;
            break;
         }
      }
      // Run flag and copies of the sensitivity signals of combinational
      // processes with report statements or warnings, compared on each
      // call.  They come before the signals so that the speculative Mode
      // A layout keeps them (vhdl_island_new_a_variant): a process that
      // ran in Mode A clears its run flag (vi_build_comb_unit).
      for (unsigned k = 0; k < isl_comb.count; k++) {
         vhdl_iproc_t *p = &(procs.items[isl_comb.items[k]]);
         if (!p->has_report && !p->has_warn)
            continue;
         free(p->evt_copy_off);
         free(p->evt_copy_bytes);
         const uint32_t n = MAX(1u, p->n_evt_sigs);
         p->evt_copy_off = xmalloc_array(n, sizeof(uint32_t));
         p->evt_copy_bytes = xmalloc_array(n, sizeof(uint32_t));
         p->evt_flag_off = off;
         off += 8;
         for (uint32_t i = 0; i < p->n_evt_sigs; i++) {
            const vhdl_isig_t *s = &(ctx->sigs[p->evt_sigs[i]]);
            uint32_t nbytes = 0;
            if (s->is_sparse_ram)
               nbytes = 0;   // The lowering ejects the process
            else if (p->evt_part_bytes[i] > 0)
               nbytes = p->evt_part_bytes[i];
            else if (s->two_state)
               nbytes = (s->width + 63u) / 64u * s->nelems * 8u;
            else
               nbytes = ALIGN_UP(s->width * s->nelems * s->byte_size, 8u);
            p->evt_copy_off[i] = off;
            p->evt_copy_bytes[i] = nbytes;
            off += ALIGN_UP(nbytes, 8u);
         }
      }

      // Fused PSL C-cone header: island ptr, strong-liveness bitwords, and
      // per-directive uint64_t active FSM state masks + fixed-width prev slots.
      // Placed before signals so Mode A/B share identical offsets in hdr_bytes.
      if (isl_psls.count > 0) {
         off = ALIGN_UP(off, 8u);
         isl->psl_hdr_off = off;
         isl->psl_ptr_off = off;
         off += 8u;
         bool any_strong = false, any_prev = false;
         for (unsigned k = 0; k < isl_psls.count; k++) {
            const vhdl_ipsl_t *psl = &(ctx->psls[isl_psls.items[k]]);
            if (psl->strong_mask != 0)
               any_strong = true;
            if (psl->n_prevs > 0)
               any_prev = true;
         }
         if (any_strong) {
            isl->psl_strong_off = off;
            isl->psl_strong_nwords = (isl_psls.count + 63u) / 64u;
            off += isl->psl_strong_nwords * 8u;
         }
         for (unsigned k = 0; k < isl_psls.count; k++) {
            vhdl_ipsl_t *psl = &(ctx->psls[isl_psls.items[k]]);
            psl->psl_idx = k;
            psl->mask_off = off;
            off += 8u;
            for (uint32_t pvi = 0; pvi < psl->n_prevs; pvi++) {
               vhdl_ipsl_prev_t *pv = &(psl->prevs[pvi]);
               pv->slot_off = off;
               pv->slot_stride = ALIGN_UP(pv->width * pv->byte_size, 8u);
               pv->slot_bytes = pv->cycles * pv->slot_stride;
               off += pv->slot_bytes;
            }
         }
         isl->psl_hdr_bytes = off - isl->psl_hdr_off;
         if (any_prev)
            isl->psl_init_name = ident_sprintf("%s.$vhdl_island_psl_init_%u",
                                               istr(ctx->scope_prefix), ii);
      }

      bool has_sparse = false;
      for (unsigned j = 0; j < isl_sig_ids.count; j++) {
         const uint32_t gid = isl_sig_ids.items[j];
         const vhdl_isig_t *s = &(ctx->sigs[gid]);
         if (s->is_sparse_ram) {
            has_sparse = true;
            continue;
         }

         isl_sigs[j].a_off = off;
         if (s->two_state) {
            const uint32_t nwords = (s->width + 63u) / 64u;
            off += nwords * s->nelems * 8u;
         }
         else {
            const uint32_t nbytes = s->width * s->nelems * s->byte_size;
            off += ALIGN_UP(nbytes, 8u);
         }
      }
      isl->state_bytes = off;
      if (has_sparse) {
         const uint32_t stride = RT_ISLAND_STRIDE(off);
         uint32_t soff = (doms.count > 0 ? 2u : 1u) * stride;
         isl->sparse_log_off = soff;
         soff += ALIGN_UP((uint32_t)sizeof(rt_island_sparse_log_t), 64u);
         for (unsigned j = 0; j < isl_sig_ids.count; j++) {
            const uint32_t gid = isl_sig_ids.items[j];
            const vhdl_isig_t *s = &(ctx->sigs[gid]);
            if (!s->is_sparse_ram)
               continue;
            isl_sigs[j].a_off = soff;
            const uint32_t nbytes = s->width * s->nelems * s->byte_size;
            soff += ALIGN_UP(nbytes, 64u);
         }
         isl->total_state_bytes = ALIGN_UP(soff, 64u);
      }
      else {
         isl->sparse_log_off = 0;
         isl->total_state_bytes = 0;
      }

      for (unsigned j = 0; j < isl_sig_ids.count; j++) {
         const uint32_t gid = isl_sig_ids.items[j];
         const vhdl_isig_t *s = &(ctx->sigs[gid]);
         const uint8_t lf = loc_flags[j];
         uint32_t f = (s->two_state ? RT_ISIG_TWO_STATE : RT_ISIG_STD_LOGIC9)
            | RT_ISIG_VHDL;
         if (s->is_sparse_ram)
            f |= RT_ISIG_SPARSE_RAM;
         if (s->elem_kind == VISIG_STD_LOGIC)
            f |= RT_ISIG_STD_LOGIC_ELEM;
         if (lf & LOC_COMB_READ)
            f |= RT_ISIG_COMB_READ;
         // A sparse RAM is written through its log: its readers always run
         if ((lf & LOC_COMB_READ) && isl->has_act && !s->is_sparse_ram)
            f |= RT_ISIG_ACT;
         if (lf & LOC_COMB_WRITTEN)
            f |= RT_ISIG_COMB_WRITTEN;
         if (lf & LOC_FF_WRITTEN)
            f |= RT_ISIG_FF_WRITTEN;

         const bool is_driven_here = !!(lf & (LOC_COMB_WRITTEN | LOC_FF_WRITTEN));
         const bool edge_here = !!(lf & LOC_USED_EDGE);
         // A signal used only as a flip-flop clock is sampled through the
         // domain clock watch which reads the raw signal, so the island's
         // local copy is never loaded and needs no input watch.  The reset
         // value is loaded by the domain function and keeps its watch.
         const bool clk_only = !is_driven_here && (lf & LOC_USED_CLK)
            && !(lf & (LOC_USED_RST | LOC_COMB_READ | LOC_BODY_READ));
         if ((!is_driven_here || edge_here) && !clk_only)
            f |= RT_ISIG_IN;

         const bool is_port_out = s->is_port
            && (s->port_mode == PORT_OUT || s->port_mode == PORT_BUFFER
                || s->port_mode == PORT_INOUT);
         if (is_driven_here
             && (is_port_out || s->is_ancestor_sig || s->child_read
                 || s->ext_read || edge_here))
            f |= RT_ISIG_OUT;

         isl_sigs[j].rt_flags = f;
         gid_to_loc[gid] = -1;
      }

      isl->sigs = isl_sigs;
      isl->n_sigs = isl_sig_ids.count;
      ACLEAR(isl_sig_ids);
      isl->comb_procs = isl_comb.items;
      isl->n_comb_procs = isl_comb.count;
      if (isl->n_comb_procs > 0)
         isl->eval_name = ident_sprintf("%s.$vhdl_island_comb_%u",
                                        istr(ctx->scope_prefix), ii);
      isl->doms = doms.items;
      isl->n_doms = doms.count;
      isl->psl_idxs = isl_psls.items;
      isl->n_psl = isl_psls.count;
   }

   ACLEAR(topo_comb_procs);

   ctx->islands = islands.items;
   ctx->n_islands = islands.count;
   ctx->ext_read_sigs = ext_reads.items;
   ctx->n_ext_read_sigs = ext_reads.count;
}

vhdl_island_ctx_t *vhdl_island_analyze(tree_t block, const tree_t *ancestors,
                                       int n_ancestors, ident_t scope_prefix)
{
   return vhdl_island_analyze_mode(block, ancestors, n_ancestors, scope_prefix,
                                   opt_get_int(OPT_TWO_STATE)
                                   >= TWO_STATE_ISLANDS);
}

vhdl_island_ctx_t *vhdl_island_analyze_mode(tree_t block,
                                            const tree_t *ancestors,
                                            int n_ancestors,
                                            ident_t scope_prefix,
                                            bool two_state)
{
   if (n_ancestors > VHDL_ISLAND_MAX_ANCESTORS)
      n_ancestors = VHDL_ISLAND_MAX_ANCESTORS;

   sig_list_t sigs = AINIT;
   int path[VHDL_ISIG_MAX_DEPTH];

   const int nports = tree_ports(block);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(block, i);
      if (tree_class(p) == C_SIGNAL)
         collect_decl_leaves(block, ancestors, n_ancestors, p, tree_type(p),
                             path, 0, two_state, &sigs);
   }

   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(block, i);
      if (tree_kind(d) == T_SIGNAL_DECL)
         collect_decl_leaves(block, ancestors, n_ancestors, d, tree_type(d),
                             path, 0, two_state, &sigs);
      else if (tree_kind(d) == T_IMPLICIT_SIGNAL) {
         // Implicit attributes like 'delayed/'stable/'quiet invalidate target
         for (uint32_t j = 0; j < sigs.count; j++) {
            if (tree_ident(sigs.items[j].decl) != NULL
                && ident_starts_with(tree_ident(d), tree_ident(sigs.items[j].decl)))
               sigs.items[j].ineligible = true;
         }
      }
   }

   const bool is_gen_block = vhdl_island_gen_block_eligible(block);
   int arch_idx = -1;
   if (is_gen_block && n_ancestors > 0) {
      for (int a = 0; a < n_ancestors; a++) {
         tree_t anc = ancestors[a];
         if (anc == NULL || tree_kind(anc) != T_BLOCK)
            break;
         bool anc_is_du = false;
         if (tree_decls(anc) > 0 && tree_kind(tree_decl(anc, 0)) == T_HIER) {
            tree_t ah = tree_decl(anc, 0);
            if (tree_subkind(ah) == T_VERILOG)
               break;
            tree_t au = tree_ref(ah);
            if (au != NULL && (is_design_unit(au) || tree_kind(au) == T_COMPONENT))
               anc_is_du = true;
         }
         const uint32_t prev_cnt = sigs.count;
         const tree_t *a_ancs = (a + 1 < n_ancestors) ? ancestors + a + 1 : NULL;
         const int a_nancs = n_ancestors - a - 1;
         const int ap = tree_ports(anc);
         for (int i = 0; i < ap; i++) {
            tree_t p = tree_port(anc, i);
            if (tree_class(p) == C_SIGNAL)
               collect_decl_leaves(anc, a_ancs, a_nancs, p, tree_type(p),
                                   path, 0, two_state, &sigs);
         }
         const int ad = tree_decls(anc);
         for (int i = 0; i < ad; i++) {
            tree_t d = tree_decl(anc, i);
            if (tree_kind(d) == T_SIGNAL_DECL)
               collect_decl_leaves(anc, a_ancs, a_nancs, d, tree_type(d),
                                   path, 0, two_state, &sigs);
            else if (tree_kind(d) == T_IMPLICIT_SIGNAL) {
               for (uint32_t j = prev_cnt; j < sigs.count; j++) {
                  if (tree_ident(sigs.items[j].decl) != NULL
                      && ident_starts_with(tree_ident(d),
                                           tree_ident(sigs.items[j].decl)))
                     sigs.items[j].ineligible = true;
               }
            }
         }
         for (uint32_t j = prev_cnt; j < sigs.count; j++) {
            sigs.items[j].is_ancestor_sig = true;
            if (sigs.items[j].is_port && sigs.items[j].port_mode == PORT_IN)
               sigs.items[j].has_ext_driver = true;
         }
         arch_idx = a;
         if (anc_is_du)
            break;
      }
   }

   const int nstmts = tree_stmts(block);
   uint32_t total_procs = 0;
   for (int i = 0; i < nstmts; i++) {
      if (tree_kind(tree_stmt(block, i)) == T_PROCESS)
         total_procs++;
   }

   if (sigs.count == 0) {
      if (opt_get_int(OPT_DUMP_ISLANDS) && total_procs > 0)
         printf("VHDL_ISLAND_ELAB: %s islands=0 fused_procs=0/%u "
                "sigs=0 state_bytes=0 two_state=0\n",
                istr(scope_prefix), total_procs);
      ACLEAR(sigs);
      return NULL;
   }

   vhdl_island_ctx_t *ctx = xcalloc(sizeof(vhdl_island_ctx_t));
   ctx->block = block;
   ctx->n_ancestors = n_ancestors;
   if (n_ancestors > 0)
      memcpy(ctx->ancestors, ancestors, n_ancestors * sizeof(tree_t));
   vhdl_island_set_eval_scope(ctx, block, ancestors, n_ancestors);
   ctx->scope_prefix = scope_prefix;
   ctx->sigs = sigs.items;
   ctx->n_sigs = sigs.count;
   ctx->n_block_stmts = nstmts;
   ctx->stmt_fused = xcalloc_array(MAX(1, nstmts), sizeof(bool));
   ctx->two_state = two_state;

   u32_list_t ext_reads = AINIT;
   proc_list_t procs = AINIT;
   psl_list_t psls = AINIT;
   total_procs = 0;
   uint32_t total_psls = 0;

   collect_block_contents(ctx, block, ancestors, n_ancestors, scope_prefix,
                          true, two_state, &sigs, &procs, &psls, &ext_reads,
                          &total_procs, &total_psls);
   ctx->sigs = sigs.items;
   ctx->n_sigs = sigs.count;

   if (is_gen_block && arch_idx >= 0) {
      const tree_t *a_ancs = (arch_idx + 1 < n_ancestors)
         ? ancestors + arch_idx + 1 : NULL;
      const int a_nancs = n_ancestors - arch_idx - 1;
      scan_ancestor_outside(ctx, ancestors[arch_idx], a_ancs, a_nancs,
                            block, &ext_reads, &sigs, two_state, 0);
      vhdl_island_set_eval_scope(ctx, ctx->block, ctx->ancestors,
                                 ctx->n_ancestors);
   }

   ctx->total_procs = total_procs;
   ctx->total_psls = total_psls;
   ctx->procs = procs.items;
   ctx->n_procs = procs.count;
   ctx->psls = psls.items;
   ctx->n_psls = psls.count;
   ctx->ext_read_sigs = ext_reads.items;
   ctx->n_ext_read_sigs = ext_reads.count;
   ctx->base_n_ext_read_sigs = ext_reads.count;
   for (uint32_t i = 0; i < ctx->n_sigs; i++) {
      ctx->sigs[i].base_has_ext_driver = ctx->sigs[i].has_ext_driver;
      ctx->sigs[i].base_has_9state_driver = ctx->sigs[i].has_9state_driver;
      ctx->sigs[i].base_ext_read = ctx->sigs[i].ext_read;
   }

   vhdl_island_rebuild(ctx);
   return ctx;
}

void vhdl_island_ctx_free(vhdl_island_ctx_t *ctx)
{
   if (ctx == NULL)
      return;

   // Each deferred Mode A function holds a reference (vi_lazy_defer) and
   // drops it once lowered; the owner's call is the last one
   if (atomic_fetch_add(&(ctx->refs), -1) > 0)
      return;

   for (uint32_t i = 0; i < ctx->n_procs; i++) {
      free(ctx->procs[i].reads);
      free(ctx->procs[i].writes);
      free(ctx->procs[i].read_ranges);
      free(ctx->procs[i].write_ranges);
      free(ctx->procs[i].evt_sigs);
      free(ctx->procs[i].evt_part_off);
      free(ctx->procs[i].evt_part_bytes);
      free(ctx->procs[i].evt_copy_off);
      free(ctx->procs[i].evt_copy_bytes);
   }
   free(ctx->procs);

   for (uint32_t i = 0; i < ctx->n_psls; i++) {
      if (ctx->psls[i].fsm != NULL)
         psl_fsm_free(ctx->psls[i].fsm);
      free(ctx->psls[i].reads);
      free(ctx->psls[i].prevs);
   }
   free(ctx->psls);

   free_ctx_islands(ctx);
   free(ctx->sigs);
   free(ctx->port_aliases);
   free(ctx->var_defs);
   free(ctx->ext_read_sigs);
   free(ctx->stmt_fused);
   free(ctx->notes);
   free(ctx);
}

bool vhdl_island_stmt_fused(const vhdl_island_ctx_t *ctx, int stmt_idx)
{
   if (ctx == NULL || stmt_idx < 0 || stmt_idx >= ctx->n_block_stmts)
      return false;
   return ctx->stmt_fused[stmt_idx];
}
