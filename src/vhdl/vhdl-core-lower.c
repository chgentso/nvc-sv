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
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "svcore/core-ir.h"
#include "svcore/core-rt.h"
#include "tree.h"
#include "type.h"
#include "vhdl/vhdl-core-lower.h"
#include "vhdl/vhdl-island.h"
#include "vhdl/vhdl-util.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VC_MAX_WIDTH        4096u
#define VC_MAX_LOOP_ITERS   1024
#define VC_MAX_CALL_DEPTH   16

////////////////////////////////////////////////////////////////////////////////
// Public Enable & MIR Registration Helper

bool vhdl_core_is_enabled(cover_data_t *cover)
{
   const int eng = opt_get_int(OPT_VHDL_ENGINE);
   return (eng == VHDL_ENGINE_CORE || eng == VHDL_ENGINE_AUTO)
      && opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER
      && opt_get_int(OPT_ISLAND_FAST)
      && cover == NULL
      && !opt_get_int(OPT_DEBUG_STMTS)
      && !access_is_full(NULL);
}

ident_t vhdl_core_reg_helper_sym(ident_t root_name)
{
   return ident_prefix(root_name, ident_new("$core_reg"), '\0');
}

void vhdl_core_emit_reg_helper(core_region_t *r, mir_context_t *mc)
{
   assert(r != NULL && mc != NULL);

   size_t desc_size = 0;
   void *desc_blob = NULL;
   if (r->desc_blob != NULL) {
      desc_blob = r->desc_blob;
      desc_size = r->desc_size;
      r->desc_blob = NULL;
      r->desc_size = 0;
   }
   else
      desc_blob = svcore_build_desc(r, &desc_size);

   ident_t sym = vhdl_core_reg_helper_sym(r->root_name);
   mir_unit_t *mu = mir_unit_new(mc, sym, tree_to_object(r->root_block),
                                 MIR_UNIT_FUNCTION, NULL);
   mir_type_t t_byte = mir_int_type(mu, 0, 255);
   mir_type_t t_ptr = mir_pointer_type(mu, t_byte);
   mir_type_t t_offset = mir_offset_type(mu);

   mir_set_result(mu, t_ptr);

   const size_t pad_size = MAX((desc_size + 7u) & ~(size_t)7u, 1u);
   mir_type_t t_desc = mir_carray_type(mu, pad_size, t_byte);
   mir_value_t desc_ptr = mir_build_address_of(
      mu, mir_const_bytes(mu, t_desc, desc_blob, desc_size));
   free(desc_blob);

   mir_value_t reg_args[2] = {
      desc_ptr,
      mir_const(mu, t_offset, (int64_t)desc_size),
   };
   mir_value_t reg = mir_build_fcall(mu, ident_new("__svcore_register"),
                                     t_ptr, MIR_NULL_STAMP, reg_args, 2);
   mir_build_return(mu, reg);

   mir_optimise(mu, MIR_PASS_O0);
   mir_put_unit(mc, mu);
}

////////////////////////////////////////////////////////////////////////////////
// Core IR Builder Helpers

static inline uint64_t vc_mask64(uint32_t w)
{
   return w >= 64u ? UINT64_MAX : (w == 0 ? 0 : (UINT64_C(1) << w) - 1u);
}

static int32_t vc_add_net(core_region_t *r, uint32_t width, bool is_signed,
                          bool is_two_state, uint32_t flags, tree_t block,
                          ident_t hier_name)
{
   const int32_t id = (int32_t)r->nets.count;
   core_net_t net = {
      .id           = id,
      .width        = width,
      .is_signed    = is_signed,
      .is_two_state = is_two_state,
      .flags        = flags,
      .block        = block,
      .hier_name    = hier_name,
      .alias_to     = -1,
      .driver_v     = -1,
      .init_v       = -1,
      .rd_vert      = -1,
   };
   APUSH(r->nets, net);
   return id;
}

static int32_t vc_add_vert(core_region_t *r, core_op_t op, uint32_t width,
                           bool is_signed, bool is_two_state)
{
   const int32_t id = (int32_t)r->verts.count;
   core_vert_t v = {
      .id           = id,
      .op           = op,
      .width        = width,
      .is_signed    = is_signed ? 1 : 0,
      .is_two_state = is_two_state ? 1 : 0,
      .a            = -1,
      .b            = -1,
      .c            = -1,
      .aux_id       = -1,
   };
   APUSH(r->verts, v);
   if (op == CORE_OP_CONST)
      r->n_const_verts++;
   else if (op == CORE_OP_NET_RD)
      r->n_net_rd_verts++;
   else if (op == CORE_OP_MEM_RD)
      r->n_mem_rd_verts++;
   else
      r->n_expr_verts++;
   return id;
}

static int32_t vc_const_u64(core_region_t *r, uint32_t width, bool is_signed,
                            bool is_two_state, uint64_t a, uint64_t b)
{
   const uint32_t nw = core_nwords(width);
   const int32_t vid = vc_add_vert(r, CORE_OP_CONST, width, is_signed,
                                   is_two_state || b == 0);
   core_vert_t *v = &(r->verts.items[vid]);
   v->const_off = r->const_a.count;
   v->const_nwords = nw;
   for (uint32_t w = 0; w < nw; w++) {
      const uint32_t bits = (w == nw - 1u) ? ((width - 1u) % 64u) + 1u : 64u;
      const uint64_t wm = vc_mask64(bits);
      uint64_t wa = (w == 0) ? (a & wm) : 0;
      uint64_t wb = (w == 0) ? (b & wm) : 0;
      if (is_two_state) {
         wa &= ~wb;
         wb = 0;
      }
      APUSH(r->const_a, wa);
      APUSH(r->const_b, wb);
   }
   return vid;
}

static int32_t vc_const_words(core_region_t *r, uint32_t width, bool is_signed,
                              bool is_two_state, const uint64_t *aw,
                              const uint64_t *bw, uint32_t nw)
{
   bool any_b = false;
   if (!is_two_state && bw != NULL) {
      for (uint32_t w = 0; w < nw; w++)
         if (bw[w] != 0) { any_b = true; break; }
   }
   const int32_t vid = vc_add_vert(r, CORE_OP_CONST, width, is_signed,
                                   is_two_state || !any_b);
   core_vert_t *v = &(r->verts.items[vid]);
   v->const_off = r->const_a.count;
   v->const_nwords = nw;
   for (uint32_t w = 0; w < nw; w++) {
      const uint32_t bits = (w == nw - 1u) ? ((width - 1u) % 64u) + 1u : 64u;
      const uint64_t wm = vc_mask64(bits);
      uint64_t a = (aw != NULL ? aw[w] : 0) & wm;
      uint64_t b = (!is_two_state && bw != NULL ? bw[w] : 0) & wm;
      if (is_two_state) { a &= ~b; b = 0; }
      APUSH(r->const_a, a);
      APUSH(r->const_b, b);
   }
   return vid;
}

static int32_t vc_net_rd(core_region_t *r, int32_t nid)
{
   nid = core_net_find(r, nid);
   core_net_t *net = &(r->nets.items[nid]);
   if (net->rd_vert >= 0)
      return net->rd_vert;
   const int32_t vid = vc_add_vert(r, CORE_OP_NET_RD, net->width,
                                   net->is_signed, net->is_two_state);
   r->verts.items[vid].a = nid;
   r->nets.items[nid].rd_vert = vid;
   return vid;
}

static int32_t vc_unary(core_region_t *r, core_op_t op, uint32_t width,
                        bool is_signed, bool is_two_state, int32_t a)
{
   const int32_t vid = vc_add_vert(r, op, width, is_signed, is_two_state);
   r->verts.items[vid].a = a;
   return vid;
}

static int32_t vc_binary(core_region_t *r, core_op_t op, uint32_t width,
                         bool is_signed, bool is_two_state,
                         int32_t a, int32_t b)
{
   const int32_t vid = vc_add_vert(r, op, width, is_signed, is_two_state);
   r->verts.items[vid].a = a;
   r->verts.items[vid].b = b;
   return vid;
}

static int32_t vc_mux(core_region_t *r, int32_t cond, int32_t t_v, int32_t f_v,
                      uint32_t width, bool is_signed, bool is_two_state)
{
   const int32_t vid = vc_add_vert(r, CORE_OP_MUX_IF, width, is_signed,
                                   is_two_state);
   r->verts.items[vid].a = cond;
   r->verts.items[vid].b = t_v;
   r->verts.items[vid].c = f_v;
   return vid;
}

static int32_t vc_extract(core_region_t *r, int32_t src, uint32_t lo,
                          uint32_t width)
{
   const core_vert_t *sv = &(r->verts.items[src]);
   if (lo == 0 && width == sv->width)
      return src;
   const int32_t vid = vc_add_vert(r, CORE_OP_EXTRACT, width, false,
                                   sv->is_two_state != 0);
   r->verts.items[vid].a = src;
   r->verts.items[vid].bit_lo = lo;
   return vid;
}

static int32_t vc_resize(core_region_t *r, int32_t src, uint32_t dst_w,
                         bool is_signed)
{
   const core_vert_t *sv = &(r->verts.items[src]);
   if (sv->width == dst_w)
      return src;
   if (sv->width > dst_w)
      return vc_extract(r, src, 0, dst_w);
   return vc_unary(r, is_signed ? CORE_OP_SEXT : CORE_OP_ZEXT, dst_w,
                   is_signed, sv->is_two_state != 0, src);
}

static int32_t vc_part_insert(core_region_t *r, int32_t base, uint32_t lo,
                              uint32_t w, int32_t val)
{
   const core_vert_t *bv = &(r->verts.items[base]);
   const core_vert_t *vv = &(r->verts.items[val]);
   if (lo == 0 && w == bv->width && vv->width == bv->width)
      return val;
   val = vc_resize(r, val, w, false);
   const bool ts = (r->verts.items[base].is_two_state != 0)
      && (r->verts.items[val].is_two_state != 0);
   const int32_t vid = vc_add_vert(r, CORE_OP_PART_INSERT, bv->width,
                                   bv->is_signed != 0, ts);
   r->verts.items[vid].a = base;
   r->verts.items[vid].b = val;
   r->verts.items[vid].bit_lo = lo;
   r->verts.items[vid].ins_width = w;
   return vid;
}

static int32_t vc_concat(core_region_t *r, const int32_t *args, uint32_t nargs,
                         uint32_t total_w, bool is_two_state)
{
   if (nargs == 1)
      return args[0];
   const int32_t vid = vc_add_vert(r, CORE_OP_CONCAT, total_w, false,
                                   is_two_state);
   r->verts.items[vid].arg_off = r->arg_pool.count;
   r->verts.items[vid].nargs = nargs;
   for (uint32_t i = 0; i < nargs; i++)
      APUSH(r->arg_pool, args[i]);
   return vid;
}

////////////////////////////////////////////////////////////////////////////////
// VHDL Type Classification

typedef struct {
   vhdl_isig_elem_t elem_kind;
   bool             is_vector;
   bool             is_signed;
   bool             is_two_state;
   bool             is_scalar_int;
   bool             is_ascending;
   uint8_t          byte_size;
   uint32_t         width;
   int64_t          left;
   int64_t          right;
} vc_type_info_t;

static bool vc_is_std_logic_resolved(tree_t fn)
{
   if (fn == NULL)
      return false;
   const char *s = istr(tree_ident2(fn));
   return strncmp(s, "IEEE.STD_LOGIC_1164.RESOLVED", 28) == 0
      && (s[28] == '(' || s[28] == '\0');
}

static bool vc_type_has_disallowed_res(type_t t)
{
   type_t cur = t;
   while (cur != NULL && type_kind(cur) == T_SUBTYPE) {
      if (type_has_resolution(cur)) {
         tree_t res = type_resolution(cur);
         if (tree_kind(res) == T_REF && tree_has_ref(res)) {
            if (!vc_is_std_logic_resolved(tree_ref(res)))
               return true;
         }
         else if (tree_kind(res) == T_ELEM_RESOLUTION) {
            for (int i = 0; i < tree_assocs(res); i++) {
               tree_t val = tree_value(tree_assoc(res, i));
               if (tree_kind(val) != T_REF || !tree_has_ref(val)
                   || !vc_is_std_logic_resolved(tree_ref(val)))
                  return true;
            }
         }
         else
            return true;
      }
      cur = type_base(cur);
   }
   return false;
}

static bool vc_classify_scalar(type_t t, vc_type_info_t *out)
{
   memset(out, 0, sizeof(*out));
   if (t == NULL || vc_type_has_disallowed_res(t))
      return false;

   type_t base = type_base_recur(t);
   well_known_t wk = is_well_known(type_ident(base));
   switch (wk) {
   case W_IEEE_ULOGIC:
   case W_IEEE_LOGIC:
      out->elem_kind = VISIG_STD_LOGIC;
      out->width = 1;
      out->byte_size = 1;
      out->is_two_state = false;
      return true;
   case W_STD_BIT:
      out->elem_kind = VISIG_BIT;
      out->width = 1;
      out->byte_size = 1;
      out->is_two_state = true;
      return true;
   case W_STD_BOOL:
      out->elem_kind = VISIG_BOOL;
      out->width = 1;
      out->byte_size = 1;
      out->is_two_state = true;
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
      out->elem_kind = VISIG_ENUM;
      out->width = (uint32_t)bsz * 8u;
      out->byte_size = bsz;
      out->is_two_state = true;
      out->is_scalar_int = true;
      return true;
   }

   if (type_kind(base) == T_INTEGER) {
      int64_t low = INT32_MIN, high = INT32_MAX;
      uint8_t bsz = 4;
      bool sgn = true;
      if (type_dims(t) > 0 && folded_bounds(type_dim(t, 0), &low, &high)) {
         const unsigned bits = bits_for_range(low, high);
         if (bits > 0) {
            bsz = (bits <= 8) ? 1 : (uint8_t)(bits / 8);
            sgn = (low < 0);
         }
      }
      else if (type_dims(base) > 0
               && folded_bounds(type_dim(base, 0), &low, &high)) {
         const unsigned bits = bits_for_range(low, high);
         if (bits > 0) {
            bsz = (bits <= 8) ? 1 : (uint8_t)(bits / 8);
            sgn = (low < 0);
         }
      }
      if (bsz != 1 && bsz != 2 && bsz != 4 && bsz != 8)
         return false;
      out->elem_kind = VISIG_INT;
      out->width = (uint32_t)bsz * 8u;
      out->byte_size = bsz;
      out->is_signed = sgn;
      out->is_two_state = true;
      out->is_scalar_int = true;
      return true;
   }

   return false;
}

static bool vc_classify_type(type_t t, vc_type_info_t *out)
{
   if (t == NULL)
      return false;
   if (!type_is_array(t)) {
      if (type_is_record(t))
         return false;
      return vc_classify_scalar(t, out);
   }

   if (dimension_of(t) != 1 || vc_type_has_disallowed_res(t))
      return false;
   if (type_is_unconstrained(t))
      return false;

   type_t elem = type_elem(t);
   if (type_is_array(elem) || type_is_record(elem))
      return false;

   vc_type_info_t ei;
   if (!vc_classify_scalar(elem, &ei))
      return false;
   if (ei.elem_kind != VISIG_STD_LOGIC && ei.elem_kind != VISIG_BIT
       && ei.elem_kind != VISIG_BOOL)
      return false;

   tree_t r = range_of(t, 0);
   int64_t left = 0, right = 0;
   if (!folded_int(tree_left(r), &left) || !folded_int(tree_right(r), &right))
      return false;

   const range_kind_t dir = tree_subkind(r);
   int64_t len = (dir == RANGE_TO) ? (right - left + 1) : (left - right + 1);
   if (len <= 0 || (uint64_t)len > VC_MAX_WIDTH)
      return false;

   type_t base = type_base_recur(t);
   const char *bname = istr(type_ident(base));
   const bool is_sgn = (strcmp(bname, "IEEE.NUMERIC_STD.SIGNED") == 0
                        || strcmp(bname, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0);

   memset(out, 0, sizeof(*out));
   out->elem_kind    = ei.elem_kind;
   out->is_vector    = true;
   out->is_signed    = is_sgn;
   out->is_two_state = ei.is_two_state;
   out->is_ascending = (dir == RANGE_TO);
   out->byte_size    = 1;
   out->width        = (uint32_t)len;
   out->left         = left;
   out->right        = right;
   return true;
}

// Map VHDL index idx to canonical LSB=0 bit offset in core_net_t
// (for descending L downto R: bit = idx - R; for ascending L to R: bit = R - idx)
static inline int64_t vc_idx_to_bit(const vc_type_info_t *ti, int64_t idx)
{
   return ti->is_ascending ? (ti->right - idx) : (idx - ti->right);
}

////////////////////////////////////////////////////////////////////////////////
// Region Lowering Context (M3.1 Flat Single-Entity, Extensible for M3.2-M3.4)

typedef struct {
   tree_t         decl;
   tree_t         owner_block;
   vc_type_info_t ti;
   int32_t        net_id;
   bool           is_port;
   port_mode_t    port_mode;
   bool           driven_by_comb;
   bool           driven_by_ff;
   int            driver_count;
} vc_sig_t;

typedef struct {
   tree_t         decl;
   vc_type_info_t ti;
   int32_t        cur_v;
} vc_var_t;

typedef struct {
   core_region_t *r;
   tree_t         root_block;
   ident_t        root_name;
   A(vc_sig_t)    sigs;
   hash_t        *decl_to_sig;   // tree_t decl -> (void *)(uintptr_t)(idx + 1)

   // Per-process lowering state
   A(vc_var_t)    vars;
   hash_t        *var_map;       // tree_t var_decl -> (void *)(uintptr_t)(idx + 1)
   int32_t       *sig_val;       // [sigs.count] current SSA vertex for written sigs
   uint8_t       *sig_written;   // [sigs.count] 1 if written in current branch/proc
   bool           failed;
   const char    *fail_reason;
} vc_ctx_t;

static int32_t vc_find_sig_idx(vc_ctx_t *ctx, tree_t decl)
{
   uintptr_t v = (uintptr_t)hash_get(ctx->decl_to_sig, decl);
   return v == 0 ? -1 : (int32_t)(v - 1);
}

static vc_var_t *vc_find_var(vc_ctx_t *ctx, tree_t decl)
{
   if (ctx->var_map == NULL)
      return NULL;
   uintptr_t v = (uintptr_t)hash_get(ctx->var_map, decl);
   return v == 0 ? NULL : &(ctx->vars.items[v - 1]);
}

static bool vc_fail(vc_ctx_t *ctx, const char *why)
{
   if (!ctx->failed) {
      ctx->failed = true;
      ctx->fail_reason = why;
   }
   return false;
}

// Rule S1: convert std_logic enum ordinal (0..8) to (a, b), rejecting 9-state
// values Z(4), W(5), L(6), H(7), -(8).
static bool vc_std_lit_to_ab(int64_t ord, uint64_t *a_out, uint64_t *b_out)
{
   switch (ord) {
   case 0: *a_out = 0; *b_out = 1; return true;  // 'U'
   case 1: *a_out = 1; *b_out = 1; return true;  // 'X'
   case 2: *a_out = 0; *b_out = 0; return true;  // '0'
   case 3: *a_out = 1; *b_out = 0; return true;  // '1'
   default: return false;                        // 'Z','W','L','H','-' -> cutout
   }
}

////////////////////////////////////////////////////////////////////////////////
// VHDL Expression Lowering -> core_vert_t

static int32_t vc_lower_expr(vc_ctx_t *ctx, tree_t expr, bool use_ssa);

static int32_t vc_coerce_bool1(vc_ctx_t *ctx, int32_t v)
{
   if (v < 0)
      return -1;
   const core_vert_t *vv = &(ctx->r->verts.items[v]);
   if (vv->width == 1)
      return v;
   return vc_binary(ctx->r, CORE_OP_NEQ, 1, false, vv->is_two_state != 0,
                    v, vc_const_u64(ctx->r, vv->width, false, true, 0, 0));
}

static int32_t vc_lower_string_lit(vc_ctx_t *ctx, tree_t expr)
{
   vc_type_info_t ti;
   if (!vc_classify_type(tree_type(expr), &ti) || !ti.is_vector) {
      vc_fail(ctx, "string literal non-vector type");
      return -1;
   }
   const int nchars = tree_chars(expr);
   if ((uint32_t)nchars != ti.width) {
      vc_fail(ctx, "string literal width mismatch");
      return -1;
   }
   const uint32_t nw = core_nwords(ti.width);
   uint64_t aw[64], bw[64];
   if (nw > 64) {
      vc_fail(ctx, "wide string literal");
      return -1;
   }
   memset(aw, 0, nw * sizeof(uint64_t));
   memset(bw, 0, nw * sizeof(uint64_t));
   for (int i = 0; i < nchars; i++) {
      tree_t ch = tree_char(expr, i);
      const uint32_t bit = ti.width - 1u - (uint32_t)i;
      const uint32_t w = bit >> 6;
      const uint32_t b = bit & 63u;
      if (ti.elem_kind == VISIG_STD_LOGIC) {
         int64_t ord = tree_pos(tree_ref(ch));
         uint64_t a = 0, bv = 0;
         if (!vc_std_lit_to_ab(ord, &a, &bv)) {
            vc_fail(ctx, "9-state std_logic literal");
            return -1;
         }
         aw[w] |= a << b;
         bw[w] |= bv << b;
      }
      else {
         int64_t ord = tree_pos(tree_ref(ch));
         if (ord != 0)
            aw[w] |= UINT64_C(1) << b;
      }
   }
   return vc_const_words(ctx->r, ti.width, ti.is_signed, ti.is_two_state,
                         aw, bw, nw);
}

static int32_t vc_lower_aggregate(vc_ctx_t *ctx, tree_t expr, bool use_ssa)
{
   vc_type_info_t ti;
   if (!vc_classify_type(tree_type(expr), &ti) || !ti.is_vector) {
      vc_fail(ctx, "aggregate non-vector type");
      return -1;
   }

   int32_t *bits = xmalloc_array(ti.width, sizeof(int32_t));
   for (uint32_t i = 0; i < ti.width; i++)
      bits[i] = -1;

   int32_t others_v = -1;
   const int nassocs = tree_assocs(expr);
   int pos_idx = 0;
   for (int i = 0; i < nassocs; i++) {
      tree_t a = tree_assoc(expr, i);
      int32_t val = vc_lower_expr(ctx, tree_value(a), use_ssa);
      if (val < 0) {
         free(bits);
         return -1;
      }
      switch (tree_subkind(a)) {
      case A_POS:
         {
            const uint32_t vw = ctx->r->verts.items[val].width;
            for (uint32_t k = 0; k < vw; k++) {
               if (pos_idx >= (int)ti.width) {
                  free(bits);
                  vc_fail(ctx, "aggregate positional overflow");
                  return -1;
               }
               const uint32_t bit = ti.width - 1u - (uint32_t)pos_idx++;
               bits[bit] = vc_extract(ctx->r, val, vw - 1u - k, 1);
            }
         }
         break;
      case A_NAMED:
         {
            int64_t idx = 0;
            if (!folded_int(tree_name(a), &idx)) {
               free(bits);
               vc_fail(ctx, "aggregate non-constant named index");
               return -1;
            }
            const int64_t bit = vc_idx_to_bit(&ti, idx);
            if (bit < 0 || bit >= (int64_t)ti.width) {
               free(bits);
               vc_fail(ctx, "aggregate index OOB");
               return -1;
            }
            bits[bit] = vc_resize(ctx->r, val, 1, false);
         }
         break;
      case A_RANGE:
         {
            tree_t rng = tree_range(a, 0);
            int64_t lo = 0, hi = 0;
            if (!folded_bounds(rng, &lo, &hi)) {
               free(bits);
               vc_fail(ctx, "aggregate non-constant range");
               return -1;
            }
            int32_t b1 = vc_resize(ctx->r, val, 1, false);
            for (int64_t idx = lo; idx <= hi; idx++) {
               const int64_t bit = vc_idx_to_bit(&ti, idx);
               if (bit >= 0 && bit < (int64_t)ti.width)
                  bits[bit] = b1;
            }
         }
         break;
      case A_OTHERS:
         others_v = vc_resize(ctx->r, val, 1, false);
         break;
      default:
         free(bits);
         vc_fail(ctx, "unsupported aggregate assoc");
         return -1;
      }
   }

   for (uint32_t i = 0; i < ti.width; i++) {
      if (bits[i] < 0) {
         if (others_v < 0) {
            free(bits);
            vc_fail(ctx, "aggregate missing element");
            return -1;
         }
         bits[i] = others_v;
      }
   }

   // Fast path: all bits constant
   bool all_const = true;
   for (uint32_t i = 0; i < ti.width; i++) {
      if (ctx->r->verts.items[bits[i]].op != CORE_OP_CONST) {
         all_const = false;
         break;
      }
   }
   if (all_const) {
      const uint32_t nw = core_nwords(ti.width);
      uint64_t *aw = xcalloc_array(nw, sizeof(uint64_t));
      uint64_t *bw = xcalloc_array(nw, sizeof(uint64_t));
      for (uint32_t i = 0; i < ti.width; i++) {
         const core_vert_t *cv = &(ctx->r->verts.items[bits[i]]);
         const uint64_t ca = ctx->r->const_a.items[cv->const_off] & 1u;
         const uint64_t cb = ctx->r->const_b.items[cv->const_off] & 1u;
         aw[i >> 6] |= ca << (i & 63u);
         bw[i >> 6] |= cb << (i & 63u);
      }
      int32_t res = vc_const_words(ctx->r, ti.width, ti.is_signed,
                                   ti.is_two_state, aw, bw, nw);
      free(aw);
      free(bw);
      free(bits);
      return res;
   }

   // CORE_OP_CONCAT expects MSB-first arguments
   int32_t *msb = xmalloc_array(ti.width, sizeof(int32_t));
   bool all_2s = ti.is_two_state;
   if (!all_2s) {
      all_2s = true;
      for (uint32_t i = 0; i < ti.width; i++) {
         if (!ctx->r->verts.items[bits[i]].is_two_state) {
            all_2s = false;
            break;
         }
      }
   }
   for (uint32_t i = 0; i < ti.width; i++)
      msb[i] = bits[ti.width - 1u - i];
   int32_t res = vc_concat(ctx->r, msb, ti.width, ti.width, all_2s);
   free(msb);
   free(bits);
   return res;
}

static bool vc_parse_std_match_const(tree_t pat_expr, uint32_t width,
                                     uint64_t *pat_a, uint64_t *mask_w,
                                     uint32_t nw)
{
   memset(pat_a, 0, nw * sizeof(uint64_t));
   memset(mask_w, 0, nw * sizeof(uint64_t));
   if (tree_kind(pat_expr) == T_STRING) {
      if ((uint32_t)tree_chars(pat_expr) != width)
         return false;
      for (uint32_t i = 0; i < width; i++) {
         int64_t ord = tree_pos(tree_ref(tree_char(pat_expr, i)));
         const uint32_t bit = width - 1u - i;
         if (ord == 8)   // '-' wildcard
            continue;
         if (ord == 2)   // '0'
            mask_w[bit >> 6] |= UINT64_C(1) << (bit & 63u);
         else if (ord == 3) {  // '1'
            mask_w[bit >> 6] |= UINT64_C(1) << (bit & 63u);
            pat_a[bit >> 6]  |= UINT64_C(1) << (bit & 63u);
         }
         else
            return false;
      }
      return true;
   }
   return false;
}

static int32_t vc_lower_fcall(vc_ctx_t *ctx, tree_t expr, bool use_ssa)
{
   tree_t fn = tree_ref(expr);
   const char *fname = istr(tree_ident(fn));
   const char *fqual = istr(tree_ident2(fn));
   const int nparams = tree_params(expr);

   // Special case: std_match(v, CONST_PAT) with '-' wildcards (Rule S1)
   if (nparams == 2 && strcasecmp(fname, "STD_MATCH") == 0) {
      int32_t lhs = vc_lower_expr(ctx, tree_value(tree_param(expr, 0)), use_ssa);
      if (lhs < 0)
         return -1;
      const uint32_t w = ctx->r->verts.items[lhs].width;
      const uint32_t nw = core_nwords(w);
      if (nw <= 8) {
         uint64_t pa[8], mw[8];
         if (vc_parse_std_match_const(tree_value(tree_param(expr, 1)), w,
                                      pa, mw, nw)) {
            int32_t m_v = vc_const_words(ctx->r, w, false, true, mw, NULL, nw);
            int32_t p_v = vc_const_words(ctx->r, w, false, true, pa, NULL, nw);
            int32_t masked = vc_binary(ctx->r, CORE_OP_AND, w, false,
                                       ctx->r->verts.items[lhs].is_two_state != 0,
                                       lhs, m_v);
            return vc_binary(ctx->r, CORE_OP_EQ, 1, false, true, masked, p_v);
         }
      }
      vc_fail(ctx, "non-constant std_match");
      return -1;
   }

   // Special case: is_x(s) -> (b != 0)
   if (nparams == 1 && strcasecmp(fname, "IS_X") == 0) {
      int32_t a = vc_lower_expr(ctx, tree_value(tree_param(expr, 0)), use_ssa);
      if (a < 0)
         return -1;
      if (ctx->r->verts.items[a].is_two_state)
         return vc_const_u64(ctx->r, 1, false, true, 0, 0);
      // Compare a === a? No, in 4-state: (a ^ a) has b = a_b, so red_or(a ^ a)
      // wait: CORE_OP_EQ(a, a) is X iff any bit is X/Z; CORE_OP_CEQ(a, CORE_OP_COERCE_2S(a))
      // is 1 iff b == 0! So !CEQ(a, COERCE_2S(a)) is 1 iff b != 0!
      int32_t a2 = vc_unary(ctx->r, CORE_OP_COERCE_2S,
                            ctx->r->verts.items[a].width, false, true, a);
      return vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, a, a2);
   }

   // Conversions & numeric_std helpers
   if (nparams == 1 && (strcasecmp(fname, "TO_INTEGER") == 0
                        || strcasecmp(fname, "TO_X01") == 0
                        || strcasecmp(fname, "TO_BIT") == 0
                        || strcasecmp(fname, "TO_BITVECTOR") == 0
                        || strcasecmp(fname, "TO_STDLOGICVECTOR") == 0
                        || strcasecmp(fname, "TO_STDULOGICVECTOR") == 0
                        || strcasecmp(fname, "TO_STDULOGIC") == 0
                        || strcasecmp(fname, "TO_STDLOGIC") == 0)) {
      int32_t a = vc_lower_expr(ctx, tree_value(tree_param(expr, 0)), use_ssa);
      if (a < 0)
         return -1;
      vc_type_info_t rti;
      if (!vc_classify_type(tree_type(expr), &rti)) {
         vc_fail(ctx, "conversion unsupported result type");
         return -1;
      }
      vc_type_info_t ati;
      const bool src_sgn = vc_classify_type(
         tree_type(tree_value(tree_param(expr, 0))), &ati) && ati.is_signed;
      int32_t r = vc_resize(ctx->r, a, rti.width, src_sgn);
      if (rti.is_two_state && !ctx->r->verts.items[r].is_two_state)
         r = vc_unary(ctx->r, CORE_OP_COERCE_2S, rti.width, rti.is_signed,
                      true, r);
      return r;
   }

   if (nparams == 2 && (strcasecmp(fname, "TO_UNSIGNED") == 0
                        || strcasecmp(fname, "TO_SIGNED") == 0
                        || strcasecmp(fname, "RESIZE") == 0)) {
      int32_t a = vc_lower_expr(ctx, tree_value(tree_param(expr, 0)), use_ssa);
      int64_t dst_w = 0;
      if (a < 0 || !folded_int(tree_value(tree_param(expr, 1)), &dst_w)
          || dst_w <= 0 || (uint64_t)dst_w > VC_MAX_WIDTH) {
         vc_fail(ctx, "non-constant resize/to_unsigned width");
         return -1;
      }
      vc_type_info_t ati;
      const bool src_sgn = (strcasecmp(fname, "TO_SIGNED") == 0)
         || (vc_classify_type(tree_type(tree_value(tree_param(expr, 0))), &ati)
             && ati.is_signed);
      return vc_resize(ctx->r, a, (uint32_t)dst_w, src_sgn);
   }

   if (nparams == 2 && (strcasecmp(fname, "SHIFT_LEFT") == 0
                        || strcasecmp(fname, "SHIFT_RIGHT") == 0)) {
      int32_t a = vc_lower_expr(ctx, tree_value(tree_param(expr, 0)), use_ssa);
      int32_t sh = vc_lower_expr(ctx, tree_value(tree_param(expr, 1)), use_ssa);
      if (a < 0 || sh < 0)
         return -1;
      vc_type_info_t rti;
      const bool have_r = vc_classify_type(tree_type(expr), &rti);
      const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
      const bool rsgn = have_r ? rti.is_signed : (ctx->r->verts.items[a].is_signed != 0);
      core_op_t op = (strcasecmp(fname, "SHIFT_LEFT") == 0)
         ? CORE_OP_SHL : (rsgn ? CORE_OP_ASHR : CORE_OP_SHR);
      const bool ts = (ctx->r->verts.items[a].is_two_state != 0)
         && (ctx->r->verts.items[sh].is_two_state != 0);
      return vc_binary(ctx->r, op, rw, rsgn, ts, a, sh);
   }

   // Standard unary operators
   if (nparams == 1) {
      int32_t a = vc_lower_expr(ctx, tree_value(tree_param(expr, 0)), use_ssa);
      if (a < 0)
         return -1;
      const core_vert_t *av = &(ctx->r->verts.items[a]);
      if (strcmp(fname, "\"not\"") == 0)
         return vc_unary(ctx->r, CORE_OP_NOT, av->width, av->is_signed != 0,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"-\"") == 0)
         return vc_unary(ctx->r, CORE_OP_NEG, av->width, true,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"+\"") == 0)
         return a;
      if (strcmp(fname, "\"and\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_AND, 1, false,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"or\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_OR, 1, false,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"xor\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_XOR, 1, false,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"nand\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_NAND, 1, false,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"nor\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_NOR, 1, false,
                         av->is_two_state != 0, a);
      if (strcmp(fname, "\"xnor\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_XNOR, 1, false,
                         av->is_two_state != 0, a);
   }

   // Standard binary operators
   if (nparams == 2) {
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      int32_t b = vc_lower_expr(ctx, p1, use_ssa);
      if (a < 0 || b < 0)
         return -1;

      vc_type_info_t rti, ati, bti;
      const bool have_r = vc_classify_type(tree_type(expr), &rti);
      const bool have_a = vc_classify_type(tree_type(p0), &ati);
      const bool have_b = vc_classify_type(tree_type(p1), &bti);
      const bool ts = (ctx->r->verts.items[a].is_two_state != 0)
         && (ctx->r->verts.items[b].is_two_state != 0);

      if (strcmp(fname, "\"&\"") == 0) {
         const uint32_t tw = ctx->r->verts.items[a].width
            + ctx->r->verts.items[b].width;
         int32_t args[2] = { a, b };
         return vc_concat(ctx->r, args, 2, tw, ts);
      }

      if (strcmp(fname, "\"and\"") == 0)
         return vc_binary(ctx->r, CORE_OP_AND, ctx->r->verts.items[a].width,
                          false, ts, a, b);
      if (strcmp(fname, "\"or\"") == 0)
         return vc_binary(ctx->r, CORE_OP_OR, ctx->r->verts.items[a].width,
                          false, ts, a, b);
      if (strcmp(fname, "\"xor\"") == 0)
         return vc_binary(ctx->r, CORE_OP_XOR, ctx->r->verts.items[a].width,
                          false, ts, a, b);
      if (strcmp(fname, "\"xnor\"") == 0)
         return vc_binary(ctx->r, CORE_OP_XNOR, ctx->r->verts.items[a].width,
                          false, ts, a, b);
      if (strcmp(fname, "\"nand\"") == 0) {
         int32_t t = vc_binary(ctx->r, CORE_OP_AND, ctx->r->verts.items[a].width,
                               false, ts, a, b);
         return vc_unary(ctx->r, CORE_OP_NOT, ctx->r->verts.items[a].width,
                         false, ts, t);
      }
      if (strcmp(fname, "\"nor\"") == 0) {
         int32_t t = vc_binary(ctx->r, CORE_OP_OR, ctx->r->verts.items[a].width,
                               false, ts, a, b);
         return vc_unary(ctx->r, CORE_OP_NOT, ctx->r->verts.items[a].width,
                         false, ts, t);
      }

      // Comparisons
      if (strcmp(fname, "\"=\"") == 0 || strcmp(fname, "\"/=\"") == 0
          || strcmp(fname, "\"<\"") == 0 || strcmp(fname, "\"<=\"") == 0
          || strcmp(fname, "\">\"") == 0 || strcmp(fname, "\">=\"") == 0) {
         const bool sgn = (have_a && ati.is_signed) || (have_b && bti.is_signed);
         const uint32_t cw = MAX(ctx->r->verts.items[a].width,
                                 ctx->r->verts.items[b].width);
         a = vc_resize(ctx->r, a, cw, sgn);
         b = vc_resize(ctx->r, b, cw, sgn);
         // Note: in VHDL, '=' and '/=' on std_logic_vector/std_logic return
         // boolean (2-state!). In Rule S1 we rejected explicit comparisons
         // against 'U','X','Z','W','L','H','-'. For '=' against '0'/'1',
         // CEQ (case equality: 1 iff exact bit match, 0 if X/U!) matches
         // VHDL boolean '='!
         core_op_t op;
         if (strcmp(fname, "\"=\"") == 0)       op = CORE_OP_CEQ;
         else if (strcmp(fname, "\"/=\"") == 0) op = CORE_OP_CNEQ;
         else if (strcmp(fname, "\"<\"") == 0)  op = CORE_OP_LT;
         else if (strcmp(fname, "\"<=\"") == 0) op = CORE_OP_LE;
         else if (strcmp(fname, "\">\"") == 0)  op = CORE_OP_GT;
         else                                   op = CORE_OP_GE;
         int32_t res = vc_binary(ctx->r, op, 1, sgn, true, a, b);
         if (op != CORE_OP_CEQ && op != CORE_OP_CNEQ && !ts)
            res = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, res);
         return res;
      }

      // Arithmetic (+, -, *)
      if (strcmp(fname, "\"+\"") == 0 || strcmp(fname, "\"-\"") == 0
          || strcmp(fname, "\"*\"") == 0) {
         const bool is_mul = (strcmp(fname, "\"*\"") == 0);
         const uint32_t aw = ctx->r->verts.items[a].width;
         const uint32_t bw = ctx->r->verts.items[b].width;
         uint32_t rw = 0;
         bool rsgn = false;
         bool r2s = false;
         if (have_r) {
            rw = rti.width;
            rsgn = rti.is_signed;
            r2s = rti.is_two_state;
         }
         else {
            // Unconstrained unsigned/signed return type
            const bool a_is_vec = type_is_array(tree_type(p0));
            const bool b_is_vec = type_is_array(tree_type(p1));
            if (is_mul)
               rw = (a_is_vec && b_is_vec) ? (aw + bw)
                  : (a_is_vec ? aw * 2u : bw * 2u);
            else if (a_is_vec && !b_is_vec)
               rw = aw;
            else if (!a_is_vec && b_is_vec)
               rw = bw;
            else
               rw = MAX(aw, bw);
            const char *bname = istr(type_ident(type_base_recur(tree_type(expr))));
            rsgn = (strcmp(bname, "IEEE.NUMERIC_STD.SIGNED") == 0
                    || strcmp(bname, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0);
            r2s = false;
         }
         const bool sgn = rsgn
            || (have_a && ati.is_signed) || (have_b && bti.is_signed);
         a = vc_resize(ctx->r, a, rw, sgn);
         b = vc_resize(ctx->r, b, rw, sgn);
         core_op_t op = (strcmp(fname, "\"+\"") == 0) ? CORE_OP_ADD
            : (strcmp(fname, "\"-\"") == 0) ? CORE_OP_SUB : CORE_OP_MUL;
         return vc_binary(ctx->r, op, rw, sgn, ts && r2s, a, b);
      }

      // Shifts (sll, srl, sla, sra)
      if (strcmp(fname, "\"sll\"") == 0 || strcmp(fname, "\"srl\"") == 0
          || strcmp(fname, "\"sla\"") == 0 || strcmp(fname, "\"sra\"") == 0) {
         const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
         const bool rsgn = have_r ? rti.is_signed : (ctx->r->verts.items[a].is_signed != 0);
         core_op_t op = (strcmp(fname, "\"sll\"") == 0
                         || strcmp(fname, "\"sla\"") == 0)
            ? CORE_OP_SHL
            : (strcmp(fname, "\"sra\"") == 0 ? CORE_OP_ASHR : CORE_OP_SHR);
         return vc_binary(ctx->r, op, rw, rsgn, ts, a, b);
      }
   }

   (void)fqual;
   vc_fail(ctx, "unsupported function call");
   return -1;
}

static int32_t vc_lower_expr(vc_ctx_t *ctx, tree_t expr, bool use_ssa)
{
   if (expr == NULL || ctx->failed)
      return -1;

   switch (tree_kind(expr)) {
   case T_LITERAL:
      {
         vc_type_info_t ti;
         if (!vc_classify_type(tree_type(expr), &ti)) {
            vc_fail(ctx, "unsupported literal type");
            return -1;
         }
         if (tree_subkind(expr) == L_INT)
            return vc_const_u64(ctx->r, ti.width, ti.is_signed, true,
                                (uint64_t)tree_ival(expr), 0);
         vc_fail(ctx, "unsupported literal subkind");
         return -1;
      }

   case T_STRING:
      return vc_lower_string_lit(ctx, expr);

   case T_REF:
      {
         tree_t decl = tree_ref(expr);
         if (tree_kind(decl) == T_ENUM_LIT) {
            vc_type_info_t ti;
            if (!vc_classify_type(tree_type(expr), &ti)) {
               vc_fail(ctx, "unsupported enum literal");
               return -1;
            }
            const int64_t ord = tree_pos(decl);
            if (ti.elem_kind == VISIG_STD_LOGIC) {
               uint64_t a = 0, b = 0;
               if (!vc_std_lit_to_ab(ord, &a, &b)) {
                  vc_fail(ctx, "9-state std_logic enum literal");
                  return -1;
               }
               return vc_const_u64(ctx->r, 1, false, b == 0, a, b);
            }
            return vc_const_u64(ctx->r, ti.width, false, true,
                                (uint64_t)ord, 0);
         }
         if (tree_kind(decl) == T_CONST_DECL && tree_has_value(decl))
            return vc_lower_expr(ctx, tree_value(decl), false);
         if (tree_kind(decl) == T_GENERIC_DECL && tree_has_value(decl))
            return vc_lower_expr(ctx, tree_value(decl), false);

         vc_var_t *v = vc_find_var(ctx, decl);
         if (v != NULL) {
            if (v->cur_v < 0) {
               vc_fail(ctx, "uninitialized variable read");
               return -1;
            }
            return v->cur_v;
         }

         const int32_t sidx = vc_find_sig_idx(ctx, decl);
         if (sidx >= 0) {
            if (use_ssa && ctx->sig_val != NULL && ctx->sig_val[sidx] >= 0)
               return ctx->sig_val[sidx];
            return vc_net_rd(ctx->r, ctx->sigs.items[sidx].net_id);
         }

         vc_fail(ctx, "unresolved T_REF");
         return -1;
      }

   case T_TYPE_CONV:
   case T_QUALIFIED:
      {
         int32_t inner = vc_lower_expr(ctx, tree_value(expr), use_ssa);
         if (inner < 0)
            return -1;
         type_t tt = tree_type(expr);
         vc_type_info_t ti;
         if (vc_classify_type(tt, &ti))
            return vc_resize(ctx->r, inner, ti.width, ti.is_signed);
         // Unconstrained array type conversion (e.g. unsigned(slv), std_logic_vector(u))
         if (type_is_array(tt) && dimension_of(tt) == 1)
            return inner;
         vc_fail(ctx, "type_conv unsupported target");
         return -1;
      }

   case T_ARRAY_REF:
      {
         if (tree_params(expr) != 1) {
            vc_fail(ctx, "multi-dim array ref");
            return -1;
         }
         tree_t base_e = tree_value(expr);
         int32_t base_v = vc_lower_expr(ctx, base_e, use_ssa);
         if (base_v < 0)
            return -1;
         vc_type_info_t bti;
         if (!vc_classify_type(tree_type(base_e), &bti) || !bti.is_vector) {
            vc_fail(ctx, "array ref non-vector base");
            return -1;
         }
         tree_t idx_e = tree_value(tree_param(expr, 0));
         int64_t cidx = 0;
         if (folded_int(idx_e, &cidx)) {
            const int64_t bit = vc_idx_to_bit(&bti, cidx);
            if (bit < 0 || bit >= (int64_t)bti.width) {
               vc_fail(ctx, "array ref index OOB");
               return -1;
            }
            return vc_extract(ctx->r, base_v, (uint32_t)bit, 1);
         }
         int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
         if (idx_v < 0)
            return -1;
         // Normalize dynamic index to bit offset:
         // descending: bit = idx - right; ascending: bit = right - idx
         int32_t r_v = vc_const_u64(ctx->r, 32, true, true,
                                    (uint64_t)bti.right, 0);
         idx_v = vc_resize(ctx->r, idx_v, 32, true);
         int32_t bit_v = bti.is_ascending
            ? vc_binary(ctx->r, CORE_OP_SUB, 32, true, true, r_v, idx_v)
            : vc_binary(ctx->r, CORE_OP_SUB, 32, true, true, idx_v, r_v);
         const int32_t vid = vc_add_vert(ctx->r, CORE_OP_DYN_EXTRACT, 1, false,
                                         ctx->r->verts.items[base_v].is_two_state != 0);
         ctx->r->verts.items[vid].a = base_v;
         ctx->r->verts.items[vid].b = bit_v;
         return vid;
      }

   case T_ARRAY_SLICE:
      {
         tree_t base_e = tree_value(expr);
         int32_t base_v = vc_lower_expr(ctx, base_e, use_ssa);
         if (base_v < 0)
            return -1;
         vc_type_info_t bti;
         if (!vc_classify_type(tree_type(base_e), &bti) || !bti.is_vector) {
            vc_fail(ctx, "array slice non-vector base");
            return -1;
         }
         tree_t rng = tree_range(expr, 0);
         int64_t left = 0, right = 0;
         if (!folded_int(tree_left(rng), &left)
             || !folded_int(tree_right(rng), &right)) {
            vc_fail(ctx, "non-constant array slice");
            return -1;
         }
         const range_kind_t dir = tree_subkind(rng);
         const int64_t len = (dir == RANGE_TO)
            ? (right - left + 1) : (left - right + 1);
         if (len <= 0) {
            vc_fail(ctx, "null array slice");
            return -1;
         }
         const int64_t b0 = vc_idx_to_bit(&bti, left);
         const int64_t b1 = vc_idx_to_bit(&bti, right);
         const int64_t lo = MIN(b0, b1);
         if (lo < 0 || lo + len > (int64_t)bti.width) {
            vc_fail(ctx, "array slice OOB");
            return -1;
         }
         return vc_extract(ctx->r, base_v, (uint32_t)lo, (uint32_t)len);
      }

   case T_AGGREGATE:
      return vc_lower_aggregate(ctx, expr, use_ssa);

   case T_FCALL:
      return vc_lower_fcall(ctx, expr, use_ssa);

   case T_COND_VALUE:
      {
         const int nconds = tree_conds(expr);
         int32_t cur = -1;
         for (int i = nconds - 1; i >= 0; i--) {
            tree_t ce = tree_cond(expr, i);
            int32_t val = vc_lower_expr(ctx, tree_result(ce), use_ssa);
            if (val < 0)
               return -1;
            if (!tree_has_value(ce)) {
               cur = val;
            }
            else {
               int32_t cond = vc_lower_expr(ctx, tree_value(ce), use_ssa);
               if (cond < 0)
                  return -1;
               cond = vc_coerce_bool1(ctx, cond);
               if (cur < 0)
                  cur = val;
               else {
                  const core_vert_t *vv = &(ctx->r->verts.items[val]);
                  const core_vert_t *cv = &(ctx->r->verts.items[cur]);
                  const bool ts = (vv->is_two_state != 0) && (cv->is_two_state != 0);
                  cur = vc_mux(ctx->r, cond, val, cur, vv->width,
                               vv->is_signed != 0, ts);
               }
            }
         }
         return cur;
      }

   default:
      vc_fail(ctx, "unsupported expression kind");
      return -1;
   }
}

////////////////////////////////////////////////////////////////////////////////
// VHDL Statement Lowering (Combinational & Clocked Body SSA)

static bool vc_lower_stmt_list(vc_ctx_t *ctx, tree_t container,
                               int start_idx, int end_idx, bool use_ssa);

static bool vc_lower_target_assign(vc_ctx_t *ctx, tree_t target, int32_t rhs,
                                   bool is_var, bool use_ssa)
{
   if (rhs < 0 || ctx->failed)
      return false;

   if (tree_kind(target) == T_REF) {
      tree_t decl = tree_ref(target);
      if (is_var) {
         vc_var_t *v = vc_find_var(ctx, decl);
         if (v == NULL)
            return vc_fail(ctx, "unknown var target");
         v->cur_v = vc_resize(ctx->r, rhs, v->ti.width, v->ti.is_signed);
         return true;
      }
      const int32_t sidx = vc_find_sig_idx(ctx, decl);
      if (sidx < 0)
         return vc_fail(ctx, "unknown signal target");
      const vc_sig_t *s = &(ctx->sigs.items[sidx]);
      ctx->sig_val[sidx] = vc_resize(ctx->r, rhs, s->ti.width, s->ti.is_signed);
      ctx->sig_written[sidx] = 1;
      return true;
   }

   if (tree_kind(target) == T_ARRAY_REF && tree_params(target) == 1) {
      tree_t base_e = tree_value(target);
      if (tree_kind(base_e) != T_REF)
         return vc_fail(ctx, "nested array ref target");
      tree_t decl = tree_ref(base_e);
      tree_t idx_e = tree_value(tree_param(target, 0));
      int64_t cidx = 0;

      int32_t cur_v = -1;
      const vc_type_info_t *bti = NULL;
      vc_var_t *var = NULL;
      int32_t sidx = -1;

      if (is_var) {
         var = vc_find_var(ctx, decl);
         if (var == NULL || var->cur_v < 0)
            return vc_fail(ctx, "unknown var array target");
         cur_v = var->cur_v;
         bti = &(var->ti);
      }
      else {
         sidx = vc_find_sig_idx(ctx, decl);
         if (sidx < 0)
            return vc_fail(ctx, "unknown sig array target");
         bti = &(ctx->sigs.items[sidx].ti);
         cur_v = (ctx->sig_val[sidx] >= 0)
            ? ctx->sig_val[sidx]
            : vc_net_rd(ctx->r, ctx->sigs.items[sidx].net_id);
      }

      int32_t updated = -1;
      if (folded_int(idx_e, &cidx)) {
         const int64_t bit = vc_idx_to_bit(bti, cidx);
         if (bit < 0 || bit >= (int64_t)bti->width)
            return vc_fail(ctx, "array ref target OOB");
         updated = vc_part_insert(ctx->r, cur_v, (uint32_t)bit, 1, rhs);
      }
      else {
         int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
         if (idx_v < 0)
            return false;
         int32_t r_v = vc_const_u64(ctx->r, 32, true, true,
                                    (uint64_t)bti->right, 0);
         idx_v = vc_resize(ctx->r, idx_v, 32, true);
         int32_t bit_v = bti->is_ascending
            ? vc_binary(ctx->r, CORE_OP_SUB, 32, true, true, r_v, idx_v)
            : vc_binary(ctx->r, CORE_OP_SUB, 32, true, true, idx_v, r_v);
         rhs = vc_resize(ctx->r, rhs, 1, false);
         const bool ts = (ctx->r->verts.items[cur_v].is_two_state != 0)
            && (ctx->r->verts.items[rhs].is_two_state != 0);
         updated = vc_add_vert(ctx->r, CORE_OP_DYN_INSERT, bti->width,
                               bti->is_signed, ts);
         ctx->r->verts.items[updated].a = cur_v;
         ctx->r->verts.items[updated].b = bit_v;
         ctx->r->verts.items[updated].c = rhs;
         ctx->r->verts.items[updated].ins_width = 1;
      }

      if (is_var)
         var->cur_v = updated;
      else {
         ctx->sig_val[sidx] = updated;
         ctx->sig_written[sidx] = 1;
      }
      return true;
   }

   if (tree_kind(target) == T_ARRAY_SLICE) {
      tree_t base_e = tree_value(target);
      if (tree_kind(base_e) != T_REF)
         return vc_fail(ctx, "nested slice target");
      tree_t decl = tree_ref(base_e);
      tree_t rng = tree_range(target, 0);
      int64_t left = 0, right = 0;
      if (!folded_int(tree_left(rng), &left)
          || !folded_int(tree_right(rng), &right))
         return vc_fail(ctx, "non-constant slice target");
      const range_kind_t dir = tree_subkind(rng);
      const int64_t len = (dir == RANGE_TO)
         ? (right - left + 1) : (left - right + 1);
      if (len <= 0)
         return vc_fail(ctx, "null slice target");

      int32_t cur_v = -1;
      const vc_type_info_t *bti = NULL;
      vc_var_t *var = NULL;
      int32_t sidx = -1;
      if (is_var) {
         var = vc_find_var(ctx, decl);
         if (var == NULL || var->cur_v < 0)
            return vc_fail(ctx, "unknown var slice target");
         cur_v = var->cur_v;
         bti = &(var->ti);
      }
      else {
         sidx = vc_find_sig_idx(ctx, decl);
         if (sidx < 0)
            return vc_fail(ctx, "unknown sig slice target");
         bti = &(ctx->sigs.items[sidx].ti);
         cur_v = (ctx->sig_val[sidx] >= 0)
            ? ctx->sig_val[sidx]
            : vc_net_rd(ctx->r, ctx->sigs.items[sidx].net_id);
      }
      const int64_t b0 = vc_idx_to_bit(bti, left);
      const int64_t b1 = vc_idx_to_bit(bti, right);
      const int64_t lo = MIN(b0, b1);
      if (lo < 0 || lo + len > (int64_t)bti->width)
         return vc_fail(ctx, "slice target OOB");
      int32_t updated = vc_part_insert(ctx->r, cur_v, (uint32_t)lo,
                                       (uint32_t)len, rhs);
      if (is_var)
         var->cur_v = updated;
      else {
         ctx->sig_val[sidx] = updated;
         ctx->sig_written[sidx] = 1;
      }
      return true;
   }

   return vc_fail(ctx, "unsupported assignment target");
}

static bool vc_lower_stmt(vc_ctx_t *ctx, tree_t s, bool use_ssa)
{
   if (ctx->failed)
      return false;

   switch (tree_kind(s)) {
   case T_NULL:
      return true;

   case T_SIGNAL_ASSIGN:
      {
         if (tree_waveforms(s) != 1)
            return vc_fail(ctx, "multi-waveform signal assign");
         tree_t wf = tree_waveform(s, 0);
         if (tree_has_delay(wf)) {
            int64_t d = 0;
            if (!folded_int(tree_delay(wf), &d) || d != 0)
               return vc_fail(ctx, "nonzero delay signal assign");
         }
         if (!tree_has_value(wf))
            return vc_fail(ctx, "null waveform");
         int32_t rhs = vc_lower_expr(ctx, tree_value(wf), use_ssa);
         if (rhs < 0)
            return false;
         return vc_lower_target_assign(ctx, tree_target(s), rhs, false, use_ssa);
      }

   case T_VAR_ASSIGN:
      {
         int32_t rhs = vc_lower_expr(ctx, tree_value(s), use_ssa);
         if (rhs < 0)
            return false;
         return vc_lower_target_assign(ctx, tree_target(s), rhs, true, use_ssa);
      }

   case T_IF:
      {
         const unsigned ns = ctx->sigs.count;
         const unsigned nv = ctx->vars.count;
         const int nconds = tree_conds(s);

         int32_t *base_s = xmalloc_array(MAX(1u, ns), sizeof(int32_t));
         uint8_t *base_w = xmalloc_array(MAX(1u, ns), 1);
         int32_t *base_v = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
         memcpy(base_s, ctx->sig_val, ns * sizeof(int32_t));
         memcpy(base_w, ctx->sig_written, ns);
         for (unsigned i = 0; i < nv; i++)
            base_v[i] = ctx->vars.items[i].cur_v;

         int32_t *conds = xmalloc_array(nconds, sizeof(int32_t));
         int32_t **br_s = xcalloc_array(nconds, sizeof(int32_t *));
         uint8_t **br_w = xcalloc_array(nconds, sizeof(uint8_t *));
         int32_t **br_v = xcalloc_array(nconds, sizeof(int32_t *));
         bool has_else = false;

         for (int c = 0; c < nconds; c++) {
            tree_t ce = tree_cond(s, c);
            if (tree_has_value(ce)) {
               conds[c] = vc_lower_expr(ctx, tree_value(ce), use_ssa);
               if (conds[c] < 0)
                  goto if_fail;
               conds[c] = vc_coerce_bool1(ctx, conds[c]);
            }
            else {
               conds[c] = -1;
               has_else = true;
            }
            memcpy(ctx->sig_val, base_s, ns * sizeof(int32_t));
            memset(ctx->sig_written, 0, ns);
            for (unsigned i = 0; i < nv; i++)
               ctx->vars.items[i].cur_v = base_v[i];

            if (!vc_lower_stmt_list(ctx, ce, 0, tree_stmts(ce), use_ssa))
               goto if_fail;

            br_s[c] = xmalloc_array(MAX(1u, ns), sizeof(int32_t));
            br_w[c] = xmalloc_array(MAX(1u, ns), 1);
            br_v[c] = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
            memcpy(br_s[c], ctx->sig_val, ns * sizeof(int32_t));
            memcpy(br_w[c], ctx->sig_written, ns);
            for (unsigned i = 0; i < nv; i++)
               br_v[c][i] = ctx->vars.items[i].cur_v;
         }

         // Merge from else backwards
         for (unsigned i = 0; i < ns; i++) {
            bool any_w = false;
            for (int c = 0; c < nconds; c++)
               if (br_w[c][i]) { any_w = true; break; }
            if (!any_w) {
               ctx->sig_val[i] = base_s[i];
               ctx->sig_written[i] = base_w[i];
               continue;
            }
            int32_t cur = has_else ? br_s[nconds - 1][i] : base_s[i];
            if (cur < 0)
               cur = vc_net_rd(ctx->r, ctx->sigs.items[i].net_id);
            const vc_sig_t *sg = &(ctx->sigs.items[i]);
            for (int c = (has_else ? nconds - 2 : nconds - 1); c >= 0; c--) {
               int32_t tv = br_s[c][i];
               if (tv < 0)
                  tv = (base_s[i] >= 0) ? base_s[i] : vc_net_rd(ctx->r, sg->net_id);
               if (tv != cur) {
                  const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, conds[c], tv, cur, sg->ti.width,
                               sg->ti.is_signed, ts);
               }
            }
            ctx->sig_val[i] = cur;
            ctx->sig_written[i] = 1;
         }

         for (unsigned i = 0; i < nv; i++) {
            int32_t cur = has_else ? br_v[nconds - 1][i] : base_v[i];
            const vc_var_t *vr = &(ctx->vars.items[i]);
            for (int c = (has_else ? nconds - 2 : nconds - 1); c >= 0; c--) {
               int32_t tv = br_v[c][i];
               if (tv != cur && tv >= 0 && cur >= 0) {
                  const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, conds[c], tv, cur, vr->ti.width,
                               vr->ti.is_signed, ts);
               }
            }
            ctx->vars.items[i].cur_v = cur;
         }

         for (int c = 0; c < nconds; c++) {
            free(br_s[c]); free(br_w[c]); free(br_v[c]);
         }
         free(conds); free(br_s); free(br_w); free(br_v);
         free(base_s); free(base_w); free(base_v);
         return true;

      if_fail:
         for (int c = 0; c < nconds; c++) {
            free(br_s[c]); free(br_w[c]); free(br_v[c]);
         }
         free(conds); free(br_s); free(br_w); free(br_v);
         free(base_s); free(base_w); free(base_v);
         return false;
      }

   case T_CASE:
      {
         int32_t sel = vc_lower_expr(ctx, tree_value(s), use_ssa);
         if (sel < 0)
            return false;
         const uint32_t sel_w = ctx->r->verts.items[sel].width;
         const unsigned ns = ctx->sigs.count;
         const unsigned nv = ctx->vars.count;
         const int nalts = tree_stmts(s);

         int32_t *base_s = xmalloc_array(MAX(1u, ns), sizeof(int32_t));
         uint8_t *base_w = xmalloc_array(MAX(1u, ns), 1);
         int32_t *base_v = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
         memcpy(base_s, ctx->sig_val, ns * sizeof(int32_t));
         memcpy(base_w, ctx->sig_written, ns);
         for (unsigned i = 0; i < nv; i++)
            base_v[i] = ctx->vars.items[i].cur_v;

         int32_t *alt_cond = xmalloc_array(nalts, sizeof(int32_t));
         int32_t **br_s = xcalloc_array(nalts, sizeof(int32_t *));
         uint8_t **br_w = xcalloc_array(nalts, sizeof(uint8_t *));
         int32_t **br_v = xcalloc_array(nalts, sizeof(int32_t *));
         int others_idx = -1;

         for (int a = 0; a < nalts; a++) {
            tree_t alt = tree_stmt(s, a);
            const int nassocs = tree_assocs(alt);
            int32_t cond = -1;
            bool is_others = false;
            for (int k = 0; k < nassocs; k++) {
               tree_t ch = tree_assoc(alt, k);
               if (tree_subkind(ch) == A_OTHERS) {
                  is_others = true;
                  others_idx = a;
                  break;
               }
               else if (tree_subkind(ch) == A_NAMED) {
                  int32_t cv = vc_lower_expr(ctx, tree_name(ch), false);
                  if (cv < 0)
                     goto case_fail;
                  cv = vc_resize(ctx->r, cv, sel_w, false);
                  int32_t eq = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true,
                                         sel, cv);
                  cond = (cond < 0) ? eq : vc_binary(ctx->r, CORE_OP_OR, 1,
                                                     false, true, cond, eq);
               }
               else if (tree_subkind(ch) == A_RANGE) {
                  tree_t rng = tree_range(ch, 0);
                  int64_t lo = 0, hi = 0;
                  if (!folded_bounds(rng, &lo, &hi))
                     goto case_fail;
                  const bool sgn = ctx->r->verts.items[sel].is_signed != 0;
                  int32_t lo_v = vc_const_u64(ctx->r, sel_w, sgn, true, (uint64_t)lo, 0);
                  int32_t hi_v = vc_const_u64(ctx->r, sel_w, sgn, true, (uint64_t)hi, 0);
                  int32_t ge = vc_binary(ctx->r, CORE_OP_GE, 1, sgn, true, sel, lo_v);
                  int32_t le = vc_binary(ctx->r, CORE_OP_LE, 1, sgn, true, sel, hi_v);
                  int32_t inr = vc_binary(ctx->r, CORE_OP_AND, 1, false, true, ge, le);
                  cond = (cond < 0) ? inr : vc_binary(ctx->r, CORE_OP_OR, 1,
                                                      false, true, cond, inr);
               }
               else
                  goto case_fail;
            }
            alt_cond[a] = is_others ? -1 : cond;

            memcpy(ctx->sig_val, base_s, ns * sizeof(int32_t));
            memset(ctx->sig_written, 0, ns);
            for (unsigned i = 0; i < nv; i++)
               ctx->vars.items[i].cur_v = base_v[i];

            if (!vc_lower_stmt_list(ctx, alt, 0, tree_stmts(alt), use_ssa))
               goto case_fail;

            br_s[a] = xmalloc_array(MAX(1u, ns), sizeof(int32_t));
            br_w[a] = xmalloc_array(MAX(1u, ns), 1);
            br_v[a] = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
            memcpy(br_s[a], ctx->sig_val, ns * sizeof(int32_t));
            memcpy(br_w[a], ctx->sig_written, ns);
            for (unsigned i = 0; i < nv; i++)
               br_v[a][i] = ctx->vars.items[i].cur_v;
         }

         for (unsigned i = 0; i < ns; i++) {
            bool any_w = false;
            for (int a = 0; a < nalts; a++)
               if (br_w[a][i]) { any_w = true; break; }
            if (!any_w) {
               ctx->sig_val[i] = base_s[i];
               ctx->sig_written[i] = base_w[i];
               continue;
            }
            const vc_sig_t *sg = &(ctx->sigs.items[i]);
            int32_t cur = (others_idx >= 0) ? br_s[others_idx][i] : base_s[i];
            if (cur < 0)
               cur = vc_net_rd(ctx->r, sg->net_id);
            for (int a = nalts - 1; a >= 0; a--) {
               if (a == others_idx || alt_cond[a] < 0)
                  continue;
               int32_t tv = br_s[a][i];
               if (tv < 0)
                  tv = (base_s[i] >= 0) ? base_s[i] : vc_net_rd(ctx->r, sg->net_id);
               if (tv != cur) {
                  const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, alt_cond[a], tv, cur, sg->ti.width,
                               sg->ti.is_signed, ts);
               }
            }
            ctx->sig_val[i] = cur;
            ctx->sig_written[i] = 1;
         }

         for (unsigned i = 0; i < nv; i++) {
            int32_t cur = (others_idx >= 0) ? br_v[others_idx][i] : base_v[i];
            const vc_var_t *vr = &(ctx->vars.items[i]);
            for (int a = nalts - 1; a >= 0; a--) {
               if (a == others_idx || alt_cond[a] < 0)
                  continue;
               int32_t tv = br_v[a][i];
               if (tv != cur && tv >= 0 && cur >= 0) {
                  const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, alt_cond[a], tv, cur, vr->ti.width,
                               vr->ti.is_signed, ts);
               }
            }
            ctx->vars.items[i].cur_v = cur;
         }

         for (int a = 0; a < nalts; a++) {
            free(br_s[a]); free(br_w[a]); free(br_v[a]);
         }
         free(alt_cond); free(br_s); free(br_w); free(br_v);
         free(base_s); free(base_w); free(base_v);
         return true;

      case_fail:
         for (int a = 0; a < nalts; a++) {
            free(br_s[a]); free(br_w[a]); free(br_v[a]);
         }
         free(alt_cond); free(br_s); free(br_w); free(br_v);
         free(base_s); free(base_w); free(base_v);
         return vc_fail(ctx, "unsupported case statement");
      }

   default:
      return vc_fail(ctx, "unsupported statement kind");
   }
}

static bool vc_lower_stmt_list(vc_ctx_t *ctx, tree_t container,
                               int start_idx, int end_idx, bool use_ssa)
{
   for (int i = start_idx; i < end_idx; i++) {
      tree_t s = tree_stmt(container, i);
      if (tree_kind(s) == T_WAIT)
         continue;
      if (!vc_lower_stmt(ctx, s, use_ssa))
         return false;
   }
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Clocked Process Edge Recognition (rising_edge / falling_edge / clk'event)

typedef struct {
   bool        matched;
   int32_t     clk_sig_idx;
   core_edge_t edge;
   uint8_t     clk_t0;   // CORE_CLK_VHDL_RISING or CORE_CLK_VHDL_EVENT1
} vc_edge_match_t;

static bool vc_match_clk_edge(vc_ctx_t *ctx, tree_t cond, vc_edge_match_t *out)
{
   memset(out, 0, sizeof(*out));
   if (cond == NULL || tree_kind(cond) != T_FCALL)
      return false;

   tree_t fn = tree_ref(cond);
   const char *fname = istr(tree_ident(fn));
   const int nparams = tree_params(cond);

   // IEEE 1164 rising_edge(clk) / falling_edge(clk)
   if (nparams == 1 && (strcasecmp(fname, "RISING_EDGE") == 0
                        || strcasecmp(fname, "FALLING_EDGE") == 0)) {
      tree_t arg = tree_value(tree_param(cond, 0));
      if (tree_kind(arg) != T_REF)
         return false;
      const int32_t sidx = vc_find_sig_idx(ctx, tree_ref(arg));
      if (sidx < 0 || ctx->sigs.items[sidx].ti.width != 1)
         return false;
      out->matched = true;
      out->clk_sig_idx = sidx;
      out->edge = (strcasecmp(fname, "RISING_EDGE") == 0)
         ? CORE_EDGE_POS : CORE_EDGE_NEG;
      out->clk_t0 = CORE_CLK_VHDL_RISING;
      return true;
   }

   // Legacy clk'event and clk = '1' (or clk = '1' and clk'event)
   if (nparams == 2 && strcmp(fname, "\"and\"") == 0) {
      tree_t p0 = tree_value(tree_param(cond, 0));
      tree_t p1 = tree_value(tree_param(cond, 1));
      tree_t attr = NULL, eq = NULL;
      if (tree_kind(p0) == T_ATTR_REF && tree_kind(p1) == T_FCALL) {
         attr = p0; eq = p1;
      }
      else if (tree_kind(p1) == T_ATTR_REF && tree_kind(p0) == T_FCALL) {
         attr = p1; eq = p0;
      }
      if (attr == NULL || tree_subkind(attr) != ATTR_EVENT)
         return false;
      tree_t clk_e = tree_name(attr);
      if (tree_kind(clk_e) != T_REF)
         return false;
      tree_t clk_decl = tree_ref(clk_e);
      if (strcmp(istr(tree_ident(tree_ref(eq))), "\"=\"") != 0
          || tree_params(eq) != 2)
         return false;
      tree_t e0 = tree_value(tree_param(eq, 0));
      tree_t e1 = tree_value(tree_param(eq, 1));
      tree_t lit = NULL;
      if (tree_kind(e0) == T_REF && tree_ref(e0) == clk_decl)
         lit = e1;
      else if (tree_kind(e1) == T_REF && tree_ref(e1) == clk_decl)
         lit = e0;
      if (lit == NULL || tree_kind(lit) != T_REF
          || tree_kind(tree_ref(lit)) != T_ENUM_LIT)
         return false;
      const int32_t sidx = vc_find_sig_idx(ctx, clk_decl);
      if (sidx < 0 || ctx->sigs.items[sidx].ti.width != 1)
         return false;
      int64_t ord = tree_pos(tree_ref(lit));
      const bool is_std = (ctx->sigs.items[sidx].ti.elem_kind == VISIG_STD_LOGIC);
      core_edge_t edge = CORE_EDGE_NONE;
      if (is_std) {
         if (ord == 3) edge = CORE_EDGE_POS;       // '1'
         else if (ord == 2) edge = CORE_EDGE_NEG;  // '0'
      }
      else {
         if (ord == 1) edge = CORE_EDGE_POS;
         else if (ord == 0) edge = CORE_EDGE_NEG;
      }
      if (edge == CORE_EDGE_NONE)
         return false;
      out->matched = true;
      out->clk_sig_idx = sidx;
      out->edge = edge;
      out->clk_t0 = CORE_CLK_VHDL_EVENT1;
      return true;
   }

   return false;
}

static bool vc_match_arst_cond(vc_ctx_t *ctx, tree_t cond,
                               int32_t *rst_sig_out, core_edge_t *rst_edge_out)
{
   if (cond == NULL || tree_kind(cond) != T_FCALL)
      return false;
   if (strcmp(istr(tree_ident(tree_ref(cond))), "\"=\"") != 0
       || tree_params(cond) != 2)
      return false;
   tree_t e0 = tree_value(tree_param(cond, 0));
   tree_t e1 = tree_value(tree_param(cond, 1));
   tree_t sig_e = NULL, lit_e = NULL;
   if (tree_kind(e0) == T_REF && tree_kind(e1) == T_REF) {
      if (tree_kind(tree_ref(e1)) == T_ENUM_LIT) { sig_e = e0; lit_e = e1; }
      else if (tree_kind(tree_ref(e0)) == T_ENUM_LIT) { sig_e = e1; lit_e = e0; }
   }
   if (sig_e == NULL)
      return false;
   const int32_t sidx = vc_find_sig_idx(ctx, tree_ref(sig_e));
   if (sidx < 0 || ctx->sigs.items[sidx].ti.width != 1)
      return false;
   const int64_t ord = tree_pos(tree_ref(lit_e));
   const bool is_std = (ctx->sigs.items[sidx].ti.elem_kind == VISIG_STD_LOGIC);
   if (is_std) {
      if (ord == 3) { *rst_sig_out = sidx; *rst_edge_out = CORE_EDGE_POS; return true; }
      if (ord == 2) { *rst_sig_out = sidx; *rst_edge_out = CORE_EDGE_NEG; return true; }
   }
   else {
      if (ord == 1) { *rst_sig_out = sidx; *rst_edge_out = CORE_EDGE_POS; return true; }
      if (ord == 0) { *rst_sig_out = sidx; *rst_edge_out = CORE_EDGE_NEG; return true; }
   }
   return false;
}

static bool vc_init_proc_vars(vc_ctx_t *ctx, tree_t proc)
{
   ACLEAR(ctx->vars);
   if (ctx->var_map != NULL) {
      hash_free(ctx->var_map);
      ctx->var_map = NULL;
   }
   const int ndecls = tree_decls(proc);
   if (ndecls == 0)
      return true;
   ctx->var_map = hash_new(MAX(8, ndecls * 2));
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(proc, i);
      if (tree_kind(d) == T_CONST_DECL)
         continue;
      if (tree_kind(d) != T_VAR_DECL)
         return vc_fail(ctx, "unsupported process decl");
      vc_var_t v = { .decl = d, .cur_v = -1 };
      if (!vc_classify_type(tree_type(d), &v.ti))
         return vc_fail(ctx, "unsupported var type");
      if (tree_has_value(d)) {
         v.cur_v = vc_lower_expr(ctx, tree_value(d), false);
         if (v.cur_v < 0)
            return false;
      }
      else if (v.ti.is_two_state)
         v.cur_v = vc_const_u64(ctx->r, v.ti.width, v.ti.is_signed, true, 0, 0);
      else
         v.cur_v = vc_const_u64(ctx->r, v.ti.width, false, false, 0, UINT64_MAX);
      const uintptr_t idx = ctx->vars.count;
      APUSH(ctx->vars, v);
      hash_put(ctx->var_map, d, (void *)(idx + 1));
   }
   return true;
}

static bool vc_lower_process(vc_ctx_t *ctx, tree_t proc)
{
   const int nstmts = tree_stmts(proc);
   if (nstmts == 0)
      return true;

   // Must end with a single sensitivity T_WAIT (no multi-wait or wait for)
   int body_end = nstmts;
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(proc, i);
      if (tree_kind(s) == T_WAIT) {
         if (i != nstmts - 1 || tree_has_delay(s) || tree_has_value(s))
            return vc_fail(ctx, "non-sensitivity wait");
         if (tree_triggers(s) == 0)
            return vc_fail(ctx, "empty wait");
         body_end = i;
      }
   }
   if (body_end == 0)
      return true;

   if (!vc_init_proc_vars(ctx, proc))
      return false;

   // Check for clocked process: single T_IF at top level
   if (body_end == 1 && tree_kind(tree_stmt(proc, 0)) == T_IF) {
      tree_t top_if = tree_stmt(proc, 0);
      const int nconds = tree_conds(top_if);
      vc_edge_match_t em;
      int32_t rst_sidx = -1;
      core_edge_t rst_edge = CORE_EDGE_NONE;
      tree_t rst_branch = NULL;
      tree_t clk_branch = NULL;

      if (nconds == 1 && tree_has_value(tree_cond(top_if, 0))
          && vc_match_clk_edge(ctx, tree_value(tree_cond(top_if, 0)), &em)) {
         clk_branch = tree_cond(top_if, 0);
      }
      else if (nconds == 2
               && tree_has_value(tree_cond(top_if, 0))
               && tree_has_value(tree_cond(top_if, 1))
               && vc_match_arst_cond(ctx, tree_value(tree_cond(top_if, 0)),
                                     &rst_sidx, &rst_edge)
               && vc_match_clk_edge(ctx, tree_value(tree_cond(top_if, 1)), &em)) {
         rst_branch = tree_cond(top_if, 0);
         clk_branch = tree_cond(top_if, 1);
      }

      if (clk_branch != NULL) {
         const unsigned ns = ctx->sigs.count;
         int32_t *rst_vals = xmalloc_array(MAX(1u, ns), sizeof(int32_t));
         uint8_t *rst_wr   = xcalloc_array(MAX(1u, ns), 1);
         for (unsigned i = 0; i < ns; i++) rst_vals[i] = -1;

         if (rst_branch != NULL) {
            for (unsigned i = 0; i < ns; i++) ctx->sig_val[i] = -1;
            memset(ctx->sig_written, 0, ns);
            if (!vc_lower_stmt_list(ctx, rst_branch, 0, tree_stmts(rst_branch), false)) {
               free(rst_vals); free(rst_wr);
               return false;
            }
            memcpy(rst_vals, ctx->sig_val, ns * sizeof(int32_t));
            memcpy(rst_wr, ctx->sig_written, ns);
         }

         for (unsigned i = 0; i < ns; i++) ctx->sig_val[i] = -1;
         memset(ctx->sig_written, 0, ns);
         if (!vc_lower_stmt_list(ctx, clk_branch, 0, tree_stmts(clk_branch), false)) {
            free(rst_vals); free(rst_wr);
            return false;
         }

         const int32_t clk_nid = ctx->sigs.items[em.clk_sig_idx].net_id;
         ctx->r->nets.items[clk_nid].flags |= CORE_NET_CLOCK;
         const int32_t rst_nid = (rst_sidx >= 0)
            ? ctx->sigs.items[rst_sidx].net_id : -1;
         if (rst_nid >= 0)
            ctx->r->nets.items[rst_nid].flags |= CORE_NET_ASYNC_RST;

         for (unsigned i = 0; i < ns; i++) {
            if (!ctx->sig_written[i] && !rst_wr[i])
               continue;
            vc_sig_t *sg = &(ctx->sigs.items[i]);
            if (sg->driven_by_comb || sg->driven_by_ff) {
               free(rst_vals); free(rst_wr);
               return vc_fail(ctx, "multiple drivers on signal");
            }
            sg->driven_by_ff = true;
            sg->driver_count++;
            ctx->r->nets.items[sg->net_id].flags |= CORE_NET_FF;

            int32_t d_v = ctx->sig_written[i]
               ? ctx->sig_val[i] : vc_net_rd(ctx->r, sg->net_id);
            int32_t rv = (rst_wr[i] && rst_vals[i] >= 0) ? rst_vals[i] : -1;
            int32_t ff_rst_nid = (rv >= 0) ? rst_nid : -1;
            core_edge_t ff_rst_edge = (rv >= 0) ? rst_edge : CORE_EDGE_NONE;

            const int32_t fvid = vc_add_vert(ctx->r, CORE_OP_FF, sg->ti.width,
                                             sg->ti.is_signed,
                                             sg->ti.is_two_state);
            core_ff_t ff = {
               .vert_id       = fvid,
               .net_id        = sg->net_id,
               .clk_net       = clk_nid,
               .clk_bit       = 0,
               .clk_edge      = em.edge,
               .clk_t0        = em.clk_t0,
               .rst_net       = ff_rst_nid,
               .rst_bit       = 0,
               .rst_edge      = ff_rst_edge,
               .rst_val_v     = rv,
               .en_v          = -1,
               .d_v           = d_v,
               .xedge_rst_net = -1,
               .xedge_d_v     = -1,
            };
            ctx->r->verts.items[fvid].aux_id = (int32_t)ctx->r->ffs.count;
            ctx->r->verts.items[fvid].a = d_v;
            ctx->r->verts.items[fvid].b = -1;
            ctx->r->verts.items[fvid].c = rv;
            APUSH(ctx->r->ffs, ff);
         }

         free(rst_vals);
         free(rst_wr);
         return true;
      }
   }

   // Combinational process
   const unsigned ns = ctx->sigs.count;
   for (unsigned i = 0; i < ns; i++) ctx->sig_val[i] = -1;
   memset(ctx->sig_written, 0, ns);

   if (!vc_lower_stmt_list(ctx, proc, 0, body_end, false))
      return false;

   for (unsigned i = 0; i < ns; i++) {
      if (!ctx->sig_written[i])
         continue;
      vc_sig_t *sg = &(ctx->sigs.items[i]);
      if (sg->driven_by_comb || sg->driven_by_ff)
         return vc_fail(ctx, "multiple drivers on comb signal");
      sg->driven_by_comb = true;
      sg->driver_count++;
      ctx->r->nets.items[sg->net_id].driver_v = ctx->sig_val[i];
      ctx->r->nets.items[sg->net_id].flags |= CORE_NET_PROC_COMB;
   }
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Single-Block Region Flattener (M3.1)

static core_region_t *vc_try_lower_flat_block(tree_t block, unsigned min_procs)
{
   // Must have no child T_BLOCKs in M3.1 (hierarchy flattening arrives in M3.2)
   unsigned n_procs = 0;
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_BLOCK)
         return NULL;
      if (tree_kind(s) == T_PSL_DIRECT)
         return NULL;
      if (tree_kind(s) == T_PROCESS)
         n_procs++;
   }
   if (n_procs < min_procs || n_procs == 0)
      return NULL;

   tree_t hier = tree_decl(block, 0);
   if (hier == NULL || tree_kind(hier) != T_HIER
       || tree_subkind(hier) == T_VERILOG)
      return NULL;

   core_region_t *r = xcalloc(sizeof(core_region_t));
   r->root_block = block;
   r->root_name  = tree_ident(hier);
   r->flags      = CORE_REG_VHDL;
   APUSH(r->blocks, block);

   vc_ctx_t ctx = {
      .r           = r,
      .root_block  = block,
      .root_name   = r->root_name,
      .decl_to_sig = hash_new(64),
   };

   // Register ports
   const int nports = tree_ports(block);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(block, i);
      vc_sig_t sg = {
         .decl        = p,
         .owner_block = block,
         .is_port     = true,
         .port_mode   = tree_subkind(p),
      };
      if (sg.port_mode == PORT_INOUT || sg.port_mode == PORT_LINKAGE) {
         vc_fail(&ctx, "inout port");
         goto cleanup;
      }
      if (!vc_classify_type(tree_type(p), &sg.ti)) {
         vc_fail(&ctx, "unsupported port type");
         goto cleanup;
      }
      uint32_t nfl = 0;
      if (sg.port_mode == PORT_IN)
         nfl |= CORE_NET_INPUT;
      else
         nfl |= CORE_NET_OUTPUT;
      if (sg.ti.is_scalar_int)
         nfl |= CORE_NET_SCALAR_INT;
      if (sg.ti.elem_kind == VISIG_STD_LOGIC)
         nfl |= CORE_NET_INIT_STD_U;

      ident_t hname = ident_prefix(r->root_name, tree_ident(p), '.');
      sg.net_id = vc_add_net(r, sg.ti.width, sg.ti.is_signed,
                             sg.ti.is_two_state, nfl, block, hname);

      if (tree_has_value(p)) {
         int32_t iv = vc_lower_expr(&ctx, tree_value(p), false);
         if (iv < 0)
            goto cleanup;
         r->nets.items[sg.net_id].init_v = iv;
         r->nets.items[sg.net_id].flags &= ~CORE_NET_INIT_STD_U;
      }

      const uintptr_t sidx = ctx.sigs.count;
      APUSH(ctx.sigs, sg);
      hash_put(ctx.decl_to_sig, p, (void *)(sidx + 1));

      core_vhdl_bind_t bind = {
         .decl        = p,
         .owner_block = block,
      };
      if (sg.port_mode == PORT_IN) {
         APUSH(r->inputs, sg.net_id);
         APUSH(r->input_ports, NULL);
         APUSH(r->vhdl_in_binds, bind);
      }
      else {
         APUSH(r->outputs, sg.net_id);
         APUSH(r->output_ports, NULL);
         APUSH(r->vhdl_out_binds, bind);
      }
   }

   // Register local signals
   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(block, i);
      if (tree_kind(d) != T_SIGNAL_DECL)
         continue;
      vc_sig_t sg = {
         .decl        = d,
         .owner_block = block,
      };
      if (!vc_classify_type(tree_type(d), &sg.ti)) {
         vc_fail(&ctx, "unsupported signal type");
         goto cleanup;
      }
      uint32_t nfl = 0;
      if (sg.ti.is_scalar_int)
         nfl |= CORE_NET_SCALAR_INT;
      if (sg.ti.elem_kind == VISIG_STD_LOGIC)
         nfl |= CORE_NET_INIT_STD_U;

      ident_t hname = ident_prefix(r->root_name, tree_ident(d), '.');
      sg.net_id = vc_add_net(r, sg.ti.width, sg.ti.is_signed,
                             sg.ti.is_two_state, nfl, block, hname);

      if (tree_has_value(d)) {
         int32_t iv = vc_lower_expr(&ctx, tree_value(d), false);
         if (iv < 0)
            goto cleanup;
         r->nets.items[sg.net_id].init_v = iv;
         r->nets.items[sg.net_id].flags &= ~CORE_NET_INIT_STD_U;
      }

      const uintptr_t sidx = ctx.sigs.count;
      APUSH(ctx.sigs, sg);
      hash_put(ctx.decl_to_sig, d, (void *)(sidx + 1));
   }

   ctx.sig_val = xmalloc_array(MAX(1u, ctx.sigs.count), sizeof(int32_t));
   ctx.sig_written = xcalloc_array(MAX(1u, ctx.sigs.count), 1);

   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_PROCESS) {
         if (!vc_lower_process(&ctx, s))
            goto cleanup;
      }
   }

cleanup:
   free(ctx.sig_val);
   free(ctx.sig_written);
   ACLEAR(ctx.sigs);
   ACLEAR(ctx.vars);
   if (ctx.decl_to_sig != NULL)
      hash_free(ctx.decl_to_sig);
   if (ctx.var_map != NULL)
      hash_free(ctx.var_map);

   if (ctx.failed) {
      if (getenv("NVC_VHDL_CORE_DUMP") != NULL
          && atoi(getenv("NVC_VHDL_CORE_DUMP")) > 0)
         printf("VHDL-CORE: reject %s (%s)\n", istr(r->root_name),
                ctx.fail_reason ?: "unknown");
      ACLEAR(r->blocks);
      ACLEAR(r->nets);
      ACLEAR(r->verts);
      ACLEAR(r->arg_pool);
      ACLEAR(r->const_a);
      ACLEAR(r->const_b);
      ACLEAR(r->ffs);
      ACLEAR(r->inputs);
      ACLEAR(r->outputs);
      ACLEAR(r->input_ports);
      ACLEAR(r->output_ports);
      ACLEAR(r->vhdl_in_binds);
      ACLEAR(r->vhdl_out_binds);
      ACLEAR(r->vhdl_mat_binds);
      ACLEAR(r->vhdl_obs_procs);
      free(r);
      return NULL;
   }

   if (getenv("NVC_VHDL_CORE_DUMP") != NULL
       && atoi(getenv("NVC_VHDL_CORE_DUMP")) > 0)
      printf("VHDL-CORE: lowered %s (procs=%u nets=%u ffs=%u in=%u out=%u)\n",
             istr(r->root_name), n_procs, r->nets.count, r->ffs.count,
             r->inputs.count, r->outputs.count);
   return r;
}

static void vc_walk_blocks(tree_t block, unsigned min_procs,
                           core_design_t **design_io, tree_t top)
{
   tree_t hier = tree_decl(block, 0);
   if (hier != NULL && tree_kind(hier) == T_HIER
       && tree_subkind(hier) == T_VERILOG)
      return;

   // Do not absorb the top-level testbench block itself unless it has ports
   if (tree_ports(block) > 0) {
      core_region_t *r = vc_try_lower_flat_block(block, min_procs);
      if (r != NULL) {
         if (*design_io == NULL) {
            *design_io = xcalloc(sizeof(core_design_t));
            (*design_io)->top = top;
         }
         r->id = (int32_t)(*design_io)->regions.count;
         APUSH((*design_io)->regions, r);
         return;
      }
   }

   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_BLOCK)
         vc_walk_blocks(s, min_procs, design_io, top);
   }
}

void vhdl_core_build_regions(tree_t top, core_design_t **design_io)
{
   assert(tree_kind(top) == T_ELAB);

   const int eng = opt_get_int(OPT_VHDL_ENGINE);
   const unsigned min_procs = (eng == VHDL_ENGINE_CORE)
      ? 1u : VHDL_CORE_AUTO_MIN_PROCS;

   const int ntops = tree_stmts(top);
   for (int i = 0; i < ntops; i++) {
      tree_t s = tree_stmt(top, i);
      if (tree_kind(s) == T_BLOCK)
         vc_walk_blocks(s, min_procs, design_io, top);
   }
}
