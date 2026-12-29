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
      && !access_is_full(NULL)
      && !access_has_implied_full();
}

ident_t vhdl_core_reg_helper_sym(ident_t root_name)
{
   return ident_prefix(root_name, ident_new("$core_reg"), '\0');
}

ident_t vhdl_core_find_helper_sym(ident_t root_name)
{
   return ident_prefix(root_name, ident_new("$core_find"), '\0');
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

   {
      ident_t fsym = vhdl_core_find_helper_sym(r->root_name);
      mir_unit_t *fmu = mir_unit_new(mc, fsym, tree_to_object(r->root_block),
                                     MIR_UNIT_FUNCTION, NULL);
      mir_type_t fb = mir_int_type(fmu, 0, 255);
      mir_type_t fp = mir_pointer_type(fmu, fb);
      mir_type_t fo = mir_offset_type(fmu);
      mir_set_result(fmu, fp);
      const char *rstr_s = istr(r->root_name);
      mir_value_t rptr = mir_build_address_of(
         fmu, mir_const_string(fmu, rstr_s));
      mir_value_t fargs[2] = {
         rptr,
         mir_const(fmu, fo, (int64_t)strlen(rstr_s)),
      };
      mir_value_t res = mir_build_fcall(fmu, ident_new("__svcore_find_region"),
                                        fp, MIR_NULL_STAMP, fargs, 2);
      mir_build_return(fmu, res);
      mir_optimise(fmu, MIR_PASS_O0);
      mir_put_unit(mc, fmu);
   }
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
   else if (op != CORE_OP_FF && op != CORE_OP_LATCH
            && op != CORE_OP_MEM_WR && op != CORE_OP_OPAQUE)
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

static int32_t vc_const_i64(core_region_t *r, uint32_t width, bool is_signed,
                            bool is_two_state, int64_t val)
{
   const uint32_t nw = core_nwords(width);
   const int32_t vid = vc_add_vert(r, CORE_OP_CONST, width, is_signed,
                                   is_two_state);
   core_vert_t *v = &(r->verts.items[vid]);
   v->const_off = r->const_a.count;
   v->const_nwords = nw;
   const uint64_t hi_fill = val < 0 ? ~UINT64_C(0) : 0;
   for (uint32_t w = 0; w < nw; w++) {
      const uint32_t bits = (w == nw - 1u) ? ((width - 1u) % 64u) + 1u : 64u;
      const uint64_t wm = vc_mask64(bits);
      uint64_t wa = (w == 0) ? ((uint64_t)val & wm) : (hi_fill & wm);
      APUSH(r->const_a, wa);
      APUSH(r->const_b, 0);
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

static int32_t vc_const_all_u(core_region_t *r, uint32_t width)
{
   if (width <= 64u)
      return vc_const_u64(r, width, false, false, 0, UINT64_MAX);
   const uint32_t nw = core_nwords(width);
   uint64_t *bw = xmalloc_array(nw, sizeof(uint64_t));
   for (uint32_t w = 0; w < nw; w++)
      bw[w] = UINT64_MAX;
   const int32_t vid = vc_const_words(r, width, false, false, NULL, bw, nw);
   free(bw);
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
   if (cond >= 0) {
      const core_vert_t *cv = &(r->verts.items[cond]);
      if (cv->op == CORE_OP_CONST && cv->width == 1 && cv->const_nwords >= 1
          && r->const_b.items[cv->const_off] == 0)
         return (r->const_a.items[cv->const_off] & 1u) ? t_v : f_v;
   }
   const int32_t vid = vc_add_vert(r, CORE_OP_MUX_IF, width, is_signed,
                                   is_two_state);
   r->verts.items[vid].a = cond;
   r->verts.items[vid].b = t_v;
   r->verts.items[vid].c = f_v;
   return vid;
}

// Return true if every leaf of a MUX_IF tree rooted at `vid` is a
// PART_INSERT covering [lo, lo+width) over a common non-MUX base (or that base).
static bool vc_mux_tree_has_common_base(const core_region_t *r, int32_t vid,
                                        int32_t *base_io, uint32_t lo,
                                        uint32_t width, unsigned depth,
                                        unsigned *budget)
{
   if (vid < 0 || depth > 12 || *budget == 0)
      return false;
   (*budget)--;
   if (*base_io >= 0 && vid == *base_io)
      return true;
   const core_vert_t *v = &(r->verts.items[vid]);
   if (v->op == CORE_OP_PART_INSERT) {
      const uint32_t ilo = v->bit_lo;
      const uint32_t ihi = ilo + v->ins_width;
      if ((lo >= ilo && lo + width <= ihi)
          || (lo + width <= ilo || lo >= ihi)) {
         // Sequential conditional bit-update loops chain PART_INSERT over a
         // previous MUX_IF; pushing extract across that triggers O(2^N) blowup.
         if (v->a >= 0 && r->verts.items[v->a].op == CORE_OP_MUX_IF)
            return false;
         if (*base_io < 0)
            *base_io = v->a;
         return v->a == *base_io;
      }
      return false;
   }
   if (v->op == CORE_OP_MUX_IF) {
      return vc_mux_tree_has_common_base(r, v->b, base_io, lo, width,
                                         depth + 1, budget)
         && vc_mux_tree_has_common_base(r, v->c, base_io, lo, width,
                                        depth + 1, budget);
   }
   if (v->op == CORE_OP_NET_RD && *base_io < 0) {
      *base_io = vid;
      return true;
   }
   return false;
}

static int32_t vc_extract_depth(core_region_t *r, int32_t src, uint32_t lo,
                                uint32_t width, unsigned mux_depth)
{
   for (unsigned iter = 0; iter < 512; iter++) {
      const core_vert_t sv = r->verts.items[src];
      const uint32_t sw = sv.width;
      if (lo == 0 && width == sw)
         return src;
      if (sv.op == CORE_OP_PART_INSERT) {
         const uint32_t ilo = sv.bit_lo;
         const uint32_t ihi = ilo + sv.ins_width;
         if (lo >= ilo && lo + width <= ihi) {
            src = sv.b;
            lo -= ilo;
            continue;
         }
         if (lo + width <= ilo || lo >= ihi) {
            src = sv.a;
            continue;
         }
      }
      else if (sv.op == CORE_OP_MUX_IF) {
         if (sv.b == sv.c) {
            src = sv.b;
            continue;
         }
         const core_vert_t bv = r->verts.items[sv.b];
         const core_vert_t cv = r->verts.items[sv.c];
         // Run O(1) disjoint PART_INSERT unwrapping before any recursive
         // common-base check so 32/64-iteration bit-update loops stay O(N).
         const bool b_pi = (bv.op == CORE_OP_PART_INSERT);
         const bool c_pi = (cv.op == CORE_OP_PART_INSERT);
         const bool b_disj = b_pi
            && (lo + width <= bv.bit_lo || lo >= bv.bit_lo + bv.ins_width);
         const bool c_disj = c_pi
            && (lo + width <= cv.bit_lo || lo >= cv.bit_lo + cv.ins_width);
         if (b_disj && bv.a == sv.c) {
            src = sv.c;
            continue;
         }
         if (c_disj && cv.a == sv.b) {
            src = sv.b;
            continue;
         }
         if (b_disj && c_disj && bv.a == cv.a) {
            src = bv.a;
            continue;
         }
         if (mux_depth < 8) {
            int32_t common_base = -1;
            unsigned budget = 64;
            if ((b_pi && c_pi && bv.a == cv.a)
                || vc_mux_tree_has_common_base(r, src, &common_base, lo, width,
                                               0, &budget)) {
               const int32_t tv = vc_extract_depth(r, sv.b, lo, width,
                                                   mux_depth + 1);
               const int32_t fv = vc_extract_depth(r, sv.c, lo, width,
                                                   mux_depth + 1);
               if (tv == fv)
                  return tv;
               return vc_mux(r, sv.a, tv, fv, width, false,
                             sv.is_two_state != 0);
            }
         }
      }
      break;
   }
   const core_vert_t sv = r->verts.items[src];
   const bool s2s = sv.is_two_state != 0;
   const int32_t vid = vc_add_vert(r, CORE_OP_EXTRACT, width, false, s2s);
   r->verts.items[vid].a = src;
   r->verts.items[vid].bit_lo = lo;
   return vid;
}

static int32_t vc_extract(core_region_t *r, int32_t src, uint32_t lo,
                          uint32_t width)
{
   return vc_extract_depth(r, src, lo, width, 0);
}

static int32_t vc_resize(core_region_t *r, int32_t src, uint32_t dst_w,
                         bool is_signed)
{
   const uint32_t sw = r->verts.items[src].width;
   const bool s2s = r->verts.items[src].is_two_state != 0;
   if (sw == dst_w)
      return src;
   if (sw > dst_w)
      return vc_extract(r, src, 0, dst_w);
   return vc_unary(r, is_signed ? CORE_OP_SEXT : CORE_OP_ZEXT, dst_w,
                   is_signed, s2s, src);
}

static int32_t vc_part_insert(core_region_t *r, int32_t base, uint32_t lo,
                              uint32_t w, int32_t val)
{
   const uint32_t bw = r->verts.items[base].width;
   const bool bsgn = r->verts.items[base].is_signed != 0;
   const uint32_t vw = r->verts.items[val].width;
   if (lo == 0 && w == bw && vw == bw)
      return val;
   val = vc_resize(r, val, w, false);
   const bool ts = (r->verts.items[base].is_two_state != 0)
      && (r->verts.items[val].is_two_state != 0);
   const int32_t vid = vc_add_vert(r, CORE_OP_PART_INSERT, bw, bsgn, ts);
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
      tree_t r = range_of(t, 0);
      if (r != NULL && folded_bounds(r, &low, &high)) {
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

static inline bool vc_range_is_explicit(tree_t rng)
{
   if (rng == NULL)
      return false;
   const range_kind_t rk = tree_subkind(rng);
   return rk == RANGE_TO || rk == RANGE_DOWNTO;
}

static bool vc_type_is_bit_vector(type_t t)
{
   if (t == NULL || !type_is_array(t) || dimension_of(t) != 1)
      return false;
   type_t base = type_base_recur(t);
   const well_known_t wk = is_well_known(type_ident(base));
   if (wk == W_STD_BIT_VECTOR || wk == W_IEEE_LOGIC_VECTOR
       || wk == W_IEEE_ULOGIC_VECTOR || wk == W_IEEE_UNSIGNED
       || wk == W_IEEE_SIGNED)
      return true;
   const char *nm = istr(type_ident(base));
   return strcmp(nm, "IEEE.NUMERIC_STD.UNRESOLVED_UNSIGNED") == 0
       || strcmp(nm, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0
       || strcmp(nm, "IEEE.STD_LOGIC_ARITH.UNSIGNED") == 0
       || strcmp(nm, "IEEE.STD_LOGIC_ARITH.SIGNED") == 0;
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
   if (!vc_range_is_explicit(r)
       || !folded_int(tree_left(r), &left)
       || !folded_int(tree_right(r), &right))
      return false;

   const range_kind_t dir = tree_subkind(r);
   int64_t len = (dir == RANGE_TO) ? (right - left + 1) : (left - right + 1);
   if (len <= 0 || (uint64_t)len > VC_MAX_WIDTH)
      return false;

   type_t base = type_base_recur(t);
   const char *bname = istr(type_ident(base));
   const bool is_sgn = (strcmp(bname, "IEEE.NUMERIC_STD.SIGNED") == 0
                        || strcmp(bname, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0
                        || strcmp(bname, "IEEE.STD_LOGIC_ARITH.SIGNED") == 0);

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

static inline int64_t vc_idx_to_bit(const vc_type_info_t *ti, int64_t idx)
{
   return ti->is_ascending ? (ti->right - idx) : (idx - ti->right);
}

////////////////////////////////////////////////////////////////////////////////
// Region Lowering Context (M3.2 Hierarchy Flattening + Functions + Slices)

typedef struct {
   tree_t         decl;
   tree_t         owner_block;
   vc_type_info_t ti;
   int32_t        net_id;
   int            field_path[CORE_VHDL_BIND_MAX_DEPTH];
   uint8_t        path_len;
   bool           is_port;
   bool           is_root_port;
   port_mode_t    port_mode;
   bool           driven_whole;
   bool           driven_by_ff;
   bool           has_slice_drv;
   int            driver_count;
} vc_sig_t;

typedef struct {
   tree_t         decl;
   tree_t         owner_block;
   type_t         type;
   uint32_t       leaf_start;   // First leaf in ctx->sigs (or ctx->vars)
   uint32_t       n_leaves;     // >= 1 (0 if is_mem)
   bool           is_mem;
   bool           mem_is_rec;   // element is a packed record
   int32_t        mem_nid;      // core_net_t ID if is_mem
   uint32_t       mem_depth;
   int64_t        mem_left;
   int64_t        mem_right;
   bool           mem_asc;
   uint8_t        mem_ndims;
   int64_t        mem_dim_left[4];
   int64_t        mem_dim_right[4];
   uint32_t       mem_dim_len[4];
   bool           mem_dim_asc[4];
   type_t         mem_rec_type;
   vc_type_info_t mem_elem_ti;
} vc_decl_entry_t;

typedef struct {
   int32_t  mem_nid;
   int32_t  en_v;      // 1-bit 2s enable vertex (-1 = unconditional 1)
   int32_t  addr_v;
   int32_t  data_v;
   uint32_t bit_lo;
   uint32_t bit_width;
} vc_memwr_rec_t;

typedef struct {
   tree_t         decl;
   vc_type_info_t ti;
   int32_t        cur_v;
   int32_t        ff_nid;       // >= 0 if promoted to clocked state FF
   bool           is_const_int;
   int64_t        const_ival;
} vc_var_t;

typedef struct {
   ident_t label;
   int32_t exit_v;
   int32_t next_v;
} vc_loop_frame_t;

typedef struct {
   vc_var_t        *saved_vars;
   unsigned         saved_nvars;
   hash_t          *saved_var_map;
   vc_decl_entry_t *saved_var_decls;
   unsigned         saved_nvar_decls;
   unsigned         saved_var_decls_limit;
   hash_t          *saved_var_decl_map;
   int32_t          ret_v;
   int32_t         *ret_leaves;
   uint32_t         ret_nleaves;
   type_t           ret_type;
   bool             has_ret;
   int32_t          ret_guard;   // 1-bit cond: 1 if already returned
} vc_call_frame_t;

typedef struct {
   int32_t  sig_idx;
   int32_t  net_id;
   uint32_t bit_off;
   uint32_t width;
   uint32_t flags;
} vc_ff_bind_t;

typedef struct {
   int32_t  sidx;
   int32_t  val;
   uint32_t lo;
   uint32_t hi;
   uint8_t  written;
   uint8_t  whole;
} vc_sig_undo_t;

typedef struct {
   int32_t  sidx;
   uint32_t lo;
   uint32_t hi;
   uint8_t  whole;
} vc_sig_wr_t;

typedef struct {
   int32_t  sidx;
   int32_t  val;
   uint32_t lo;
   uint32_t hi;
   uint8_t  whole;
} vc_sig_delta_t;

typedef A(vc_sig_delta_t) vc_sig_delta_list_t;

typedef struct {
   int32_t  nid;
   uint32_t lo;
   uint32_t width;
} vc_cutout_slice_t;

typedef struct {
   core_region_t *r;
   tree_t         root_block;
   ident_t        root_name;
   A(vc_sig_t)    sigs;
   A(vc_decl_entry_t) sig_decls;
   hash_t        *block_sig_maps; // tree_t block -> hash_t *(tree_t decl -> decl_idx+1)
   A(hash_t *)    owned_sig_maps; // For cleanup
   tree_t         cur_block;      // Active lexical block for T_REF resolution

   // Pending memory writes during clocked process lowering
   A(vc_memwr_rec_t) pending_memwrs;
   A(int32_t)        pending_guards;
   A(vc_ff_bind_t) ff_binds;
   bool           has_local_var_ff;
   unsigned       n_local_var_ffs;
   bool           obs_unsafe;
   bool           in_clk_body;

   // Block parent map inside region (for nested for-generate / generic resolution)
   hash_t        *block_parent;  // tree_t child_block -> tree_t parent_block

   // Active generic bindings for current block + its ancestors in region
   A(int64_t)     gen_vals;
   hash_t        *gen_map;       // tree_t generic_decl -> (void *)(uintptr_t)(idx + 1)
   hash_t        *gen_expr_map;  // tree_t generic_decl -> tree_t value_expr (all types)

   // Per-process / per-call local bindings (vars, params, loop indices)
   A(vc_var_t)        vars;
   hash_t            *var_map;       // tree_t decl -> (void *)(uintptr_t)(idx + 1)
   A(vc_decl_entry_t) var_decls;
   hash_t            *var_decl_map;  // tree_t decl -> (void *)(uintptr_t)(idx + 1)
   A(tree_t)          port_cutouts;  // Child blocks carved out with PORT_OUT ports
   A(tree_t)          unpromotable_blocks; // Blocks causing promotable=0
   hset_t            *forced_cutouts;      // Optional surgical port cutouts on retry
   const tree_t      *forced_cutout_procs; // Optional root T_PROCESS cutouts on retry
   unsigned           n_forced_cutout_procs;
   hset_t            *root_9s_open_ports;  // Root PORT_INs open with 9-state defaults
   unsigned           n_9s_periph_cutouts;
   A(tree_t)          fused_vlog_children; // SV child blocks fused into this region
   hset_t            *absorbed_blocks;     // Shared set of blocks absorbed into regions
   bool               is_fused_child;      // Lowering a VHDL child inside an SV parent
   hset_t            *cutout_drv_nids; // Canonical nets driven whole-leaf by cutout PORT_OUT
   A(int32_t)         cutout_partial_nids; // Canonical nets with slice driver from cutout PORT_OUT
   A(vc_cutout_slice_t) cutout_slices; // Exact [lo, lo+width) slices driven by cutout PORT_OUT
   bool               cutout_partial_drv; // Cutout PORT_OUT drives a conflicting partial sub-slice
   bool               in_port_cutout;
   int32_t       *sig_val;       // [sigs.count] current SSA vertex
   uint8_t       *sig_written;   // [sigs.count] 1 if written
   uint32_t      *sig_wr_lo;     // [sigs.count] lowest bit written in this proc
   uint32_t      *sig_wr_hi;     // [sigs.count] highest bit+1 written in this proc
   uint8_t       *sig_wr_whole;  // [sigs.count] 1 if whole signal written
   A(vc_sig_undo_t) sig_undo;
   A(vc_sig_wr_t)   sig_wr_log;
   unsigned         sig_undo_depth;
   uint32_t        *sig_touch_gen;
   uint32_t         sig_touch_cur;
   unsigned       call_depth;
   vc_call_frame_t *cur_frame;
   bool           failed;
   const char    *fail_reason;
   tree_t         fail_node;
   tree_t         fail_block;
   bool           fail_hard;
   bool           fail_allow_cache;
   uint32_t       agg_width_hint;
   const tree_t  *outer_anc;
   int            n_outer_anc;
   bool           in_for_loop;
   int32_t        loop_exit_v;
   vc_loop_frame_t loop_stack[16];
   unsigned       loop_depth;
   int32_t        path_cond;
} vc_ctx_t;

static int vc_suppress_dump = 0;
static int vc_suppress_names = 0;

static void vc_put_decl_in_block(vc_ctx_t *ctx, tree_t block, tree_t decl,
                                 uintptr_t didx)
{
   hash_t *bm = hash_get(ctx->block_sig_maps, block);
   if (bm == NULL) {
      bm = hash_new(32);
      hash_put(ctx->block_sig_maps, block, bm);
      APUSH(ctx->owned_sig_maps, bm);
   }
   hash_put(bm, decl, (void *)(didx + 1));
}

static vc_decl_entry_t *vc_find_decl_in_block(vc_ctx_t *ctx, tree_t start_block,
                                              tree_t decl)
{
   if (decl == NULL || ctx->block_sig_maps == NULL)
      return NULL;
   for (tree_t b = start_block; b != NULL; ) {
      hash_t *bm = hash_get(ctx->block_sig_maps, b);
      if (bm != NULL) {
         uintptr_t v = (uintptr_t)hash_get(bm, decl);
         if (v != 0)
            return &(ctx->sig_decls.items[v - 1]);
      }
      b = (ctx->block_parent != NULL)
         ? (tree_t)hash_get(ctx->block_parent, b) : NULL;
   }
   return NULL;
}

static int32_t vc_find_sig_in_block(vc_ctx_t *ctx, tree_t start_block, tree_t decl)
{
   vc_decl_entry_t *de = vc_find_decl_in_block(ctx, start_block, decl);
   if (de == NULL || de->is_mem || de->n_leaves != 1)
      return -1;
   return (int32_t)de->leaf_start;
}

static int32_t vc_find_sig_idx(vc_ctx_t *ctx, tree_t decl)
{
   return vc_find_sig_in_block(ctx, ctx->cur_block, decl);
}

static vc_var_t *vc_find_var(vc_ctx_t *ctx, tree_t decl)
{
   if (decl == NULL || ctx->var_map == NULL)
      return NULL;
   uintptr_t v = (uintptr_t)hash_get(ctx->var_map, decl);
   return v == 0 ? NULL : &(ctx->vars.items[v - 1]);
}

static vc_decl_entry_t *vc_find_var_decl(vc_ctx_t *ctx, tree_t decl)
{
   if (decl == NULL || ctx->var_decl_map == NULL)
      return NULL;
   uintptr_t v = (uintptr_t)hash_get(ctx->var_decl_map, decl);
   return v == 0 ? NULL : &(ctx->var_decls.items[v - 1]);
}

static bool vc_fail_at(vc_ctx_t *ctx, const char *why, tree_t node)
{
   if (!ctx->failed) {
      ctx->failed = true;
      ctx->fail_reason = why;
      ctx->fail_node = node;
      ctx->fail_block = ctx->cur_block;
      ctx->fail_hard = ctx->fail_allow_cache;
   }
   return false;
}

static bool vc_fail(vc_ctx_t *ctx, const char *why)
{
   return vc_fail_at(ctx, why, NULL);
}

static bool vc_fail_soft_at(vc_ctx_t *ctx, const char *why, tree_t node)
{
   if (!ctx->failed) {
      ctx->failed = true;
      ctx->fail_reason = why;
      ctx->fail_node = node;
      ctx->fail_block = ctx->cur_block;
      ctx->fail_hard = false;
   }
   return false;
}

static bool vc_fail_soft(vc_ctx_t *ctx, const char *why)
{
   return vc_fail_soft_at(ctx, why, NULL);
}

static void vc_note_unpromotable_block(vc_ctx_t *ctx, tree_t block)
{
   if (ctx == NULL || block == NULL)
      return;
   for (unsigned i = 0; i < ctx->unpromotable_blocks.count; i++)
      if (ctx->unpromotable_blocks.items[i] == block)
         return;
   APUSH(ctx->unpromotable_blocks, block);
}

static bool vc_is_port_cutout(const vc_ctx_t *ctx, tree_t block)
{
   for (unsigned i = 0; i < ctx->port_cutouts.count; i++)
      if (ctx->port_cutouts.items[i] == block)
         return true;
   return false;
}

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

// Constant integer evaluator that also resolves active loop parameters / const vars
static bool vc_eval_const_int(vc_ctx_t *ctx, tree_t expr, int64_t *out);
static bool vc_eval_const_bool(vc_ctx_t *ctx, tree_t expr, bool *out);
static bool vc_classify_type_ctx(vc_ctx_t *ctx, type_t t, vc_type_info_t *out);

// Tiny pure-integer constant function interpreter for array/vector width
// expressions (e.g. clog2_f(N), max_tmo_bit_f(const_arr)) during lowering.
typedef struct {
   tree_t   decl;
   bool     is_arr;
   int64_t  ival;
   int64_t  arr_vals[64];
   int64_t  arr_lo;
   int64_t  arr_hi;
   bool     arr_asc;
   uint32_t arr_len;
} vc_ceval_var_t;

typedef struct {
   vc_ceval_var_t vars[32];
   unsigned       nvars;
   bool           returned;
   int64_t        ret_val;
} vc_ceval_env_t;

static vc_ceval_var_t *vc_ceval_find(vc_ceval_env_t *env, tree_t d)
{
   for (unsigned i = 0; i < env->nvars; i++)
      if (env->vars[i].decl == d)
         return &(env->vars[i]);
   return NULL;
}

static bool vc_try_eval_const_fcall_depth(vc_ctx_t *ctx,
                                          vc_ceval_env_t *caller_env,
                                          tree_t expr,
                                          int64_t *out, unsigned depth);
static bool vc_ceval_int_depth(vc_ctx_t *ctx, vc_ceval_env_t *env, tree_t e,
                               int64_t *out, unsigned depth);

static bool vc_ceval_int_depth(vc_ctx_t *ctx, vc_ceval_env_t *env, tree_t e,
                               int64_t *out, unsigned depth)
{
   if (e == NULL || depth > 8)
      return false;
   if (folded_int(e, out))
      return true;
   switch (tree_kind(e)) {
   case T_REF:
      {
         tree_t d = tree_ref(e);
         vc_ceval_var_t *cv = vc_ceval_find(env, d);
         if (cv != NULL && !cv->is_arr) { *out = cv->ival; return true; }
         return vc_eval_const_int(ctx, e, out);
      }
   case T_TYPE_CONV:
   case T_QUALIFIED:
      return vc_ceval_int_depth(ctx, env, tree_value(e), out, depth);
   case T_ATTR_REF:
      {
         const attr_kind_t ak = tree_subkind(e);
         if ((ak == ATTR_POS || ak == ATTR_VAL) && tree_params(e) == 1)
            return vc_ceval_int_depth(ctx, env, tree_value(tree_param(e, 0)),
                                      out, depth);
         tree_t nm = tree_name(e);
         if (tree_kind(nm) == T_REF) {
            vc_ceval_var_t *av = vc_ceval_find(env, tree_ref(nm));
            if (av != NULL && av->is_arr) {
               switch (ak) {
               case ATTR_LENGTH: *out = (int64_t)av->arr_len; return true;
               case ATTR_LEFT:   *out = av->arr_asc ? av->arr_lo : av->arr_hi; return true;
               case ATTR_RIGHT:  *out = av->arr_asc ? av->arr_hi : av->arr_lo; return true;
               case ATTR_LOW:    *out = av->arr_lo; return true;
               case ATTR_HIGH:   *out = av->arr_hi; return true;
               default: return false;
               }
            }
         }
         return vc_eval_const_int(ctx, e, out);
      }
   case T_ARRAY_REF:
      {
         if (tree_params(e) != 1 || tree_kind(tree_value(e)) != T_REF)
            return false;
         vc_ceval_var_t *cv = vc_ceval_find(env, tree_ref(tree_value(e)));
         int64_t idx = 0;
         if (cv == NULL || !cv->is_arr
             || !vc_ceval_int_depth(ctx, env, tree_value(tree_param(e, 0)),
                                    &idx, depth))
            return false;
         int64_t pos = cv->arr_asc ? (idx - cv->arr_lo) : (cv->arr_hi - idx);
         if (pos < 0 || pos >= (int64_t)cv->arr_len)
            return false;
         *out = cv->arr_vals[pos];
         return true;
      }
   case T_FCALL:
      {
         const char *fn = istr(tree_ident(tree_ref(e)));
         const int np = tree_params(e);
         if (np == 1 && fn[0] == '"') {
            int64_t a = 0;
            if (!vc_ceval_int_depth(ctx, env, tree_value(tree_param(e, 0)),
                                    &a, depth))
               return false;
            if (strcmp(fn, "\"-\"") == 0) {
               if (a == INT64_MIN) return false;
               *out = -a;
               return true;
            }
            if (strcmp(fn, "\"+\"") == 0) { *out = a; return true; }
            if (strcmp(fn, "\"abs\"") == 0) {
               if (a == INT64_MIN) return false;
               *out = a < 0 ? -a : a;
               return true;
            }
            if (strcmp(fn, "\"not\"") == 0) { *out = !a; return true; }
         }
         else if (np == 2 && fn[0] == '"') {
            int64_t a = 0, b = 0;
            if (!vc_ceval_int_depth(ctx, env, tree_value(tree_param(e, 0)),
                                    &a, depth)
                || !vc_ceval_int_depth(ctx, env, tree_value(tree_param(e, 1)),
                                       &b, depth))
               return false;
            if (strcmp(fn, "\"+\"") == 0)  return !__builtin_add_overflow(a, b, out);
            if (strcmp(fn, "\"-\"") == 0)  return !__builtin_sub_overflow(a, b, out);
            if (strcmp(fn, "\"*\"") == 0)  return !__builtin_mul_overflow(a, b, out);
            if (strcmp(fn, "\"/\"") == 0 && b != 0
                && !(a == INT64_MIN && b == -1)) { *out = a / b; return true; }
            if (strcmp(fn, "\"=\"") == 0)  { *out = (a == b); return true; }
            if (strcmp(fn, "\"/=\"") == 0) { *out = (a != b); return true; }
            if (strcmp(fn, "\"<\"") == 0)  { *out = (a < b); return true; }
            if (strcmp(fn, "\"<=\"") == 0) { *out = (a <= b); return true; }
            if (strcmp(fn, "\">\"") == 0)  { *out = (a > b); return true; }
            if (strcmp(fn, "\">=\"") == 0) { *out = (a >= b); return true; }
            if (strcmp(fn, "\"and\"") == 0) { *out = (a && b); return true; }
            if (strcmp(fn, "\"or\"") == 0)  { *out = (a || b); return true; }
            if (strcmp(fn, "\"xor\"") == 0) { *out = (!a != !b); return true; }
            if (strcmp(fn, "\"mod\"") == 0 && b != 0
                && !(a == INT64_MIN && b == -1)) {
               int64_t r = a % b;
               if (r != 0 && ((r < 0) != (b < 0))) r += b;
               *out = r;
               return true;
            }
            if (strcmp(fn, "\"rem\"") == 0 && b != 0
                && !(a == INT64_MIN && b == -1)) { *out = a % b; return true; }
            if (strcmp(fn, "\"**\"") == 0 && b >= 0 && b <= 62) {
               int64_t res = 1, base = a, exp = b;
               while (exp > 0) {
                  if ((exp & 1) && __builtin_mul_overflow(res, base, &res))
                     return false;
                  if (exp > 1 && __builtin_mul_overflow(base, base, &base))
                     return false;
                  exp >>= 1;
               }
               *out = res;
               return true;
            }
         }
         // Nested pure helper call (e.g. compareNoCase calling toLower)
         return vc_try_eval_const_fcall_depth(ctx, env, e, out, depth + 1);
      }
   default:
      return false;
   }
}

static bool vc_ceval_exec(vc_ctx_t *ctx, vc_ceval_env_t *env, tree_t s,
                          unsigned *budget, unsigned depth)
{
   if (s == NULL || env->returned)
      return true;
   if (depth > 8 || ++(*budget) > 16384)
      return false;
   switch (tree_kind(s)) {
   case T_NULL:
      return true;
   case T_SEQUENCE:
      for (int i = 0; i < tree_stmts(s) && !env->returned; i++)
         if (!vc_ceval_exec(ctx, env, tree_stmt(s, i), budget, depth))
            return false;
      return true;
   case T_VAR_ASSIGN:
      {
         tree_t tgt = tree_target(s);
         int64_t val = 0;
         if (tree_kind(tgt) != T_REF
             || !vc_ceval_int_depth(ctx, env, tree_value(s), &val, depth))
            return false;
         vc_ceval_var_t *cv = vc_ceval_find(env, tree_ref(tgt));
         if (cv == NULL || cv->is_arr)
            return false;
         cv->ival = val;
         return true;
      }
   case T_RETURN:
      if (!tree_has_value(s)
          || !vc_ceval_int_depth(ctx, env, tree_value(s), &env->ret_val, depth))
         return false;
      env->returned = true;
      return true;
   case T_IF:
      for (int c = 0; c < tree_conds(s); c++) {
         tree_t ce = tree_cond(s, c);
         int64_t cond = 1;
         if (tree_has_value(ce)
             && !vc_ceval_int_depth(ctx, env, tree_value(ce), &cond, depth))
            return false;
         if (cond != 0) {
            for (int j = 0; j < tree_stmts(ce) && !env->returned; j++)
               if (!vc_ceval_exec(ctx, env, tree_stmt(ce, j), budget, depth))
                  return false;
            return true;
         }
      }
      return true;
   case T_WHILE:
      {
         int iter = 0;
         while (!env->returned) {
            if (++iter > 4096)
               return false;
            int64_t cond = 0;
            if (!vc_ceval_int_depth(ctx, env, tree_value(s), &cond, depth))
               return false;
            if (cond == 0)
               break;
            for (int j = 0; j < tree_stmts(s) && !env->returned; j++)
               if (!vc_ceval_exec(ctx, env, tree_stmt(s, j), budget, depth))
                  return false;
         }
         return true;
      }
   case T_FOR:
      {
         if (tree_decls(s) != 1 || env->nvars >= 32)
            return false;
         tree_t lvar = tree_decl(s, 0);
         tree_t rng = tree_range(s, 0);
         int64_t lo = 0, hi = 0;
         bool asc = true;
         if (tree_subkind(rng) == RANGE_EXPR) {
            tree_t rref = tree_value(rng);
            if (tree_kind(rref) != T_ATTR_REF
                || (tree_subkind(rref) != ATTR_RANGE
                    && tree_subkind(rref) != ATTR_REVERSE_RANGE)
                || tree_kind(tree_name(rref)) != T_REF)
               return false;
            vc_ceval_var_t *av = vc_ceval_find(env, tree_ref(tree_name(rref)));
            if (av == NULL || !av->is_arr)
               return false;
            asc = (tree_subkind(rref) == ATTR_RANGE) ? av->arr_asc : !av->arr_asc;
            lo = asc ? av->arr_lo : av->arr_hi;
            hi = asc ? av->arr_hi : av->arr_lo;
         }
         else if (vc_range_is_explicit(rng)) {
            asc = (tree_subkind(rng) == RANGE_TO);
            if (!vc_ceval_int_depth(ctx, env, tree_left(rng), &lo, depth)
                || !vc_ceval_int_depth(ctx, env, tree_right(rng), &hi, depth))
               return false;
         }
         else
            return false;
         unsigned saved_nv = env->nvars;
         vc_ceval_var_t *lv = &(env->vars[env->nvars++]);
         memset(lv, 0, sizeof(*lv));
         lv->decl = lvar;
         int64_t step = asc ? 1 : -1;
         int64_t len = asc ? (hi - lo + 1) : (lo - hi + 1);
         if (len < 0 || len > 1024)
            return false;
         for (int64_t k = 0, val = lo; k < len && !env->returned; k++, val += step) {
            lv->ival = val;
            for (int j = 0; j < tree_stmts(s) && !env->returned; j++)
               if (!vc_ceval_exec(ctx, env, tree_stmt(s, j), budget, depth)) {
                  env->nvars = saved_nv;
                  return false;
               }
         }
         env->nvars = saved_nv;
         return true;
      }
   default:
      return false;
   }
}

static bool vc_ceval_bind_const_arr(vc_ctx_t *ctx, tree_t e, vc_ceval_var_t *out)
{
   while (e != NULL && (tree_kind(e) == T_QUALIFIED || tree_kind(e) == T_TYPE_CONV))
      e = tree_value(e);
   if (e != NULL && tree_kind(e) == T_REF) {
      tree_t d = tree_ref(e);
      if (tree_kind(d) == T_GENERIC_DECL && ctx->gen_expr_map != NULL) {
         tree_t gval = hash_get(ctx->gen_expr_map, d);
         if (gval != NULL)
            return vc_ceval_bind_const_arr(ctx, gval, out);
      }
      if ((tree_kind(d) == T_CONST_DECL || tree_kind(d) == T_GENERIC_DECL)
          && tree_has_value(d))
         return vc_ceval_bind_const_arr(ctx, tree_value(d), out);
      return false;
   }
   if (e != NULL && tree_kind(e) == T_STRING) {
      const int nc = tree_chars(e);
      if (nc < 0 || nc > 64)
         return false;
      out->is_arr = true;
      out->arr_lo = 1;
      out->arr_hi = nc;
      out->arr_asc = true;
      out->arr_len = (uint32_t)nc;
      for (int i = 0; i < nc; i++) {
         tree_t ch = tree_char(e, i);
         out->arr_vals[i] = (tree_kind(ch) == T_REF
                             && tree_kind(tree_ref(ch)) == T_ENUM_LIT)
            ? (int64_t)tree_pos(tree_ref(ch)) : 0;
      }
      return true;
   }
   if (e == NULL || tree_kind(e) != T_AGGREGATE)
      return false;
   const int na = tree_assocs(e);
   if (na <= 0 || na > 64)
      return false;
   out->is_arr = true;
   out->arr_lo = 0;
   out->arr_hi = na - 1;
   out->arr_asc = true;
   out->arr_len = (uint32_t)na;
   int64_t pos = 0;
   for (int i = 0; i < na; i++) {
      tree_t a = tree_assoc(e, i);
      int64_t val = 0;
      if (!vc_eval_const_int(ctx, tree_value(a), &val))
         return false;
      if (tree_subkind(a) == A_POS) {
         if (pos < 0 || pos >= na)
            return false;
         out->arr_vals[pos++] = val;
      }
      else if (tree_subkind(a) == A_NAMED) {
         int64_t idx = 0;
         if (!vc_eval_const_int(ctx, tree_name(a), &idx)
             || idx < 0 || idx >= na)
            return false;
         out->arr_vals[idx] = val;
      }
      else if (tree_subkind(a) == A_OTHERS) {
         for (int k = 0; k < na; k++)
            out->arr_vals[k] = val;
      }
      else
         return false;
   }
   return true;
}

static bool vc_try_eval_const_fcall_depth(vc_ctx_t *ctx,
                                          vc_ceval_env_t *caller_env,
                                          tree_t expr,
                                          int64_t *out, unsigned depth)
{
   if (depth > 8)
      return false;
   tree_t fn = tree_ref(expr);
   if (fn == NULL)
      return false;
   tree_t body = vhdl_island_resolve_func_body(fn);
   if (body == NULL || (tree_flags(body) & TREE_F_IMPURE)) {
      return false;
   }
   const int np = tree_ports(body);
   if (tree_params(expr) != np || np > 8) {
      return false;
   }
   vc_ceval_env_t env = { 0 };
   for (int i = 0; i < np; i++) {
      tree_t fp = tree_port(body, i);
      tree_t act = tree_value(tree_param(expr, i));
      if (env.nvars >= 32)
         return false;
      vc_ceval_var_t *cv = &(env.vars[env.nvars++]);
      memset(cv, 0, sizeof(*cv));
      cv->decl = fp;
      if (type_is_array(tree_type(fp))) {
         if (caller_env != NULL && tree_kind(act) == T_REF) {
            vc_ceval_var_t *src = vc_ceval_find(caller_env, tree_ref(act));
            if (src != NULL && src->is_arr) {
               *cv = *src;
               cv->decl = fp;
               continue;
            }
         }
         if (!vc_ceval_bind_const_arr(ctx, act, cv))
            return false;
      }
      else if (caller_env != NULL) {
         if (!vc_ceval_int_depth(ctx, caller_env, act, &cv->ival, depth))
            return false;
      }
      else if (!vc_eval_const_int(ctx, act, &cv->ival))
         return false;
   }
   for (int i = 0; i < tree_decls(body); i++) {
      tree_t d = tree_decl(body, i);
      if (tree_kind(d) == T_TYPE_DECL || tree_kind(d) == T_SUBTYPE_DECL)
         continue;
      if ((tree_kind(d) != T_VAR_DECL && tree_kind(d) != T_CONST_DECL)
          || env.nvars >= 32)
         return false;
      vc_ceval_var_t *cv = &(env.vars[env.nvars++]);
      memset(cv, 0, sizeof(*cv));
      cv->decl = d;
      if (tree_has_value(d)
          && !vc_ceval_int_depth(ctx, &env, tree_value(d), &cv->ival, depth))
         return false;
   }
   unsigned budget = 0;
   for (int i = 0; i < tree_stmts(body) && !env.returned; i++)
      if (!vc_ceval_exec(ctx, &env, tree_stmt(body, i), &budget, depth))
         return false;
   if (!env.returned)
      return false;
   *out = env.ret_val;
   return true;
}

static bool vc_try_eval_const_fcall(vc_ctx_t *ctx, tree_t expr, int64_t *out)
{
   return vc_try_eval_const_fcall_depth(ctx, NULL, expr, out, 0);
}

static bool vc_expr_is_trap_free(tree_t e, unsigned depth)
{
   if (e == NULL || depth > 8)
      return false;
   while (tree_kind(e) == T_TYPE_CONV || tree_kind(e) == T_QUALIFIED)
      e = tree_value(e);
   switch (tree_kind(e)) {
   case T_LITERAL:
   case T_STRING:
      return true;
   case T_REF:
      return tree_has_ref(e) && tree_kind(tree_ref(e)) != T_FILE_DECL;
   case T_FCALL:
      {
         tree_t fn = tree_ref(e);
         if (fn == NULL || (tree_flags(fn) & TREE_F_IMPURE))
            return false;
         const char *nm = istr(tree_ident(fn));
         if (nm[0] != '"')
            return false;
         const int np = tree_params(e);
         if (np == 1) {
            if (strcmp(nm, "\"not\"") != 0 && strcmp(nm, "\"+\"") != 0
                && strcmp(nm, "\"-\"") != 0 && strcmp(nm, "\"??\"") != 0)
               return false;
         }
         else if (np == 2) {
            if (strcmp(nm, "\"=\"") != 0 && strcmp(nm, "\"/=\"") != 0
                && strcmp(nm, "\"<\"") != 0 && strcmp(nm, "\"<=\"") != 0
                && strcmp(nm, "\">\"") != 0 && strcmp(nm, "\">=\"") != 0
                && strcmp(nm, "\"and\"") != 0 && strcmp(nm, "\"or\"") != 0
                && strcmp(nm, "\"xor\"") != 0 && strcmp(nm, "\"nand\"") != 0
                && strcmp(nm, "\"nor\"") != 0 && strcmp(nm, "\"xnor\"") != 0
                && strcmp(nm, "\"+\"") != 0 && strcmp(nm, "\"-\"") != 0)
               return false;
         }
         else
            return false;
         for (int i = 0; i < np; i++)
            if (!vc_expr_is_trap_free(tree_value(tree_param(e, i)), depth + 1))
               return false;
         return true;
      }
   default:
      return false;
   }
}

static bool vc_eval_const_bool(vc_ctx_t *ctx, tree_t expr, bool *out)
{
   if (expr == NULL)
      return false;
   while (tree_kind(expr) == T_TYPE_CONV || tree_kind(expr) == T_QUALIFIED)
      expr = tree_value(expr);
   if (tree_kind(expr) == T_FCALL && tree_params(expr) == 2) {
      const char *fn = istr(tree_ident(tree_ref(expr)));
      if (strcmp(fn, "\"and\"") == 0) {
         tree_t e0 = tree_value(tree_param(expr, 0));
         tree_t e1 = tree_value(tree_param(expr, 1));
         bool b0 = false, b1 = false;
         bool ok0 = vc_eval_const_bool(ctx, e0, &b0);
         if (ok0 && !b0) { *out = false; return true; }
         bool ok1 = vc_eval_const_bool(ctx, e1, &b1);
         if (ok0 && ok1) { *out = (b0 && b1); return true; }
         if (ok1 && !b1 && vc_expr_is_trap_free(e0, 0)) { *out = false; return true; }
         return false;
      }
      if (strcmp(fn, "\"or\"") == 0) {
         tree_t e0 = tree_value(tree_param(expr, 0));
         tree_t e1 = tree_value(tree_param(expr, 1));
         bool b0 = false, b1 = false;
         bool ok0 = vc_eval_const_bool(ctx, e0, &b0);
         if (ok0 && b0) { *out = true; return true; }
         bool ok1 = vc_eval_const_bool(ctx, e1, &b1);
         if (ok0 && ok1) { *out = (b0 || b1); return true; }
         if (ok1 && b1 && vc_expr_is_trap_free(e0, 0)) { *out = true; return true; }
         return false;
      }
   }
   if (tree_kind(expr) == T_FCALL && tree_params(expr) == 1
       && strcmp(istr(tree_ident(tree_ref(expr))), "\"not\"") == 0) {
      bool b0 = false;
      if (vc_eval_const_bool(ctx, tree_value(tree_param(expr, 0)), &b0)) {
         *out = !b0;
         return true;
      }
      return false;
   }
   vc_type_info_t ti;
   if (!vc_classify_type_ctx(ctx, tree_type(expr), &ti))
      return false;
   int64_t val = 0;
   if (!vc_eval_const_int(ctx, expr, &val))
      return false;
   if ((ti.elem_kind == VISIG_BOOL || ti.elem_kind == VISIG_BIT) && !ti.is_vector) {
      *out = (val != 0);
      return true;
   }
   if (ti.elem_kind == VISIG_STD_LOGIC && !ti.is_vector) {
      if (val == 2) { *out = false; return true; }
      if (val == 3) { *out = true; return true; }
      return false;
   }
   return false;
}

static bool vc_eval_const_int(vc_ctx_t *ctx, tree_t expr, int64_t *out)
{
   if (expr == NULL)
      return false;
   if (folded_int(expr, out))
      return true;
   switch (tree_kind(expr)) {
   case T_REF:
      {
         tree_t d = tree_ref(expr);
         vc_var_t *v = vc_find_var(ctx, d);
         if (v != NULL && v->is_const_int) {
            *out = v->const_ival;
            return true;
         }
         if (ctx->gen_map != NULL) {
            uintptr_t gi = (uintptr_t)hash_get(ctx->gen_map, d);
            if (gi != 0) {
               *out = ctx->gen_vals.items[gi - 1];
               return true;
            }
         }
         if ((tree_kind(d) == T_CONST_DECL || tree_kind(d) == T_GENERIC_DECL)
             && tree_has_value(d))
            return vc_eval_const_int(ctx, tree_value(d), out);
         return false;
      }
   case T_TYPE_CONV:
   case T_QUALIFIED:
      return vc_eval_const_int(ctx, tree_value(expr), out);
   case T_ATTR_REF:
      {
         tree_t nm = tree_name(expr);
         vc_type_info_t ti;
         bool have = false;
         if (tree_kind(nm) == T_REF) {
            vc_var_t *v = vc_find_var(ctx, tree_ref(nm));
            if (v != NULL) { ti = v->ti; have = true; }
            if (!have) {
               const int32_t sidx = vc_find_sig_idx(ctx, tree_ref(nm));
               if (sidx >= 0) { ti = ctx->sigs.items[sidx].ti; have = true; }
            }
            if (!have && ctx->gen_expr_map != NULL
                && tree_kind(tree_ref(nm)) == T_GENERIC_DECL) {
               tree_t gval = hash_get(ctx->gen_expr_map, tree_ref(nm));
               if (gval != NULL) {
                  if (tree_has_type(gval)
                      && vc_classify_type_ctx(ctx, tree_type(gval), &ti))
                     have = true;
                  else if (tree_kind(gval) == T_STRING) {
                     memset(&ti, 0, sizeof(ti));
                     ti.is_vector = true;
                     ti.is_ascending = true;
                     ti.width = (uint32_t)tree_chars(gval);
                     ti.left = 1;
                     ti.right = (int64_t)ti.width;
                     have = true;
                  }
               }
            }
            if (!have && (tree_kind(tree_ref(nm)) == T_CONST_DECL
                          || tree_kind(tree_ref(nm)) == T_GENERIC_DECL)
                && tree_has_value(tree_ref(nm))) {
               tree_t cval = tree_value(tree_ref(nm));
               if (tree_has_type(cval)
                   && vc_classify_type_ctx(ctx, tree_type(cval), &ti))
                  have = true;
               else if (tree_kind(cval) == T_STRING) {
                  memset(&ti, 0, sizeof(ti));
                  ti.is_vector = true;
                  ti.is_ascending = true;
                  ti.width = (uint32_t)tree_chars(cval);
                  ti.left = 1;
                  ti.right = (int64_t)ti.width;
                  have = true;
               }
            }
         }
         if (!have && tree_has_type(nm))
            have = vc_classify_type_ctx(ctx, tree_type(nm), &ti);
         if (!have || !ti.is_vector)
            return false;
         switch (tree_subkind(expr)) {
         case ATTR_LENGTH: *out = (int64_t)ti.width; return true;
         case ATTR_LEFT:   *out = ti.left; return true;
         case ATTR_RIGHT:  *out = ti.right; return true;
         case ATTR_HIGH:   *out = MAX(ti.left, ti.right); return true;
         case ATTR_LOW:    *out = MIN(ti.left, ti.right); return true;
         default: return false;
         }
      }
   case T_FCALL:
      {
         const char *fn = istr(tree_ident(tree_ref(expr)));
         const int np = tree_params(expr);
         if (np == 1 && (strcmp(fn, "\"-\"") == 0 || strcmp(fn, "\"+\"") == 0
                         || strcmp(fn, "\"abs\"") == 0
                         || strcmp(fn, "\"not\"") == 0)) {
            int64_t a = 0;
            if (!vc_eval_const_int(ctx, tree_value(tree_param(expr, 0)), &a))
               return false;
            if (strcmp(fn, "\"-\"") == 0) {
               if (a == INT64_MIN) return false;
               *out = -a;
               return true;
            }
            if (strcmp(fn, "\"+\"") == 0) { *out = a; return true; }
            if (strcmp(fn, "\"abs\"") == 0) {
               if (a == INT64_MIN) return false;
               *out = a < 0 ? -a : a;
               return true;
            }
            if (strcmp(fn, "\"not\"") == 0) { *out = !a; return true; }
         }
         else if (np == 2 && fn[0] == '"') {
            int64_t a = 0, b = 0;
            if (!vc_eval_const_int(ctx, tree_value(tree_param(expr, 0)), &a)
                || !vc_eval_const_int(ctx, tree_value(tree_param(expr, 1)), &b))
               return false;
            if (strcmp(fn, "\"=\"") == 0)   { *out = (a == b); return true; }
            if (strcmp(fn, "\"/=\"") == 0)  { *out = (a != b); return true; }
            if (strcmp(fn, "\"<\"") == 0)   { *out = (a < b);  return true; }
            if (strcmp(fn, "\"<=\"") == 0)  { *out = (a <= b); return true; }
            if (strcmp(fn, "\">\"") == 0)   { *out = (a > b);  return true; }
            if (strcmp(fn, "\">=\"") == 0)  { *out = (a >= b); return true; }
            if (strcmp(fn, "\"and\"") == 0) { *out = (a && b); return true; }
            if (strcmp(fn, "\"or\"") == 0)  { *out = (a || b); return true; }
            if (strcmp(fn, "\"xor\"") == 0) { *out = (!a != !b); return true; }
            if (strcmp(fn, "\"+\"") == 0) return !__builtin_add_overflow(a, b, out);
            if (strcmp(fn, "\"-\"") == 0) return !__builtin_sub_overflow(a, b, out);
            if (strcmp(fn, "\"*\"") == 0) return !__builtin_mul_overflow(a, b, out);
            if (strcmp(fn, "\"/\"") == 0 && b != 0
                && !(a == INT64_MIN && b == -1)) { *out = a / b; return true; }
            if (strcmp(fn, "\"mod\"") == 0 && b != 0
                && !(a == INT64_MIN && b == -1)) {
               int64_t r = a % b;
               if (r != 0 && ((r < 0) != (b < 0))) r += b;
               *out = r;
               return true;
            }
            if (strcmp(fn, "\"rem\"") == 0 && b != 0
                && !(a == INT64_MIN && b == -1)) { *out = a % b; return true; }
            if (strcmp(fn, "\"**\"") == 0 && b >= 0 && b <= 62) {
               int64_t res = 1, base = a;
               int64_t exp = b;
               while (exp > 0) {
                  if ((exp & 1) && __builtin_mul_overflow(res, base, &res))
                     return false;
                  if (exp > 1 && __builtin_mul_overflow(base, base, &base))
                     return false;
                  exp >>= 1;
               }
               *out = res;
               return true;
            }
         }
         return vc_try_eval_const_fcall(ctx, expr, out);
      }
   default:
      return false;
   }
}

static bool vc_classify_type_ctx(vc_ctx_t *ctx, type_t t, vc_type_info_t *out)
{
   if (vc_classify_type(t, out))
      return true;
   if (ctx == NULL || t == NULL || !type_is_array(t) || dimension_of(t) != 1
       || vc_type_has_disallowed_res(t) || type_is_unconstrained(t))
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
   if (!vc_range_is_explicit(r)
       || !vc_eval_const_int(ctx, tree_left(r), &left)
       || !vc_eval_const_int(ctx, tree_right(r), &right))
      return false;

   const range_kind_t dir = tree_subkind(r);
   int64_t len = (dir == RANGE_TO) ? (right - left + 1) : (left - right + 1);
   if (len <= 0 || (uint64_t)len > VC_MAX_WIDTH)
      return false;

   type_t base = type_base_recur(t);
   const char *bname = istr(type_ident(base));
   const bool is_sgn = (strcmp(bname, "IEEE.NUMERIC_STD.SIGNED") == 0
                        || strcmp(bname, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0
                        || strcmp(bname, "IEEE.STD_LOGIC_ARITH.SIGNED") == 0);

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

static bool vc_expr_type_info(vc_ctx_t *ctx, tree_t expr, vc_type_info_t *out)
{
   if (expr == NULL)
      return false;
   if (tree_kind(expr) == T_REF) {
      tree_t d = tree_ref(expr);
      vc_var_t *v = vc_find_var(ctx, d);
      if (v != NULL) {
         *out = v->ti;
         return true;
      }
      int32_t sidx = vc_find_sig_idx(ctx, d);
      if (sidx >= 0) {
         *out = ctx->sigs.items[sidx].ti;
         return true;
      }
   }
   return vc_classify_type_ctx(ctx, tree_type(expr), out);
}

// Count scalar/1D-vector leaves in a composite type (record or small unpacked array)
static bool vc_eval_range(vc_ctx_t *ctx, tree_t rng,
                          int64_t *left, int64_t *right, range_kind_t *dir);

static bool vc_count_type_leaves(vc_ctx_t *ctx, type_t t, uint32_t depth,
                                 uint32_t *out)
{
   if (t == NULL || depth >= CORE_VHDL_BIND_MAX_DEPTH)
      return false;
   vc_type_info_t ti;
   if (vc_classify_type_ctx(ctx, t, &ti)) {
      *out = 1;
      return true;
   }
   if (type_is_record(t)) {
      type_t base = type_base_recur(t);
      const int nf = type_fields(base);
      uint32_t tot = 0;
      for (int i = 0; i < nf; i++) {
         uint32_t fl = 0;
         if (!vc_count_type_leaves(ctx, tree_type(type_field(base, i)),
                                   depth + 1, &fl))
            return false;
         tot += fl;
      }
      *out = tot;
      return tot > 0;
   }
   if (type_is_array(t) && !type_is_unconstrained(t)) {
      const unsigned nd = dimension_of(t);
      if (nd == 0 || nd > 4)
         return false;
      int64_t total = 1;
      for (unsigned d = 0; d < nd; d++) {
         tree_t r = range_of(t, d);
         int64_t l = 0, rr = 0;
         range_kind_t dir = RANGE_TO;
         if (!vc_eval_range(ctx, r, &l, &rr, &dir))
            return false;
         const int64_t len = (dir == RANGE_TO)
            ? (rr - l + 1) : (l - rr + 1);
         if (len <= 0 || len > 64)
            return false;
         total *= len;
         if (total > 64)
            return false;
      }
      uint32_t el = 0;
      if (!vc_count_type_leaves(ctx, type_elem(t), depth + 1, &el))
         return false;
      *out = (uint32_t)total * el;
      return *out > 0 && *out <= 512;
   }
   return false;
}

static bool vc_eval_range(vc_ctx_t *ctx, tree_t rng,
                          int64_t *left, int64_t *right, range_kind_t *dir)
{
   if (rng == NULL)
      return false;
   const range_kind_t rk = tree_subkind(rng);
   if (rk == RANGE_EXPR) {
      tree_t re = tree_value(rng);
      if (tree_kind(re) == T_ATTR_REF
          && (tree_subkind(re) == ATTR_RANGE
              || tree_subkind(re) == ATTR_REVERSE_RANGE)) {
         vc_type_info_t ti;
         if (!vc_expr_type_info(ctx, tree_name(re), &ti) || !ti.is_vector)
            return false;
         const bool rev = (tree_subkind(re) == ATTR_REVERSE_RANGE);
         *left  = rev ? ti.right : ti.left;
         *right = rev ? ti.left  : ti.right;
         if (dir != NULL)
            *dir = (ti.is_ascending ^ rev) ? RANGE_TO : RANGE_DOWNTO;
         return true;
      }
      return false;
   }
   if (rk != RANGE_TO && rk != RANGE_DOWNTO)
      return false;
   if (!vc_eval_const_int(ctx, tree_left(rng), left)
       || !vc_eval_const_int(ctx, tree_right(rng), right))
      return false;
   if (dir != NULL)
      *dir = rk;
   return true;
}

// Resolve a T_REF / T_RECORD_REF / constant-index T_ARRAY_REF on a composite
// signal to its contiguous leaf range [start_out, start_out + count_out).
static bool vc_resolve_sig_leaf_range(vc_ctx_t *ctx, tree_t block, tree_t expr,
                                      uint32_t *start_out, uint32_t *count_out,
                                      type_t *type_out)
{
   if (expr == NULL)
      return false;
   switch (tree_kind(expr)) {
   case T_REF:
      {
         tree_t decl = tree_ref(expr);
         if (tree_kind(decl) == T_ALIAS && tree_has_value(decl))
            return vc_resolve_sig_leaf_range(ctx, block, tree_value(decl),
                                             start_out, count_out, type_out);
         vc_decl_entry_t *de = vc_find_decl_in_block(ctx, block, decl);
         if (de == NULL || de->is_mem || de->n_leaves == 0)
            return false;
         *start_out = de->leaf_start;
         *count_out = de->n_leaves;
         if (type_out != NULL) *type_out = de->type;
         return true;
      }
   case T_RECORD_REF:
      {
         uint32_t bstart = 0, bcount = 0;
         type_t btype = NULL;
         if (!vc_resolve_sig_leaf_range(ctx, block, tree_value(expr),
                                        &bstart, &bcount, &btype))
            return false;
         if (btype == NULL || !type_is_record(btype))
            return false;
         type_t base = type_base_recur(btype);
         tree_t fdecl = tree_ref(expr);
         const int nf = type_fields(base);
         uint32_t off = 0;
         for (int i = 0; i < nf; i++) {
            tree_t f = type_field(base, i);
            uint32_t fl = 0;
            if (!vc_count_type_leaves(ctx, tree_type(f), 0, &fl))
               return false;
            if (f == fdecl || tree_ident(f) == tree_ident(fdecl)) {
               *start_out = bstart + off;
               *count_out = fl;
               if (type_out != NULL) *type_out = tree_type(f);
               return true;
            }
            off += fl;
         }
         return false;
      }
   case T_ARRAY_REF:
      {
         const int np = tree_params(expr);
         if (np < 1 || np > 4)
            return false;
         uint32_t bstart = 0, bcount = 0;
         type_t btype = NULL;
         if (!vc_resolve_sig_leaf_range(ctx, block, tree_value(expr),
                                        &bstart, &bcount, &btype))
            return false;
         // If bcount == 1, this is a bit-vector element, not a composite array!
         if (bcount <= 1 || btype == NULL || !type_is_array(btype))
            return false;
         vc_type_info_t dummy;
         if (vc_classify_type_ctx(ctx, btype, &dummy))
            return false;
         if ((int)dimension_of(btype) != np)
            return false;
         int64_t total_len = 1;
         int64_t flat_pos = 0;
         for (int d = 0; d < np; d++) {
            int64_t idx = 0;
            if (!vc_eval_const_int(ctx, tree_value(tree_param(expr, d)), &idx))
               return false;
            tree_t r = range_of(btype, d);
            int64_t l = 0, rr = 0;
            range_kind_t dir = RANGE_TO;
            if (!vc_eval_range(ctx, r, &l, &rr, &dir))
               return false;
            const bool asc = (dir == RANGE_TO);
            const int64_t len = asc ? (rr - l + 1) : (l - rr + 1);
            const int64_t epos = asc ? (idx - l) : (l - idx);
            if (len <= 0 || epos < 0 || epos >= len)
               return false;
            flat_pos = flat_pos * len + epos;
            total_len *= len;
         }
         uint32_t el = bcount / (uint32_t)total_len;
         *start_out = bstart + (uint32_t)flat_pos * el;
         *count_out = el;
         if (type_out != NULL) *type_out = type_elem(btype);
         return true;
      }
   default:
      return false;
   }
}

// Resolve a T_REF / T_RECORD_REF / constant-index T_ARRAY_REF on a composite
// local variable/parameter/const to its contiguous leaf range in ctx->vars.
static bool vc_resolve_var_leaf_range(vc_ctx_t *ctx, tree_t expr,
                                      uint32_t *start_out, uint32_t *count_out,
                                      type_t *type_out)
{
   if (expr == NULL)
      return false;
   switch (tree_kind(expr)) {
   case T_REF:
      {
         tree_t decl = tree_ref(expr);
         if (tree_kind(decl) == T_ALIAS && tree_has_value(decl))
            return vc_resolve_var_leaf_range(ctx, tree_value(decl),
                                             start_out, count_out, type_out);
         vc_decl_entry_t *de = vc_find_var_decl(ctx, decl);
         if (de == NULL || de->n_leaves == 0)
            return false;
         *start_out = de->leaf_start;
         *count_out = de->n_leaves;
         if (type_out != NULL) *type_out = de->type;
         return true;
      }
   case T_RECORD_REF:
      {
         uint32_t bstart = 0, bcount = 0;
         type_t btype = NULL;
         if (!vc_resolve_var_leaf_range(ctx, tree_value(expr),
                                        &bstart, &bcount, &btype))
            return false;
         if (btype == NULL || !type_is_record(btype))
            return false;
         type_t base = type_base_recur(btype);
         tree_t fdecl = tree_ref(expr);
         const int nf = type_fields(base);
         uint32_t off = 0;
         for (int i = 0; i < nf; i++) {
            tree_t f = type_field(base, i);
            uint32_t fl = 0;
            if (!vc_count_type_leaves(ctx, tree_type(f), 0, &fl))
               return false;
            if (f == fdecl || tree_ident(f) == tree_ident(fdecl)) {
               *start_out = bstart + off;
               *count_out = fl;
               if (type_out != NULL) *type_out = tree_type(f);
               return true;
            }
            off += fl;
         }
         return false;
      }
   case T_ARRAY_REF:
      {
         const int np = tree_params(expr);
         if (np < 1 || np > 4)
            return false;
         uint32_t bstart = 0, bcount = 0;
         type_t btype = NULL;
         if (!vc_resolve_var_leaf_range(ctx, tree_value(expr),
                                        &bstart, &bcount, &btype))
            return false;
         if (bcount <= 1 || btype == NULL || !type_is_array(btype))
            return false;
         vc_type_info_t dummy;
         if (vc_classify_type_ctx(ctx, btype, &dummy))
            return false;
         if ((int)dimension_of(btype) != np)
            return false;
         int64_t total_len = 1;
         int64_t flat_pos = 0;
         for (int d = 0; d < np; d++) {
            int64_t idx = 0;
            if (!vc_eval_const_int(ctx, tree_value(tree_param(expr, d)), &idx))
               return false;
            tree_t r = range_of(btype, d);
            int64_t l = 0, rr = 0;
            range_kind_t dir = RANGE_TO;
            if (!vc_eval_range(ctx, r, &l, &rr, &dir))
               return false;
            const bool asc = (dir == RANGE_TO);
            const int64_t len = asc ? (rr - l + 1) : (l - rr + 1);
            const int64_t epos = asc ? (idx - l) : (l - idx);
            if (len <= 0 || epos < 0 || epos >= len)
               return false;
            flat_pos = flat_pos * len + epos;
            total_len *= len;
         }
         uint32_t el = bcount / (uint32_t)total_len;
         *start_out = bstart + (uint32_t)flat_pos * el;
         *count_out = el;
         if (type_out != NULL) *type_out = type_elem(btype);
         return true;
      }
   default:
      return false;
   }
}

static bool vc_expand_var_leaves(vc_ctx_t *ctx, tree_t decl, type_t t,
                                 uint32_t depth, bool add_to_map)
{
   if (depth >= CORE_VHDL_BIND_MAX_DEPTH)
      return vc_fail(ctx, "composite var nesting depth exceeded");
   if (ctx->vars.count >= 4096)
      return vc_fail(ctx, "too many local var leaves");

   vc_type_info_t ti;
   if (vc_classify_type_ctx(ctx, t, &ti)) {
      vc_var_t v = {
         .decl   = decl,
         .ti     = ti,
         .cur_v  = -1,
         .ff_nid = -1,
      };
      if (ti.is_two_state)
         v.cur_v = vc_const_u64(ctx->r, ti.width, ti.is_signed, true, 0, 0);
      else
         v.cur_v = vc_const_all_u(ctx->r, ti.width);
      const uintptr_t idx = ctx->vars.count;
      APUSH(ctx->vars, v);
      if (add_to_map && ctx->var_map != NULL)
         hash_put(ctx->var_map, decl, (void *)(idx + 1));
      return true;
   }

   if (type_is_record(t)) {
      type_t base = type_base_recur(t);
      const int nf = type_fields(base);
      for (int i = 0; i < nf; i++) {
         tree_t f = type_field(base, i);
         if (!vc_expand_var_leaves(ctx, decl, tree_type(f), depth + 1, false))
            return false;
      }
      return true;
   }

   if (type_is_array(t) && !type_is_unconstrained(t)) {
      const unsigned nd = dimension_of(t);
      if (nd == 0 || nd > 4)
         return vc_fail(ctx, "unsupported composite var array dims");
      int64_t total = 1;
      for (unsigned d = 0; d < nd; d++) {
         tree_t r = range_of(t, d);
         int64_t l = 0, rr = 0;
         range_kind_t dir = RANGE_TO;
         if (!vc_eval_range(ctx, r, &l, &rr, &dir))
            return vc_fail(ctx, "unconstrained composite var array");
         const int64_t len = (dir == RANGE_TO)
            ? (rr - l + 1) : (l - rr + 1);
         if (len <= 0 || len > 64)
            return vc_fail(ctx, "composite var array too large");
         total *= len;
         if (total > 64)
            return vc_fail(ctx, "composite var array too large");
      }
      type_t elem = type_elem(t);
      for (int64_t e = 0; e < total; e++) {
         if (!vc_expand_var_leaves(ctx, decl, elem, depth + 1, false))
            return false;
      }
      return true;
   }

   return vc_fail_at(ctx, "unsupported var type", decl);
}

////////////////////////////////////////////////////////////////////////////////
// VHDL Expression Lowering -> core_vert_t

static bool vc_rec_field_bit_range(vc_ctx_t *ctx, type_t rec_type, tree_t fdecl,
                                   uint32_t *bit_lo_out, uint32_t *bit_w_out,
                                   vc_type_info_t *fti_out);
static int32_t vc_compute_md_mem_addr(vc_ctx_t *ctx, const vc_decl_entry_t *de,
                                      tree_t aref, bool use_ssa);
static bool vc_same_base_expr(tree_t a, tree_t b)
{
   if (a == NULL || b == NULL)
      return false;
   while (tree_kind(a) == T_TYPE_CONV || tree_kind(a) == T_QUALIFIED)
      a = tree_value(a);
   while (tree_kind(b) == T_TYPE_CONV || tree_kind(b) == T_QUALIFIED)
      b = tree_value(b);
   int64_t ia = 0, ib = 0;
   if (folded_int(a, &ia) && folded_int(b, &ib))
      return ia == ib;
   if (tree_kind(a) != tree_kind(b))
      return false;
   switch (tree_kind(a)) {
   case T_REF:
      return tree_ref(a) == tree_ref(b);
   case T_ATTR_REF:
      if (tree_subkind(a) != tree_subkind(b)
          || tree_params(a) != tree_params(b)
          || !vc_same_base_expr(tree_name(a), tree_name(b)))
         return false;
      for (int i = 0; i < tree_params(a); i++) {
         tree_t pa = tree_param(a, i), pb = tree_param(b, i);
         if (tree_subkind(pa) != tree_subkind(pb))
            return false;
         if (!vc_same_base_expr(tree_value(pa), tree_value(pb)))
            return false;
      }
      return true;
   case T_FCALL:
      {
         tree_t fn = tree_ref(a);
         if (fn == NULL || fn != tree_ref(b)
             || (tree_flags(fn) & TREE_F_IMPURE)
             || tree_params(a) != tree_params(b))
            return false;
         tree_t body = vhdl_island_resolve_func_body(fn);
         if (body != NULL && (tree_flags(body) & TREE_F_IMPURE))
            return false;
         for (int i = 0; i < tree_params(a); i++) {
            tree_t pa = tree_param(a, i), pb = tree_param(b, i);
            if (tree_subkind(pa) != tree_subkind(pb))
               return false;
            if (tree_subkind(pa) == P_NAMED
                && !vc_same_base_expr(tree_name(pa), tree_name(pb)))
               return false;
            if (!vc_same_base_expr(tree_value(pa), tree_value(pb)))
               return false;
         }
         return true;
      }
   case T_ARRAY_REF:
      if (tree_params(a) != tree_params(b)
          || !vc_same_base_expr(tree_value(a), tree_value(b)))
         return false;
      for (int i = 0; i < tree_params(a); i++)
         if (!vc_same_base_expr(tree_value(tree_param(a, i)),
                                tree_value(tree_param(b, i))))
            return false;
      return true;
   case T_RECORD_REF:
      return tree_ref(a) == tree_ref(b)
         && vc_same_base_expr(tree_value(a), tree_value(b));
   default:
      return false;
   }
}

static bool vc_split_linear_offset(vc_ctx_t *ctx, tree_t e,
                                   tree_t *base_out, int64_t *off_out)
{
   while (e != NULL && (tree_kind(e) == T_TYPE_CONV || tree_kind(e) == T_QUALIFIED))
      e = tree_value(e);
   if (e == NULL)
      return false;
   int64_t c = 0;
   if (vc_eval_const_int(ctx, e, &c)) {
      *base_out = NULL;
      *off_out = c;
      return true;
   }
   if (tree_kind(e) == T_FCALL && tree_params(e) == 2) {
      const char *fn = istr(tree_ident(tree_ref(e)));
      const bool is_add = (strcmp(fn, "\"+\"") == 0);
      const bool is_sub = (strcmp(fn, "\"-\"") == 0);
      if (is_add || is_sub) {
         tree_t e0 = tree_value(tree_param(e, 0));
         tree_t e1 = tree_value(tree_param(e, 1));
         int64_t k = 0;
         if (vc_eval_const_int(ctx, e1, &k)) {
            tree_t b = NULL;
            int64_t bo = 0;
            if (vc_split_linear_offset(ctx, e0, &b, &bo)) {
               int64_t res = 0;
               if (is_add ? !__builtin_add_overflow(bo, k, &res)
                          : !__builtin_sub_overflow(bo, k, &res)) {
                  *base_out = b;
                  *off_out = res;
                  return true;
               }
            }
         }
         if (is_add && vc_eval_const_int(ctx, e0, &k)) {
            tree_t b = NULL;
            int64_t bo = 0;
            if (vc_split_linear_offset(ctx, e1, &b, &bo)) {
               int64_t res = 0;
               if (!__builtin_add_overflow(bo, k, &res)) {
                  *base_out = b;
                  *off_out = res;
                  return true;
               }
            }
         }
      }
   }
   *base_out = e;
   *off_out = 0;
   return true;
}

static bool vc_eval_const_range_width(vc_ctx_t *ctx, tree_t rng,
                                      bool *is_downto_out, uint32_t *width_out,
                                      tree_t *lsb_expr_out, int64_t *lsb_off_out)
{
   if (rng == NULL || !vc_range_is_explicit(rng))
      return false;
   const bool is_downto = (tree_subkind(rng) == RANGE_DOWNTO);
   tree_t lb = NULL, rb = NULL;
   int64_t lo = 0, ro = 0;
   if (!vc_split_linear_offset(ctx, tree_left(rng), &lb, &lo)
       || !vc_split_linear_offset(ctx, tree_right(rng), &rb, &ro))
      return false;
   if (lb == NULL || rb == NULL || !vc_same_base_expr(lb, rb))
      return false;
   int64_t diff = 0;
   if (is_downto ? __builtin_sub_overflow(lo, ro, &diff)
                 : __builtin_sub_overflow(ro, lo, &diff))
      return false;
   if (diff < -1 || diff >= (int64_t)VC_MAX_WIDTH)
      return false;
   *is_downto_out = is_downto;
   *width_out = (uint32_t)(diff + 1);
   *lsb_expr_out = rb;
   *lsb_off_out = ro;
   return true;
}

static int32_t vc_emit_slice_oob_guard(vc_ctx_t *ctx, int32_t bit_v,
                                       uint32_t vec_w, uint32_t slice_w,
                                       int32_t val_v)
{
   const bool ts = (ctx->r->verts.items[bit_v].is_two_state != 0);
   int32_t oob = -1;
   if (slice_w > vec_w) {
      oob = vc_const_u64(ctx->r, 1, false, true, 1, 0);
   }
   else {
      int32_t zero_v = vc_const_u64(ctx->r, 64, true, true, 0, 0);
      int32_t max_v = vc_const_u64(ctx->r, 64, true, true,
                                   (uint64_t)(vec_w - slice_w), 0);
      int32_t lt0 = vc_binary(ctx->r, CORE_OP_LT, 1, true, ts, bit_v, zero_v);
      int32_t gt_m = vc_binary(ctx->r, CORE_OP_GT, 1, true, ts, bit_v, max_v);
      oob = vc_binary(ctx->r, CORE_OP_OR, 1, false, ts, lt0, gt_m);
   }
   if (ctx->path_cond >= 0) {
      oob = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                      (ctx->r->verts.items[ctx->path_cond].is_two_state != 0)
                      && (ctx->r->verts.items[oob].is_two_state != 0),
                      ctx->path_cond, oob);
   }
   const core_vert_t *vv = &(ctx->r->verts.items[val_v]);
   int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, vv->width,
                           vv->is_signed != 0, vv->is_two_state != 0);
   ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
   ctx->r->verts.items[g].a = oob;
   ctx->r->verts.items[g].b = val_v;
   if (!ts)
      ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
   return g;
}

static int32_t vc_guard_int_range(vc_ctx_t *ctx, int32_t val_v,
                                  int64_t lo, int64_t hi)
{
   if (val_v < 0)
      return val_v;
   const core_vert_t *vv = &(ctx->r->verts.items[val_v]);
   if (vv->op == CORE_OP_CONST && vv->const_nwords >= 1) {
      bool has_xz = false;
      for (uint32_t i = 0; i < vv->const_nwords; i++) {
         if (ctx->r->const_b.items[vv->const_off + i] != 0)
            has_xz = true;
      }
      if (!has_xz && vv->width <= 64) {
         uint64_t u = ctx->r->const_a.items[vv->const_off];
         if (vv->is_signed && vv->width < 64 && (u & (UINT64_C(1) << (vv->width - 1))))
            u |= (~UINT64_C(0) << vv->width);
         const int64_t sv = (int64_t)u;
         if (vv->is_signed) {
            if (sv >= lo && sv <= hi)
               return val_v;
         }
         else if (lo >= 0 ? (u >= (uint64_t)lo && u <= (uint64_t)hi)
                          : (hi >= 0 && u <= (uint64_t)hi))
            return val_v;
      }
   }
   const uint32_t vw = vv->width;
   const bool vsgn = vv->is_signed != 0;
   const uint32_t cw = (vw > 64) ? vw : 64u;
   const bool csgn = vsgn || lo < 0;
   int32_t wv = vc_resize(ctx->r, val_v, cw, vsgn);
   int32_t lo_v = csgn
      ? vc_const_i64(ctx->r, cw, true, true, lo)
      : vc_const_u64(ctx->r, cw, false, true, (uint64_t)lo, 0);
   int32_t hi_v = csgn
      ? vc_const_i64(ctx->r, cw, true, true, hi)
      : vc_const_u64(ctx->r, cw, false, true, (uint64_t)hi, 0);
   int32_t lt = vc_binary(ctx->r, CORE_OP_LT, 1, csgn, true, wv, lo_v);
   int32_t gt = vc_binary(ctx->r, CORE_OP_GT, 1, csgn, true, wv, hi_v);
   int32_t oob = vc_binary(ctx->r, CORE_OP_OR, 1, false, true, lt, gt);
   if (ctx->path_cond >= 0) {
      int32_t pc = ctx->path_cond;
      if (!ctx->r->verts.items[pc].is_two_state)
         pc = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, pc);
      oob = vc_binary(ctx->r, CORE_OP_AND, 1, false, true, pc, oob);
   }
   vv = &(ctx->r->verts.items[val_v]);
   int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, vv->width,
                           vv->is_signed != 0, vv->is_two_state != 0);
   ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
   ctx->r->verts.items[g].a = oob;
   ctx->r->verts.items[g].b = val_v;
   return g;
}

static int32_t vc_guard_type_int_bounds(vc_ctx_t *ctx, type_t t, int32_t val_v)
{
   if (t == NULL || !type_is_integer(t))
      return val_v;
   tree_t r = range_of(t, 0);
   int64_t lo, hi;
   if (r == NULL || !folded_bounds(r, &lo, &hi))
      return val_v;
   return vc_guard_int_range(ctx, val_v, lo, hi);
}

static int32_t vc_lower_expr(vc_ctx_t *ctx, tree_t expr, bool use_ssa);
static bool vc_lower_stmt_list(vc_ctx_t *ctx, tree_t container,
                               int start_idx, int end_idx, bool use_ssa);

static int32_t vc_coerce_bool1(vc_ctx_t *ctx, int32_t v)
{
   if (v < 0)
      return -1;
   const uint32_t vw = ctx->r->verts.items[v].width;
   const bool v2s = ctx->r->verts.items[v].is_two_state != 0;
   if (vw == 1)
      return v;
   return vc_binary(ctx->r, CORE_OP_NEQ, 1, false, v2s,
                    v, vc_const_u64(ctx->r, vw, false, true, 0, 0));
}

static int32_t vc_lower_string_lit(vc_ctx_t *ctx, tree_t expr)
{
   vc_type_info_t ti;
   if (!vc_classify_type_ctx(ctx, tree_type(expr), &ti) || !ti.is_vector) {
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
            vc_fail_at(ctx, "9-state std_logic literal", expr);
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
   if (!vc_classify_type_ctx(ctx, tree_type(expr), &ti) || !ti.is_vector) {
      type_t et = tree_type(expr);
      vc_type_info_t eti;
      if (ctx->agg_width_hint > 0 && ctx->agg_width_hint <= 1024
          && type_is_array(et) && dimension_of(et) == 1
          && vc_classify_type_ctx(ctx, type_elem(et), &eti) && eti.width == 1) {
         memset(&ti, 0, sizeof(ti));
         ti.elem_kind    = eti.elem_kind;
         ti.width        = ctx->agg_width_hint;
         ti.byte_size    = eti.byte_size;
         ti.is_two_state = eti.is_two_state;
         ti.is_vector    = true;
         ti.left         = (int64_t)ctx->agg_width_hint - 1;
         ti.right        = 0;
         ti.is_ascending = false;
      }
      else {
         vc_fail_at(ctx, "aggregate non-vector type", expr);
         return -1;
      }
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
            if (!vc_eval_const_int(ctx, tree_name(a), &idx)) {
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
            range_kind_t dir = RANGE_TO;
            if (!vc_eval_range(ctx, rng, &lo, &hi, &dir)) {
               free(bits);
               vc_fail(ctx, "aggregate non-constant range");
               return -1;
            }
            const bool asc = (dir == RANGE_TO);
            const int64_t rlen = asc ? (hi - lo + 1) : (lo - hi + 1);
            const uint32_t vw = ctx->r->verts.items[val].width;
            if (rlen > 0 && vw == (uint32_t)rlen) {
               for (int64_t k = 0; k < rlen; k++) {
                  int64_t idx = asc ? (lo + k) : (lo - k);
                  const int64_t bit = vc_idx_to_bit(&ti, idx);
                  if (bit >= 0 && bit < (int64_t)ti.width)
                     bits[bit] = vc_extract(ctx->r, val, vw - 1u - (uint32_t)k, 1);
               }
            }
            else {
               if (lo > hi) { int64_t t = lo; lo = hi; hi = t; }
               int32_t b1 = vc_resize(ctx->r, val, 1, false);
               for (int64_t idx = lo; idx <= hi; idx++) {
                  const int64_t bit = vc_idx_to_bit(&ti, idx);
                  if (bit >= 0 && bit < (int64_t)ti.width)
                     bits[bit] = b1;
               }
            }
         }
         break;
      case A_CONCAT:
         {
            const uint32_t vw = ctx->r->verts.items[val].width;
            for (uint32_t k = 0; k < vw; k++) {
               if (pos_idx >= (int)ti.width) {
                  free(bits);
                  vc_fail(ctx, "aggregate concat overflow");
                  return -1;
               }
               const uint32_t bit = ti.width - 1u - (uint32_t)pos_idx++;
               bits[bit] = vc_extract(ctx->r, val, vw - 1u - k, 1);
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

// Inline a pure user VHDL function (T_FUNC_BODY) with bounded call depth
static bool vc_lower_composite_assign_ex(vc_ctx_t *ctx, uint32_t dst_start,
                                         uint32_t dst_cnt, type_t dst_type,
                                         tree_t rhs_expr, bool is_var,
                                         bool use_ssa);

static bool vc_inline_user_func_ex(vc_ctx_t *ctx, tree_t fcall, tree_t body,
                                   bool use_ssa, int32_t **out_leaves,
                                   uint32_t *out_nleaves);

static int32_t vc_inline_user_func(vc_ctx_t *ctx, tree_t fcall, tree_t body,
                                   bool use_ssa)
{
   int32_t *leaves = NULL;
   uint32_t nleaves = 0;
   if (!vc_inline_user_func_ex(ctx, fcall, body, use_ssa, &leaves, &nleaves))
      return -1;
   int32_t res = (nleaves >= 1 && leaves != NULL) ? leaves[0] : -1;
   free(leaves);
   return res;
}

static bool vc_inline_user_func_ex(vc_ctx_t *ctx, tree_t fcall, tree_t body,
                                   bool use_ssa, int32_t **out_leaves,
                                   uint32_t *out_nleaves)
{
   if (out_leaves != NULL) *out_leaves = NULL;
   if (out_nleaves != NULL) *out_nleaves = 0;
   if (ctx->call_depth >= VC_MAX_CALL_DEPTH)
      return vc_fail(ctx, "function call depth exceeded");
   if (tree_flags(body) & TREE_F_IMPURE)
      return vc_fail(ctx, "impure function call");

   type_t ret_t = type_result(tree_type(body));
   vc_type_info_t ret_ti;
   bool ret_is_comp = false;
   uint32_t ret_nleaves = 1;
   if (!vc_classify_type_ctx(ctx, ret_t, &ret_ti)) {
      if (type_is_record(ret_t) || (type_is_array(ret_t) && !type_is_unconstrained(ret_t))) {
         if (vc_count_type_leaves(ctx, ret_t, 0, &ret_nleaves) && ret_nleaves > 0)
            ret_is_comp = true;
      }
   }
   if (out_nleaves == NULL && ret_is_comp)
      return vc_fail(ctx, "composite function return unexpected");

   const int nports = tree_ports(body);
   const int nparams = tree_params(fcall);
   int32_t *arg_v = xmalloc_array(MAX(1, nports), sizeof(int32_t));
   bool *arg_is_comp = xcalloc_array(MAX(1, nports), sizeof(bool));
   uint32_t *arg_nleaves = xcalloc_array(MAX(1, nports), sizeof(uint32_t));
   int32_t **arg_leaves = xcalloc_array(MAX(1, nports), sizeof(int32_t *));
   vc_type_info_t *arg_ti = xcalloc_array(MAX(1, nports), sizeof(vc_type_info_t));
   bool *arg_have_ti = xcalloc_array(MAX(1, nports), sizeof(bool));
   bool *arg_is_ci = xcalloc_array(MAX(1, nports), sizeof(bool));
   int64_t *arg_ci = xcalloc_array(MAX(1, nports), sizeof(int64_t));
   bool *arg_set = xcalloc_array(MAX(1, nports), sizeof(bool));
   for (int i = 0; i < nports; i++)
      arg_v[i] = -1;

   for (int i = 0; i < nparams; i++) {
      tree_t p = tree_param(fcall, i);
      int pos = i;
      if (tree_subkind(p) == P_NAMED && tree_kind(tree_name(p)) == T_REF) {
         tree_t fdecl = tree_ref(tree_name(p));
         pos = -1;
         for (int k = 0; k < nports; k++) {
            if (tree_port(body, k) == fdecl
                || tree_ident(tree_port(body, k)) == tree_ident(fdecl)) {
               pos = k;
               break;
            }
         }
      }
      if (pos < 0 || pos >= nports) {
         vc_fail(ctx, "function param mismatch");
         goto fn_pre_fail;
      }
      tree_t val_e = tree_value(p);
      tree_t fp = tree_port(body, pos);
      vc_type_info_t fti;
      const bool fp_is_comp = !vc_classify_type_ctx(ctx, tree_type(fp), &fti)
         && (type_is_record(tree_type(fp))
             || (type_is_array(tree_type(fp)) && !type_is_unconstrained(tree_type(fp))));
      if (fp_is_comp) {
         uint32_t ls = 0, lc = 0;
         if (vc_resolve_var_leaf_range(ctx, val_e, &ls, &lc, NULL) && lc > 0) {
            arg_is_comp[pos] = true;
            arg_nleaves[pos] = lc;
            arg_leaves[pos] = xmalloc_array(lc, sizeof(int32_t));
            for (uint32_t k = 0; k < lc; k++)
               arg_leaves[pos][k] = ctx->vars.items[ls + k].cur_v;
         }
         else if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, val_e,
                                            &ls, &lc, NULL) && lc > 0) {
            arg_is_comp[pos] = true;
            arg_nleaves[pos] = lc;
            arg_leaves[pos] = xmalloc_array(lc, sizeof(int32_t));
            for (uint32_t k = 0; k < lc; k++)
               arg_leaves[pos][k] = (use_ssa && ctx->sig_val != NULL
                                     && ctx->sig_val[ls + k] >= 0)
                  ? ctx->sig_val[ls + k]
                  : vc_net_rd(ctx->r, ctx->sigs.items[ls + k].net_id);
         }
         else if (tree_kind(val_e) == T_FCALL) {
            tree_t abody = vhdl_island_resolve_func_body(tree_ref(val_e));
            if (abody == NULL
                || !vc_inline_user_func_ex(ctx, val_e, abody, use_ssa,
                                           &arg_leaves[pos], &arg_nleaves[pos]))
               goto fn_pre_fail;
            arg_is_comp[pos] = true;
         }
         else {
            vc_fail_at(ctx, "function composite arg unsupported", val_e);
            goto fn_pre_fail;
         }
         arg_set[pos] = true;
      }
      else {
         arg_v[pos] = vc_lower_expr(ctx, val_e, use_ssa);
         if (arg_v[pos] < 0)
            goto fn_pre_fail;
         arg_have_ti[pos] = vc_expr_type_info(ctx, val_e, &arg_ti[pos]);
         arg_is_ci[pos] = vc_eval_const_int(ctx, val_e, &arg_ci[pos]);
         arg_set[pos] = true;
      }
   }

   // Fill default values for omitted parameters
   for (int i = 0; i < nports; i++) {
      if (!arg_set[i]) {
         tree_t fp = tree_port(body, i);
         if (!tree_has_value(fp)) {
            vc_fail(ctx, "function missing default param");
            goto fn_pre_fail;
         }
         arg_v[i] = vc_lower_expr(ctx, tree_value(fp), false);
         if (arg_v[i] < 0)
            goto fn_pre_fail;
         arg_have_ti[i] = vc_expr_type_info(ctx, tree_value(fp), &arg_ti[i]);
         arg_is_ci[i] = vc_eval_const_int(ctx, tree_value(fp), &arg_ci[i]);
         arg_set[i] = true;
      }
   }

   // Push new local variable frame
   vc_call_frame_t frame = {
      .saved_vars            = ctx->vars.items,
      .saved_nvars           = ctx->vars.count,
      .saved_var_map         = ctx->var_map,
      .saved_var_decls       = ctx->var_decls.items,
      .saved_nvar_decls      = ctx->var_decls.count,
      .saved_var_decls_limit = ctx->var_decls.limit,
      .saved_var_decl_map    = ctx->var_decl_map,
      .ret_v                 = -1,
      .ret_leaves            = ret_is_comp ? xmalloc_array(ret_nleaves, sizeof(int32_t)) : NULL,
      .ret_nleaves           = ret_is_comp ? ret_nleaves : 0,
      .ret_type              = ret_is_comp ? ret_t : NULL,
      .has_ret               = false,
      .ret_guard             = -1,
   };
   if (frame.ret_leaves != NULL) {
      for (uint32_t k = 0; k < ret_nleaves; k++)
         frame.ret_leaves[k] = -1;
   }
   vc_call_frame_t *prev_frame = ctx->cur_frame;
   unsigned saved_limit = ctx->vars.limit;
   const uint32_t saved_agg_hint = ctx->agg_width_hint;
   ctx->agg_width_hint = 0;

   ctx->vars.items = NULL;
   ctx->vars.count = 0;
   ctx->vars.limit = 0;
   ctx->var_map    = hash_new(MAX(16, (nports + tree_decls(body)) * 2));
   ctx->var_decls.items = NULL;
   ctx->var_decls.count = 0;
   ctx->var_decls.limit = 0;
   ctx->var_decl_map    = hash_new(MAX(8, (nports + tree_decls(body)) * 2));
   ctx->cur_frame  = &frame;
   ctx->call_depth++;

   // Bind formal parameters
   for (int i = 0; i < nports; i++) {
      tree_t fp = tree_port(body, i);
      if (arg_is_comp[i]) {
         const uint32_t vs = ctx->vars.count;
         if (!vc_expand_var_leaves(ctx, fp, tree_type(fp), 0, false))
            goto fn_done;
         const uint32_t vc = ctx->vars.count - vs;
         for (uint32_t k = 0; k < vc && k < arg_nleaves[i]; k++)
            ctx->vars.items[vs + k].cur_v = arg_leaves[i][k];
         vc_decl_entry_t vde = {
            .decl       = fp,
            .type       = tree_type(fp),
            .leaf_start = vs,
            .n_leaves   = vc,
         };
         const uintptr_t didx = ctx->var_decls.count;
         APUSH(ctx->var_decls, vde);
         hash_put(ctx->var_decl_map, fp, (void *)(didx + 1));
         continue;
      }
      vc_var_t v = {
         .decl         = fp,
         .cur_v        = arg_v[i],
         .is_const_int = arg_is_ci[i],
         .const_ival   = arg_ci[i],
      };
      if (!vc_classify_type_ctx(ctx, tree_type(fp), &v.ti)) {
         if (arg_have_ti[i])
            v.ti = arg_ti[i];
         else {
            v.ti.width = ctx->r->verts.items[arg_v[i]].width;
            v.ti.is_signed = ctx->r->verts.items[arg_v[i]].is_signed != 0;
            v.ti.is_two_state = ctx->r->verts.items[arg_v[i]].is_two_state != 0;
            v.ti.is_vector = type_is_array(tree_type(fp));
            v.ti.left = (int64_t)v.ti.width - 1;
            v.ti.right = 0;
         }
      }
      const uintptr_t idx = ctx->vars.count;
      APUSH(ctx->vars, v);
      hash_put(ctx->var_map, fp, (void *)(idx + 1));
   }

   for (int i = 0; i < nports; i++) free(arg_leaves[i]);
   free(arg_v); free(arg_is_comp); free(arg_nleaves); free(arg_leaves);
   free(arg_ti); free(arg_have_ti); free(arg_is_ci); free(arg_ci); free(arg_set);

   // Bind local declarations in function body
   const int ndecls = tree_decls(body);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(body, i);
      if (tree_kind(d) == T_TYPE_DECL || tree_kind(d) == T_SUBTYPE_DECL
          || tree_kind(d) == T_FUNC_DECL || tree_kind(d) == T_FUNC_BODY)
         continue;
      if (tree_kind(d) == T_CONST_DECL) {
         vc_var_t v = { .decl = d, .cur_v = -1 };
         if (tree_has_value(d)) {
            v.is_const_int = vc_eval_const_int(ctx, tree_value(d), &v.const_ival);
            if (vc_classify_type_ctx(ctx, tree_type(d), &v.ti)) {
               v.cur_v = vc_lower_expr(ctx, tree_value(d), false);
               if (v.cur_v < 0)
                  goto fn_done;
            }
            const uintptr_t idx = ctx->vars.count;
            APUSH(ctx->vars, v);
            hash_put(ctx->var_map, d, (void *)(idx + 1));
         }
         continue;
      }
      if (tree_kind(d) != T_VAR_DECL) {
         vc_fail(ctx, "unsupported func local decl");
         goto fn_done;
      }
      vc_var_t v = { .decl = d, .cur_v = -1 };
      if (!vc_classify_type_ctx(ctx, tree_type(d), &v.ti)) {
         // Try to infer unconstrained local var from init value or range
         if (tree_has_value(d) && vc_expr_type_info(ctx, tree_value(d), &v.ti)) {
            ;
         }
         else {
            // Try composite (record / small unpacked array) local var
            const uint32_t vstart = ctx->vars.count;
            if (!vc_expand_var_leaves(ctx, d, tree_type(d), 0, false))
               goto fn_done;
            const uint32_t vcnt = ctx->vars.count - vstart;
            vc_decl_entry_t vde = {
               .decl       = d,
               .type       = tree_type(d),
               .leaf_start = vstart,
               .n_leaves   = vcnt,
            };
            const uintptr_t didx = ctx->var_decls.count;
            APUSH(ctx->var_decls, vde);
            hash_put(ctx->var_decl_map, d, (void *)(didx + 1));
            if (tree_has_value(d)
                && !vc_lower_composite_assign_ex(ctx, vstart, vcnt,
                                                 tree_type(d), tree_value(d),
                                                 true, use_ssa))
               goto fn_done;
            continue;
         }
      }
      if (tree_has_value(d)) {
         v.is_const_int = vc_eval_const_int(ctx, tree_value(d), &v.const_ival);
         v.cur_v = vc_lower_expr(ctx, tree_value(d), false);
         if (v.cur_v < 0)
            goto fn_done;
      }
      else if (v.ti.is_two_state)
         v.cur_v = vc_const_u64(ctx->r, v.ti.width, v.ti.is_signed, true, 0, 0);
      else
         v.cur_v = vc_const_all_u(ctx->r, v.ti.width);
      const uintptr_t idx = ctx->vars.count;
      APUSH(ctx->vars, v);
      hash_put(ctx->var_map, d, (void *)(idx + 1));
   }

   if (!vc_lower_stmt_list(ctx, body, 0, tree_stmts(body), false))
      goto fn_done;

fn_done:
   ctx->call_depth--;
   ctx->cur_frame = prev_frame;
   ctx->agg_width_hint = saved_agg_hint;
   ACLEAR(ctx->vars);
   hash_free(ctx->var_map);
   ACLEAR(ctx->var_decls);
   hash_free(ctx->var_decl_map);
   ctx->vars.items = frame.saved_vars;
   ctx->vars.count = frame.saved_nvars;
   ctx->vars.limit = saved_limit;
   ctx->var_map    = frame.saved_var_map;
   ctx->var_decls.items = frame.saved_var_decls;
   ctx->var_decls.count = frame.saved_nvar_decls;
   ctx->var_decls.limit = frame.saved_var_decls_limit;
   ctx->var_decl_map    = frame.saved_var_decl_map;

   if (ctx->failed || !frame.has_ret
       || (!ret_is_comp && frame.ret_v < 0)) {
      free(frame.ret_leaves);
      return vc_fail(ctx, "function did not return value");
   }
   if (ret_is_comp) {
      if (out_leaves != NULL) *out_leaves = frame.ret_leaves;
      else free(frame.ret_leaves);
      if (out_nleaves != NULL) *out_nleaves = frame.ret_nleaves;
   }
   else {
      int32_t *one = xmalloc(sizeof(int32_t));
      one[0] = frame.ret_v;
      if (out_leaves != NULL) *out_leaves = one;
      else free(one);
      if (out_nleaves != NULL) *out_nleaves = 1;
   }
   return true;

fn_pre_fail:
   for (int i = 0; i < nports; i++) free(arg_leaves[i]);
   free(arg_v); free(arg_is_comp); free(arg_nleaves); free(arg_leaves);
   free(arg_ti); free(arg_have_ti); free(arg_is_ci); free(arg_ci); free(arg_set);
   return false;
}

static bool vc_vert_is_const_nonneg(const core_region_t *r, int32_t vid)
{
   if (vid < 0)
      return false;
   const core_vert_t *v = &(r->verts.items[vid]);
   if (v->op != CORE_OP_CONST || v->const_nwords == 0 || v->width == 0)
      return false;
   for (uint32_t i = 0; i < v->const_nwords; i++)
      if (r->const_b.items[v->const_off + i] != 0)
         return false;
   const uint32_t top_w = (v->width - 1u) / 64u;
   const uint32_t top_b = (v->width - 1u) % 64u;
   return ((r->const_a.items[v->const_off + top_w] >> top_b) & 1u) == 0;
}

static int32_t vc_guard_nonneg(vc_ctx_t *ctx, int32_t val, int32_t pass)
{
   if (vc_vert_is_const_nonneg(ctx->r, val))
      return pass;
   const uint32_t vw = ctx->r->verts.items[val].width;
   const bool v2s = ctx->r->verts.items[val].is_two_state != 0;
   int32_t zero_v = vc_const_u64(ctx->r, vw, true, true, 0, 0);
   int32_t is_neg = vc_binary(ctx->r, CORE_OP_LT, 1, true, v2s, val, zero_v);
   if (ctx->path_cond >= 0) {
      is_neg = vc_binary(
         ctx->r, CORE_OP_AND, 1, false,
         (ctx->r->verts.items[ctx->path_cond].is_two_state != 0)
         && (ctx->r->verts.items[is_neg].is_two_state != 0),
         ctx->path_cond, is_neg);
   }
   const core_vert_t *pv = &(ctx->r->verts.items[pass]);
   int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, pv->width,
                           pv->is_signed != 0, pv->is_two_state != 0);
   ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
   ctx->r->verts.items[g].a = is_neg;
   ctx->r->verts.items[g].b = pass;
   return g;
}

static int32_t vc_shift_fill(vc_ctx_t *ctx, int32_t a, int32_t sh,
                             bool is_left, uint32_t rw, bool rsgn, bool ts,
                             int32_t fill_bit)
{
   int32_t shifted = vc_binary(ctx->r, is_left ? CORE_OP_SHL : CORE_OP_SHR,
                               rw, rsgn, ts, a, sh);
   int32_t zeros = vc_const_u64(ctx->r, rw, false, true, 0, 0);
   int32_t ones = vc_unary(ctx->r, CORE_OP_NOT, rw, false, true, zeros);
   int32_t kept = vc_binary(ctx->r, is_left ? CORE_OP_SHL : CORE_OP_SHR,
                            rw, false, ts, ones, sh);
   int32_t fill_mask = vc_unary(ctx->r, CORE_OP_NOT, rw, false, ts, kept);
   int32_t fill_vec = vc_mux(ctx->r, fill_bit, ones, zeros, rw, false, ts);
   int32_t fill_bits = vc_binary(ctx->r, CORE_OP_AND, rw, false, ts,
                                 fill_vec, fill_mask);
   return vc_binary(ctx->r, CORE_OP_OR, rw, rsgn, ts, shifted, fill_bits);
}

static bool vc_is_null_vec_expr(vc_ctx_t *ctx, tree_t e)
{
   if (e == NULL)
      return false;
   const tree_kind_t ek = tree_kind(e);
   if (ek == T_STRING && tree_chars(e) == 0)
      return true;
   if (ek == T_FCALL && tree_params(e) == 2
       && strcmp(istr(tree_ident(tree_ref(e))), "\"&\"") == 0) {
      return vc_is_null_vec_expr(ctx, tree_value(tree_param(e, 0)))
         && vc_is_null_vec_expr(ctx, tree_value(tree_param(e, 1)));
   }
   if (ek == T_ARRAY_SLICE) {
      int64_t l = 0, r = 0;
      range_kind_t dir = RANGE_TO;
      if (vc_eval_range(ctx, tree_range(e, 0), &l, &r, &dir)) {
         const int64_t len = (dir == RANGE_TO) ? (r - l + 1) : (l - r + 1);
         if (len == 0)
            return true;
      }
   }
   type_t t = tree_type(e);
   if (t != NULL && type_is_array(t) && dimension_of(t) == 1
       && !type_is_unconstrained(t)) {
      int64_t l = 0, r = 0;
      range_kind_t dir = RANGE_TO;
      if (vc_eval_range(ctx, range_of(t, 0), &l, &r, &dir)) {
         const int64_t len = (dir == RANGE_TO) ? (r - l + 1) : (l - r + 1);
         if (len == 0)
            return true;
      }
   }
   return false;
}

static bool vc_fn_is_numeric_pkg(tree_t fn)
{
   if (fn == NULL || !tree_has_ident2(fn))
      return false;
   const char *fn_full = istr(tree_ident2(fn));
   return strncmp(fn_full, "IEEE.NUMERIC_STD.", 17) == 0
      || strncmp(fn_full, "IEEE.NUMERIC_BIT.", 17) == 0
      || strncmp(fn_full, "IEEE.NUMERIC_STD_UNSIGNED.", 26) == 0
      || strncmp(fn_full, "IEEE.NUMERIC_BIT_UNSIGNED.", 26) == 0
      || strncmp(fn_full, "IEEE.STD_LOGIC_ARITH.", 21) == 0
      || strncmp(fn_full, "IEEE.STD_LOGIC_UNSIGNED.", 24) == 0
      || strncmp(fn_full, "IEEE.STD_LOGIC_SIGNED.", 22) == 0;
}

static bool vc_fn_is_std_logic_arith_pkg(tree_t fn)
{
   if (fn == NULL || !tree_has_ident2(fn))
      return false;
   const char *fn_full = istr(tree_ident2(fn));
   return strncmp(fn_full, "IEEE.STD_LOGIC_ARITH.", 21) == 0
      || strncmp(fn_full, "IEEE.STD_LOGIC_UNSIGNED.", 24) == 0
      || strncmp(fn_full, "IEEE.STD_LOGIC_SIGNED.", 22) == 0;
}

static int32_t vc_const_all_x(core_region_t *r, uint32_t width, bool is_signed)
{
   const uint32_t nw = core_nwords(width);
   uint64_t buf[8] = { 0 };
   uint64_t *w = nw <= 8u ? buf : xmalloc_array(nw, sizeof(uint64_t));
   for (uint32_t i = 0; i < nw; i++)
      w[i] = UINT64_MAX;
   int32_t vid = vc_const_words(r, width, is_signed, false, w, w, nw);
   if (w != buf)
      free(w);
   return vid;
}

static int32_t vc_has_meta(vc_ctx_t *ctx, int32_t v)
{
   if (v < 0 || ctx->r->verts.items[v].is_two_state)
      return -1;
   const uint32_t vw = ctx->r->verts.items[v].width;
   int32_t c2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, vw, false, true, v);
   return vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, v, c2);
}

// Emit a path_cond-gated CORE_GUARD_IEEE_WARN side-effect guard without
// touching pass_v (preserves CORE_OP_CONST checks and prevents DCE on all-1s
// or upper-bit extracts).
static int32_t vc_emit_ieee_warn_if(vc_ctx_t *ctx, int32_t cond_v,
                                    int32_t pass_v)
{
   if (cond_v < 0 || pass_v < 0)
      return pass_v;
   {
      const core_vert_t *cv0 = &(ctx->r->verts.items[cond_v]);
      if (cv0->op == CORE_OP_CONST && cv0->is_two_state
          && (ctx->r->const_a.items[cv0->const_off] & 1u) == 0)
         return pass_v;
   }
   int32_t c = vc_coerce_bool1(ctx, cond_v);
   if (!ctx->r->verts.items[c].is_two_state)
      c = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, c);
   if (ctx->path_cond >= 0) {
      int32_t pc = ctx->path_cond;
      if (!ctx->r->verts.items[pc].is_two_state)
         pc = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, pc);
      c = vc_binary(ctx->r, CORE_OP_AND, 1, false, true, pc, c);
   }
   {
      const core_vert_t *cf = &(ctx->r->verts.items[c]);
      if (cf->op == CORE_OP_CONST && cf->is_two_state
          && (ctx->r->const_a.items[cf->const_off] & 1u) == 0)
         return pass_v;
   }
   int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, 1, false, true);
   ctx->r->verts.items[g].subkind = CORE_GUARD_IEEE_WARN;
   ctx->r->verts.items[g].a = c;
   ctx->r->verts.items[g].b = -1;
   APUSH(ctx->pending_guards, g);
   return pass_v;
}

static int32_t vc_emit_any_meta_warn(vc_ctx_t *ctx, int32_t a, int32_t b,
                                     int32_t pass_v)
{
   int32_t ma = vc_has_meta(ctx, a);
   int32_t mb = vc_has_meta(ctx, b);
   int32_t m = (ma >= 0 && mb >= 0)
      ? vc_binary(ctx->r, CORE_OP_OR, 1, false, true, ma, mb)
      : (ma >= 0 ? ma : mb);
   return vc_emit_ieee_warn_if(ctx, m, pass_v);
}

static int32_t vc_lower_fcall(vc_ctx_t *ctx, tree_t expr, bool use_ssa)
{
   tree_t fn = tree_ref(expr);
   const char *fname = istr(tree_ident(fn));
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
            return vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true, masked, p_v);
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
      int32_t a2 = vc_unary(ctx->r, CORE_OP_COERCE_2S,
                            ctx->r->verts.items[a].width, false, true, a);
      return vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, a, a2);
   }

   // Conversions & numeric_std / std_logic_arith helpers
   if (nparams == 2 && strcasecmp(fname, "TO_01") == 0
       && tree_kind(tree_value(tree_param(expr, 1))) != T_OPEN) {
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      int64_t xord = -1;
      if (!vc_eval_const_int(ctx, p1, &xord) || (xord != 2 && xord != 3)) {
         vc_fail(ctx, "non-constant TO_01 xmap");
         return -1;
      }
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      if (a < 0)
         return -1;
      vc_type_info_t rti;
      const bool have_r = vc_classify_type_ctx(ctx, tree_type(expr), &rti);
      const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
      const bool rsgn = have_r ? rti.is_signed : (ctx->r->verts.items[a].is_signed != 0);
      int32_t r = vc_resize(ctx->r, a, rw, rsgn);
      if (!ctx->r->verts.items[r].is_two_state) {
         int32_t c2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, rw, rsgn, true, r);
         int32_t has_meta = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, r, c2);
         int32_t fill_v = vc_const_u64(ctx->r, rw, rsgn, true, 0, 0);
         if (xord == 3)
            fill_v = vc_unary(ctx->r, CORE_OP_NOT, rw, rsgn, true, fill_v);
         r = vc_mux(ctx->r, has_meta, fill_v, c2, rw, rsgn, true);
      }
      return r;
   }

   if ((nparams == 1 || (nparams == 2
                         && tree_kind(tree_value(tree_param(expr, 1))) == T_OPEN))
       && (strcasecmp(fname, "TO_INTEGER") == 0
           || strcasecmp(fname, "CONV_INTEGER") == 0
           || strcasecmp(fname, "TO_X01") == 0
           || strcasecmp(fname, "TO_01") == 0
           || strcasecmp(fname, "TO_BIT") == 0
           || strcasecmp(fname, "TO_BITVECTOR") == 0
           || strcasecmp(fname, "TO_STDLOGICVECTOR") == 0
           || strcasecmp(fname, "TO_STDULOGICVECTOR") == 0
           || strcasecmp(fname, "TO_STDULOGIC") == 0
           || strcasecmp(fname, "TO_STDLOGIC") == 0)) {
      tree_t p0 = tree_value(tree_param(expr, 0));
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      if (a < 0)
         return -1;
      vc_type_info_t rti, ati;
      const bool have_r = vc_classify_type_ctx(ctx, tree_type(expr), &rti);
      const char *fn_full = (fn != NULL && tree_has_ident2(fn))
         ? istr(tree_ident2(fn)) : "";
      const bool is_sl_sgn = (strncmp(fn_full, "IEEE.STD_LOGIC_SIGNED.", 22) == 0);
      const bool src_sgn = (strcasecmp(fname, "CONV_INTEGER") == 0 && is_sl_sgn)
         || (vc_expr_type_info(ctx, p0, &ati) && ati.is_signed);
      const uint32_t aw = ctx->r->verts.items[a].width;
      const uint32_t rw = have_r ? rti.width : aw;
      const bool r2s = have_r ? rti.is_two_state : false;
      const bool rsgn = have_r ? rti.is_signed : src_sgn;
      const bool is_to_01 = (strcasecmp(fname, "TO_01") == 0);
      const bool is_to_x01 = (strcasecmp(fname, "TO_X01") == 0);
      const bool is_to_int = (strcasecmp(fname, "TO_INTEGER") == 0
                              || strcasecmp(fname, "CONV_INTEGER") == 0);
      if (is_to_x01) {
         int32_t r = vc_resize(ctx->r, a, rw, src_sgn);
         if (ctx->r->verts.items[r].is_two_state)
            return r;
         if (rw > 256u) {
            vc_fail(ctx, "TO_X01 width > 256");
            return -1;
         }
         int32_t x1 = vc_const_u64(ctx->r, 1, false, false, 1, 1);
         if (rw == 1u) {
            int32_t b2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, r);
            int32_t bm = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, r, b2);
            return vc_mux(ctx->r, bm, x1, b2, 1, rsgn, false);
         }
         int32_t cv = vc_add_vert(ctx->r, CORE_OP_CONCAT, rw, rsgn, false);
         ctx->r->verts.items[cv].arg_off = ctx->r->arg_pool.count;
         ctx->r->verts.items[cv].nargs = rw;
         int32_t bits[256];
         for (uint32_t k = 0; k < rw; k++) {
            const uint32_t bit = rw - 1u - k;
            int32_t bk = vc_extract(ctx->r, r, bit, 1);
            int32_t b2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, bk);
            int32_t bm = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, bk, b2);
            bits[k] = vc_mux(ctx->r, bm, x1, b2, 1, false, false);
         }
         ctx->r->verts.items[cv].arg_off = ctx->r->arg_pool.count;
         for (uint32_t k = 0; k < rw; k++)
            APUSH(ctx->r->arg_pool, bits[k]);
         return cv;
      }
      if (is_to_01) {
         int32_t r = vc_resize(ctx->r, a, rw, src_sgn);
         if (!ctx->r->verts.items[r].is_two_state) {
            int32_t c2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, rw, rsgn, true, r);
            int32_t has_meta = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, r, c2);
            int32_t zero_v = vc_const_u64(ctx->r, rw, rsgn, true, 0, 0);
            r = vc_mux(ctx->r, has_meta, zero_v, c2, rw, rsgn, true);
         }
         return r;
      }
      int32_t a_2s = a;
      int32_t a_meta = -1;
      if (is_to_int && !ctx->r->verts.items[a].is_two_state) {
         a_2s = vc_unary(ctx->r, CORE_OP_COERCE_2S, aw, src_sgn, true, a);
         a_meta = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, a, a_2s);
      }
      int32_t r = vc_resize(ctx->r, a, rw, src_sgn);
      if (r2s && !ctx->r->verts.items[r].is_two_state) {
         if (is_to_int) {
            int32_t c2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, rw, rsgn, true, r);
            int32_t has_meta = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, r, c2);
            int32_t zero_v = vc_const_u64(ctx->r, rw, rsgn, true, 0, 0);
            r = vc_mux(ctx->r, has_meta, zero_v, c2, rw, rsgn, true);
            if (ctx->path_cond < 0)
               ctx->r->verts.items[c2].flags |= CORE_VERT_IEEE_WARN;
            else
               r = vc_emit_ieee_warn_if(ctx, (a_meta >= 0 ? a_meta : has_meta), r);
         }
         else {
            r = vc_unary(ctx->r, CORE_OP_COERCE_2S, rw, rsgn, true, r);
         }
      }
      if (is_to_int && ((!src_sgn && aw >= 32u) || (src_sgn && aw > 32u))) {
         int32_t ovf = -1;
         if (!src_sgn) {
            int32_t hi = vc_extract(ctx->r, a_2s, 31u, aw - 31u);
            int32_t z = vc_const_u64(ctx->r, aw - 31u, false, true, 0, 0);
            ovf = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, hi, z);
         }
         else {
            int32_t t32 = vc_resize(ctx->r, a_2s, 32u, true);
            int32_t re = vc_resize(ctx->r, t32, aw, true);
            ovf = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, re, a_2s);
         }
         if (a_meta >= 0) {
            int32_t not_m = vc_unary(ctx->r, CORE_OP_NOT, 1, false, true, a_meta);
            ovf = vc_binary(ctx->r, CORE_OP_AND, 1, false, true, not_m, ovf);
         }
         if (ctx->path_cond >= 0) {
            int32_t pc = ctx->path_cond;
            if (!ctx->r->verts.items[pc].is_two_state)
               pc = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, pc);
            ovf = vc_binary(ctx->r, CORE_OP_AND, 1, false, true, pc, ovf);
         }
         const core_vert_t *rv = &(ctx->r->verts.items[r]);
         int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, rv->width,
                                 rv->is_signed != 0, rv->is_two_state != 0);
         ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
         ctx->r->verts.items[g].a = ovf;
         ctx->r->verts.items[g].b = r;
         r = g;
      }
      return r;
   }

   if (nparams == 2 && (strcasecmp(fname, "TO_UNSIGNED") == 0
                        || strcasecmp(fname, "TO_SIGNED") == 0
                        || strcasecmp(fname, "CONV_STD_LOGIC_VECTOR") == 0
                        || strcasecmp(fname, "CONV_UNSIGNED") == 0
                        || strcasecmp(fname, "CONV_SIGNED") == 0
                        || strcasecmp(fname, "RESIZE") == 0
                        || strcasecmp(fname, "SXT") == 0
                        || strcasecmp(fname, "EXT") == 0)) {
      tree_t p0 = tree_value(tree_param(expr, 0));
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      int64_t dst_w = 0;
      if (a < 0 || !vc_eval_const_int(ctx, tree_value(tree_param(expr, 1)), &dst_w)
          || dst_w <= 0 || (uint64_t)dst_w > VC_MAX_WIDTH) {
         vc_fail(ctx, "non-constant resize/to_unsigned width");
         return -1;
      }
      vc_type_info_t ati;
      const bool have_a = vc_expr_type_info(ctx, p0, &ati);
      const bool src_sgn = (strcasecmp(fname, "TO_SIGNED") == 0
                            || strcasecmp(fname, "CONV_SIGNED") == 0
                            || strcasecmp(fname, "SXT") == 0)
         || (have_a && ati.is_signed);
      const bool is_to_uns = (strcasecmp(fname, "TO_UNSIGNED") == 0);
      const bool is_to_sgn = (strcasecmp(fname, "TO_SIGNED") == 0);
      const bool is_sla_conv = vc_fn_is_std_logic_arith_pkg(fn)
         && (strcasecmp(fname, "CONV_STD_LOGIC_VECTOR") == 0
             || strcasecmp(fname, "CONV_UNSIGNED") == 0
             || strcasecmp(fname, "CONV_SIGNED") == 0
             || strcasecmp(fname, "SXT") == 0
             || strcasecmp(fname, "EXT") == 0);
      const uint32_t aw = ctx->r->verts.items[a].width;
      const uint32_t dw = (uint32_t)dst_w;
      int32_t res = vc_resize(ctx->r, a, dw, src_sgn);
      if (is_sla_conv && !ctx->r->verts.items[a].is_two_state) {
         int32_t has_meta = vc_has_meta(ctx, a);
         int32_t all_x = vc_const_all_x(ctx->r, dw, src_sgn);
         res = vc_mux(ctx->r, has_meta, all_x, res, dw, src_sgn, false);
         res = vc_emit_ieee_warn_if(ctx, has_meta, res);
      }
      else if ((is_to_uns || is_to_sgn)
               && (have_a && ati.is_scalar_int)) {
         const core_vert_t *av = &(ctx->r->verts.items[a]);
         const bool a_is_c2s = (av->op == CORE_OP_CONST && av->is_two_state);
         if (is_to_uns) {
            bool const_ok = false, const_neg = false, const_tr = false;
            if (a_is_c2s && av->const_nwords == 1) {
               const int64_t aval = (av->width <= 32)
                  ? (int64_t)(int32_t)ctx->r->const_a.items[av->const_off]
                  : (int64_t)ctx->r->const_a.items[av->const_off];
               const_ok = true;
               const_neg = (aval < 0);
               const_tr = (!const_neg && dw < 64u
                           && ((uint64_t)aval >> dw) != 0);
            }
            if (!const_ok || const_neg)
               res = vc_guard_nonneg(ctx, a, res);
            if (!const_ok && aw > dw) {
               int32_t re = vc_resize(ctx->r, res, aw, false);
               int32_t ne = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, re, a);
               res = vc_emit_ieee_warn_if(ctx, ne, res);
            }
            else if (const_ok && const_tr) {
               int32_t one = vc_const_u64(ctx->r, 1, false, true, 1, 0);
               res = vc_emit_ieee_warn_if(ctx, one, res);
            }
         }
         else if (aw > dw) {
            bool const_ok = false, const_tr = false;
            if (a_is_c2s && av->const_nwords == 1 && dw < 64u) {
               const int64_t aval = (av->width <= 32)
                  ? (int64_t)(int32_t)ctx->r->const_a.items[av->const_off]
                  : (int64_t)ctx->r->const_a.items[av->const_off];
               const int64_t sign_min = -(int64_t)(UINT64_C(1) << (dw - 1u));
               const int64_t sign_max = (int64_t)(UINT64_C(1) << (dw - 1u)) - 1;
               const_ok = true;
               const_tr = (aval < sign_min || aval > sign_max);
            }
            if (!const_ok) {
               int32_t re = vc_resize(ctx->r, res, aw, true);
               int32_t ne = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, re, a);
               res = vc_emit_ieee_warn_if(ctx, ne, res);
            }
            else if (const_tr) {
               int32_t one = vc_const_u64(ctx->r, 1, false, true, 1, 0);
               res = vc_emit_ieee_warn_if(ctx, one, res);
            }
         }
      }
      return res;
   }

   if (nparams == 2 && (strcasecmp(fname, "SHIFT_LEFT") == 0
                        || strcasecmp(fname, "SHIFT_RIGHT") == 0
                        || strcasecmp(fname, "SHL") == 0
                        || strcasecmp(fname, "SHR") == 0)) {
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      int32_t sh = vc_lower_expr(ctx, p1, use_ssa);
      if (a < 0 || sh < 0)
         return -1;
      vc_type_info_t rti, ati;
      const bool have_r = vc_classify_type_ctx(ctx, tree_type(expr), &rti);
      const bool have_a = vc_expr_type_info(ctx, p0, &ati);
      const char *fn_full = (fn != NULL && tree_has_ident2(fn))
         ? istr(tree_ident2(fn)) : "";
      const bool is_sl_sgn = (strncmp(fn_full, "IEEE.STD_LOGIC_SIGNED.", 22) == 0);
      const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
      const bool rsgn = is_sl_sgn ? true
         : (have_r ? rti.is_signed
            : (have_a ? ati.is_signed : (ctx->r->verts.items[a].is_signed != 0)));
      const bool is_left = (strcasecmp(fname, "SHIFT_LEFT") == 0
                            || strcasecmp(fname, "SHL") == 0);
      core_op_t op = is_left ? CORE_OP_SHL : (rsgn ? CORE_OP_ASHR : CORE_OP_SHR);
      const bool ts = (ctx->r->verts.items[a].is_two_state != 0)
         && (ctx->r->verts.items[sh].is_two_state != 0);
      int32_t res = vc_binary(ctx->r, op, rw, rsgn, ts, a, sh);
      if (!ctx->r->verts.items[sh].is_two_state && vc_fn_is_std_logic_arith_pkg(fn))
         res = vc_emit_ieee_warn_if(ctx, vc_has_meta(ctx, sh), res);
      return res;
   }

   if (nparams == 2 && (strcasecmp(fname, "MINIMUM") == 0
                        || strcasecmp(fname, "MAXIMUM") == 0)) {
      if (!vc_fn_is_numeric_pkg(fn)) {
         vc_fail(ctx, "std_logic_1164 minimum/maximum");
         return -1;
      }
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      int32_t b = vc_lower_expr(ctx, p1, use_ssa);
      if (a < 0 || b < 0)
         return -1;
      vc_type_info_t ati, bti, rti;
      const bool have_a = vc_expr_type_info(ctx, p0, &ati);
      const bool have_b = vc_expr_type_info(ctx, p1, &bti);
      const bool have_r = vc_classify_type_ctx(ctx, tree_type(expr), &rti);
      const char *fn_full = (fn != NULL && tree_has_ident2(fn))
         ? istr(tree_ident2(fn)) : "";
      const int pkg_sgn = (strncmp(fn_full, "IEEE.STD_LOGIC_SIGNED.", 22) == 0) ? 1
         : ((strncmp(fn_full, "IEEE.STD_LOGIC_UNSIGNED.", 24) == 0
             || strncmp(fn_full, "IEEE.NUMERIC_STD_UNSIGNED.", 26) == 0) ? 0 : -1);
      const bool a_is_vec = type_is_array(tree_type(p0));
      const bool b_is_vec = type_is_array(tree_type(p1));
      const uint32_t aw = ctx->r->verts.items[a].width;
      const uint32_t bw = ctx->r->verts.items[b].width;
      const bool a_1b = !a_is_vec && aw == 1 && !(have_a && ati.is_scalar_int);
      const bool b_1b = !b_is_vec && bw == 1 && !(have_b && bti.is_scalar_int);
      const bool a_sgn = a_1b ? false
         : ((pkg_sgn >= 0 && a_is_vec) ? (pkg_sgn != 0) : (have_a && ati.is_signed));
      const bool b_sgn = b_1b ? false
         : ((pkg_sgn >= 0 && b_is_vec) ? (pkg_sgn != 0) : (have_b && bti.is_signed));
      const bool cmp_sgn = a_sgn || b_sgn;
      const uint32_t cw = (a_sgn != b_sgn)
         ? MAX(aw + (a_sgn ? 0u : 1u), bw + (b_sgn ? 0u : 1u))
         : MAX(aw, bw);
      int32_t ac = vc_resize(ctx->r, a, cw, a_sgn);
      int32_t bc = vc_resize(ctx->r, b, cw, b_sgn);
      const bool ts = (ctx->r->verts.items[ac].is_two_state != 0)
         && (ctx->r->verts.items[bc].is_two_state != 0);
      const bool is_min = (strcasecmp(fname, "MINIMUM") == 0);
      int32_t cmp = vc_binary(ctx->r, is_min ? CORE_OP_LT : CORE_OP_GT,
                              1, cmp_sgn, ts, ac, bc);
      if (!ts)
         cmp = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, cmp);
      const uint32_t rw = have_r ? rti.width : MAX(aw, bw);
      const bool rsgn = have_r ? rti.is_signed : cmp_sgn;
      int32_t mux_v = vc_mux(ctx->r, cmp, ac, bc, cw, cmp_sgn, ts);
      int32_t res = (cw != rw) ? vc_resize(ctx->r, mux_v, rw, rsgn) : mux_v;
      if (!ts) {
         int32_t ma = vc_has_meta(ctx, ac);
         int32_t mb = vc_has_meta(ctx, bc);
         int32_t has_meta = (ma >= 0 && mb >= 0)
            ? vc_binary(ctx->r, CORE_OP_OR, 1, false, true, ma, mb)
            : (ma >= 0 ? ma : mb);
         int32_t all_x = vc_const_all_x(ctx->r, rw, rsgn);
         res = vc_mux(ctx->r, has_meta, all_x, res, rw, rsgn, false);
         if (vc_fn_is_std_logic_arith_pkg(fn))
            res = vc_emit_ieee_warn_if(ctx, has_meta, res);
      }
      return res;
   }

   if (nparams == 2 && (strcasecmp(fname, "FIND_LEFTMOST") == 0
                        || strcasecmp(fname, "FIND_RIGHTMOST") == 0)) {
      const char *fn_full = (fn != NULL && tree_has_ident2(fn))
         ? istr(tree_ident2(fn)) : "";
      if (strncmp(fn_full, "IEEE.NUMERIC_STD.", 17) != 0
          && strncmp(fn_full, "IEEE.NUMERIC_BIT.", 17) != 0) {
         vc_fail(ctx, "unsupported find_leftmost/rightmost package");
         return -1;
      }
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      if (vc_is_null_vec_expr(ctx, p0))
         return vc_const_u64(ctx->r, 32, true, true, (uint64_t)(int64_t)-1, 0);
      vc_type_info_t vti;
      if (!vc_expr_type_info(ctx, p0, &vti) || !vti.is_vector || vti.width > 256) {
         vc_fail(ctx, "unsupported find_leftmost/rightmost arg");
         return -1;
      }
      int32_t v = vc_lower_expr(ctx, p0, use_ssa);
      int32_t tgt = vc_lower_expr(ctx, p1, use_ssa);
      if (v < 0 || tgt < 0)
         return -1;
      tgt = vc_resize(ctx->r, tgt, 1, false);
      const bool ts = (ctx->r->verts.items[v].is_two_state != 0)
         && (ctx->r->verts.items[tgt].is_two_state != 0);
      int32_t res = vc_const_u64(ctx->r, 32, true, true, (uint64_t)(int64_t)-1, 0);
      const bool is_left = (strcasecmp(fname, "FIND_LEFTMOST") == 0);
      // Fold from lowest-priority end to highest-priority end
      for (uint32_t k = 0; k < vti.width; k++) {
         const uint32_t pos = is_left ? (vti.width - 1u - k) : k;
         const uint32_t bit = vti.width - 1u - pos;
         const int64_t idx = vti.is_ascending
            ? (vti.left + (int64_t)pos) : (vti.left - (int64_t)pos);
         int32_t b_v = vc_extract(ctx->r, v, bit, 1);
         int32_t eq = vc_binary(ctx->r, CORE_OP_EQ, 1, false, ts, b_v, tgt);
         if (!ts)
            eq = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, eq);
         int32_t idx_c = vc_const_u64(ctx->r, 32, true, true, (uint64_t)idx, 0);
         res = vc_mux(ctx->r, eq, idx_c, res, 32, true, true);
      }
      if (!ts) {
         int32_t v2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, vti.width, false, true, v);
         int32_t t2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, tgt);
         int32_t vx = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, v, v2);
         int32_t tx = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, tgt, t2);
         int32_t any_x = vc_binary(ctx->r, CORE_OP_OR, 1, false, true, vx, tx);
         if (ctx->path_cond >= 0)
            any_x = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                              ctx->r->verts.items[ctx->path_cond].is_two_state != 0,
                              ctx->path_cond, any_x);
         int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, 32, true, true);
         ctx->r->verts.items[g].subkind = CORE_GUARD_METAVAL;
         ctx->r->verts.items[g].a = any_x;
         ctx->r->verts.items[g].b = res;
         ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
         res = g;
      }
      return res;
   }

   if (nparams == 2 && (strcasecmp(fname, "ROTATE_LEFT") == 0
                        || strcasecmp(fname, "ROTATE_RIGHT") == 0)) {
      const bool is_left = (strcasecmp(fname, "ROTATE_LEFT") == 0);
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      if (a < 0)
         return -1;
      vc_type_info_t rti;
      const bool have_r = vc_classify_type_ctx(ctx, tree_type(expr), &rti);
      const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
      const bool rsgn = have_r ? rti.is_signed : (ctx->r->verts.items[a].is_signed != 0);
      if (rw <= 1)
         return a;
      int32_t sh = vc_lower_expr(ctx, p1, use_ssa);
      if (sh < 0)
         return -1;
      vc_type_info_t bti;
      const bool have_b = vc_expr_type_info(ctx, p1, &bti);
      const bool b_sgn = (have_b && bti.is_signed)
         || (ctx->r->verts.items[sh].is_signed != 0);
      const bool ts = (ctx->r->verts.items[a].is_two_state != 0)
         && (ctx->r->verts.items[sh].is_two_state != 0);
      int32_t rv = vc_binary(ctx->r, is_left ? CORE_OP_ROL : CORE_OP_ROR,
                             rw, rsgn, ts, a, sh);
      ctx->r->verts.items[rv].subkind = b_sgn ? 1u : 0u;
      return rv;
   }

   // Standard unary operators
   if (nparams == 1 && fname[0] == '"') {
      tree_t p0 = tree_value(tree_param(expr, 0));
      if (strcmp(fname, "\"??\"") == 0) {
         tree_t e = p0;
         while (tree_kind(e) == T_TYPE_CONV || tree_kind(e) == T_QUALIFIED)
            e = tree_value(e);
         {
            vc_type_info_t eti;
            int64_t ord = 0;
            if (vc_classify_type_ctx(ctx, tree_type(e), &eti)
                && eti.elem_kind == VISIG_STD_LOGIC && !eti.is_vector
                && ((tree_kind(e) == T_REF && tree_kind(tree_ref(e)) == T_ENUM_LIT
                     && (ord = tree_pos(tree_ref(e)), true))
                    || vc_eval_const_int(ctx, e, &ord))) {
               return vc_const_u64(ctx->r, 1, false, true,
                                   (ord == 3 || ord == 7) ? 1u : 0u, 0);
            }
         }
         int32_t a = vc_lower_expr(ctx, p0, use_ssa);
         if (a < 0)
            return -1;
         a = vc_coerce_bool1(ctx, a);
         if (!ctx->r->verts.items[a].is_two_state)
            a = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, a);
         return a;
      }
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      if (a < 0)
         return -1;
      const uint32_t aw = ctx->r->verts.items[a].width;
      const bool asgn = ctx->r->verts.items[a].is_signed != 0;
      const bool a2s = ctx->r->verts.items[a].is_two_state != 0;
      if (strcmp(fname, "\"not\"") == 0)
         return vc_unary(ctx->r, CORE_OP_NOT, aw, asgn, a2s, a);
      if (strcmp(fname, "\"+\"") == 0)
         return a;
      if (strcmp(fname, "\"-\"") == 0 || strcmp(fname, "\"abs\"") == 0) {
         const bool is_neg = (fname[1] == '-');
         int32_t res = vc_unary(ctx->r, is_neg ? CORE_OP_NEG : CORE_OP_ABS,
                                aw, true, a2s, a);
         if (type_is_integer(tree_type(expr)) && type_is_integer(tree_type(p0))) {
            type_t bt = type_base_recur(tree_type(expr));
            int64_t blo = INT32_MIN, bhi = INT32_MAX;
            if (range_of(bt, 0) != NULL)
               folded_bounds(range_of(bt, 0), &blo, &bhi);
            const uint32_t ww = MAX(aw + 1u, 64u);
            int32_t wa = vc_resize(ctx->r, a, ww, asgn);
            int32_t wres = vc_unary(ctx->r, is_neg ? CORE_OP_NEG : CORE_OP_ABS,
                                    ww, true, a2s, wa);
            wres = vc_guard_int_range(ctx, wres, blo, bhi);
            if (ctx->r->verts.items[wres].op == CORE_OP_GUARD) {
               const int32_t oob = ctx->r->verts.items[wres].a;
               const core_vert_t *rv = &(ctx->r->verts.items[res]);
               int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, rv->width,
                                       rv->is_signed != 0,
                                       rv->is_two_state != 0);
               ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
               ctx->r->verts.items[g].a = oob;
               ctx->r->verts.items[g].b = res;
               res = g;
            }
         }
         if (!a2s && vc_fn_is_std_logic_arith_pkg(fn)) {
            if (ctx->path_cond < 0)
               ctx->r->verts.items[res].flags |= CORE_VERT_IEEE_WARN;
            else
               res = vc_emit_ieee_warn_if(ctx, vc_has_meta(ctx, a), res);
         }
         return res;
      }
      if (strcmp(fname, "\"and\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_AND, 1, false, a2s, a);
      if (strcmp(fname, "\"or\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_OR, 1, false, a2s, a);
      if (strcmp(fname, "\"xor\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_XOR, 1, false, a2s, a);
      if (strcmp(fname, "\"nand\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_NAND, 1, false, a2s, a);
      if (strcmp(fname, "\"nor\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_NOR, 1, false, a2s, a);
      if (strcmp(fname, "\"xnor\"") == 0)
         return vc_unary(ctx->r, CORE_OP_RED_XNOR, 1, false, a2s, a);
   }

   // Standard binary operators
   if (nparams == 2 && fname[0] == '"') {
      tree_t p0 = tree_value(tree_param(expr, 0));
      tree_t p1 = tree_value(tree_param(expr, 1));
      if (strcmp(fname, "\"=\"") == 0 || strcmp(fname, "\"/=\"") == 0) {
         vc_type_info_t tmp_ti;
         type_t t0 = tree_type(p0);
         const bool is_comp = (t0 != NULL)
            && (type_is_record(t0)
                || (type_is_array(t0) && !vc_classify_type_ctx(ctx, t0, &tmp_ti)))
            && (fn == NULL || vhdl_island_resolve_func_body(fn) == NULL);
         if (is_comp) {
            const bool is_neq = (fname[1] == '/');
            int32_t *lv0 = NULL, *lv1 = NULL;
            uint32_t n0 = 0, n1 = 0;
            bool ok0 = false, ok1 = false;
            // Collect leaves for both operands (var/sig range, const ref, fcall, aggregate)
            for (int side = 0; side < 2; side++) {
               tree_t op = side == 0 ? p0 : p1;
               while (tree_kind(op) == T_TYPE_CONV || tree_kind(op) == T_QUALIFIED)
                  op = tree_value(op);
               int32_t **out_lv = side == 0 ? &lv0 : &lv1;
               uint32_t *out_n = side == 0 ? &n0 : &n1;
               bool *out_ok = side == 0 ? &ok0 : &ok1;
               uint32_t ls = 0, lc = 0;
               if (vc_resolve_var_leaf_range(ctx, op, &ls, &lc, NULL) && lc > 0) {
                  *out_lv = xmalloc_array(lc, sizeof(int32_t));
                  *out_n = lc;
                  *out_ok = true;
                  for (uint32_t k = 0; k < lc; k++) {
                     (*out_lv)[k] = ctx->vars.items[ls + k].cur_v;
                     if ((*out_lv)[k] < 0) { *out_ok = false; break; }
                  }
               }
               else if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, op,
                                                  &ls, &lc, NULL) && lc > 0) {
                  *out_lv = xmalloc_array(lc, sizeof(int32_t));
                  *out_n = lc;
                  *out_ok = true;
                  for (uint32_t k = 0; k < lc; k++) {
                     (*out_lv)[k] = (use_ssa && ctx->sig_val != NULL
                                     && ctx->sig_val[ls + k] >= 0)
                        ? ctx->sig_val[ls + k]
                        : vc_net_rd(ctx->r, ctx->sigs.items[ls + k].net_id);
                  }
               }
               else if (tree_kind(op) == T_FCALL) {
                  tree_t fbody = vhdl_island_resolve_func_body(tree_ref(op));
                  if (fbody != NULL
                      && vc_inline_user_func_ex(ctx, op, fbody, use_ssa,
                                                out_lv, out_n)
                      && *out_n > 0)
                     *out_ok = true;
               }
               else if (tree_kind(op) == T_AGGREGATE && type_is_record(tree_type(op))) {
                  type_t rb = type_base_recur(tree_type(op));
                  const int nf = type_fields(rb);
                  uint32_t tot = 0;
                  if (nf > 0 && vc_count_type_leaves(ctx, tree_type(op), 0, &tot)
                      && tot > 0 && tot <= 128) {
                     int32_t *buf = xmalloc_array(tot, sizeof(int32_t));
                     for (uint32_t k = 0; k < tot; k++) buf[k] = -1;
                     uint32_t foff[64];
                     uint32_t flen[64];
                     bool ok_rec = (nf <= 64);
                     uint32_t cur = 0;
                     for (int fi = 0; ok_rec && fi < nf; fi++) {
                        foff[fi] = cur;
                        if (!vc_count_type_leaves(ctx, tree_type(type_field(rb, fi)),
                                                  0, &flen[fi]) || flen[fi] != 1)
                           ok_rec = false;
                        cur += flen[fi];
                     }
                     int pos = 0;
                     for (int ai = 0; ok_rec && ai < tree_assocs(op); ai++) {
                        tree_t a = tree_assoc(op, ai);
                        const assoc_kind_t ak = tree_subkind(a);
                        int32_t val = vc_lower_expr(ctx, tree_value(a), use_ssa);
                        if (val < 0) { ok_rec = false; break; }
                        if (ak == A_POS) {
                           if (pos >= nf) { ok_rec = false; break; }
                           buf[foff[pos++]] = val;
                        }
                        else if (ak == A_NAMED) {
                           tree_t fnm = tree_name(a);
                           bool hit = false;
                           for (int fi = 0; fi < nf; fi++) {
                              tree_t f = type_field(rb, fi);
                              if (f == tree_ref(fnm)
                                  || tree_ident(f) == tree_ident(tree_ref(fnm))) {
                                 buf[foff[fi]] = val;
                                 hit = true;
                                 break;
                              }
                           }
                           if (!hit) ok_rec = false;
                        }
                        else if (ak == A_OTHERS) {
                           for (uint32_t k = 0; k < tot; k++)
                              if (buf[k] < 0) buf[k] = val;
                        }
                        else
                           ok_rec = false;
                     }
                     for (uint32_t k = 0; ok_rec && k < tot; k++)
                        if (buf[k] < 0) ok_rec = false;
                     if (ok_rec) {
                        *out_lv = buf;
                        *out_n = tot;
                        *out_ok = true;
                     }
                     else
                        free(buf);
                  }
               }
            }
            if (ok0 && ok1 && n0 == n1) {
               int32_t acc = -1;
               for (uint32_t k = 0; k < n0; k++) {
                  int32_t x = lv0[k], y = lv1[k];
                  const uint32_t wx = ctx->r->verts.items[x].width;
                  const uint32_t wy = ctx->r->verts.items[y].width;
                  const uint32_t cw = MAX(wx, wy);
                  const bool sgn = (ctx->r->verts.items[x].is_signed != 0)
                     || (ctx->r->verts.items[y].is_signed != 0);
                  x = vc_resize(ctx->r, x, cw, sgn);
                  y = vc_resize(ctx->r, y, cw, sgn);
                  int32_t cmp = vc_binary(ctx->r,
                                          is_neq ? CORE_OP_CNEQ : CORE_OP_CEQ,
                                          1, false, true, x, y);
                  acc = (acc < 0) ? cmp
                     : vc_binary(ctx->r,
                                 is_neq ? CORE_OP_OR : CORE_OP_AND,
                                 1, false, true, acc, cmp);
               }
               free(lv0);
               free(lv1);
               return acc;
            }
            free(lv0);
            free(lv1);
            if (ctx->failed)
               return -1;
         }
      }
      if (strcmp(fname, "\"&\"") == 0) {
         const bool n0 = vc_is_null_vec_expr(ctx, p0);
         const bool n1 = vc_is_null_vec_expr(ctx, p1);
         if (n0 && !n1)
            return vc_lower_expr(ctx, p1, use_ssa);
         if (n1 && !n0)
            return vc_lower_expr(ctx, p0, use_ssa);
      }
      int32_t a = vc_lower_expr(ctx, p0, use_ssa);
      int32_t b = vc_lower_expr(ctx, p1, use_ssa);
      if (a < 0 || b < 0)
         return -1;

      vc_type_info_t rti, ati, bti;
      const bool have_r = vc_classify_type_ctx(ctx, tree_type(expr), &rti);
      const bool have_a = vc_expr_type_info(ctx, p0, &ati);
      const bool have_b = vc_expr_type_info(ctx, p1, &bti);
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
         const uint32_t aw = ctx->r->verts.items[a].width;
         int32_t t = vc_binary(ctx->r, CORE_OP_AND, aw, false, ts, a, b);
         return vc_unary(ctx->r, CORE_OP_NOT, aw, false, ts, t);
      }
      if (strcmp(fname, "\"nor\"") == 0) {
         const uint32_t aw = ctx->r->verts.items[a].width;
         int32_t t = vc_binary(ctx->r, CORE_OP_OR, aw, false, ts, a, b);
         return vc_unary(ctx->r, CORE_OP_NOT, aw, false, ts, t);
      }

      const char *fn_full = (fn != NULL && tree_has_ident2(fn))
         ? istr(tree_ident2(fn)) : "";
      const int pkg_sgn =
         (strncmp(fn_full, "IEEE.STD_LOGIC_SIGNED.", 22) == 0) ? 1
         : ((strncmp(fn_full, "IEEE.STD_LOGIC_UNSIGNED.", 24) == 0
             || strncmp(fn_full, "IEEE.NUMERIC_STD_UNSIGNED.", 26) == 0) ? 0 : -1);

      if (strcmp(fname, "\"**\"") == 0) {
         vc_type_info_t rti_p;
         const bool hr = vc_classify_type_ctx(ctx, tree_type(expr), &rti_p);
         const uint32_t rw = hr ? rti_p.width : MAX(ctx->r->verts.items[a].width, 32u);
         const bool rsgn = hr ? rti_p.is_signed : (ctx->r->verts.items[a].is_signed != 0);
         int64_t base_c = 0, exp_c = 0;
         if (vc_eval_const_int(ctx, p0, &base_c) && base_c == 2) {
            int32_t one = vc_const_u64(ctx->r, rw, rsgn, true, 1, 0);
            int32_t sh = vc_binary(ctx->r, CORE_OP_SHL, rw, rsgn,
                                   ctx->r->verts.items[b].is_two_state != 0,
                                   one, b);
            if ((have_b && bti.is_signed) || ctx->r->verts.items[b].is_signed)
               sh = vc_guard_nonneg(ctx, b, sh);
            return sh;
         }
         if (vc_eval_const_int(ctx, p1, &exp_c) && exp_c >= 0 && exp_c <= 32) {
            int32_t res = vc_const_u64(ctx->r, rw, rsgn, true, 1, 0);
            int32_t cur = vc_resize(ctx->r, a, rw, rsgn);
            uint64_t e = (uint64_t)exp_c;
            while (e > 0) {
               if (e & 1u) {
                  const bool mts = (ctx->r->verts.items[res].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  res = vc_binary(ctx->r, CORE_OP_MUL, rw, rsgn, mts, res, cur);
               }
               e >>= 1;
               if (e > 0) {
                  const bool mts = (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_binary(ctx->r, CORE_OP_MUL, rw, rsgn, mts, cur, cur);
               }
            }
            return res;
         }
         vc_fail(ctx, "unsupported exponentiation operator");
         return -1;
      }

      if (strcmp(fname, "\"?=\"") == 0 || strcmp(fname, "\"?/=\"") == 0
          || strcmp(fname, "\"?<\"") == 0 || strcmp(fname, "\"?<=\"") == 0
          || strcmp(fname, "\"?>\"") == 0 || strcmp(fname, "\"?>=\"") == 0) {
         const bool a_is_vec = type_is_array(tree_type(p0));
         const bool b_is_vec = type_is_array(tree_type(p1));
         const uint32_t aw = ctx->r->verts.items[a].width;
         const uint32_t bw = ctx->r->verts.items[b].width;
         const bool a_1b = !a_is_vec && aw == 1 && !(have_a && ati.is_scalar_int);
         const bool b_1b = !b_is_vec && bw == 1 && !(have_b && bti.is_scalar_int);
         const bool a_sgn = a_1b ? false
            : ((pkg_sgn >= 0 && a_is_vec) ? (pkg_sgn != 0) : (have_a && ati.is_signed));
         const bool b_sgn = b_1b ? false
            : ((pkg_sgn >= 0 && b_is_vec) ? (pkg_sgn != 0) : (have_b && bti.is_signed));
         const bool sgn = a_sgn || b_sgn;
         const uint32_t cw = (a_sgn != b_sgn)
            ? MAX(aw + (a_sgn ? 0u : 1u), bw + (b_sgn ? 0u : 1u))
            : MAX(aw, bw);
         a = vc_resize(ctx->r, a, cw, a_sgn);
         b = vc_resize(ctx->r, b, cw, b_sgn);
         core_op_t op;
         if (strcmp(fname, "\"?=\"") == 0)       op = CORE_OP_EQ;
         else if (strcmp(fname, "\"?/=\"") == 0) op = CORE_OP_NEQ;
         else if (strcmp(fname, "\"?<\"") == 0)  op = CORE_OP_LT;
         else if (strcmp(fname, "\"?<=\"") == 0) op = CORE_OP_LE;
         else if (strcmp(fname, "\"?>\"") == 0)  op = CORE_OP_GT;
         else                                    op = CORE_OP_GE;
         int32_t res = vc_binary(ctx->r, op, 1, sgn, ts, a, b);
         if (!ts) {
            int32_t a2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, cw, false, true, a);
            int32_t b2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, cw, false, true, b);
            int32_t ax = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, a, a2);
            int32_t bx = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, b, b2);
            int32_t any_x = vc_binary(ctx->r, CORE_OP_OR, 1, false, true, ax, bx);
            if (ctx->path_cond >= 0)
               any_x = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                                 ctx->r->verts.items[ctx->path_cond].is_two_state != 0,
                                 ctx->path_cond, any_x);
            int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, 1, false,
                                    ctx->r->verts.items[res].is_two_state != 0);
            ctx->r->verts.items[g].subkind = CORE_GUARD_METAVAL;
            ctx->r->verts.items[g].a = any_x;
            ctx->r->verts.items[g].b = res;
            ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
            res = g;
         }
         return res;
      }

      if (strcmp(fname, "\"=\"") == 0 || strcmp(fname, "\"/=\"") == 0
          || strcmp(fname, "\"<\"") == 0 || strcmp(fname, "\"<=\"") == 0
          || strcmp(fname, "\">\"") == 0 || strcmp(fname, "\">=\"") == 0) {
         const bool a_is_vec = type_is_array(tree_type(p0));
         const bool b_is_vec = type_is_array(tree_type(p1));
         const uint32_t aw = ctx->r->verts.items[a].width;
         const uint32_t bw = ctx->r->verts.items[b].width;
         const bool a_1b = !a_is_vec && aw == 1 && !(have_a && ati.is_scalar_int);
         const bool b_1b = !b_is_vec && bw == 1 && !(have_b && bti.is_scalar_int);
         const bool a_sgn = a_1b ? false
            : ((pkg_sgn >= 0 && a_is_vec) ? (pkg_sgn != 0) : (have_a && ati.is_signed));
         const bool b_sgn = b_1b ? false
            : ((pkg_sgn >= 0 && b_is_vec) ? (pkg_sgn != 0) : (have_b && bti.is_signed));
         const bool sgn = a_sgn || b_sgn;
         const uint32_t cw = (a_sgn != b_sgn)
            ? MAX(aw + (a_sgn ? 0u : 1u), bw + (b_sgn ? 0u : 1u))
            : MAX(aw, bw);
         a = vc_resize(ctx->r, a, cw, a_sgn);
         b = vc_resize(ctx->r, b, cw, b_sgn);
         const bool num_pkg = vc_fn_is_numeric_pkg(fn);
         core_op_t op;
         if (strcmp(fname, "\"=\"") == 0)
            op = (num_pkg && !ts) ? CORE_OP_EQ : CORE_OP_CEQ;
         else if (strcmp(fname, "\"/=\"") == 0)
            op = (num_pkg && !ts) ? CORE_OP_EQ : CORE_OP_CNEQ;
         else if (strcmp(fname, "\"<\"") == 0)  op = CORE_OP_LT;
         else if (strcmp(fname, "\"<=\"") == 0) op = CORE_OP_LE;
         else if (strcmp(fname, "\">\"") == 0)  op = CORE_OP_GT;
         else                                   op = CORE_OP_GE;
         int32_t res = vc_binary(ctx->r, op, 1, sgn,
                                 (num_pkg && !ts) ? false : true, a, b);
         if (num_pkg && !ts) {
            if (ctx->path_cond < 0) {
               ctx->r->verts.items[res].flags |= CORE_VERT_IEEE_WARN;
               res = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, res);
               ctx->r->verts.items[res].flags |= CORE_VERT_IEEE_WARN;
               if (strcmp(fname, "\"/=\"") == 0)
                  res = vc_unary(ctx->r, CORE_OP_NOT, 1, false, true, res);
            }
            else {
               res = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, res);
               if (strcmp(fname, "\"/=\"") == 0)
                  res = vc_unary(ctx->r, CORE_OP_NOT, 1, false, true, res);
               res = vc_emit_any_meta_warn(ctx, a, b, res);
            }
         }
         else if (op != CORE_OP_CEQ && op != CORE_OP_CNEQ && !ts) {
            res = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, res);
         }
         return res;
      }

      if (strcmp(fname, "\"+\"") == 0 || strcmp(fname, "\"-\"") == 0
          || strcmp(fname, "\"*\"") == 0 || strcmp(fname, "\"/\"") == 0
          || strcmp(fname, "\"mod\"") == 0 || strcmp(fname, "\"rem\"") == 0) {
         const bool is_mul = (strcmp(fname, "\"*\"") == 0);
         const bool is_divmod = (strcmp(fname, "\"/\"") == 0
                                 || strcmp(fname, "\"mod\"") == 0
                                 || strcmp(fname, "\"rem\"") == 0);
         const uint32_t aw = ctx->r->verts.items[a].width;
         const uint32_t bw = ctx->r->verts.items[b].width;
         const bool a_is_vec = type_is_array(tree_type(p0));
         const bool b_is_vec = type_is_array(tree_type(p1));
         uint32_t rw = 0;
         bool rsgn = false;
         bool r2s = false;
         bool r_is_vec = false;
         if (have_r) {
            rw = rti.width;
            rsgn = rti.is_signed;
            r2s = rti.is_two_state;
            r_is_vec = rti.is_vector;
         }
         else {
            r_is_vec = a_is_vec || b_is_vec;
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
            rsgn = (pkg_sgn >= 0) ? (pkg_sgn != 0)
               : (strcmp(bname, "IEEE.NUMERIC_STD.SIGNED") == 0
                  || strcmp(bname, "IEEE.NUMERIC_STD.UNRESOLVED_SIGNED") == 0
                  || strcmp(bname, "IEEE.STD_LOGIC_ARITH.SIGNED") == 0);
            r2s = false;
         }
         if (pkg_sgn >= 0)
            rsgn = (pkg_sgn != 0);
         const bool a_is_1b_scalar = !a_is_vec && aw == 1 && !(have_a && ati.is_scalar_int);
         const bool b_is_1b_scalar = !b_is_vec && bw == 1 && !(have_b && bti.is_scalar_int);
         const bool a_sgn = (pkg_sgn >= 0) ? (pkg_sgn != 0 && !a_is_1b_scalar)
            : (have_a && ati.is_signed);
         const bool b_sgn = (pkg_sgn >= 0) ? (pkg_sgn != 0 && !b_is_1b_scalar)
            : (have_b && bti.is_signed);
         const bool sgn = r_is_vec ? rsgn
            : (rsgn || a_sgn || b_sgn);
         const uint32_t cw = is_divmod ? MAX(rw, MAX(aw, bw)) : rw;
         const bool a_ext_sgn = a_is_1b_scalar ? false
            : ((is_divmod && !sgn && a_sgn) ? true : sgn);
         const bool b_ext_sgn = b_is_1b_scalar ? false
            : ((is_divmod && !sgn && b_sgn) ? true : sgn);
         int32_t a_raw = a, b_raw = b;
         a = vc_resize(ctx->r, a, cw, a_ext_sgn);
         b = vc_resize(ctx->r, b, cw, b_ext_sgn);
         core_op_t op = CORE_OP_ADD;
         if (strcmp(fname, "\"+\"") == 0)        op = CORE_OP_ADD;
         else if (strcmp(fname, "\"-\"") == 0)   op = CORE_OP_SUB;
         else if (strcmp(fname, "\"*\"") == 0)   op = CORE_OP_MUL;
         else if (strcmp(fname, "\"/\"") == 0)   op = CORE_OP_DIV;
         else if (strcmp(fname, "\"mod\"") == 0) op = CORE_OP_VMOD;
         else                                    op = CORE_OP_MOD;
         int32_t res = vc_binary(ctx->r, op, cw, sgn, ts && r2s, a, b);
         if (!is_divmod && !a_is_vec && !b_is_vec
             && type_is_integer(tree_type(expr))
             && have_a && ati.is_scalar_int && have_b && bti.is_scalar_int) {
            type_t bt = type_base_recur(tree_type(expr));
            int64_t blo = INT32_MIN, bhi = INT32_MAX;
            if (range_of(bt, 0) != NULL)
               folded_bounds(range_of(bt, 0), &blo, &bhi);
            const uint32_t ww = (op == CORE_OP_MUL)
               ? MAX(aw + bw, 64u)
               : MAX(MAX(aw, bw) + 1u, 64u);
            int32_t wa = vc_resize(ctx->r, a_raw, ww, a_sgn);
            int32_t wb = vc_resize(ctx->r, b_raw, ww, b_sgn);
            int32_t wres = vc_binary(ctx->r, op, ww, true, true, wa, wb);
            wres = vc_guard_int_range(ctx, wres, blo, bhi);
            if (ctx->r->verts.items[wres].op == CORE_OP_GUARD) {
               const int32_t oob = ctx->r->verts.items[wres].a;
               const core_vert_t *rv = &(ctx->r->verts.items[res]);
               int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, rv->width,
                                       rv->is_signed != 0,
                                       rv->is_two_state != 0);
               ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
               ctx->r->verts.items[g].a = oob;
               ctx->r->verts.items[g].b = res;
               res = g;
            }
         }
         const bool warn_num = !ts && vc_fn_is_numeric_pkg(fn);
         if (warn_num && ctx->path_cond < 0)
            ctx->r->verts.items[res].flags |= CORE_VERT_IEEE_WARN;
         if (is_divmod) {
            const core_vert_t *bv = &(ctx->r->verts.items[b]);
            bool b_nz_const = false;
            if (bv->op == CORE_OP_CONST) {
               bool bxz = false, bnz = false;
               for (uint32_t i = 0; i < bv->const_nwords; i++) {
                  if (ctx->r->const_b.items[bv->const_off + i] != 0) bxz = true;
                  if (ctx->r->const_a.items[bv->const_off + i] != 0) bnz = true;
               }
               b_nz_const = !bxz && bnz;
            }
            if (!b_nz_const) {
               int32_t z = vc_const_u64(ctx->r, cw, sgn, true, 0, 0);
               int32_t is_z = vc_binary(ctx->r, CORE_OP_EQ, 1, false,
                                        bv->is_two_state != 0, b, z);
               if (ctx->path_cond >= 0) {
                  is_z = vc_binary(
                     ctx->r, CORE_OP_AND, 1, false,
                     (ctx->r->verts.items[ctx->path_cond].is_two_state != 0)
                     && (ctx->r->verts.items[is_z].is_two_state != 0),
                     ctx->path_cond, is_z);
               }
               int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, cw, sgn,
                                       ctx->r->verts.items[res].is_two_state != 0);
               ctx->r->verts.items[res].flags |= CORE_VERT_SV_4S;
               ctx->r->verts.items[g].subkind = CORE_GUARD_DIV_ZERO;
               ctx->r->verts.items[g].a = is_z;
               ctx->r->verts.items[g].b = res;
               res = g;
            }
            const int32_t full_res = res;
            if (cw != rw) {
               res = vc_resize(ctx->r, res, rw, sgn);
               if (((have_a && ati.is_scalar_int) || (have_b && bti.is_scalar_int))
                   && vc_fn_is_numeric_pkg(fn)) {
                  int32_t f2 = ctx->r->verts.items[full_res].is_two_state
                     ? full_res
                     : vc_unary(ctx->r, CORE_OP_COERCE_2S, cw, sgn, true, full_res);
                  int32_t r2 = vc_resize(ctx->r, f2, rw, sgn);
                  int32_t re = vc_resize(ctx->r, r2, cw, sgn);
                  int32_t is_tr = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, re, f2);
                  res = vc_emit_ieee_warn_if(ctx, is_tr, res);
               }
            }
         }
         if (warn_num && ctx->path_cond >= 0)
            res = vc_emit_any_meta_warn(ctx, a, b, res);
         if (!rsgn && r_is_vec) {
            if (!a_is_vec && a_sgn)
               res = vc_guard_nonneg(ctx, a_raw, res);
            if (!b_is_vec && b_sgn)
               res = vc_guard_nonneg(ctx, b_raw, res);
         }
         return res;
      }

      if (strcmp(fname, "\"rol\"") == 0 || strcmp(fname, "\"ror\"") == 0) {
         const bool is_left = (strcmp(fname, "\"rol\"") == 0);
         const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
         const bool rsgn = have_r ? rti.is_signed : (ctx->r->verts.items[a].is_signed != 0);
         const bool b_sgn = (have_b && bti.is_signed)
            || (ctx->r->verts.items[b].is_signed != 0);
         int32_t rv = vc_binary(ctx->r, is_left ? CORE_OP_ROL : CORE_OP_ROR,
                                rw, rsgn, ts, a, b);
         ctx->r->verts.items[rv].subkind = b_sgn ? 1u : 0u;
         return rv;
      }

      if (strcmp(fname, "\"sll\"") == 0 || strcmp(fname, "\"srl\"") == 0
          || strcmp(fname, "\"sla\"") == 0 || strcmp(fname, "\"sra\"") == 0) {
         const uint32_t rw = have_r ? rti.width : ctx->r->verts.items[a].width;
         const bool rsgn = have_r ? rti.is_signed : (ctx->r->verts.items[a].is_signed != 0);
         const bool is_sla = (strcmp(fname, "\"sla\"") == 0);
         const bool is_sra = (strcmp(fname, "\"sra\"") == 0);
         const bool is_left = (strcmp(fname, "\"sll\"") == 0) || is_sla;
         const char *fn_full = (fn != NULL && tree_has_ident2(fn))
            ? istr(tree_ident2(fn)) : "";
         const bool is_numeric_pkg =
            strncmp(fn_full, "IEEE.NUMERIC_STD.", 17) == 0
            || strncmp(fn_full, "IEEE.NUMERIC_BIT.", 17) == 0;
         const bool use_predef_fill = (is_sla || is_sra) && !is_numeric_pkg;
         if (use_predef_fill && rw <= 1)
            return a;
         core_op_t op = is_left ? CORE_OP_SHL
            : (is_sra ? (rsgn ? CORE_OP_ASHR : CORE_OP_SHR) : CORE_OP_SHR);
         core_op_t opp = is_left
            ? (is_sla ? (rsgn ? CORE_OP_ASHR : CORE_OP_SHR) : CORE_OP_SHR)
            : CORE_OP_SHL;
         const bool b_sgn = (have_b && bti.is_signed)
            || (ctx->r->verts.items[b].is_signed != 0);
         if (!b_sgn) {
            if (use_predef_fill) {
               int32_t fbit = vc_extract(ctx->r, a, is_left ? 0u : (rw - 1u), 1u);
               return vc_shift_fill(ctx, a, b, is_left, rw, rsgn, ts, fbit);
            }
            return vc_binary(ctx->r, op, rw, rsgn, ts, a, b);
         }
         const uint32_t bw = ctx->r->verts.items[b].width;
         const bool b2s = ctx->r->verts.items[b].is_two_state != 0;
         int32_t zero_b = vc_const_u64(ctx->r, bw, true, true, 0, 0);
         int32_t neg = vc_binary(ctx->r, CORE_OP_LT, 1, true, b2s, b, zero_b);
         int32_t abs_b = vc_unary(ctx->r, CORE_OP_ABS, bw, true, b2s, b);
         int32_t pos_sh, neg_sh;
         if (use_predef_fill) {
            int32_t f_lsb = vc_extract(ctx->r, a, 0u, 1u);
            int32_t f_msb = vc_extract(ctx->r, a, rw - 1u, 1u);
            pos_sh = vc_shift_fill(ctx, a, abs_b, is_left, rw, rsgn, ts,
                                   is_left ? f_lsb : f_msb);
            neg_sh = vc_shift_fill(ctx, a, abs_b, !is_left, rw, rsgn, ts,
                                   is_left ? f_msb : f_lsb);
         }
         else {
            pos_sh = vc_binary(ctx->r, op, rw, rsgn, ts, a, abs_b);
            neg_sh = vc_binary(ctx->r, opp, rw, rsgn, ts, a, abs_b);
         }
         return vc_mux(ctx->r, neg, neg_sh, pos_sh, rw, rsgn, ts);
      }
   }

   // Try inlining user pure VHDL function body
   tree_t body = vhdl_island_resolve_func_body(fn);
   if (body != NULL)
      return vc_inline_user_func(ctx, expr, body, use_ssa);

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
         if (!vc_classify_type_ctx(ctx, tree_type(expr), &ti)) {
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

   case T_ATTR_REF:
      {
         int64_t val = 0;
         if (vc_eval_const_int(ctx, expr, &val)) {
            vc_type_info_t ti;
            uint32_t w = 32;
            bool sgn = true;
            if (vc_classify_type_ctx(ctx, tree_type(expr), &ti)) {
               w = ti.width;
               sgn = ti.is_signed;
            }
            return vc_const_u64(ctx->r, w, sgn, true, (uint64_t)val, 0);
         }
         const attr_kind_t ak = tree_subkind(expr);
         if ((ak == ATTR_POS || ak == ATTR_VAL) && tree_params(expr) == 1) {
            tree_t arg = tree_value(tree_param(expr, 0));
            int32_t av = vc_lower_expr(ctx, arg, use_ssa);
            if (av < 0)
               return -1;
            if (ak == ATTR_POS) {
               vc_type_info_t ati;
               if (vc_expr_type_info(ctx, arg, &ati)
                   && ati.elem_kind == VISIG_STD_LOGIC && !ati.is_vector) {
                  // Dynamic std_logic'pos(x): 0/1 -> 2/3, X/U -> guard metaval
                  int32_t a2 = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, av);
                  int32_t base = vc_binary(ctx->r, CORE_OP_ADD, 32, true, true,
                                           vc_resize(ctx->r, a2, 32, false),
                                           vc_const_u64(ctx->r, 32, true, true, 2, 0));
                  if (!ctx->r->verts.items[av].is_two_state) {
                     int32_t is_x = vc_binary(ctx->r, CORE_OP_CNEQ, 1, false, true, av, a2);
                     if (ctx->path_cond >= 0)
                        is_x = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                                         ctx->r->verts.items[ctx->path_cond].is_two_state != 0,
                                         ctx->path_cond, is_x);
                     int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, 32, true, true);
                     ctx->r->verts.items[g].subkind = CORE_GUARD_METAVAL;
                     ctx->r->verts.items[g].a = is_x;
                     ctx->r->verts.items[g].b = base;
                     ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
                     return g;
                  }
                  return base;
               }
               return vc_resize(ctx->r, av, 32,
                                ati.is_signed);
            }
            // Dynamic T'val(expr)
            vc_type_info_t rti, ati;
            const bool have_a = vc_expr_type_info(ctx, arg, &ati);
            const bool a_sgn = have_a && ati.is_signed;
            type_t rt = tree_type(expr);
            if (vc_classify_type_ctx(ctx, rt, &rti)) {
               type_t base = type_base_recur(rt);
               if (type_kind(base) == T_ENUM) {
                  const int64_t nlits = (int64_t)type_enum_literals(base);
                  const uint32_t cw = (ctx->r->verts.items[av].width > 32u) ? 64u : 32u;
                  int32_t idx = vc_resize(ctx->r, av, cw, a_sgn);
                  const bool ts = (ctx->r->verts.items[idx].is_two_state != 0);
                  int32_t res = vc_resize(ctx->r, idx, rti.width, rti.is_signed);
                  if (rti.elem_kind == VISIG_STD_LOGIC) {
                     // Map 2->'0', 3->'1'; guard anything outside [2,3]
                     int32_t bit = vc_binary(ctx->r, CORE_OP_SUB, cw, true, ts, idx,
                                             vc_const_u64(ctx->r, cw, true, true, 2, 0));
                     res = vc_resize(ctx->r, bit, 1, false);
                     int32_t oob = vc_binary(
                        ctx->r, CORE_OP_OR, 1, false, ts,
                        vc_binary(ctx->r, CORE_OP_LT, 1, true, ts, idx,
                                  vc_const_u64(ctx->r, cw, true, true, 2, 0)),
                        vc_binary(ctx->r, CORE_OP_GT, 1, true, ts, idx,
                                  vc_const_u64(ctx->r, cw, true, true, 3, 0)));
                     if (ctx->path_cond >= 0)
                        oob = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                                        ts && ctx->r->verts.items[ctx->path_cond].is_two_state != 0,
                                        ctx->path_cond, oob);
                     int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, 1, false, ts);
                     ctx->r->verts.items[g].subkind = CORE_GUARD_METAVAL;
                     ctx->r->verts.items[g].a = oob;
                     ctx->r->verts.items[g].b = res;
                     if (!ts) ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
                     return g;
                  }
                  int32_t lt0 = vc_binary(ctx->r, CORE_OP_LT, 1, true, ts, idx,
                                          vc_const_u64(ctx->r, cw, true, true, 0, 0));
                  int32_t geN = vc_binary(ctx->r, CORE_OP_GE, 1, true, ts, idx,
                                          vc_const_u64(ctx->r, cw, true, true,
                                                       (uint64_t)nlits, 0));
                  int32_t oob = vc_binary(ctx->r, CORE_OP_OR, 1, false, ts, lt0, geN);
                  if (ctx->path_cond >= 0)
                     oob = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                                     ts && ctx->r->verts.items[ctx->path_cond].is_two_state != 0,
                                     ctx->path_cond, oob);
                  int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, rti.width,
                                          rti.is_signed, ts);
                  ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
                  ctx->r->verts.items[g].a = oob;
                  ctx->r->verts.items[g].b = res;
                  if (!ts) ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
                  return g;
               }
               return vc_resize(ctx->r, av, rti.width, a_sgn);
            }
         }
         vc_fail(ctx, "unsupported attribute ref");
         return -1;
      }

   case T_REF:
      {
         tree_t decl = tree_ref(expr);
         if (tree_kind(decl) == T_ENUM_LIT) {
            vc_type_info_t ti;
            if (!vc_classify_type_ctx(ctx, tree_type(expr), &ti)) {
               vc_fail(ctx, "unsupported enum literal");
               return -1;
            }
            const int64_t ord = tree_pos(decl);
            if (ti.elem_kind == VISIG_STD_LOGIC) {
               uint64_t a = 0, b = 0;
               if (!vc_std_lit_to_ab(ord, &a, &b)) {
                  vc_fail_at(ctx, "9-state std_logic enum literal", expr);
                  return -1;
               }
               return vc_const_u64(ctx->r, 1, false, b == 0, a, b);
            }
            return vc_const_u64(ctx->r, ti.width, false, true,
                                (uint64_t)ord, 0);
         }
         if (tree_kind(decl) == T_ALIAS && tree_has_value(decl))
            return vc_lower_expr(ctx, tree_value(decl), use_ssa);
         if (tree_kind(decl) == T_CONST_DECL && tree_has_value(decl)) {
            vc_var_t *cv = vc_find_var(ctx, decl);
            if (cv != NULL && cv->cur_v >= 0)
               return cv->cur_v;
            return vc_lower_expr(ctx, tree_value(decl), false);
         }
         if (tree_kind(decl) == T_GENERIC_DECL) {
            if (ctx->gen_expr_map != NULL) {
               tree_t gval = hash_get(ctx->gen_expr_map, decl);
               if (gval != NULL)
                  return vc_lower_expr(ctx, gval, false);
            }
            if (tree_has_value(decl))
               return vc_lower_expr(ctx, tree_value(decl), false);
         }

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

         vc_fail_soft_at(ctx, "unresolved T_REF", expr);
         return -1;
      }

   case T_TYPE_CONV:
   case T_QUALIFIED:
   case T_INERTIAL:
      {
         int32_t inner = vc_lower_expr(ctx, tree_value(expr), use_ssa);
         if (inner < 0)
            return -1;
         if (tree_kind(expr) == T_INERTIAL)
            return inner;
         type_t tt = tree_type(expr);
         vc_type_info_t ti;
         if (vc_classify_type_ctx(ctx, tt, &ti))
            return vc_resize(ctx->r, inner, ti.width, ti.is_signed);
         if (type_is_array(tt) && dimension_of(tt) == 1)
            return inner;
         vc_fail(ctx, "type_conv unsupported target");
         return -1;
      }

   case T_RECORD_REF:
      {
         tree_t base_e = tree_value(expr);
         // Packed record-element memory field read: mem(addr).field
         if (tree_kind(base_e) == T_ARRAY_REF && tree_kind(tree_value(base_e)) == T_REF) {
            vc_decl_entry_t *de = vc_find_decl_in_block(ctx, ctx->cur_block,
                                                        tree_ref(tree_value(base_e)));
            if (de != NULL && de->is_mem && de->mem_is_rec) {
               uint32_t bit_lo = 0, bit_w = 0;
               vc_type_info_t fti;
               if (!vc_rec_field_bit_range(ctx, de->mem_rec_type, tree_ref(expr),
                                           &bit_lo, &bit_w, &fti)) {
                  vc_fail(ctx, "unsupported mem record field read");
                  return -1;
               }
               int32_t addr_v = vc_compute_md_mem_addr(ctx, de, base_e, use_ssa);
               if (addr_v < 0)
                  return -1;
               const int32_t vid = vc_add_vert(ctx->r, CORE_OP_MEM_RD,
                                               de->mem_elem_ti.width,
                                               de->mem_elem_ti.is_signed,
                                               de->mem_elem_ti.is_two_state);
               ctx->r->verts.items[vid].a = de->mem_nid;
               ctx->r->verts.items[vid].b = addr_v;
               int32_t ex = vc_extract(ctx->r, vid, bit_lo, bit_w);
               ctx->r->verts.items[ex].is_signed = fti.is_signed ? 1u : 0u;
               return ex;
            }
         }
         if (tree_kind(base_e) == T_FCALL) {
            tree_t fbody = vhdl_island_resolve_func_body(tree_ref(base_e));
            if (fbody != NULL) {
               type_t rt = type_result(tree_type(fbody));
               if (rt != NULL && type_is_record(rt)) {
                  int32_t *leaves = NULL;
                  uint32_t nleaves = 0;
                  if (!vc_inline_user_func_ex(ctx, base_e, fbody, use_ssa,
                                              &leaves, &nleaves))
                     return -1;
                  type_t base = type_base_recur(rt);
                  tree_t fdecl = tree_ref(expr);
                  const int nf = type_fields(base);
                  uint32_t off = 0;
                  int32_t res = -1;
                  for (int i = 0; i < nf; i++) {
                     tree_t f = type_field(base, i);
                     uint32_t fl = 0;
                     if (!vc_count_type_leaves(ctx, tree_type(f), 0, &fl)) {
                        free(leaves);
                        vc_fail(ctx, "unsupported composite func field");
                        return -1;
                     }
                     if (f == fdecl || tree_ident(f) == tree_ident(fdecl)) {
                        if (fl == 1 && off < nleaves)
                           res = leaves[off];
                        break;
                     }
                     off += fl;
                  }
                  free(leaves);
                  if (res >= 0)
                     return res;
                  vc_fail(ctx, "unresolved field on composite func return");
                  return -1;
               }
            }
         }
         uint32_t lstart = 0, lcnt = 0;
         if (vc_resolve_var_leaf_range(ctx, expr, &lstart, &lcnt, NULL)
             && lcnt == 1) {
            if (ctx->vars.items[lstart].cur_v < 0) {
               vc_fail(ctx, "uninitialized var record field read");
               return -1;
            }
            return ctx->vars.items[lstart].cur_v;
         }
         if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, expr,
                                       &lstart, &lcnt, NULL) && lcnt == 1) {
            if (use_ssa && ctx->sig_val != NULL && ctx->sig_val[lstart] >= 0)
               return ctx->sig_val[lstart];
            return vc_net_rd(ctx->r, ctx->sigs.items[lstart].net_id);
         }
         vc_fail(ctx, "unresolved T_RECORD_REF");
         return -1;
      }

   case T_ARRAY_REF:
      {
         const int np = tree_params(expr);
         if (np < 1 || np > 4) {
            vc_fail(ctx, "multi-dim array ref");
            return -1;
         }
         tree_t base_e = tree_value(expr);
         tree_t idx_e = tree_value(tree_param(expr, 0));

         // Case 1: Inferred memory read (1D or multi-dim, CORE_OP_MEM_RD)
         if (tree_kind(base_e) == T_REF) {
            vc_decl_entry_t *de = vc_find_decl_in_block(ctx, ctx->cur_block,
                                                        tree_ref(base_e));
            if (de != NULL && de->is_mem) {
               int32_t addr_v = vc_compute_md_mem_addr(ctx, de, expr, use_ssa);
               if (addr_v < 0)
                  return -1;
               const int32_t vid = vc_add_vert(ctx->r, CORE_OP_MEM_RD,
                                               de->mem_elem_ti.width,
                                               de->mem_elem_ti.is_signed,
                                               de->mem_elem_ti.is_two_state);
               ctx->r->verts.items[vid].a = de->mem_nid;
               ctx->r->verts.items[vid].b = addr_v;
               return vid;
            }
         }
         if (np != 1) {
            // Case 2m: Constant-index leaf of scalarized multi-dim array
            uint32_t lstart = 0, lcnt = 0;
            if (vc_resolve_var_leaf_range(ctx, expr, &lstart, &lcnt, NULL)
                && lcnt == 1) {
               if (ctx->vars.items[lstart].cur_v < 0) {
                  vc_fail(ctx, "uninitialized var array element read");
                  return -1;
               }
               return ctx->vars.items[lstart].cur_v;
            }
            if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, expr,
                                          &lstart, &lcnt, NULL) && lcnt == 1) {
               if (use_ssa && ctx->sig_val != NULL && ctx->sig_val[lstart] >= 0)
                  return ctx->sig_val[lstart];
               return vc_net_rd(ctx->r, ctx->sigs.items[lstart].net_id);
            }
            vc_fail(ctx, "multi-dim array ref");
            return -1;
         }

         if (tree_kind(base_e) == T_REF) {

            // Case 1b: Constant 1D array ROM lookup (e.g. AES/SM4 S-boxes)
            tree_t cdecl = tree_ref(base_e);
            if (tree_kind(cdecl) == T_CONST_DECL && tree_has_value(cdecl)) {
               tree_t cval = tree_value(cdecl);
               while (tree_kind(cval) == T_QUALIFIED)
                  cval = tree_value(cval);
               type_t ct = tree_type(cdecl);
               vc_type_info_t eti;
               if (tree_kind(cval) == T_AGGREGATE && type_is_array(ct)
                   && dimension_of(ct) == 1 && !type_is_unconstrained(ct)
                   && vc_classify_type_ctx(ctx, type_elem(ct), &eti)
                   && eti.width <= 64) {
                  tree_t rng = range_of(ct, 0);
                  int64_t l = 0, rr = 0;
                  range_kind_t dir = RANGE_TO;
                  if (vc_eval_range(ctx, rng, &l, &rr, &dir)) {
                     const bool asc = (dir == RANGE_TO);
                     const int64_t len = asc ? (rr - l + 1) : (l - rr + 1);
                     if (len > 0 && len <= 1024) {
                        tree_t *elems = xcalloc_array((size_t)len, sizeof(tree_t));
                        tree_t others_e = NULL;
                        bool ok_agg = true;
                        const int nassocs = tree_assocs(cval);
                        for (int ai = 0; ai < nassocs && ok_agg; ai++) {
                           tree_t as = tree_assoc(cval, ai);
                           tree_t av = tree_value(as);
                           switch (tree_subkind(as)) {
                           case A_POS:
                              if (ai < len)
                                 elems[ai] = av;
                              break;
                           case A_NAMED:
                              {
                                 int64_t nv = 0;
                                 if (!vc_eval_const_int(ctx, tree_name(as), &nv))
                                    ok_agg = false;
                                 else {
                                    int64_t p = asc ? (nv - l) : (l - nv);
                                    if (p >= 0 && p < len)
                                       elems[p] = av;
                                 }
                                 break;
                              }
                           case A_RANGE:
                              {
                                 tree_t ar = tree_range(as, 0);
                                 int64_t rl = 0, rrr = 0;
                                 if (!vc_eval_range(ctx, ar, &rl, &rrr, NULL))
                                    ok_agg = false;
                                 else {
                                    int64_t lo = MIN(rl, rrr), hi = MAX(rl, rrr);
                                    for (int64_t k = lo; k <= hi; k++) {
                                       int64_t p = asc ? (k - l) : (l - k);
                                       if (p >= 0 && p < len)
                                          elems[p] = av;
                                    }
                                 }
                                 break;
                              }
                           case A_OTHERS:
                              others_e = av;
                              break;
                           default:
                              ok_agg = false;
                              break;
                           }
                        }
                        if (ok_agg) {
                           for (int64_t k = 0; k < len; k++) {
                              if (elems[k] == NULL)
                                 elems[k] = others_e;
                              if (elems[k] == NULL)
                                 ok_agg = false;
                           }
                        }
                        int64_t cidx = 0;
                        if (ok_agg && vc_eval_const_int(ctx, idx_e, &cidx)) {
                           int64_t p = asc ? (cidx - l) : (l - cidx);
                           tree_t pick = (p >= 0 && p < len) ? elems[p] : NULL;
                           free(elems);
                           if (pick != NULL)
                              return vc_lower_expr(ctx, pick, false);
                           vc_fail_at(ctx, "constant ROM index out of bounds", expr);
                           return -1;
                        }
                        if (ok_agg && len <= 512) {
                           int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
                           if (idx_v < 0) {
                              free(elems);
                              return -1;
                           }
                           idx_v = vc_resize(ctx->r, idx_v, 32, true);
                           int32_t l_v = vc_const_u64(ctx->r, 32, true, true,
                                                      (uint64_t)l, 0);
                           int32_t pos_v = asc
                              ? vc_binary(ctx->r, CORE_OP_SUB, 32, false, true, idx_v, l_v)
                              : vc_binary(ctx->r, CORE_OP_SUB, 32, false, true, l_v, idx_v);
                           uint32_t p2 = 1;
                           while (p2 < (uint32_t)len)
                              p2 <<= 1;
                           int32_t *vals = xmalloc_array(p2, sizeof(int32_t));
                           bool ok_vals = true;
                           for (int64_t k = 0; k < len; k++) {
                              int32_t ev = vc_lower_expr(ctx, elems[k], false);
                              if (ev < 0) {
                                 ok_vals = false;
                                 break;
                              }
                              vals[k] = vc_resize(ctx->r, ev, eti.width, eti.is_signed);
                           }
                           free(elems);
                           if (!ok_vals) {
                              free(vals);
                              return -1;
                           }
                           for (uint32_t k = (uint32_t)len; k < p2; k++)
                              vals[k] = vals[len - 1];
                           uint32_t cur_n = p2;
                           for (uint32_t bit = 0; cur_n > 1; bit++, cur_n >>= 1) {
                              int32_t sel = vc_extract(ctx->r, pos_v, bit, 1);
                              for (uint32_t j = 0; j < (cur_n >> 1); j++) {
                                 int32_t f_v = vals[2 * j];
                                 int32_t t_v = vals[2 * j + 1];
                                 if (f_v == t_v)
                                    vals[j] = f_v;
                                 else {
                                    const bool ts = (ctx->r->verts.items[t_v].is_two_state != 0)
                                       && (ctx->r->verts.items[f_v].is_two_state != 0);
                                    vals[j] = vc_mux(ctx->r, sel, t_v, f_v,
                                                     eti.width, eti.is_signed, ts);
                                 }
                              }
                           }
                           int32_t res = vals[0];
                           free(vals);
                           return res;
                        }
                        free(elems);
                     }
                  }
               }
            }
         }

         // Case 2: Constant-index leaf of scalarized unpacked array (var or sig)
         uint32_t lstart = 0, lcnt = 0;
         if (vc_resolve_var_leaf_range(ctx, expr, &lstart, &lcnt, NULL)
             && lcnt == 1) {
            if (ctx->vars.items[lstart].cur_v < 0) {
               vc_fail(ctx, "uninitialized var array element read");
               return -1;
            }
            return ctx->vars.items[lstart].cur_v;
         }
         if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, expr,
                                       &lstart, &lcnt, NULL) && lcnt == 1) {
            if (use_ssa && ctx->sig_val != NULL && ctx->sig_val[lstart] >= 0)
               return ctx->sig_val[lstart];
            return vc_net_rd(ctx->r, ctx->sigs.items[lstart].net_id);
         }

         // Case 3: Dynamic-index read of scalarized unpacked array of 1D vectors (var)
         uint32_t bstart = 0, bcnt = 0;
         type_t btype = NULL;
         if (vc_resolve_var_leaf_range(ctx, base_e, &bstart, &bcnt, &btype)
             && bcnt > 1 && btype != NULL && type_is_array(btype)) {
            tree_t rng = range_of(btype, 0);
            int64_t l = 0, rr = 0;
            range_kind_t dir = RANGE_TO;
            if (vc_eval_range(ctx, rng, &l, &rr, &dir)) {
               const bool asc = (dir == RANGE_TO);
               const int64_t len = asc ? (rr - l + 1) : (l - rr + 1);
               if (len > 0 && (uint32_t)len == bcnt) {
                  int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
                  if (idx_v < 0)
                     return -1;
                  idx_v = vc_resize(ctx->r, idx_v, 32, true);
                  const vc_var_t *v0 = &(ctx->vars.items[bstart]);
                  int32_t cur = ctx->vars.items[bstart + bcnt - 1].cur_v;
                  for (int64_t e = len - 2; e >= 0; e--) {
                     int64_t vidx = asc ? (l + e) : (l - e);
                     int32_t c_v = vc_const_u64(ctx->r, 32, true, true, (uint64_t)vidx, 0);
                     int32_t eq = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true, idx_v, c_v);
                     int32_t ev = ctx->vars.items[bstart + (uint32_t)e].cur_v;
                     const bool ts = (ctx->r->verts.items[ev].is_two_state != 0)
                        && (ctx->r->verts.items[cur].is_two_state != 0);
                     cur = vc_mux(ctx->r, eq, ev, cur, v0->ti.width,
                                  v0->ti.is_signed, ts);
                  }
                  return cur;
               }
            }
         }

         // Case 3b: Dynamic-index read of scalarized unpacked array of 1D vectors (sig)
         if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, base_e,
                                       &bstart, &bcnt, &btype)
             && bcnt > 1 && btype != NULL && type_is_array(btype)) {
            tree_t rng = range_of(btype, 0);
            int64_t l = 0, rr = 0;
            range_kind_t dir = RANGE_TO;
            if (vc_eval_range(ctx, rng, &l, &rr, &dir)) {
               const bool asc = (dir == RANGE_TO);
               const int64_t len = asc ? (rr - l + 1) : (l - rr + 1);
               if (len > 0 && (uint32_t)len == bcnt) {
                  int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
                  if (idx_v < 0)
                     return -1;
                  idx_v = vc_resize(ctx->r, idx_v, 32, true);
                  const vc_sig_t *sg0 = &(ctx->sigs.items[bstart]);
                  int32_t cur = vc_net_rd(ctx->r, ctx->sigs.items[bstart + bcnt - 1].net_id);
                  for (int64_t e = len - 2; e >= 0; e--) {
                     int64_t vidx = asc ? (l + e) : (l - e);
                     int32_t c_v = vc_const_u64(ctx->r, 32, true, true, (uint64_t)vidx, 0);
                     int32_t eq = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true, idx_v, c_v);
                     int32_t ev = vc_net_rd(ctx->r, ctx->sigs.items[bstart + (uint32_t)e].net_id);
                     const bool ts = (ctx->r->verts.items[ev].is_two_state != 0)
                        && (ctx->r->verts.items[cur].is_two_state != 0);
                     cur = vc_mux(ctx->r, eq, ev, cur, sg0->ti.width,
                                  sg0->ti.is_signed, ts);
                  }
                  return cur;
               }
            }
         }

         int32_t base_v = vc_lower_expr(ctx, base_e, use_ssa);
         if (base_v < 0)
            return -1;
         vc_type_info_t bti;
         if (!vc_expr_type_info(ctx, base_e, &bti) || !bti.is_vector) {
            vc_fail(ctx, "array ref non-vector base");
            return -1;
         }
         int64_t cidx = 0;
         if (vc_eval_const_int(ctx, idx_e, &cidx)) {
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
         if (!vc_expr_type_info(ctx, base_e, &bti) || !bti.is_vector) {
            vc_fail(ctx, "array slice non-vector base");
            return -1;
         }
         tree_t rng = tree_range(expr, 0);
         int64_t left = 0, right = 0;
         range_kind_t dir = RANGE_TO;
         if (vc_eval_range(ctx, rng, &left, &right, &dir)) {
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
         bool is_downto = false;
         uint32_t sw = 0;
         tree_t lsb_e = NULL;
         int64_t lsb_off = 0;
         if (!vc_eval_const_range_width(ctx, rng, &is_downto, &sw,
                                        &lsb_e, &lsb_off)
             || sw == 0 || sw > bti.width
             || is_downto != !bti.is_ascending) {
            vc_fail(ctx, "non-constant array slice");
            return -1;
         }
         int64_t rel_off = 0;
         const bool ro_ovf = bti.is_ascending
            ? __builtin_sub_overflow(bti.right, lsb_off, &rel_off)
            : __builtin_sub_overflow(lsb_off, bti.right, &rel_off);
         if (ro_ovf) {
            vc_fail(ctx, "dynamic slice offset overflow");
            return -1;
         }
         int32_t idx_v = vc_lower_expr(ctx, lsb_e, use_ssa);
         if (idx_v < 0)
            return -1;
         const bool idx_sgn = (ctx->r->verts.items[idx_v].is_signed != 0);
         idx_v = vc_resize(ctx->r, idx_v, 64, idx_sgn);
         int32_t bit_v = idx_v;
         if (bti.is_ascending) {
            int32_t ro_v = vc_const_u64(ctx->r, 64, true, true,
                                        (uint64_t)rel_off, 0);
            bit_v = vc_binary(ctx->r, CORE_OP_SUB, 64, true,
                              ctx->r->verts.items[idx_v].is_two_state != 0,
                              ro_v, idx_v);
         }
         else if (rel_off != 0) {
            int32_t ro_v = vc_const_u64(ctx->r, 64, true, true,
                                        (uint64_t)rel_off, 0);
            bit_v = vc_binary(ctx->r, CORE_OP_ADD, 64, true,
                              ctx->r->verts.items[idx_v].is_two_state != 0,
                              idx_v, ro_v);
         }
         const bool ts = (ctx->r->verts.items[base_v].is_two_state != 0)
            && (ctx->r->verts.items[bit_v].is_two_state != 0);
         const int32_t vid = vc_add_vert(ctx->r, CORE_OP_DYN_EXTRACT, sw,
                                         false, ts);
         ctx->r->verts.items[vid].a = base_v;
         ctx->r->verts.items[vid].b = bit_v;
         return vc_emit_slice_oob_guard(ctx, bit_v, bti.width, sw, vid);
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
            int32_t cond = -1;
            const int32_t saved_pc = ctx->path_cond;
            if (tree_has_value(ce)) {
               cond = vc_lower_expr(ctx, tree_value(ce), use_ssa);
               if (cond < 0)
                  return -1;
               cond = vc_coerce_bool1(ctx, cond);
               ctx->path_cond = (saved_pc >= 0)
                  ? vc_binary(ctx->r, CORE_OP_AND, 1, false,
                              (ctx->r->verts.items[saved_pc].is_two_state != 0)
                              && (ctx->r->verts.items[cond].is_two_state != 0),
                              saved_pc, cond)
                  : cond;
            }
            const uint32_t saved_hint = ctx->agg_width_hint;
            if (cur >= 0)
               ctx->agg_width_hint = ctx->r->verts.items[cur].width;
            int32_t val = vc_lower_expr(ctx, tree_result(ce), use_ssa);
            ctx->agg_width_hint = saved_hint;
            ctx->path_cond = saved_pc;
            if (val < 0)
               return -1;
            if (!tree_has_value(ce)) {
               cur = val;
            }
            else {
               if (cur < 0)
                  cur = val;
               else {
                  const uint32_t vw = ctx->r->verts.items[val].width;
                  const bool vsgn = ctx->r->verts.items[val].is_signed != 0;
                  const bool ts = (ctx->r->verts.items[val].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, cond, val, cur, vw, vsgn, ts);
               }
            }
         }
         return cur;
      }

   default:
      vc_fail_at(ctx, "unsupported expression kind", expr);
      return -1;
   }
}

////////////////////////////////////////////////////////////////////////////////
// VHDL Statement Lowering (Combinational, Clocked Body, & Pure Functions)

static inline void vc_sig_undo_save(vc_ctx_t *ctx, int32_t sidx)
{
   if (ctx->sig_undo_depth > 0 && ctx->cur_frame == NULL && sidx >= 0) {
      vc_sig_undo_t u = {
         .sidx    = sidx,
         .val     = ctx->sig_val[sidx],
         .lo      = ctx->sig_wr_lo[sidx],
         .hi      = ctx->sig_wr_hi[sidx],
         .written = ctx->sig_written[sidx],
         .whole   = ctx->sig_wr_whole[sidx],
      };
      APUSH(ctx->sig_undo, u);
   }
}

static void vc_sig_undo_rollback(vc_ctx_t *ctx, unsigned u_lo)
{
   for (unsigned k = ctx->sig_undo.count; k > u_lo; k--) {
      const vc_sig_undo_t *u = &(ctx->sig_undo.items[k - 1u]);
      ctx->sig_val[u->sidx]      = u->val;
      ctx->sig_wr_lo[u->sidx]    = u->lo;
      ctx->sig_wr_hi[u->sidx]    = u->hi;
      ctx->sig_written[u->sidx]  = u->written;
      ctx->sig_wr_whole[u->sidx] = u->whole;
   }
   ctx->sig_undo.count = u_lo;
}

static inline void vc_sig_touch_ensure(vc_ctx_t *ctx)
{
   if (unlikely(ctx->sig_touch_gen == NULL))
      ctx->sig_touch_gen = xcalloc_array(MAX(1u, ctx->sigs.count),
                                         sizeof(uint32_t));
}

static void vc_sig_collect_branch(vc_ctx_t *ctx, unsigned u_lo, unsigned w_lo,
                                  vc_sig_delta_list_t *out,
                                  int32_t **touched_io, unsigned *ntouched_io,
                                  unsigned *ctouched_io, uint32_t touch_epoch)
{
   const unsigned w_hi = ctx->sig_wr_log.count;
   if (w_hi == w_lo) {
      vc_sig_undo_rollback(ctx, u_lo);
      return;
   }
   vc_sig_touch_ensure(ctx);
   for (unsigned k = w_lo; k < w_hi; k++) {
      const vc_sig_wr_t *wr = &(ctx->sig_wr_log.items[k]);
      const int32_t sidx = wr->sidx;
      bool found = false;
      for (unsigned j = 0; j < out->count; j++) {
         if (out->items[j].sidx == sidx) {
            vc_sig_delta_t *d = &(out->items[j]);
            if (wr->whole) {
               d->whole = 1;
               d->lo = 0;
               d->hi = ctx->sigs.items[sidx].ti.width;
            }
            else if (!d->whole) {
               if (wr->lo < d->lo) d->lo = wr->lo;
               if (wr->hi > d->hi) d->hi = wr->hi;
            }
            found = true;
            break;
         }
      }
      if (!found) {
         vc_sig_delta_t d = {
            .sidx  = sidx,
            .val   = ctx->sig_val[sidx],
            .lo    = wr->whole ? 0u : wr->lo,
            .hi    = wr->whole ? ctx->sigs.items[sidx].ti.width : wr->hi,
            .whole = wr->whole,
         };
         APUSH(*out, d);
         if (ctx->sig_touch_gen[sidx] != touch_epoch) {
            ctx->sig_touch_gen[sidx] = touch_epoch;
            if (*ntouched_io == *ctouched_io) {
               *ctouched_io = *ctouched_io ? (*ctouched_io * 2u) : 16u;
               *touched_io = xrealloc_array(*touched_io, *ctouched_io,
                                            sizeof(int32_t));
            }
            (*touched_io)[(*ntouched_io)++] = sidx;
         }
      }
   }
   ctx->sig_wr_log.count = w_lo;
   vc_sig_undo_rollback(ctx, u_lo);
}

static inline const vc_sig_delta_t *vc_find_sig_delta(
   const vc_sig_delta_list_t *list, int32_t sidx)
{
   for (unsigned j = 0; j < list->count; j++) {
      if (list->items[j].sidx == sidx)
         return &(list->items[j]);
   }
   return NULL;
}

static void vc_note_sig_write_range(vc_ctx_t *ctx, int32_t sidx,
                                    uint32_t lo, uint32_t hi, bool is_whole)
{
   if (is_whole) {
      ctx->sig_wr_whole[sidx] = 1;
      ctx->sig_wr_lo[sidx] = 0;
      ctx->sig_wr_hi[sidx] = ctx->sigs.items[sidx].ti.width;
   }
   else if (!ctx->sig_written[sidx]) {
      ctx->sig_wr_lo[sidx] = lo;
      ctx->sig_wr_hi[sidx] = hi;
   }
   else {
      if (lo < ctx->sig_wr_lo[sidx]) ctx->sig_wr_lo[sidx] = lo;
      if (hi > ctx->sig_wr_hi[sidx]) ctx->sig_wr_hi[sidx] = hi;
   }
   ctx->sig_written[sidx] = 1;
   if (ctx->sig_undo_depth > 0 && ctx->cur_frame == NULL && sidx >= 0) {
      vc_sig_wr_t w = {
         .sidx  = sidx,
         .lo    = lo,
         .hi    = hi,
         .whole = is_whole ? 1 : 0,
      };
      APUSH(ctx->sig_wr_log, w);
   }
}

static bool vc_lower_composite_assign_ex(vc_ctx_t *ctx, uint32_t dst_start,
                                         uint32_t dst_cnt, type_t dst_type,
                                         tree_t rhs_expr, bool is_var,
                                         bool use_ssa)
{
   if (dst_cnt == 1 && (dst_type == NULL || !type_is_record(dst_type))) {
      int32_t v = vc_lower_expr(ctx, rhs_expr, use_ssa);
      if (v < 0)
         return false;
      if (is_var) {
         vc_var_t *vr = &(ctx->vars.items[dst_start]);
         vr->cur_v = vc_resize(ctx->r, v, vr->ti.width, vr->ti.is_signed);
         vr->is_const_int = false;
      }
      else {
         const vc_sig_t *sg = &(ctx->sigs.items[dst_start]);
         vc_sig_undo_save(ctx, (int32_t)dst_start);
         ctx->sig_val[dst_start] = vc_resize(ctx->r, v, sg->ti.width, sg->ti.is_signed);
         vc_note_sig_write_range(ctx, (int32_t)dst_start, 0, sg->ti.width, true);
      }
      return true;
   }

   // Case 1: RHS is another composite var/sig / record ref / const array ref
   uint32_t rstart = 0, rcnt = 0;
   if (vc_resolve_var_leaf_range(ctx, rhs_expr, &rstart, &rcnt, NULL)
       && rcnt == dst_cnt) {
      for (uint32_t k = 0; k < dst_cnt; k++) {
         int32_t rv = ctx->vars.items[rstart + k].cur_v;
         if (rv < 0)
            return vc_fail(ctx, "uninitialized composite var read");
         if (is_var) {
            vc_var_t *vr = &(ctx->vars.items[dst_start + k]);
            vr->cur_v = vc_resize(ctx->r, rv, vr->ti.width, vr->ti.is_signed);
            vr->is_const_int = false;
         }
         else {
            const vc_sig_t *sg = &(ctx->sigs.items[dst_start + k]);
            vc_sig_undo_save(ctx, (int32_t)(dst_start + k));
            ctx->sig_val[dst_start + k] = vc_resize(ctx->r, rv, sg->ti.width, sg->ti.is_signed);
            vc_note_sig_write_range(ctx, (int32_t)(dst_start + k), 0, sg->ti.width, true);
         }
      }
      return true;
   }
   if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, rhs_expr,
                                 &rstart, &rcnt, NULL) && rcnt == dst_cnt) {
      for (uint32_t k = 0; k < dst_cnt; k++) {
         int32_t rv = (use_ssa && ctx->sig_val != NULL && ctx->sig_val[rstart + k] >= 0)
            ? ctx->sig_val[rstart + k]
            : vc_net_rd(ctx->r, ctx->sigs.items[rstart + k].net_id);
         if (is_var) {
            vc_var_t *vr = &(ctx->vars.items[dst_start + k]);
            vr->cur_v = vc_resize(ctx->r, rv, vr->ti.width, vr->ti.is_signed);
            vr->is_const_int = false;
         }
         else {
            const vc_sig_t *sg = &(ctx->sigs.items[dst_start + k]);
            vc_sig_undo_save(ctx, (int32_t)(dst_start + k));
            ctx->sig_val[dst_start + k] = vc_resize(ctx->r, rv, sg->ti.width, sg->ti.is_signed);
            vc_note_sig_write_range(ctx, (int32_t)(dst_start + k), 0, sg->ti.width, true);
         }
      }
      return true;
   }

   // Case 2: RHS is a record aggregate
   if (tree_kind(rhs_expr) == T_AGGREGATE && dst_type != NULL
       && type_is_record(dst_type)) {
      type_t base = type_base_recur(dst_type);
      const int nf = type_fields(base);
      uint32_t *foff = xmalloc_array(nf, sizeof(uint32_t));
      uint32_t *flen = xmalloc_array(nf, sizeof(uint32_t));
      bool *fset = xcalloc_array(nf, sizeof(bool));
      uint32_t cur = 0;
      for (int i = 0; i < nf; i++) {
         foff[i] = cur;
         if (!vc_count_type_leaves(ctx, tree_type(type_field(base, i)), 0, &flen[i])) {
            free(foff); free(flen); free(fset);
            return vc_fail(ctx, "record aggregate field leaf count");
         }
         cur += flen[i];
      }
      // Snapshot pre-statement var leaves so simultaneous aggregate swaps
      // such as vr := (a => vr.b, b => vr.a) read pre-assignment values.
      int32_t *orig_v = NULL, *new_v = NULL;
      bool *orig_is_ci = NULL, *new_is_ci = NULL;
      int64_t *orig_ci = NULL, *new_ci = NULL;
      if (is_var && dst_cnt > 0) {
         orig_v = xmalloc_array(dst_cnt, sizeof(int32_t));
         new_v = xmalloc_array(dst_cnt, sizeof(int32_t));
         orig_is_ci = xmalloc_array(dst_cnt, sizeof(bool));
         new_is_ci = xmalloc_array(dst_cnt, sizeof(bool));
         orig_ci = xmalloc_array(dst_cnt, sizeof(int64_t));
         new_ci = xmalloc_array(dst_cnt, sizeof(int64_t));
         for (uint32_t k = 0; k < dst_cnt; k++) {
            const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
            orig_v[k] = new_v[k] = vk->cur_v;
            orig_is_ci[k] = new_is_ci[k] = vk->is_const_int;
            orig_ci[k] = new_ci[k] = vk->const_ival;
         }
      }
      bool ok = true;
      tree_t others_e = NULL;
      int pos = 0;
      const int na = tree_assocs(rhs_expr);
      for (int i = 0; i < na; i++) {
         tree_t a = tree_assoc(rhs_expr, i);
         tree_t val_e = tree_value(a);
         int fi = -1;
         if (tree_subkind(a) == A_POS) {
            if (pos >= nf) {
               ok = vc_fail(ctx, "record aggregate pos overflow");
               break;
            }
            fi = pos++;
         }
         else if (tree_subkind(a) == A_NAMED && tree_kind(tree_name(a)) == T_REF) {
            tree_t fd = tree_ref(tree_name(a));
            for (int k = 0; k < nf; k++) {
               tree_t f = type_field(base, k);
               if (f == fd || tree_ident(f) == tree_ident(fd)) { fi = k; break; }
            }
            if (fi < 0) {
               ok = vc_fail(ctx, "record aggregate unknown field");
               break;
            }
         }
         else if (tree_subkind(a) == A_OTHERS) {
            others_e = val_e;
            continue;
         }
         else {
            ok = vc_fail(ctx, "unsupported record aggregate assoc");
            break;
         }
         if (is_var && dst_cnt > 0) {
            for (uint32_t k = 0; k < dst_cnt; k++) {
               vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
               vk->cur_v = orig_v[k];
               vk->is_const_int = orig_is_ci[k];
               vk->const_ival = orig_ci[k];
            }
         }
         if (!vc_lower_composite_assign_ex(ctx, dst_start + foff[fi], flen[fi],
                                           tree_type(type_field(base, fi)),
                                           val_e, is_var, use_ssa)) {
            ok = false;
            break;
         }
         if (is_var && dst_cnt > 0) {
            for (uint32_t k = foff[fi]; k < foff[fi] + flen[fi]; k++) {
               const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
               new_v[k] = vk->cur_v;
               new_is_ci[k] = vk->is_const_int;
               new_ci[k] = vk->const_ival;
            }
         }
         fset[fi] = true;
      }
      if (ok) {
         for (int i = 0; i < nf; i++) {
            if (!fset[i]) {
               if (others_e == NULL) {
                  ok = vc_fail(ctx, "record aggregate missing field");
                  break;
               }
               if (is_var && dst_cnt > 0) {
                  for (uint32_t k = 0; k < dst_cnt; k++) {
                     vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
                     vk->cur_v = orig_v[k];
                     vk->is_const_int = orig_is_ci[k];
                     vk->const_ival = orig_ci[k];
                  }
               }
               if (!vc_lower_composite_assign_ex(ctx, dst_start + foff[i], flen[i],
                                                 tree_type(type_field(base, i)),
                                                 others_e, is_var, use_ssa)) {
                  ok = false;
                  break;
               }
               if (is_var && dst_cnt > 0) {
                  for (uint32_t k = foff[i]; k < foff[i] + flen[i]; k++) {
                     const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
                     new_v[k] = vk->cur_v;
                     new_is_ci[k] = vk->is_const_int;
                     new_ci[k] = vk->const_ival;
                  }
               }
            }
         }
      }
      if (ok && is_var && dst_cnt > 0) {
         for (uint32_t k = 0; k < dst_cnt; k++) {
            vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
            vk->cur_v = new_v[k];
            vk->is_const_int = new_is_ci[k];
            vk->const_ival = new_ci[k];
         }
      }
      free(orig_v); free(new_v);
      free(orig_is_ci); free(new_is_ci);
      free(orig_ci); free(new_ci);
      free(foff); free(flen); free(fset);
      return ok;
   }

   // Case 3: RHS is an unpacked array aggregate (e.g. (others => (others => '0')))
   if (tree_kind(rhs_expr) == T_AGGREGATE && dst_type != NULL
       && type_is_array(dst_type)) {
      tree_t rng = range_of(dst_type, 0);
      int64_t l = 0, rr = 0;
      range_kind_t dir = RANGE_TO;
      if (!vc_eval_range(ctx, rng, &l, &rr, &dir))
         return vc_fail(ctx, "array aggregate non-const range");
      const bool asc = (dir == RANGE_TO);
      const int64_t len = asc ? (rr - l + 1) : (l - rr + 1);
      if (len <= 0 || dst_cnt % (uint32_t)len != 0)
         return vc_fail(ctx, "array aggregate len mismatch");
      const uint32_t el = dst_cnt / (uint32_t)len;
      bool *eset = xcalloc_array((size_t)len, sizeof(bool));
      int32_t *orig_v = NULL, *new_v = NULL;
      bool *orig_is_ci = NULL, *new_is_ci = NULL;
      int64_t *orig_ci = NULL, *new_ci = NULL;
      if (is_var && dst_cnt > 0) {
         orig_v = xmalloc_array(dst_cnt, sizeof(int32_t));
         new_v = xmalloc_array(dst_cnt, sizeof(int32_t));
         orig_is_ci = xmalloc_array(dst_cnt, sizeof(bool));
         new_is_ci = xmalloc_array(dst_cnt, sizeof(bool));
         orig_ci = xmalloc_array(dst_cnt, sizeof(int64_t));
         new_ci = xmalloc_array(dst_cnt, sizeof(int64_t));
         for (uint32_t k = 0; k < dst_cnt; k++) {
            const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
            orig_v[k] = new_v[k] = vk->cur_v;
            orig_is_ci[k] = new_is_ci[k] = vk->is_const_int;
            orig_ci[k] = new_ci[k] = vk->const_ival;
         }
      }
      bool ok = true;
      tree_t others_e = NULL;
      int64_t pos = 0;
      const int na = tree_assocs(rhs_expr);
      for (int i = 0; i < na; i++) {
         tree_t a = tree_assoc(rhs_expr, i);
         tree_t val_e = tree_value(a);
         int64_t ep = -1;
         if (tree_subkind(a) == A_POS) {
            if (pos >= len) { ok = vc_fail(ctx, "array agg pos OOB"); break; }
            ep = pos++;
         }
         else if (tree_subkind(a) == A_NAMED) {
            int64_t idx = 0;
            if (!vc_eval_const_int(ctx, tree_name(a), &idx)) {
               ok = vc_fail(ctx, "array agg non-const index");
               break;
            }
            ep = asc ? (idx - l) : (l - idx);
            if (ep < 0 || ep >= len) { ok = vc_fail(ctx, "array agg idx OOB"); break; }
         }
         else if (tree_subkind(a) == A_OTHERS) {
            others_e = val_e;
            continue;
         }
         else {
            ok = vc_fail(ctx, "unsupported array agg assoc");
            break;
         }
         if (is_var && dst_cnt > 0) {
            for (uint32_t k = 0; k < dst_cnt; k++) {
               vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
               vk->cur_v = orig_v[k];
               vk->is_const_int = orig_is_ci[k];
               vk->const_ival = orig_ci[k];
            }
         }
         if (!vc_lower_composite_assign_ex(ctx, dst_start + (uint32_t)ep * el,
                                           el, type_elem(dst_type), val_e, is_var, use_ssa)) {
            ok = false;
            break;
         }
         if (is_var && dst_cnt > 0) {
            for (uint32_t k = (uint32_t)ep * el; k < ((uint32_t)ep + 1u) * el; k++) {
               const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
               new_v[k] = vk->cur_v;
               new_is_ci[k] = vk->is_const_int;
               new_ci[k] = vk->const_ival;
            }
         }
         eset[ep] = true;
      }
      if (ok) {
         for (int64_t ep = 0; ep < len; ep++) {
            if (!eset[ep]) {
               if (others_e == NULL) {
                  ok = vc_fail(ctx, "array agg missing elem");
                  break;
               }
               if (is_var && dst_cnt > 0) {
                  for (uint32_t k = 0; k < dst_cnt; k++) {
                     vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
                     vk->cur_v = orig_v[k];
                     vk->is_const_int = orig_is_ci[k];
                     vk->const_ival = orig_ci[k];
                  }
               }
               if (!vc_lower_composite_assign_ex(ctx, dst_start + (uint32_t)ep * el,
                                                 el, type_elem(dst_type), others_e, is_var, use_ssa)) {
                  ok = false;
                  break;
               }
               if (is_var && dst_cnt > 0) {
                  for (uint32_t k = (uint32_t)ep * el; k < ((uint32_t)ep + 1u) * el; k++) {
                     const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
                     new_v[k] = vk->cur_v;
                     new_is_ci[k] = vk->is_const_int;
                     new_ci[k] = vk->const_ival;
                  }
               }
            }
         }
      }
      if (ok && is_var && dst_cnt > 0) {
         for (uint32_t k = 0; k < dst_cnt; k++) {
            vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
            vk->cur_v = new_v[k];
            vk->is_const_int = new_is_ci[k];
            vk->const_ival = new_ci[k];
         }
      }
      free(orig_v); free(new_v);
      free(orig_is_ci); free(new_is_ci);
      free(orig_ci); free(new_ci);
      free(eset);
      return ok;
   }

   // Case 4: RHS is a constant decl, generic decl, type conv, or qualified expr
   if (tree_kind(rhs_expr) == T_TYPE_CONV || tree_kind(rhs_expr) == T_QUALIFIED
       || tree_kind(rhs_expr) == T_INERTIAL)
      return vc_lower_composite_assign_ex(ctx, dst_start, dst_cnt, dst_type,
                                          tree_value(rhs_expr), is_var, use_ssa);
   if (tree_kind(rhs_expr) == T_REF) {
      tree_t d = tree_ref(rhs_expr);
      if (tree_kind(d) == T_CONST_DECL && tree_has_value(d))
         return vc_lower_composite_assign_ex(ctx, dst_start, dst_cnt, dst_type,
                                             tree_value(d), is_var, use_ssa);
      if (tree_kind(d) == T_GENERIC_DECL) {
         tree_t gv = (ctx->gen_expr_map != NULL)
            ? hash_get(ctx->gen_expr_map, d) : NULL;
         if (gv != NULL)
            return vc_lower_composite_assign_ex(ctx, dst_start, dst_cnt, dst_type,
                                                gv, is_var, use_ssa);
         if (tree_has_value(d))
            return vc_lower_composite_assign_ex(ctx, dst_start, dst_cnt, dst_type,
                                                tree_value(d), is_var, use_ssa);
      }
   }

   // Case 5: RHS is T_COND_VALUE (rec <= a when cond else b)
   if (tree_kind(rhs_expr) == T_COND_VALUE) {
      const int nconds = tree_conds(rhs_expr);
      if (nconds <= 0)
         return vc_fail_at(ctx, "empty conditional composite assignment", rhs_expr);
      int32_t *orig_v = NULL;
      bool *orig_is_ci = NULL;
      int64_t *orig_ci = NULL;
      if (is_var) {
         orig_v = xmalloc_array(dst_cnt, sizeof(int32_t));
         orig_is_ci = xmalloc_array(dst_cnt, sizeof(bool));
         orig_ci = xmalloc_array(dst_cnt, sizeof(int64_t));
         for (uint32_t k = 0; k < dst_cnt; k++) {
            const vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
            orig_v[k] = vk->cur_v;
            orig_is_ci[k] = vk->is_const_int;
            orig_ci[k] = vk->const_ival;
         }
      }
      int32_t **br_v = xcalloc_array(nconds, sizeof(int32_t *));
      int32_t *conds = xmalloc_array(nconds, sizeof(int32_t));
      bool has_else = false;
      bool ok = true;
      for (int c = 0; c < nconds; c++) {
         tree_t ce = tree_cond(rhs_expr, c);
         if (is_var) {
            for (uint32_t k = 0; k < dst_cnt; k++) {
               vc_var_t *vk = &(ctx->vars.items[dst_start + k]);
               vk->cur_v = orig_v[k];
               vk->is_const_int = orig_is_ci[k];
               vk->const_ival = orig_ci[k];
            }
         }
         if (tree_has_value(ce)) {
            conds[c] = vc_lower_expr(ctx, tree_value(ce), use_ssa);
            if (conds[c] < 0) {
               ok = false;
               break;
            }
            conds[c] = vc_coerce_bool1(ctx, conds[c]);
         }
         else {
            conds[c] = -1;
            has_else = true;
         }
         if (!is_var) {
            for (uint32_t k = 0; k < dst_cnt; k++) {
               vc_sig_undo_save(ctx, (int32_t)(dst_start + k));
               ctx->sig_val[dst_start + k] = -1;
            }
         }
         if (!vc_lower_composite_assign_ex(ctx, dst_start, dst_cnt, dst_type,
                                           tree_result(ce), is_var, use_ssa)) {
            ok = false;
            break;
         }
         br_v[c] = xmalloc_array(dst_cnt, sizeof(int32_t));
         for (uint32_t k = 0; k < dst_cnt; k++)
            br_v[c][k] = is_var ? ctx->vars.items[dst_start + k].cur_v
                                : ctx->sig_val[dst_start + k];
      }
      if (ok) {
         for (uint32_t k = 0; k < dst_cnt; k++) {
            const vc_type_info_t *dti = is_var
               ? &(ctx->vars.items[dst_start + k].ti)
               : &(ctx->sigs.items[dst_start + k].ti);
            int32_t cur = has_else ? br_v[nconds - 1][k]
               : (is_var ? orig_v[k]
                         : vc_net_rd(ctx->r, ctx->sigs.items[dst_start + k].net_id));
            if (cur < 0) {
               ok = vc_fail_at(ctx, "uninitialized composite var in cond assign",
                               rhs_expr);
               break;
            }
            for (int c = (has_else ? nconds - 2 : nconds - 1); c >= 0; c--) {
               int32_t tv = br_v[c][k];
               if (tv < 0) {
                  ok = vc_fail_at(ctx, "uninitialized composite branch in cond assign",
                                  rhs_expr);
                  break;
               }
               if (tv != cur) {
                  const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, conds[c], tv, cur, dti->width,
                               dti->is_signed, ts);
               }
            }
            if (!ok)
               break;
            if (is_var) {
               ctx->vars.items[dst_start + k].cur_v = cur;
               ctx->vars.items[dst_start + k].is_const_int = false;
            }
            else {
               vc_sig_undo_save(ctx, (int32_t)(dst_start + k));
               ctx->sig_val[dst_start + k] = cur;
               vc_note_sig_write_range(ctx, (int32_t)(dst_start + k), 0, dti->width, true);
            }
         }
      }
      for (int c = 0; c < nconds; c++) free(br_v[c]);
      free(br_v); free(conds);
      free(orig_v); free(orig_is_ci); free(orig_ci);
      return ok;
   }

   // Case N: RHS is a composite-returning pure user function call
   if (tree_kind(rhs_expr) == T_FCALL) {
      tree_t body = vhdl_island_resolve_func_body(tree_ref(rhs_expr));
      if (body != NULL) {
         int32_t *leaves = NULL;
         uint32_t nleaves = 0;
         if (!vc_inline_user_func_ex(ctx, rhs_expr, body, use_ssa,
                                     &leaves, &nleaves))
            return false;
         if (nleaves != dst_cnt || leaves == NULL) {
            free(leaves);
            return vc_fail_at(ctx, "composite function return leaf mismatch", rhs_expr);
         }
         for (uint32_t k = 0; k < dst_cnt; k++) {
            if (is_var) {
               vc_var_t *dv = &(ctx->vars.items[dst_start + k]);
               dv->cur_v = vc_resize(ctx->r, leaves[k], dv->ti.width, dv->ti.is_signed);
               dv->is_const_int = false;
            }
            else {
               const vc_sig_t *sg = &(ctx->sigs.items[dst_start + k]);
               vc_sig_undo_save(ctx, (int32_t)(dst_start + k));
               ctx->sig_val[dst_start + k] = vc_resize(ctx->r, leaves[k],
                                                       sg->ti.width, sg->ti.is_signed);
               vc_note_sig_write_range(ctx, (int32_t)(dst_start + k), 0, sg->ti.width, true);
            }
         }
         free(leaves);
         return true;
      }
   }

   return vc_fail_at(ctx, "unsupported composite assignment RHS", rhs_expr);
}

static bool vc_lower_composite_assign(vc_ctx_t *ctx, uint32_t dst_start,
                                      uint32_t dst_cnt, type_t dst_type,
                                      tree_t rhs_expr, bool use_ssa)
{
   return vc_lower_composite_assign_ex(ctx, dst_start, dst_cnt, dst_type,
                                       rhs_expr, false, use_ssa);
}

static bool vc_lower_target_assign(vc_ctx_t *ctx, tree_t target, int32_t rhs,
                                   bool is_var, bool use_ssa)
{
   if (rhs < 0 || ctx->failed)
      return false;

   // Record-leaf or scalarized-array-leaf signal/var target
   if (is_var && (tree_kind(target) == T_RECORD_REF
                  || tree_kind(target) == T_ARRAY_REF)) {
      uint32_t lstart = 0, lcnt = 0;
      if (vc_resolve_var_leaf_range(ctx, target, &lstart, &lcnt, NULL)
          && lcnt == 1) {
         vc_var_t *vr = &(ctx->vars.items[lstart]);
         vr->cur_v = vc_resize(ctx->r, rhs, vr->ti.width, vr->ti.is_signed);
         vr->is_const_int = false;
         return true;
      }
   }
   if (!is_var && (tree_kind(target) == T_RECORD_REF
                   || tree_kind(target) == T_ARRAY_REF)) {
      uint32_t lstart = 0, lcnt = 0;
      if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, target,
                                    &lstart, &lcnt, NULL) && lcnt == 1) {
         const vc_sig_t *sg = &(ctx->sigs.items[lstart]);
         vc_sig_undo_save(ctx, (int32_t)lstart);
         if (sg->ti.elem_kind == VISIG_INT)
            rhs = vc_guard_type_int_bounds(ctx, tree_type(target), rhs);
         ctx->sig_val[lstart] = vc_resize(ctx->r, rhs, sg->ti.width, sg->ti.is_signed);
         vc_note_sig_write_range(ctx, (int32_t)lstart, 0, sg->ti.width, true);
         return true;
      }
   }

   if (tree_kind(target) == T_REF) {
      tree_t decl = tree_ref(target);
      if (tree_kind(decl) == T_ALIAS && tree_has_value(decl))
         return vc_lower_target_assign(ctx, tree_value(decl), rhs, is_var, use_ssa);
      if (is_var) {
         vc_var_t *v = vc_find_var(ctx, decl);
         if (v == NULL)
            return vc_fail(ctx, "unknown var target");
         if (v->ti.elem_kind == VISIG_INT)
            rhs = vc_guard_type_int_bounds(ctx, tree_type(target), rhs);
         v->cur_v = vc_resize(ctx->r, rhs, v->ti.width, v->ti.is_signed);
         v->is_const_int = false;
         return true;
      }
      const int32_t sidx = vc_find_sig_idx(ctx, decl);
      if (sidx < 0)
         return vc_fail_soft(ctx, "unknown signal target");
      const vc_sig_t *s = &(ctx->sigs.items[sidx]);
      vc_sig_undo_save(ctx, sidx);
      if (s->ti.elem_kind == VISIG_INT)
         rhs = vc_guard_type_int_bounds(ctx, tree_type(target), rhs);
      ctx->sig_val[sidx] = vc_resize(ctx->r, rhs, s->ti.width, s->ti.is_signed);
      vc_note_sig_write_range(ctx, sidx, 0, s->ti.width, true);
      return true;
   }

   if (tree_kind(target) == T_ARRAY_REF && tree_params(target) == 1) {
      tree_t base_e = tree_value(target);
      tree_t idx_e = tree_value(tree_param(target, 0));
      int64_t cidx = 0;

      int32_t cur_v = -1;
      const vc_type_info_t *bti = NULL;
      vc_var_t *var = NULL;
      int32_t sidx = -1;

      if (is_var) {
         uint32_t blstart = 0, blcount = 0;
         type_t bltype = NULL;
         if (vc_resolve_var_leaf_range(ctx, base_e, &blstart, &blcount, &bltype)) {
            if (blcount == 1) {
               var = &(ctx->vars.items[blstart]);
            }
            else if (type_is_array(bltype) && dimension_of(bltype) == 1
                     && !type_is_unconstrained(bltype)) {
               // Dynamic write to a scalarized unpacked local variable array
               tree_t brng = range_of(bltype, 0);
               int64_t bl = 0, br = 0;
               range_kind_t bdir = RANGE_TO;
               if (!vc_eval_range(ctx, brng, &bl, &br, &bdir))
                  return vc_fail_at(ctx, "unconstrained var array target", target);
               const bool basc = (bdir == RANGE_TO);
               const int64_t blen = basc ? (br - bl + 1) : (bl - br + 1);
               if (blen <= 0 || blcount != (uint32_t)blen)
                  return vc_fail_at(ctx, "nested dynamic var array target", target);
               int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
               if (idx_v < 0)
                  return false;
               idx_v = vc_resize(ctx->r, idx_v, 32, true);
               for (int64_t e = 0; e < blen; e++) {
                  const uint32_t evidx = blstart + (uint32_t)e;
                  vc_var_t *ev = &(ctx->vars.items[evidx]);
                  const int64_t eidx = basc ? (bl + e) : (bl - e);
                  int32_t ec = vc_const_u64(ctx->r, 32, true, true,
                                            (uint64_t)eidx, 0);
                  int32_t eq = vc_binary(ctx->r, CORE_OP_EQ, 1, false, false,
                                         idx_v, ec);
                  int32_t ecur = ev->cur_v;
                  int32_t erhs = vc_resize(ctx->r, rhs, ev->ti.width,
                                           ev->ti.is_signed);
                  const bool ets = (ctx->r->verts.items[ecur].is_two_state != 0)
                     && (ctx->r->verts.items[erhs].is_two_state != 0);
                  ev->cur_v = vc_mux(ctx->r, eq, erhs, ecur,
                                     ev->ti.width, ev->ti.is_signed, ets);
                  ev->is_const_int = false;
               }
               return true;
            }
         }
         if (var == NULL) {
            if (tree_kind(base_e) != T_REF)
               return vc_fail_at(ctx, "nested array ref target", target);
            tree_t decl = tree_ref(base_e);
            var = vc_find_var(ctx, decl);
         }
         if (var == NULL || var->cur_v < 0)
            return vc_fail_at(ctx, "unknown var array target", target);
         cur_v = var->cur_v;
         bti = &(var->ti);
      }
      else {
         uint32_t blstart = 0, blcount = 0;
         type_t bltype = NULL;
         if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, base_e,
                                       &blstart, &blcount, &bltype)) {
            if (blcount == 1) {
               sidx = (int32_t)blstart;
            }
            else if (type_is_array(bltype) && dimension_of(bltype) == 1
                     && !type_is_unconstrained(bltype)) {
               // Dynamic write to a scalarized unpacked array of scalar/vector leaves
               tree_t brng = range_of(bltype, 0);
               int64_t bl = 0, br = 0;
               range_kind_t bdir = RANGE_TO;
               if (!vc_eval_range(ctx, brng, &bl, &br, &bdir))
                  return vc_fail_at(ctx, "unconstrained array target", target);
               const bool basc = (bdir == RANGE_TO);
               const int64_t blen = basc ? (br - bl + 1) : (bl - br + 1);
               if (blen <= 0 || blcount != (uint32_t)blen)
                  return vc_fail_at(ctx, "nested dynamic array target", target);
               int32_t idx_v = vc_lower_expr(ctx, idx_e, use_ssa);
               if (idx_v < 0)
                  return false;
               idx_v = vc_resize(ctx->r, idx_v, 32, true);
               for (int64_t e = 0; e < blen; e++) {
                  const int32_t esidx = (int32_t)(blstart + (uint32_t)e);
                  const vc_sig_t *esg = &(ctx->sigs.items[esidx]);
                  const int64_t eidx = basc ? (bl + e) : (bl - e);
                  int32_t ec = vc_const_u64(ctx->r, 32, true, true,
                                            (uint64_t)eidx, 0);
                  int32_t eq = vc_binary(ctx->r, CORE_OP_EQ, 1, false, false,
                                         idx_v, ec);
                  int32_t ecur = (ctx->sig_val[esidx] >= 0)
                     ? ctx->sig_val[esidx]
                     : vc_net_rd(ctx->r, esg->net_id);
                  int32_t erhs = vc_resize(ctx->r, rhs, esg->ti.width,
                                           esg->ti.is_signed);
                  const bool ets = (ctx->r->verts.items[ecur].is_two_state != 0)
                     && (ctx->r->verts.items[erhs].is_two_state != 0);
                  vc_sig_undo_save(ctx, esidx);
                  ctx->sig_val[esidx] = vc_mux(ctx->r, eq, erhs, ecur,
                                               esg->ti.width, esg->ti.is_signed,
                                               ets);
                  vc_note_sig_write_range(ctx, esidx, 0, esg->ti.width, true);
               }
               return true;
            }
         }
         if (sidx < 0) {
            if (tree_kind(base_e) != T_REF)
               return vc_fail_at(ctx, "nested array ref target", target);
            sidx = vc_find_sig_idx(ctx, tree_ref(base_e));
            if (sidx < 0)
               return vc_fail_soft_at(ctx, "unknown sig array target", target);
         }
         bti = &(ctx->sigs.items[sidx].ti);
         cur_v = (ctx->sig_val[sidx] >= 0)
            ? ctx->sig_val[sidx]
            : vc_net_rd(ctx->r, ctx->sigs.items[sidx].net_id);
      }

      int32_t updated = -1;
      bool is_const_bit = false;
      uint32_t cbit = 0;
      if (vc_eval_const_int(ctx, idx_e, &cidx)) {
         const int64_t bit = vc_idx_to_bit(bti, cidx);
         if (bit < 0 || bit >= (int64_t)bti->width)
            return vc_fail(ctx, "array ref target OOB");
         cbit = (uint32_t)bit;
         is_const_bit = true;
         updated = vc_part_insert(ctx->r, cur_v, cbit, 1, rhs);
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
         ctx->r->verts.items[updated].arg_off = ctx->r->arg_pool.count;
         ctx->r->verts.items[updated].nargs = 3;
         ctx->r->verts.items[updated].ins_width = 1;
         APUSH(ctx->r->arg_pool, cur_v);
         APUSH(ctx->r->arg_pool, bit_v);
         APUSH(ctx->r->arg_pool, rhs);
      }

      if (is_var) {
         var->cur_v = updated;
         var->is_const_int = false;
      }
      else {
         vc_sig_undo_save(ctx, sidx);
         ctx->sig_val[sidx] = updated;
         if (is_const_bit)
            vc_note_sig_write_range(ctx, sidx, cbit, cbit + 1u, false);
         else
            vc_note_sig_write_range(ctx, sidx, 0, bti->width, true);
      }
      return true;
   }

   if (tree_kind(target) == T_ARRAY_SLICE) {
      tree_t base_e = tree_value(target);
      tree_t rng = tree_range(target, 0);
      int64_t left = 0, right = 0;
      range_kind_t dir = RANGE_TO;
      const bool is_const_rng = vc_eval_range(ctx, rng, &left, &right, &dir);
      bool is_downto = false;
      uint32_t dyn_w = 0;
      tree_t lsb_e = NULL;
      int64_t lsb_off = 0;
      if (!is_const_rng) {
         if (!vc_eval_const_range_width(ctx, rng, &is_downto, &dyn_w,
                                        &lsb_e, &lsb_off))
            return vc_fail_at(ctx, "non-constant slice target", target);
         if (dyn_w == 0)
            return true;   // null slice assignment is a no-op
      }
      const int64_t len = is_const_rng
         ? ((dir == RANGE_TO) ? (right - left + 1) : (left - right + 1))
         : (int64_t)dyn_w;
      if (len == 0)
         return true;   // null slice assignment is a no-op
      if (len < 0)
         return vc_fail_at(ctx, "null slice target", target);

      int32_t cur_v = -1;
      const vc_type_info_t *bti = NULL;
      vc_var_t *var = NULL;
      int32_t sidx = -1;
      if (is_var) {
         uint32_t blstart = 0, blcount = 0;
         if (vc_resolve_var_leaf_range(ctx, base_e, &blstart, &blcount, NULL)
             && blcount == 1) {
            var = &(ctx->vars.items[blstart]);
         }
         else {
            if (tree_kind(base_e) != T_REF)
               return vc_fail_at(ctx, "nested slice target", target);
            var = vc_find_var(ctx, tree_ref(base_e));
         }
         if (var == NULL || var->cur_v < 0)
            return vc_fail_at(ctx, "unknown var slice target", target);
         cur_v = var->cur_v;
         bti = &(var->ti);
      }
      else {
         uint32_t blstart = 0, blcount = 0;
         type_t bltype = NULL;
         if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, base_e,
                                       &blstart, &blcount, &bltype)
             && blcount == 1) {
            sidx = (int32_t)blstart;
         }
         else {
            if (tree_kind(base_e) != T_REF)
               return vc_fail_at(ctx, "nested slice target", target);
            sidx = vc_find_sig_idx(ctx, tree_ref(base_e));
            if (sidx < 0)
               return vc_fail_soft_at(ctx, "unknown sig slice target", target);
         }
         bti = &(ctx->sigs.items[sidx].ti);
         cur_v = (ctx->sig_val[sidx] >= 0)
            ? ctx->sig_val[sidx]
            : vc_net_rd(ctx->r, ctx->sigs.items[sidx].net_id);
      }
      if (is_const_rng) {
         const int64_t b0 = vc_idx_to_bit(bti, left);
         const int64_t b1 = vc_idx_to_bit(bti, right);
         const int64_t lo = MIN(b0, b1);
         if (lo < 0 || lo + len > (int64_t)bti->width)
            return vc_fail(ctx, "slice target OOB");
         int32_t updated = vc_part_insert(ctx->r, cur_v, (uint32_t)lo,
                                          (uint32_t)len, rhs);
         if (is_var) {
            var->cur_v = updated;
            var->is_const_int = false;
         }
         else {
            vc_sig_undo_save(ctx, sidx);
            ctx->sig_val[sidx] = updated;
            vc_note_sig_write_range(ctx, sidx, (uint32_t)lo,
                                    (uint32_t)(lo + len),
                                    (lo == 0 && (uint32_t)len == bti->width));
         }
         return true;
      }
      if (dyn_w > bti->width || is_downto != !bti->is_ascending)
         return vc_fail_at(ctx, "slice target wider than base", target);
      int64_t rel_off = 0;
      const bool ro_ovf = bti->is_ascending
         ? __builtin_sub_overflow(bti->right, lsb_off, &rel_off)
         : __builtin_sub_overflow(lsb_off, bti->right, &rel_off);
      if (ro_ovf)
         return vc_fail_at(ctx, "dynamic slice offset overflow", target);
      int32_t idx_v = vc_lower_expr(ctx, lsb_e, use_ssa);
      if (idx_v < 0)
         return false;
      const bool idx_sgn = (ctx->r->verts.items[idx_v].is_signed != 0);
      idx_v = vc_resize(ctx->r, idx_v, 64, idx_sgn);
      int32_t bit_v = idx_v;
      if (bti->is_ascending) {
         int32_t ro_v = vc_const_u64(ctx->r, 64, true, true,
                                     (uint64_t)rel_off, 0);
         bit_v = vc_binary(ctx->r, CORE_OP_SUB, 64, true,
                           ctx->r->verts.items[idx_v].is_two_state != 0,
                           ro_v, idx_v);
      }
      else if (rel_off != 0) {
         int32_t ro_v = vc_const_u64(ctx->r, 64, true, true,
                                     (uint64_t)rel_off, 0);
         bit_v = vc_binary(ctx->r, CORE_OP_ADD, 64, true,
                           ctx->r->verts.items[idx_v].is_two_state != 0,
                           idx_v, ro_v);
      }
      rhs = vc_resize(ctx->r, rhs, dyn_w, false);
      const bool ts = (ctx->r->verts.items[cur_v].is_two_state != 0)
         && (ctx->r->verts.items[bit_v].is_two_state != 0)
         && (ctx->r->verts.items[rhs].is_two_state != 0);
      int32_t updated = vc_add_vert(ctx->r, CORE_OP_DYN_INSERT, bti->width,
                                    bti->is_signed, ts);
      ctx->r->verts.items[updated].arg_off = ctx->r->arg_pool.count;
      ctx->r->verts.items[updated].nargs = 3;
      ctx->r->verts.items[updated].ins_width = dyn_w;
      APUSH(ctx->r->arg_pool, cur_v);
      APUSH(ctx->r->arg_pool, bit_v);
      APUSH(ctx->r->arg_pool, rhs);
      updated = vc_emit_slice_oob_guard(ctx, bit_v, bti->width, dyn_w, updated);
      if (is_var) {
         var->cur_v = updated;
         var->is_const_int = false;
      }
      else {
         vc_sig_undo_save(ctx, sidx);
         ctx->sig_val[sidx] = updated;
         vc_note_sig_write_range(ctx, sidx, 0, bti->width, true);
      }
      return true;
   }

   return vc_fail(ctx, "unsupported assignment target");
}

static bool vc_proc_has_wait(tree_t t)
{
   if (t == NULL)
      return false;
   if (tree_kind(t) == T_WAIT)
      return true;
   switch (tree_kind(t)) {
   case T_PROC_BODY:
   case T_SEQUENCE:
   case T_FOR:
   case T_WHILE:
   case T_LOOP:
   case T_CASE:
   case T_MATCH_CASE:
      for (int i = 0; i < tree_stmts(t); i++)
         if (vc_proc_has_wait(tree_stmt(t, i)))
            return true;
      break;
   case T_IF:
      for (int i = 0; i < tree_conds(t); i++) {
         tree_t ce = tree_cond(t, i);
         for (int j = 0; j < tree_stmts(ce); j++)
            if (vc_proc_has_wait(tree_stmt(ce, j)))
               return true;
      }
      break;
   default:
      break;
   }
   return false;
}

static bool vc_emit_proc_guard(vc_ctx_t *ctx, int32_t trig_v, bool on_x)
{
   if (trig_v < 0)
      return true;
   const core_vert_t *tv = &(ctx->r->verts.items[trig_v]);
   const bool trig_2s = (tv->is_two_state != 0);
   if (tv->op == CORE_OP_CONST && trig_2s) {
      bool all_z = true;
      for (uint32_t w = 0; w < tv->const_nwords; w++)
         if (ctx->r->const_a.items[tv->const_off + w] != 0)
            all_z = false;
      if (all_z)
         return true;   // statically never fires
   }
   int32_t gv = vc_add_vert(ctx->r, CORE_OP_GUARD, 1, false, true);
   ctx->r->verts.items[gv].subkind = CORE_GUARD_ASSERT;
   ctx->r->verts.items[gv].a = trig_v;
   ctx->r->verts.items[gv].b = -1;
   if (on_x || !trig_2s)
      ctx->r->verts.items[gv].flags |= CORE_VERT_GUARD_ON_X;
   APUSH(ctx->pending_guards, gv);
   return true;
}

static int32_t vc_wrap_pending_guards(vc_ctx_t *ctx, int32_t val_v)
{
   if (ctx->pending_guards.count == 0 || val_v < 0)
      return val_v;
   int32_t cur = val_v;
   for (unsigned i = 0; i < ctx->pending_guards.count; i++) {
      int32_t gv = ctx->pending_guards.items[i];
      const core_vert_t *cv = &(ctx->r->verts.items[cur]);
      core_vert_t *g = &(ctx->r->verts.items[gv]);
      g->b            = cur;
      g->width        = cv->width;
      g->is_signed    = cv->is_signed;
      g->is_two_state = cv->is_two_state;
      cur = gv;
   }
   ACLEAR(ctx->pending_guards);
   return cur;
}

static bool vc_stmt_is_labeled_loop(tree_t s, ident_t *label_out)
{
   if (label_out != NULL)
      *label_out = tree_has_ident(s) ? tree_ident(s) : NULL;
   return true;
}

static bool vc_inline_pcall(vc_ctx_t *ctx, tree_t pcall, bool use_ssa)
{
   if (ctx->call_depth >= VC_MAX_CALL_DEPTH)
      return vc_fail(ctx, "procedure call depth exceeded");
   tree_t pdecl = tree_ref(pcall);
   tree_t body = vhdl_island_resolve_proc_body(pdecl);
   if (body == NULL)
      return vc_fail_at(ctx, "unresolved procedure body", pcall);
   if ((tree_flags(body) & TREE_F_IMPURE) || vc_proc_has_wait(body))
      return vc_fail_at(ctx, "impure or wait procedure call", pcall);

   const int nports = tree_ports(body);
   const int nparams = tree_params(pcall);
   tree_t *arg_e = xcalloc_array(MAX(1, nports), sizeof(tree_t));
   port_mode_t *modes = xcalloc_array(MAX(1, nports), sizeof(port_mode_t));
   int32_t *arg_v = xmalloc_array(MAX(1, nports), sizeof(int32_t));
   bool *arg_is_comp = xcalloc_array(MAX(1, nports), sizeof(bool));
   uint32_t *arg_nleaves = xcalloc_array(MAX(1, nports), sizeof(uint32_t));
   int32_t **arg_leaves = xcalloc_array(MAX(1, nports), sizeof(int32_t *));
   vc_type_info_t *arg_ti = xcalloc_array(MAX(1, nports), sizeof(vc_type_info_t));
   bool *arg_have_ti = xcalloc_array(MAX(1, nports), sizeof(bool));
   bool *arg_is_var_tgt = xcalloc_array(MAX(1, nports), sizeof(bool));
   uint32_t *arg_tgt_start = xcalloc_array(MAX(1, nports), sizeof(uint32_t));
   bool *arg_tgt_is_comp = xcalloc_array(MAX(1, nports), sizeof(bool));
   for (int i = 0; i < nports; i++) {
      arg_v[i] = -1;
      modes[i] = tree_subkind(tree_port(body, i));
   }

   for (int i = 0; i < nparams; i++) {
      tree_t p = tree_param(pcall, i);
      int pos = i;
      if (tree_subkind(p) == P_NAMED && tree_kind(tree_name(p)) == T_REF) {
         tree_t fdecl = tree_ref(tree_name(p));
         pos = -1;
         for (int k = 0; k < nports; k++) {
            if (tree_port(body, k) == fdecl
                || tree_ident(tree_port(body, k)) == tree_ident(fdecl)) {
               pos = k;
               break;
            }
         }
      }
      if (pos < 0 || pos >= nports) {
         vc_fail(ctx, "procedure param mismatch");
         goto pcall_cleanup_pre;
      }
      arg_e[pos] = tree_value(p);
   }

   // Evaluate inputs / snapshot caller targets before pushing frame
   for (int i = 0; i < nports; i++) {
      tree_t fp = tree_port(body, i);
      tree_t ae = arg_e[i];
      if (ae == NULL) {
         if (modes[i] != PORT_IN || !tree_has_value(fp)) {
            vc_fail(ctx, "procedure missing param");
            goto pcall_cleanup_pre;
         }
         ae = tree_value(fp);
         arg_e[i] = ae;
      }
      vc_type_info_t fti;
      const bool is_scalar_or_vec = vc_classify_type_ctx(ctx, tree_type(fp), &fti);
      if (modes[i] == PORT_OUT || modes[i] == PORT_INOUT) {
         uint32_t ls = 0, lc = 0;
         // Check root ref to detect variable vs signal base for sliced/indexed actuals (P1-14)
         tree_t root_ae = ae;
         while (root_ae != NULL && (tree_kind(root_ae) == T_ARRAY_REF
                                    || tree_kind(root_ae) == T_ARRAY_SLICE
                                    || tree_kind(root_ae) == T_RECORD_REF))
            root_ae = tree_value(root_ae);
         const bool ae_is_var = (root_ae != NULL && tree_kind(root_ae) == T_REF
                                 && vc_find_var(ctx, tree_ref(root_ae)) != NULL);
         if (vc_resolve_var_leaf_range(ctx, ae, &ls, &lc, NULL) && lc >= 1) {
            arg_is_var_tgt[i] = true;
            arg_tgt_start[i] = ls;
            arg_tgt_is_comp[i] = !is_scalar_or_vec;
            arg_nleaves[i] = lc;
            if (modes[i] == PORT_INOUT) {
               arg_leaves[i] = xmalloc_array(lc, sizeof(int32_t));
               for (uint32_t k = 0; k < lc; k++)
                  arg_leaves[i][k] = ctx->vars.items[ls + k].cur_v;
            }
         }
         else if (!ae_is_var
                  && vc_resolve_sig_leaf_range(ctx, ctx->cur_block, ae,
                                               &ls, &lc, NULL) && lc >= 1) {
            arg_is_var_tgt[i] = false;
            arg_tgt_start[i] = ls;
            arg_tgt_is_comp[i] = !is_scalar_or_vec;
            arg_nleaves[i] = lc;
            if (modes[i] == PORT_INOUT) {
               arg_leaves[i] = xmalloc_array(lc, sizeof(int32_t));
               for (uint32_t k = 0; k < lc; k++) {
                  arg_leaves[i][k] = (use_ssa && ctx->sig_val != NULL
                                      && ctx->sig_val[ls + k] >= 0)
                     ? ctx->sig_val[ls + k]
                     : vc_net_rd(ctx->r, ctx->sigs.items[ls + k].net_id);
               }
            }
         }
         else if (is_scalar_or_vec && tree_kind(ae) == T_REF) {
            vc_var_t *vv = vc_find_var(ctx, tree_ref(ae));
            if (vv != NULL) {
               arg_is_var_tgt[i] = true;
               arg_tgt_start[i] = (uint32_t)(vv - ctx->vars.items);
               arg_nleaves[i] = 1;
               if (modes[i] == PORT_INOUT)
                  arg_v[i] = vv->cur_v;
            }
            else {
               int32_t sidx = vc_find_sig_idx(ctx, tree_ref(ae));
               if (sidx < 0) {
                  vc_fail_at(ctx, "procedure out arg unsupported", ae);
                  goto pcall_cleanup_pre;
               }
               arg_is_var_tgt[i] = false;
               arg_tgt_start[i] = (uint32_t)sidx;
               arg_nleaves[i] = 1;
               if (modes[i] == PORT_INOUT) {
                  arg_v[i] = (use_ssa && ctx->sig_val != NULL
                              && ctx->sig_val[sidx] >= 0)
                     ? ctx->sig_val[sidx]
                     : vc_net_rd(ctx->r, ctx->sigs.items[sidx].net_id);
               }
            }
         }
         else if (is_scalar_or_vec && modes[i] == PORT_OUT) {
            arg_is_var_tgt[i] = ae_is_var;
            arg_nleaves[i] = 1;
         }
         else {
            vc_fail_at(ctx, "procedure out/inout arg unsupported", ae);
            goto pcall_cleanup_pre;
         }
         if (!is_scalar_or_vec) {
            arg_is_comp[i] = true;
         }
         else if (modes[i] == PORT_INOUT && arg_v[i] < 0 && arg_leaves[i] != NULL) {
            arg_v[i] = arg_leaves[i][0];
         }
      }
      else {
         if (is_scalar_or_vec) {
            arg_v[i] = vc_lower_expr(ctx, ae, use_ssa);
            if (arg_v[i] < 0)
               goto pcall_cleanup_pre;
            arg_have_ti[i] = vc_expr_type_info(ctx, ae, &arg_ti[i]);
         }
         else {
            uint32_t ls = 0, lc = 0;
            if (vc_resolve_var_leaf_range(ctx, ae, &ls, &lc, NULL) && lc > 0) {
               arg_is_comp[i] = true;
               arg_nleaves[i] = lc;
               arg_leaves[i] = xmalloc_array(lc, sizeof(int32_t));
               for (uint32_t k = 0; k < lc; k++)
                  arg_leaves[i][k] = ctx->vars.items[ls + k].cur_v;
            }
            else if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, ae,
                                               &ls, &lc, NULL) && lc > 0) {
               arg_is_comp[i] = true;
               arg_nleaves[i] = lc;
               arg_leaves[i] = xmalloc_array(lc, sizeof(int32_t));
               for (uint32_t k = 0; k < lc; k++)
                  arg_leaves[i][k] = (use_ssa && ctx->sig_val != NULL
                                      && ctx->sig_val[ls + k] >= 0)
                     ? ctx->sig_val[ls + k]
                     : vc_net_rd(ctx->r, ctx->sigs.items[ls + k].net_id);
            }
            else {
               vc_fail_at(ctx, "procedure composite in arg unsupported", ae);
               goto pcall_cleanup_pre;
            }
         }
      }
   }

   // Push new local variable frame
   vc_call_frame_t frame = {
      .saved_vars            = ctx->vars.items,
      .saved_nvars           = ctx->vars.count,
      .saved_var_map         = ctx->var_map,
      .saved_var_decls       = ctx->var_decls.items,
      .saved_nvar_decls      = ctx->var_decls.count,
      .saved_var_decls_limit = ctx->var_decls.limit,
      .saved_var_decl_map    = ctx->var_decl_map,
      .ret_v                 = -1,
      .has_ret               = false,
      .ret_guard             = -1,
   };
   vc_call_frame_t *prev_frame = ctx->cur_frame;
   unsigned saved_limit = ctx->vars.limit;
   ctx->vars.items = NULL;
   ctx->vars.count = 0;
   ctx->vars.limit = 0;
   ctx->var_map    = hash_new(MAX(16, (nports + tree_decls(body)) * 2));
   ctx->var_decls.items = NULL;
   ctx->var_decls.count = 0;
   ctx->var_decls.limit = 0;
   ctx->var_decl_map    = hash_new(MAX(8, (nports + tree_decls(body)) * 2));
   ctx->cur_frame  = &frame;
   ctx->call_depth++;

   uint32_t *formal_start = xcalloc_array(MAX(1, nports), sizeof(uint32_t));
   uint32_t *formal_cnt   = xcalloc_array(MAX(1, nports), sizeof(uint32_t));

   for (int i = 0; i < nports; i++) {
      tree_t fp = tree_port(body, i);
      if (arg_is_comp[i]) {
         const uint32_t vs = ctx->vars.count;
         if (!vc_expand_var_leaves(ctx, fp, tree_type(fp), 0, false))
            goto pcall_done;
         const uint32_t vc = ctx->vars.count - vs;
         formal_start[i] = vs;
         formal_cnt[i]   = vc;
         if (arg_leaves[i] != NULL) {
            for (uint32_t k = 0; k < vc && k < arg_nleaves[i]; k++)
               ctx->vars.items[vs + k].cur_v = arg_leaves[i][k];
         }
         vc_decl_entry_t vde = {
            .decl       = fp,
            .type       = tree_type(fp),
            .leaf_start = vs,
            .n_leaves   = vc,
         };
         const uintptr_t didx = ctx->var_decls.count;
         APUSH(ctx->var_decls, vde);
         hash_put(ctx->var_decl_map, fp, (void *)(didx + 1));
      }
      else {
         vc_var_t v = { .decl = fp, .cur_v = arg_v[i] };
         if (!vc_classify_type_ctx(ctx, tree_type(fp), &v.ti)) {
            if (arg_have_ti[i])
               v.ti = arg_ti[i];
            else if (arg_v[i] >= 0) {
               v.ti.width = ctx->r->verts.items[arg_v[i]].width;
               v.ti.is_signed = ctx->r->verts.items[arg_v[i]].is_signed != 0;
               v.ti.is_two_state = ctx->r->verts.items[arg_v[i]].is_two_state != 0;
               v.ti.is_vector = type_is_array(tree_type(fp));
               v.ti.left = (int64_t)v.ti.width - 1;
               v.ti.right = 0;
            }
         }
         if (v.cur_v < 0) {
            v.cur_v = v.ti.is_two_state
               ? vc_const_u64(ctx->r, v.ti.width, v.ti.is_signed, true, 0, 0)
               : vc_const_all_u(ctx->r, v.ti.width);
         }
         const uintptr_t idx = ctx->vars.count;
         formal_start[i] = (uint32_t)idx;
         formal_cnt[i]   = 1;
         APUSH(ctx->vars, v);
         hash_put(ctx->var_map, fp, (void *)(idx + 1));
      }
   }

   const int ndecls = tree_decls(body);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(body, i);
      if (tree_kind(d) == T_TYPE_DECL || tree_kind(d) == T_SUBTYPE_DECL
          || tree_kind(d) == T_FUNC_DECL || tree_kind(d) == T_FUNC_BODY
          || tree_kind(d) == T_PROC_DECL || tree_kind(d) == T_PROC_BODY)
         continue;
      if (tree_kind(d) == T_CONST_DECL) {
         vc_var_t v = { .decl = d, .cur_v = -1 };
         if (tree_has_value(d)) {
            v.is_const_int = vc_eval_const_int(ctx, tree_value(d), &v.const_ival);
            if (vc_classify_type_ctx(ctx, tree_type(d), &v.ti)) {
               v.cur_v = vc_lower_expr(ctx, tree_value(d), false);
               if (v.cur_v < 0)
                  goto pcall_done;
            }
            const uintptr_t idx = ctx->vars.count;
            APUSH(ctx->vars, v);
            hash_put(ctx->var_map, d, (void *)(idx + 1));
         }
         continue;
      }
      if (tree_kind(d) != T_VAR_DECL) {
         vc_fail(ctx, "unsupported proc local decl");
         goto pcall_done;
      }
      vc_var_t v = { .decl = d, .cur_v = -1 };
      if (!vc_classify_type_ctx(ctx, tree_type(d), &v.ti)) {
         if (tree_has_value(d) && vc_expr_type_info(ctx, tree_value(d), &v.ti)) {
            ;
         }
         else {
            const uint32_t vstart = ctx->vars.count;
            if (!vc_expand_var_leaves(ctx, d, tree_type(d), 0, false))
               goto pcall_done;
            const uint32_t vcnt = ctx->vars.count - vstart;
            vc_decl_entry_t vde = {
               .decl       = d,
               .type       = tree_type(d),
               .leaf_start = vstart,
               .n_leaves   = vcnt,
            };
            const uintptr_t didx = ctx->var_decls.count;
            APUSH(ctx->var_decls, vde);
            hash_put(ctx->var_decl_map, d, (void *)(didx + 1));
            if (tree_has_value(d)
                && !vc_lower_composite_assign_ex(ctx, vstart, vcnt,
                                                 tree_type(d), tree_value(d),
                                                 true, false))
               goto pcall_done;
            continue;
         }
      }
      if (tree_has_value(d)) {
         v.cur_v = vc_lower_expr(ctx, tree_value(d), false);
         if (v.cur_v < 0)
            goto pcall_done;
      }
      else if (v.ti.is_two_state)
         v.cur_v = vc_const_u64(ctx->r, v.ti.width, v.ti.is_signed, true, 0, 0);
      else
         v.cur_v = vc_const_all_u(ctx->r, v.ti.width);
      const uintptr_t idx = ctx->vars.count;
      APUSH(ctx->vars, v);
      hash_put(ctx->var_map, d, (void *)(idx + 1));
   }

   if (!vc_lower_stmt_list(ctx, body, 0, tree_stmts(body), false))
      goto pcall_done;

   // Capture final values of out/inout params before popping frame
   if (!ctx->failed) {
      for (int i = 0; i < nports; i++) {
         if (modes[i] != PORT_OUT && modes[i] != PORT_INOUT)
            continue;
         free(arg_leaves[i]);
         arg_leaves[i] = xmalloc_array(MAX(1u, formal_cnt[i]), sizeof(int32_t));
         for (uint32_t k = 0; k < formal_cnt[i]; k++)
            arg_leaves[i][k] = ctx->vars.items[formal_start[i] + k].cur_v;
         arg_nleaves[i] = formal_cnt[i];
      }
   }

pcall_done:
   ctx->call_depth--;
   ctx->cur_frame = prev_frame;
   ACLEAR(ctx->vars);
   hash_free(ctx->var_map);
   ACLEAR(ctx->var_decls);
   hash_free(ctx->var_decl_map);
   ctx->vars.items = frame.saved_vars;
   ctx->vars.count = frame.saved_nvars;
   ctx->vars.limit = saved_limit;
   ctx->var_map    = frame.saved_var_map;
   ctx->var_decls.items = frame.saved_var_decls;
   ctx->var_decls.count = frame.saved_nvar_decls;
   ctx->var_decls.limit = frame.saved_var_decls_limit;
   ctx->var_decl_map    = frame.saved_var_decl_map;
   free(formal_start);
   free(formal_cnt);

   // Write back out/inout params into caller frame/signals
   if (!ctx->failed) {
      for (int i = 0; i < nports; i++) {
         if (modes[i] != PORT_OUT && modes[i] != PORT_INOUT)
            continue;
         if (arg_nleaves[i] == 1 && !arg_is_comp[i]) {
            if (!vc_lower_target_assign(ctx, arg_e[i], arg_leaves[i][0],
                                        arg_is_var_tgt[i], use_ssa))
               break;
         }
         else if (arg_is_var_tgt[i]) {
            for (uint32_t k = 0; k < arg_nleaves[i]; k++) {
               vc_var_t *dv = &(ctx->vars.items[arg_tgt_start[i] + k]);
               dv->cur_v = vc_resize(ctx->r, arg_leaves[i][k],
                                     dv->ti.width, dv->ti.is_signed);
               dv->is_const_int = false;
            }
         }
         else {
            for (uint32_t k = 0; k < arg_nleaves[i]; k++) {
               const uint32_t sidx = arg_tgt_start[i] + k;
               const vc_sig_t *sg = &(ctx->sigs.items[sidx]);
               vc_sig_undo_save(ctx, (int32_t)sidx);
               ctx->sig_val[sidx] = vc_resize(ctx->r, arg_leaves[i][k],
                                              sg->ti.width, sg->ti.is_signed);
               vc_note_sig_write_range(ctx, (int32_t)sidx, 0, sg->ti.width, true);
            }
         }
      }
   }

pcall_cleanup_pre:
   for (int i = 0; i < nports; i++)
      free(arg_leaves[i]);
   free(arg_e); free(modes); free(arg_v); free(arg_is_comp);
   free(arg_nleaves); free(arg_leaves); free(arg_ti); free(arg_have_ti);
   free(arg_is_var_tgt); free(arg_tgt_start); free(arg_tgt_is_comp);
   return !ctx->failed;
}

static bool vc_lower_stmt(vc_ctx_t *ctx, tree_t s, bool use_ssa)
{
   if (ctx->failed)
      return false;

   switch (tree_kind(s)) {
   case T_SEQUENCE:
      return vc_lower_stmt_list(ctx, s, 0, tree_stmts(s), use_ssa);

   case T_NULL:
   case T_DUMMY_DRIVER:
      return true;

   case T_ASSERT:
      {
         int32_t ac = vc_lower_expr(ctx, tree_value(s), use_ssa);
         if (ac < 0)
            return false;
         ac = vc_coerce_bool1(ctx, ac);
         const bool ac2s = (ctx->r->verts.items[ac].is_two_state != 0);
         int32_t fail_c = vc_unary(ctx->r, CORE_OP_LNOT, 1, false, ac2s, ac);
         bool on_x = !ac2s;
         if (ctx->path_cond >= 0) {
            const bool pc2s = (ctx->r->verts.items[ctx->path_cond].is_two_state != 0);
            if (!pc2s) on_x = true;
            fail_c = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                               pc2s && ac2s, ctx->path_cond, fail_c);
         }
         return vc_emit_proc_guard(ctx, fail_c, on_x);
      }

   case T_REPORT:
      {
         int32_t trig = (ctx->path_cond >= 0)
            ? ctx->path_cond : vc_const_u64(ctx->r, 1, false, true, 1, 0);
         const bool on_x = (ctx->path_cond >= 0
                            && ctx->r->verts.items[ctx->path_cond].is_two_state == 0);
         return vc_emit_proc_guard(ctx, trig, on_x);
      }

   case T_PCALL:
      return vc_inline_pcall(ctx, s, use_ssa);

   case T_EXIT:
   case T_NEXT:
      {
         const bool is_next = (tree_kind(s) == T_NEXT);
         if (ctx->loop_depth == 0)
            return vc_fail_at(ctx, is_next ? "next outside loop" : "exit outside loop", s);
         int target_idx = (int)ctx->loop_depth - 1;
         if (tree_has_ident2(s)) {
            ident_t lbl = tree_ident2(s);
            target_idx = -1;
            for (int k = (int)ctx->loop_depth - 1; k >= 0; k--) {
               if (ctx->loop_stack[k].label == lbl) {
                  target_idx = k;
                  break;
               }
            }
            if (target_idx < 0)
               return vc_fail_at(ctx, "unknown loop label", s);
         }
         int32_t c = -1;
         if (tree_has_value(s)) {
            c = vc_lower_expr(ctx, tree_value(s), use_ssa);
            if (c < 0)
               return false;
            c = vc_coerce_bool1(ctx, c);
         }
         else
            c = vc_const_u64(ctx->r, 1, false, true, 1, 0);

         vc_loop_frame_t *tf = &(ctx->loop_stack[target_idx]);
         if (is_next) {
            tf->next_v = (tf->next_v < 0)
               ? c : vc_binary(ctx->r, CORE_OP_OR, 1, false, true, tf->next_v, c);
         }
         else {
            tf->exit_v = (tf->exit_v < 0)
               ? c : vc_binary(ctx->r, CORE_OP_OR, 1, false, true, tf->exit_v, c);
         }
         // Exit every inner loop between top and target_idx
         for (int k = (int)ctx->loop_depth - 1; k > target_idx; k--) {
            vc_loop_frame_t *inf = &(ctx->loop_stack[k]);
            inf->exit_v = (inf->exit_v < 0)
               ? c : vc_binary(ctx->r, CORE_OP_OR, 1, false, true, inf->exit_v, c);
         }
         ctx->loop_exit_v = ctx->loop_stack[ctx->loop_depth - 1].exit_v;
         return true;
      }

   case T_WHILE:
      {
         if (ctx->loop_depth >= 16)
            return vc_fail_at(ctx, "loop nesting too deep", s);
         ident_t lbl = NULL;
         vc_stmt_is_labeled_loop(s, &lbl);
         vc_loop_frame_t *lf = &(ctx->loop_stack[ctx->loop_depth++]);
         lf->label = lbl;
         lf->exit_v = -1;
         lf->next_v = -1;
         const bool saved_in_for = ctx->in_for_loop;
         const int32_t saved_pc = ctx->path_cond;
         ctx->in_for_loop = true;

         int32_t active = -1;
         const bool in_fn = (ctx->cur_frame != NULL);
         const unsigned ns = ctx->sigs.count;
         const unsigned nv = ctx->vars.count;
         int32_t *prev_v = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
         int32_t *prev_s = in_fn ? NULL : xmalloc_array(MAX(1u, ns), sizeof(int32_t));

         bool ok = true;
         bool bounded = false;
         for (int it = 0; it < VC_MAX_LOOP_ITERS; it++) {
            int64_t cv = 0;
            if (!vc_eval_const_int(ctx, tree_value(s), &cv)) {
               ok = vc_fail_at(ctx, "non-constant while loop bound", s);
               break;
            }
            if (cv == 0) {
               bounded = true;
               break;
            }
            if (active >= 0) {
               const core_vert_t *av = &(ctx->r->verts.items[active]);
               if (av->op == CORE_OP_CONST && av->is_two_state
                   && (ctx->r->const_a.items[av->const_off] & 1u) == 0) {
                  bounded = true;
                  break;
               }
               for (unsigned i = 0; i < nv; i++)
                  prev_v[i] = ctx->vars.items[i].cur_v;
               if (!in_fn)
                  memcpy(prev_s, ctx->sig_val, ns * sizeof(int32_t));
               ctx->path_cond = (saved_pc >= 0)
                  ? vc_binary(ctx->r, CORE_OP_AND, 1, false,
                              (ctx->r->verts.items[saved_pc].is_two_state != 0)
                              && (av->is_two_state != 0),
                              saved_pc, active)
                  : active;
            }
            else
               ctx->path_cond = saved_pc;

            lf->exit_v = -1;
            lf->next_v = -1;
            ctx->loop_exit_v = -1;
            const unsigned mw_it_lo = ctx->pending_memwrs.count;
            if (!vc_lower_stmt_list(ctx, s, 0, tree_stmts(s), use_ssa)) {
               ok = false;
               break;
            }
            if (active >= 0) {
               for (unsigned k = mw_it_lo; k < ctx->pending_memwrs.count; k++) {
                  vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
                  mw->en_v = (mw->en_v < 0) ? active
                     : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, active, mw->en_v);
               }
               for (unsigned i = 0; i < nv; i++) {
                  vc_var_t *vr = &(ctx->vars.items[i]);
                  if (vr->cur_v != prev_v[i] && vr->cur_v >= 0 && prev_v[i] >= 0) {
                     const bool ts = (ctx->r->verts.items[vr->cur_v].is_two_state != 0)
                        && (ctx->r->verts.items[prev_v[i]].is_two_state != 0);
                     vr->cur_v = vc_mux(ctx->r, active, vr->cur_v, prev_v[i],
                                        vr->ti.width, vr->ti.is_signed, ts);
                     vr->is_const_int = false;
                  }
               }
               if (!in_fn) {
                  for (unsigned i = 0; i < ns; i++) {
                     if (ctx->sig_val[i] != prev_s[i] && ctx->sig_val[i] >= 0) {
                        const vc_sig_t *sg = &(ctx->sigs.items[i]);
                        int32_t pv = (prev_s[i] >= 0)
                           ? prev_s[i] : vc_net_rd(ctx->r, sg->net_id);
                        const bool ts = (ctx->r->verts.items[ctx->sig_val[i]].is_two_state != 0)
                           && (ctx->r->verts.items[pv].is_two_state != 0);
                        vc_sig_undo_save(ctx, (int32_t)i);
                        ctx->sig_val[i] = vc_mux(ctx->r, active, ctx->sig_val[i], pv,
                                                 sg->ti.width, sg->ti.is_signed, ts);
                     }
                  }
               }
            }
            if (lf->exit_v >= 0) {
               const core_vert_t *ev = &(ctx->r->verts.items[lf->exit_v]);
               if (ev->op == CORE_OP_CONST && ev->is_two_state
                   && (ctx->r->const_a.items[ev->const_off] & 1u) != 0) {
                  bounded = true;
                  break;
               }
               int32_t not_ex = vc_unary(ctx->r, CORE_OP_LNOT, 1, false,
                                         ev->is_two_state != 0, lf->exit_v);
               active = (active < 0)
                  ? not_ex : vc_binary(ctx->r, CORE_OP_AND, 1, false, true,
                                       active, not_ex);
            }
         }
         free(prev_v);
         free(prev_s);
         ctx->path_cond = saved_pc;
         ctx->loop_depth--;
         ctx->in_for_loop = saved_in_for;
         ctx->loop_exit_v = (ctx->loop_depth > 0)
            ? ctx->loop_stack[ctx->loop_depth - 1].exit_v : -1;
         if (ok && !bounded)
            return vc_fail_at(ctx, "while loop exceeds max unroll", s);
         return ok;
      }

   case T_RETURN:
      {
         if (ctx->cur_frame == NULL || !tree_has_value(s))
            return vc_fail(ctx, "unexpected return stmt");
         const int32_t prev_rg = ctx->cur_frame->ret_guard;
         const int32_t take_c = (prev_rg >= 0)
            ? vc_unary(ctx->r, CORE_OP_LNOT, 1, false,
                       ctx->r->verts.items[prev_rg].is_two_state != 0, prev_rg)
            : -1;
         if (ctx->cur_frame->ret_nleaves > 0 && ctx->cur_frame->ret_leaves != NULL) {
            const uint32_t tmp_start = ctx->vars.count;
            if (!vc_expand_var_leaves(ctx, s, ctx->cur_frame->ret_type, 0, false))
               return false;
            const uint32_t tmp_cnt = ctx->vars.count - tmp_start;
            if (tmp_cnt != ctx->cur_frame->ret_nleaves) {
               ctx->vars.count = tmp_start;
               return vc_fail(ctx, "composite return leaf mismatch");
            }
            bool ok = vc_lower_composite_assign_ex(ctx, tmp_start, tmp_cnt,
                                                   ctx->cur_frame->ret_type,
                                                   tree_value(s), true, use_ssa);
            if (ok) {
               for (uint32_t k = 0; k < tmp_cnt; k++) {
                  int32_t rv = ctx->vars.items[tmp_start + k].cur_v;
                  if (!ctx->cur_frame->has_ret || ctx->cur_frame->ret_leaves[k] < 0)
                     ctx->cur_frame->ret_leaves[k] = rv;
                  else if (take_c >= 0) {
                     const uint32_t rw = ctx->r->verts.items[rv].width;
                     const bool rsgn = ctx->r->verts.items[rv].is_signed != 0;
                     int32_t prev = vc_resize(ctx->r, ctx->cur_frame->ret_leaves[k], rw, rsgn);
                     const bool ts = (ctx->r->verts.items[prev].is_two_state != 0)
                        && (ctx->r->verts.items[rv].is_two_state != 0);
                     ctx->cur_frame->ret_leaves[k] = vc_mux(
                        ctx->r, take_c, rv, prev, rw, rsgn, ts);
                  }
               }
               ctx->cur_frame->has_ret = true;
               ctx->cur_frame->ret_guard = vc_const_u64(ctx->r, 1, false, true, 1, 0);
            }
            ctx->vars.count = tmp_start;
            return ok;
         }
         int32_t rv = vc_lower_expr(ctx, tree_value(s), use_ssa);
         if (rv < 0)
            return false;
         if (!ctx->cur_frame->has_ret || ctx->cur_frame->ret_v < 0) {
            ctx->cur_frame->ret_v = rv;
            ctx->cur_frame->has_ret = true;
         }
         else if (take_c >= 0) {
            const uint32_t rw = ctx->r->verts.items[rv].width;
            const bool rsgn = ctx->r->verts.items[rv].is_signed != 0;
            int32_t prev = vc_resize(ctx->r, ctx->cur_frame->ret_v, rw, rsgn);
            const bool ts = (ctx->r->verts.items[prev].is_two_state != 0)
               && (ctx->r->verts.items[rv].is_two_state != 0);
            ctx->cur_frame->ret_v = vc_mux(ctx->r, take_c, rv, prev, rw, rsgn, ts);
         }
         ctx->cur_frame->ret_guard = vc_const_u64(ctx->r, 1, false, true, 1, 0);
         return true;
      }

   case T_FOR:
      {
         tree_t decl = tree_decl(s, 0);
         tree_t rng = tree_range(s, 0);
         int64_t left = 0, right = 0;
         range_kind_t dir = RANGE_TO;
         if (!vc_eval_range(ctx, rng, &left, &right, &dir))
            return vc_fail(ctx, "non-constant for loop bounds");

         const int64_t step = (dir == RANGE_TO) ? 1 : -1;
         const int64_t niter = (dir == RANGE_TO)
            ? (right - left + 1) : (left - right + 1);
         if (niter <= 0)
            return true;
         if (niter > VC_MAX_LOOP_ITERS)
            return vc_fail(ctx, "for loop exceeds max unroll");

         if (ctx->var_map == NULL)
            ctx->var_map = hash_new(16);
         vc_var_t lv = {
            .decl         = decl,
            .is_const_int = true,
            .const_ival   = left,
         };
         lv.ti.elem_kind = VISIG_INT;
         lv.ti.width = 32;
         lv.ti.byte_size = 4;
         lv.ti.is_signed = true;
         lv.ti.is_two_state = true;
         lv.ti.is_scalar_int = true;
         const uintptr_t lidx = ctx->vars.count;
         APUSH(ctx->vars, lv);
         hash_put(ctx->var_map, decl, (void *)(lidx + 1));

         const bool saved_in_for = ctx->in_for_loop;
         const int32_t saved_exit = ctx->loop_exit_v;
         const int32_t saved_pc = ctx->path_cond;
         if (ctx->loop_depth >= 16) {
            hash_delete(ctx->var_map, decl);
            ctx->vars.count = lidx;
            return vc_fail_at(ctx, "loop nesting too deep", s);
         }
         ident_t lbl = NULL;
         vc_stmt_is_labeled_loop(s, &lbl);
         const unsigned lf_idx = ctx->loop_depth++;
         ctx->loop_stack[lf_idx].label  = lbl;
         ctx->loop_stack[lf_idx].exit_v = -1;
         ctx->loop_stack[lf_idx].next_v = -1;
         ctx->in_for_loop = true;
         int32_t active = -1;
         const bool in_fn = (ctx->cur_frame != NULL);
         const unsigned ns = ctx->sigs.count;
         int32_t *prev_v = xmalloc_array(MAX(1u, lidx), sizeof(int32_t));
         int32_t *prev_s = in_fn ? NULL : xmalloc_array(MAX(1u, ns), sizeof(int32_t));

         bool ok = true;
         for (int64_t iv = left; (step > 0 ? iv <= right : iv >= right); iv += step) {
            ctx->vars.items[lidx].const_ival = iv;
            ctx->vars.items[lidx].cur_v = vc_const_u64(ctx->r, 32, true, true,
                                                       (uint64_t)iv, 0);
            if (active >= 0) {
               const core_vert_t *av = &(ctx->r->verts.items[active]);
               if (av->op == CORE_OP_CONST && av->is_two_state
                   && (ctx->r->const_a.items[av->const_off] & 1u) == 0)
                  break;   // statically exited loop
               for (unsigned i = 0; i < lidx; i++)
                  prev_v[i] = ctx->vars.items[i].cur_v;
               if (!in_fn)
                  memcpy(prev_s, ctx->sig_val, ns * sizeof(int32_t));
               ctx->path_cond = (saved_pc >= 0)
                  ? vc_binary(ctx->r, CORE_OP_AND, 1, false,
                              (ctx->r->verts.items[saved_pc].is_two_state != 0)
                              && (av->is_two_state != 0),
                              saved_pc, active)
                  : active;
            }
            else
               ctx->path_cond = saved_pc;

            ctx->loop_exit_v = -1;
            ctx->loop_stack[lf_idx].exit_v = -1;
            ctx->loop_stack[lf_idx].next_v = -1;
            const unsigned mw_it_lo = ctx->pending_memwrs.count;
            if (!vc_lower_stmt_list(ctx, s, 0, tree_stmts(s), use_ssa)) {
               ok = false;
               break;
            }
            if (active >= 0) {
               for (unsigned k = mw_it_lo; k < ctx->pending_memwrs.count; k++) {
                  vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
                  mw->en_v = (mw->en_v < 0) ? active
                     : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, active, mw->en_v);
               }
               for (unsigned i = 0; i < lidx; i++) {
                  vc_var_t *vr = &(ctx->vars.items[i]);
                  if (vr->cur_v != prev_v[i] && vr->cur_v >= 0 && prev_v[i] >= 0) {
                     const bool ts = (ctx->r->verts.items[vr->cur_v].is_two_state != 0)
                        && (ctx->r->verts.items[prev_v[i]].is_two_state != 0);
                     vr->cur_v = vc_mux(ctx->r, active, vr->cur_v, prev_v[i],
                                        vr->ti.width, vr->ti.is_signed, ts);
                     vr->is_const_int = false;
                  }
               }
               if (!in_fn) {
                  for (unsigned i = 0; i < ns; i++) {
                     if (ctx->sig_val[i] != prev_s[i] && ctx->sig_val[i] >= 0) {
                        const vc_sig_t *sg = &(ctx->sigs.items[i]);
                        int32_t pv = (prev_s[i] >= 0)
                           ? prev_s[i] : vc_net_rd(ctx->r, sg->net_id);
                        const bool ts = (ctx->r->verts.items[ctx->sig_val[i]].is_two_state != 0)
                           && (ctx->r->verts.items[pv].is_two_state != 0);
                        vc_sig_undo_save(ctx, (int32_t)i);
                        ctx->sig_val[i] = vc_mux(ctx->r, active, ctx->sig_val[i], pv,
                                                 sg->ti.width, sg->ti.is_signed, ts);
                     }
                  }
               }
            }
            if (ctx->loop_stack[lf_idx].exit_v >= 0) {
               const int32_t exit_v = ctx->loop_stack[lf_idx].exit_v;
               const bool exit_2s = (ctx->r->verts.items[exit_v].is_two_state != 0);
               int32_t not_ex = vc_unary(ctx->r, CORE_OP_LNOT, 1, false,
                                         exit_2s, exit_v);
               active = (active < 0)
                  ? not_ex : vc_binary(ctx->r, CORE_OP_AND, 1, false,
                                       (ctx->r->verts.items[active].is_two_state != 0)
                                       && (ctx->r->verts.items[not_ex].is_two_state != 0),
                                       active, not_ex);
            }
         }
         free(prev_v);
         free(prev_s);
         ctx->path_cond = saved_pc;
         ctx->loop_depth--;
         ctx->in_for_loop = saved_in_for;
         ctx->loop_exit_v = saved_exit;
         hash_delete(ctx->var_map, decl);
         ctx->vars.count = lidx;
         return ok;
      }

   case T_SIGNAL_ASSIGN:
      {
         if (tree_waveforms(s) != 1)
            return vc_fail(ctx, "multi-waveform signal assign");
         tree_t wf = tree_waveform(s, 0);
         if (tree_has_delay(wf)) {
            int64_t d = 0;
            if (!vc_eval_const_int(ctx, tree_delay(wf), &d) || d != 0)
               return vc_fail(ctx, "nonzero delay signal assign");
         }
         if (!tree_has_value(wf))
            return vc_fail(ctx, "null waveform");

         tree_t tgt = tree_target(s);
         tree_t val_e = tree_value(wf);

         // Clocked memory write: mem(addr) <= data, mem(r,c) <= data,
         // mem(addr)(hi downto lo) <= data, or mem(addr).field <= data
         if (ctx->in_clk_body) {
            tree_t mem_ref = NULL;
            uint32_t bit_lo = 0, bit_w = 0;
            bool is_slice = false;
            bool is_rec_fld = false;
            if (tree_kind(tgt) == T_ARRAY_REF
                && tree_kind(tree_value(tgt)) == T_REF) {
               mem_ref = tgt;
            }
            else if (tree_kind(tgt) == T_ARRAY_SLICE
                     && tree_kind(tree_value(tgt)) == T_ARRAY_REF
                     && tree_kind(tree_value(tree_value(tgt))) == T_REF) {
               mem_ref = tree_value(tgt);
               is_slice = true;
            }
            else if (tree_kind(tgt) == T_RECORD_REF
                     && tree_kind(tree_value(tgt)) == T_ARRAY_REF
                     && tree_kind(tree_value(tree_value(tgt))) == T_REF) {
               mem_ref = tree_value(tgt);
               is_rec_fld = true;
            }
            if (mem_ref != NULL) {
               vc_decl_entry_t *de = vc_find_decl_in_block(
                  ctx, ctx->cur_block, tree_ref(tree_value(mem_ref)));
               if (de != NULL && de->is_mem) {
                  if (is_rec_fld) {
                     if (!de->mem_is_rec
                         || !vc_rec_field_bit_range(ctx, de->mem_rec_type,
                                                    tree_ref(tgt), &bit_lo,
                                                    &bit_w, NULL))
                        return vc_fail(ctx, "unsupported mem record field write");
                  }
                  else if (is_slice) {
                     tree_t rng = tree_range(tgt, 0);
                     int64_t l = 0, r = 0;
                     range_kind_t sdir = RANGE_TO;
                     if (!vc_eval_range(ctx, rng, &l, &r, &sdir))
                        return vc_fail(ctx, "non-const mem slice write");
                     int64_t slen = (sdir == RANGE_TO) ? (r - l + 1) : (l - r + 1);
                     if (slen == 0)
                        return true;   // null slice write is a no-op
                     if (slen < 0)
                        return vc_fail(ctx, "invalid mem slice write");
                     int64_t b0 = vc_idx_to_bit(&de->mem_elem_ti, l);
                     int64_t b1 = vc_idx_to_bit(&de->mem_elem_ti, r);
                     if (b0 < 0 || b0 >= (int64_t)de->mem_elem_ti.width
                         || b1 < 0 || b1 >= (int64_t)de->mem_elem_ti.width)
                        return vc_fail(ctx, "mem slice write OOB");
                     bit_lo = (uint32_t)MIN(b0, b1);
                     bit_w  = (uint32_t)(MAX(b0, b1) - MIN(b0, b1) + 1);
                  }
                  else {
                     bit_lo = 0;
                     bit_w  = de->mem_elem_ti.width;
                  }
                  int32_t addr_v = vc_compute_md_mem_addr(ctx, de, mem_ref, use_ssa);
                  int32_t dat_v = vc_lower_expr(ctx, val_e, use_ssa);
                  if (addr_v < 0 || dat_v < 0)
                     return false;
                  dat_v = vc_resize(ctx->r, dat_v, bit_w, false);
                  vc_memwr_rec_t mw = {
                     .mem_nid   = de->mem_nid,
                     .en_v      = -1,
                     .addr_v    = addr_v,
                     .data_v    = dat_v,
                     .bit_lo    = bit_lo,
                     .bit_width = bit_w,
                  };
                  APUSH(ctx->pending_memwrs, mw);
                  return true;
               }
            }
         }

         // Composite record / unpacked-array signal assignment
         uint32_t lstart = 0, lcnt = 0;
         type_t ltype = NULL;
         if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, tgt,
                                       &lstart, &lcnt, &ltype)
             && (lcnt > 1 || (lcnt == 1 && ltype != NULL && type_is_record(ltype))))
            return vc_lower_composite_assign(ctx, lstart, lcnt, ltype, val_e, use_ssa);

         const uint32_t saved_hint = ctx->agg_width_hint;
         vc_type_info_t tgt_ti;
         if (tree_kind(tgt) == T_ARRAY_SLICE) {
            tree_t srng = tree_range(tgt, 0);
            int64_t sl = 0, sr = 0;
            range_kind_t sdir = RANGE_TO;
            bool s_dn = false;
            uint32_t s_dw = 0;
            tree_t s_lb = NULL;
            int64_t s_lo = 0;
            if (vc_eval_range(ctx, srng, &sl, &sr, &sdir)) {
               int64_t slen = (sdir == RANGE_TO)
                  ? (sr - sl + 1) : (sl - sr + 1);
               if (slen > 0 && slen <= 1024)
                  ctx->agg_width_hint = (uint32_t)slen;
            }
            else if (vc_eval_const_range_width(ctx, srng, &s_dn, &s_dw,
                                               &s_lb, &s_lo)
                     && s_dw > 0 && s_dw <= 1024) {
               ctx->agg_width_hint = s_dw;
            }
         }
         else if (vc_expr_type_info(ctx, tgt, &tgt_ti) && tgt_ti.is_vector)
            ctx->agg_width_hint = tgt_ti.width;
         if (tree_kind(tgt) == T_ARRAY_SLICE) {
            int64_t sl = 0, sr = 0;
            range_kind_t sdir = RANGE_TO;
            if (vc_eval_range(ctx, tree_range(tgt, 0), &sl, &sr, &sdir)) {
               int64_t slen = (sdir == RANGE_TO) ? (sr - sl + 1) : (sl - sr + 1);
               if (slen == 0) {
                  ctx->agg_width_hint = saved_hint;
                  return true;   // null slice signal assign is a no-op
               }
            }
         }
         int32_t rhs = vc_lower_expr(ctx, val_e, use_ssa);
         ctx->agg_width_hint = saved_hint;
         if (rhs < 0)
            return false;
         return vc_lower_target_assign(ctx, tgt, rhs, false, use_ssa);
      }

   case T_VAR_ASSIGN:
      {
         tree_t vtgt = tree_target(s);
         uint32_t lstart = 0, lcnt = 0;
         type_t ltype = NULL;
         if (vc_resolve_var_leaf_range(ctx, vtgt, &lstart, &lcnt, &ltype)
             && (lcnt > 1 || (lcnt == 1 && ltype != NULL && type_is_record(ltype))))
            return vc_lower_composite_assign_ex(ctx, lstart, lcnt, ltype,
                                                tree_value(s), true, use_ssa);
         const uint32_t saved_hint = ctx->agg_width_hint;
         if (tree_kind(vtgt) == T_ARRAY_SLICE) {
            tree_t srng = tree_range(vtgt, 0);
            int64_t sl = 0, sr = 0;
            range_kind_t sdir = RANGE_TO;
            bool s_dn = false;
            uint32_t s_dw = 0;
            tree_t s_lb = NULL;
            int64_t s_lo = 0;
            if (vc_eval_range(ctx, srng, &sl, &sr, &sdir)) {
               int64_t slen = (sdir == RANGE_TO)
                  ? (sr - sl + 1) : (sl - sr + 1);
               if (slen > 0 && slen <= 1024)
                  ctx->agg_width_hint = (uint32_t)slen;
            }
            else if (vc_eval_const_range_width(ctx, srng, &s_dn, &s_dw,
                                               &s_lb, &s_lo)
                     && s_dw > 0 && s_dw <= 1024) {
               ctx->agg_width_hint = s_dw;
            }
         }
         else if (lcnt == 1) {
            if (ctx->vars.items[lstart].ti.is_vector)
               ctx->agg_width_hint = ctx->vars.items[lstart].ti.width;
         }
         else if (tree_kind(vtgt) == T_REF) {
            vc_var_t *vv = vc_find_var(ctx, tree_ref(vtgt));
            if (vv != NULL && vv->ti.is_vector)
               ctx->agg_width_hint = vv->ti.width;
         }
         int32_t rhs = vc_lower_expr(ctx, tree_value(s), use_ssa);
         ctx->agg_width_hint = saved_hint;
         if (rhs < 0)
            return false;
         if (tree_kind(vtgt) == T_ARRAY_SLICE) {
            int64_t sl = 0, sr = 0;
            range_kind_t sdir = RANGE_TO;
            if (vc_eval_range(ctx, tree_range(vtgt, 0), &sl, &sr, &sdir)) {
               int64_t slen = (sdir == RANGE_TO) ? (sr - sl + 1) : (sl - sr + 1);
               if (slen == 0)
                  return true;   // null slice var assign is a no-op
            }
         }
         int64_t ci = 0;
         const bool have_ci = (tree_kind(vtgt) == T_REF
                               && vc_eval_const_int(ctx, tree_value(s), &ci));
         if (!vc_lower_target_assign(ctx, vtgt, rhs, true, use_ssa))
            return false;
         if (have_ci) {
            vc_var_t *vv = vc_find_var(ctx, tree_ref(vtgt));
            if (vv != NULL) {
               vv->is_const_int = true;
               vv->const_ival = ci;
            }
         }
         return true;
      }

   case T_IF:
      {
         const unsigned nv = ctx->vars.count;
         const int nconds = tree_conds(s);
         const bool in_fn = (ctx->cur_frame != NULL);

         int32_t *base_v = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
         bool *base_is_ci = xcalloc_array(MAX(1u, nv), sizeof(bool));
         int64_t *base_ci = xcalloc_array(MAX(1u, nv), sizeof(int64_t));
         for (unsigned i = 0; i < nv; i++) {
            base_v[i] = ctx->vars.items[i].cur_v;
            base_is_ci[i] = ctx->vars.items[i].is_const_int;
            base_ci[i] = ctx->vars.items[i].const_ival;
         }

         const int32_t base_ret_v = in_fn ? ctx->cur_frame->ret_v : -1;
         const bool base_has_ret = in_fn ? ctx->cur_frame->has_ret : false;
         const int32_t base_ret_g = in_fn ? ctx->cur_frame->ret_guard : -1;
         int32_t *base_ret_l = NULL;
         if (in_fn && ctx->cur_frame->ret_nleaves > 0 && ctx->cur_frame->ret_leaves != NULL) {
            const uint32_t rnl = ctx->cur_frame->ret_nleaves;
            base_ret_l = xmalloc_array(rnl, sizeof(int32_t));
            memcpy(base_ret_l, ctx->cur_frame->ret_leaves, rnl * sizeof(int32_t));
         }

         int32_t *conds = xmalloc_array(nconds, sizeof(int32_t));
         vc_sig_delta_list_t *br_deltas = in_fn ? NULL
            : xcalloc_array(nconds, sizeof(vc_sig_delta_list_t));
         int32_t *touched_sigs = NULL;
         unsigned n_touched = 0, c_touched = 0;
         const uint32_t if_touch_epoch = in_fn ? 0u : ++ctx->sig_touch_cur;
         const unsigned sig_u_base = ctx->sig_undo.count;
         const unsigned sig_w_base = ctx->sig_wr_log.count;
         if (!in_fn)
            ctx->sig_undo_depth++;
         int32_t **br_v = xcalloc_array(nconds, sizeof(int32_t *));
         int32_t *br_ret = in_fn ? xmalloc_array(nconds, sizeof(int32_t)) : NULL;
         int32_t **br_ret_l = (in_fn && ctx->cur_frame->ret_nleaves > 0)
            ? xcalloc_array(nconds, sizeof(int32_t *)) : NULL;
         bool *br_has_ret = in_fn ? xcalloc_array(nconds, sizeof(bool)) : NULL;
         int32_t *br_ret_g = in_fn ? xmalloc_array(nconds, sizeof(int32_t)) : NULL;
         int32_t *br_exit = xmalloc_array(nconds, sizeof(int32_t));
         int32_t base_lexit[16], base_lnext[16];
         int32_t (*br_lexit)[16] = NULL;
         int32_t (*br_lnext)[16] = NULL;
         const unsigned ldepth = ctx->loop_depth;
         if (ldepth > 0) {
            for (unsigned li = 0; li < ldepth; li++) {
               base_lexit[li] = ctx->loop_stack[li].exit_v;
               base_lnext[li] = ctx->loop_stack[li].next_v;
            }
            br_lexit = xmalloc_array(nconds, sizeof(*br_lexit));
            br_lnext = xmalloc_array(nconds, sizeof(*br_lnext));
         }
         const int32_t base_exit = ctx->loop_exit_v;
         bool has_else = false;

         const int32_t saved_pc = ctx->path_cond;
         int32_t not_prev = -1;
         unsigned mw_base = ctx->pending_memwrs.count;
         unsigned *mw_lo = xcalloc_array(nconds, sizeof(unsigned));
         unsigned *mw_hi = xcalloc_array(nconds, sizeof(unsigned));

         int eff_n = 0;
         for (int c = 0; c < nconds; c++) {
            tree_t ce = tree_cond(s, c);
            if (tree_has_value(ce)) {
               bool cb = false;
               if (vc_eval_const_bool(ctx, tree_value(ce), &cb)) {
                  if (!cb)
                     continue;   // dead branch: never lower!
                  conds[eff_n] = -1;
                  has_else = true;
               }
               else {
                  conds[eff_n] = vc_lower_expr(ctx, tree_value(ce), use_ssa);
                  if (conds[eff_n] < 0) {
                     ctx->path_cond = saved_pc;
                     goto if_fail;
                  }
                  conds[eff_n] = vc_coerce_bool1(ctx, conds[eff_n]);
                  if (!ctx->r->verts.items[conds[eff_n]].is_two_state)
                     conds[eff_n] = vc_unary(ctx->r, CORE_OP_COERCE_2S,
                                             1, false, true, conds[eff_n]);
               }
            }
            else {
               conds[eff_n] = -1;
               has_else = true;
            }
            const unsigned br_u_lo = ctx->sig_undo.count;
            const unsigned br_w_lo = ctx->sig_wr_log.count;
            if (in_fn) {
               ctx->cur_frame->has_ret = base_has_ret;
               ctx->cur_frame->ret_v = base_ret_v;
               ctx->cur_frame->ret_guard = base_ret_g;
               if (base_ret_l != NULL)
                  memcpy(ctx->cur_frame->ret_leaves, base_ret_l,
                         ctx->cur_frame->ret_nleaves * sizeof(int32_t));
            }
            for (unsigned i = 0; i < nv; i++) {
               ctx->vars.items[i].cur_v = base_v[i];
               ctx->vars.items[i].is_const_int = base_is_ci[i];
               ctx->vars.items[i].const_ival = base_ci[i];
            }

            int32_t act = -1;
            if (not_prev >= 0 && conds[eff_n] >= 0) {
               act = vc_binary(ctx->r, CORE_OP_AND, 1, false,
                               (ctx->r->verts.items[not_prev].is_two_state != 0)
                               && (ctx->r->verts.items[conds[eff_n]].is_two_state != 0),
                               not_prev, conds[eff_n]);
            }
            else {
               act = conds[eff_n] >= 0 ? conds[eff_n] : not_prev;
            }
            if (saved_pc >= 0 && act >= 0) {
               ctx->path_cond = vc_binary(
                  ctx->r, CORE_OP_AND, 1, false,
                  (ctx->r->verts.items[saved_pc].is_two_state != 0)
                  && (ctx->r->verts.items[act].is_two_state != 0),
                  saved_pc, act);
            }
            else {
               ctx->path_cond = act >= 0 ? act : saved_pc;
            }

            ctx->loop_exit_v = base_exit;
            for (unsigned li = 0; li < ldepth; li++) {
               ctx->loop_stack[li].exit_v = base_lexit[li];
               ctx->loop_stack[li].next_v = base_lnext[li];
            }
            mw_lo[eff_n] = ctx->pending_memwrs.count;
            const bool ok_br = vc_lower_stmt_list(ctx, ce, 0, tree_stmts(ce), use_ssa);
            ctx->path_cond = saved_pc;
            if (!ok_br)
               goto if_fail;
            mw_hi[eff_n] = ctx->pending_memwrs.count;
            br_exit[eff_n] = ctx->loop_exit_v;
            if (ldepth > 0) {
               for (unsigned li = 0; li < ldepth; li++) {
                  br_lexit[eff_n][li] = ctx->loop_stack[li].exit_v;
                  br_lnext[eff_n][li] = ctx->loop_stack[li].next_v;
               }
            }

            if (conds[eff_n] >= 0) {
               int32_t nc = vc_unary(ctx->r, CORE_OP_LNOT, 1, false,
                                     ctx->r->verts.items[conds[eff_n]].is_two_state != 0,
                                     conds[eff_n]);
               not_prev = (not_prev < 0) ? nc
                  : vc_binary(ctx->r, CORE_OP_AND, 1, false,
                              (ctx->r->verts.items[not_prev].is_two_state != 0)
                              && (ctx->r->verts.items[nc].is_two_state != 0),
                              not_prev, nc);
            }

            if (!in_fn) {
               vc_sig_collect_branch(ctx, br_u_lo, br_w_lo, &br_deltas[eff_n],
                                     &touched_sigs, &n_touched, &c_touched,
                                     if_touch_epoch);
            }
            else {
               br_ret[eff_n] = ctx->cur_frame->ret_v;
               br_has_ret[eff_n] = ctx->cur_frame->has_ret;
               br_ret_g[eff_n] = ctx->cur_frame->ret_guard;
               if (br_ret_l != NULL && ctx->cur_frame->has_ret) {
                  const uint32_t rnl = ctx->cur_frame->ret_nleaves;
                  br_ret_l[eff_n] = xmalloc_array(rnl, sizeof(int32_t));
                  memcpy(br_ret_l[eff_n], ctx->cur_frame->ret_leaves,
                         rnl * sizeof(int32_t));
               }
            }
            br_v[eff_n] = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
            for (unsigned i = 0; i < nv; i++)
               br_v[eff_n][i] = ctx->vars.items[i].cur_v;
            eff_n++;
            if (has_else)
               break;
         }

         if (!in_fn)
            ctx->sig_undo_depth--;

         if (eff_n == 0) {
            if (in_fn) {
               ctx->cur_frame->has_ret = base_has_ret;
               ctx->cur_frame->ret_v = base_ret_v;
               ctx->cur_frame->ret_guard = base_ret_g;
               if (base_ret_l != NULL)
                  memcpy(ctx->cur_frame->ret_leaves, base_ret_l,
                         ctx->cur_frame->ret_nleaves * sizeof(int32_t));
            }
            for (unsigned i = 0; i < nv; i++) {
               ctx->vars.items[i].cur_v = base_v[i];
               ctx->vars.items[i].is_const_int = base_is_ci[i];
               ctx->vars.items[i].const_ival = base_ci[i];
            }
            ctx->loop_exit_v = base_exit;
            for (unsigned li = 0; li < ldepth; li++) {
               ctx->loop_stack[li].exit_v = base_lexit[li];
               ctx->loop_stack[li].next_v = base_lnext[li];
            }
            goto if_done;
         }

         if (!in_fn) {
            for (unsigned ti = 0; ti < n_touched; ti++) {
               const int32_t i = touched_sigs[ti];
               const vc_sig_t *sg = &(ctx->sigs.items[i]);
               const int32_t bv = ctx->sig_val[i];
               const vc_sig_delta_t *ed = has_else
                  ? vc_find_sig_delta(&br_deltas[eff_n - 1], i) : NULL;
               int32_t cur = has_else ? (ed ? ed->val : bv) : bv;
               if (cur < 0)
                  cur = vc_net_rd(ctx->r, sg->net_id);
               for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
                  const vc_sig_delta_t *cd = vc_find_sig_delta(&br_deltas[c], i);
                  int32_t tv = cd ? cd->val : bv;
                  if (tv < 0)
                     tv = (bv >= 0) ? bv : vc_net_rd(ctx->r, sg->net_id);
                  if (tv != cur) {
                     const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                        && (ctx->r->verts.items[cur].is_two_state != 0);
                     cur = vc_mux(ctx->r, conds[c], tv, cur, sg->ti.width,
                                  sg->ti.is_signed, ts);
                  }
               }
               uint32_t m_lo = sg->ti.width, m_hi = 0;
               bool m_wh = false;
               for (int c = 0; c < eff_n; c++) {
                  const vc_sig_delta_t *cd = vc_find_sig_delta(&br_deltas[c], i);
                  if (cd != NULL) {
                     if (cd->whole) m_wh = true;
                     if (cd->lo < m_lo) m_lo = cd->lo;
                     if (cd->hi > m_hi) m_hi = cd->hi;
                  }
               }
               vc_sig_undo_save(ctx, i);
               ctx->sig_val[i] = cur;
               vc_note_sig_write_range(ctx, i, m_lo, m_hi, m_wh);
            }
         }
         else if (br_ret_l != NULL) {
            const uint32_t rnl = ctx->cur_frame->ret_nleaves;
            bool any_ret = (has_else && br_has_ret[eff_n - 1]);
            for (int c = 0; c < eff_n; c++)
               if (br_has_ret[c]) any_ret = true;
            if (any_ret) {
               for (uint32_t k = 0; k < rnl; k++) {
                  int32_t cur_rk = (has_else && br_has_ret[eff_n - 1])
                     ? br_ret_l[eff_n - 1][k] : ctx->cur_frame->ret_leaves[k];
                  for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
                     if (!br_has_ret[c])
                        continue;
                     int32_t tv = br_ret_l[c][k];
                     if (cur_rk < 0)
                        cur_rk = tv;
                     else if (tv >= 0 && tv != cur_rk) {
                        const uint32_t rw = ctx->r->verts.items[tv].width;
                        const bool rsgn = ctx->r->verts.items[tv].is_signed != 0;
                        int32_t fr = vc_resize(ctx->r, cur_rk, rw, rsgn);
                        const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                           && (ctx->r->verts.items[fr].is_two_state != 0);
                        cur_rk = vc_mux(ctx->r, conds[c], tv, fr, rw, rsgn, ts);
                     }
                  }
                  ctx->cur_frame->ret_leaves[k] = cur_rk;
               }
               ctx->cur_frame->has_ret = true;
            }
         }
         else {
            int32_t cur_ret = has_else && br_has_ret[eff_n - 1]
               ? br_ret[eff_n - 1] : -1;
            bool any_ret = (cur_ret >= 0);
            for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
               if (br_has_ret[c]) {
                  if (cur_ret < 0) {
                     cur_ret = br_ret[c];
                     any_ret = true;
                  }
                  else {
                     const uint32_t rw = ctx->r->verts.items[br_ret[c]].width;
                     const bool rsgn = ctx->r->verts.items[br_ret[c]].is_signed != 0;
                     int32_t fr = vc_resize(ctx->r, cur_ret, rw, rsgn);
                     const bool ts = (ctx->r->verts.items[br_ret[c]].is_two_state != 0)
                        && (ctx->r->verts.items[fr].is_two_state != 0);
                     cur_ret = vc_mux(ctx->r, conds[c], br_ret[c], fr, rw, rsgn, ts);
                     any_ret = true;
                  }
               }
            }
            if (any_ret) {
               ctx->cur_frame->ret_v = cur_ret;
               ctx->cur_frame->has_ret = true;
            }
         }
         if (in_fn) {
            bool any_rg = (base_ret_g >= 0);
            for (int c = 0; c < eff_n; c++)
               if (br_ret_g[c] >= 0) any_rg = true;
            if (any_rg) {
               int32_t cur_rg = (has_else && br_ret_g[eff_n - 1] >= 0)
                  ? br_ret_g[eff_n - 1]
                  : (has_else ? vc_const_u64(ctx->r, 1, false, true, 0, 0)
                     : (base_ret_g >= 0 ? base_ret_g
                        : vc_const_u64(ctx->r, 1, false, true, 0, 0)));
               for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
                  int32_t trg = (br_ret_g[c] >= 0)
                     ? br_ret_g[c] : vc_const_u64(ctx->r, 1, false, true, 0, 0);
                  if (trg != cur_rg)
                     cur_rg = vc_mux(ctx->r, conds[c], trg, cur_rg, 1, false, true);
               }
               ctx->cur_frame->ret_guard = cur_rg;
            }
            else
               ctx->cur_frame->ret_guard = -1;
         }

         for (unsigned i = 0; i < nv; i++) {
            int32_t cur = has_else ? br_v[eff_n - 1][i] : base_v[i];
            const vc_var_t *vr = &(ctx->vars.items[i]);
            for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
               int32_t tv = br_v[c][i];
               if (tv != cur && tv >= 0 && cur >= 0) {
                  const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                     && (ctx->r->verts.items[cur].is_two_state != 0);
                  cur = vc_mux(ctx->r, conds[c], tv, cur, vr->ti.width,
                               vr->ti.is_signed, ts);
                  ctx->vars.items[i].is_const_int = false;
               }
            }
            ctx->vars.items[i].cur_v = cur;
         }

         if (ldepth > 0) {
            for (unsigned li = 0; li < ldepth; li++) {
               bool any_ex = (base_lexit[li] >= 0);
               bool any_nx = (base_lnext[li] >= 0);
               for (int c = 0; c < eff_n; c++) {
                  if (br_lexit[c][li] >= 0) any_ex = true;
                  if (br_lnext[c][li] >= 0) any_nx = true;
               }
               if (any_ex) {
                  int32_t cur_ex = has_else ? br_lexit[eff_n - 1][li] : base_lexit[li];
                  if (cur_ex < 0)
                     cur_ex = vc_const_u64(ctx->r, 1, false, true, 0, 0);
                  for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
                     int32_t tex = (br_lexit[c][li] >= 0)
                        ? br_lexit[c][li] : vc_const_u64(ctx->r, 1, false, true, 0, 0);
                     if (tex != cur_ex)
                        cur_ex = vc_mux(ctx->r, conds[c], tex, cur_ex, 1, false, true);
                  }
                  ctx->loop_stack[li].exit_v = cur_ex;
               }
               else
                  ctx->loop_stack[li].exit_v = -1;

               if (any_nx) {
                  int32_t cur_nx = has_else ? br_lnext[eff_n - 1][li] : base_lnext[li];
                  if (cur_nx < 0)
                     cur_nx = vc_const_u64(ctx->r, 1, false, true, 0, 0);
                  for (int c = (has_else ? eff_n - 2 : eff_n - 1); c >= 0; c--) {
                     int32_t tnx = (br_lnext[c][li] >= 0)
                        ? br_lnext[c][li] : vc_const_u64(ctx->r, 1, false, true, 0, 0);
                     if (tnx != cur_nx)
                        cur_nx = vc_mux(ctx->r, conds[c], tnx, cur_nx, 1, false, true);
                  }
                  ctx->loop_stack[li].next_v = cur_nx;
               }
               else
                  ctx->loop_stack[li].next_v = -1;
            }
            ctx->loop_exit_v = ctx->loop_stack[ldepth - 1].exit_v;
         }
         free(br_lexit);
         free(br_lnext);
         br_lexit = NULL;
         br_lnext = NULL;

         // Guard any clocked memory writes recorded in branches of this T_IF
         if (ctx->pending_memwrs.count > mw_base) {
            int32_t not_prev = -1;
            for (int c = 0; c < eff_n; c++) {
               int32_t br_en = conds[c];
               if (not_prev >= 0) {
                  br_en = (br_en < 0) ? not_prev
                     : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, not_prev, br_en);
               }
               if (br_en >= 0) {
                  for (unsigned k = mw_lo[c]; k < mw_hi[c]; k++) {
                     vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
                     mw->en_v = (mw->en_v < 0) ? br_en
                        : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, br_en, mw->en_v);
                  }
               }
               if (conds[c] >= 0) {
                  int32_t nc = vc_unary(ctx->r, CORE_OP_LNOT, 1, false, true, conds[c]);
                  not_prev = (not_prev < 0) ? nc
                     : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, not_prev, nc);
               }
            }
         }
      if_done:
         free(mw_lo); free(mw_hi);

         for (int c = 0; c < eff_n; c++) {
            if (!in_fn)
               ACLEAR(br_deltas[c]);
            else if (br_ret_l != NULL)
               free(br_ret_l[c]);
            free(br_v[c]);
         }
         free(conds); free(br_deltas); free(touched_sigs);
         free(br_v); free(br_ret); free(br_ret_l); free(br_has_ret); free(br_ret_g);
         free(base_ret_l); free(br_exit);
         free(br_lexit); free(br_lnext);
         free(base_v); free(base_is_ci); free(base_ci);
         return true;

      if_fail:
         if (!in_fn) {
            ctx->sig_undo_depth--;
            ctx->sig_wr_log.count = sig_w_base;
            vc_sig_undo_rollback(ctx, sig_u_base);
         }
         free(mw_lo); free(mw_hi);
         for (int c = 0; c < nconds; c++) {
            if (!in_fn)
               ACLEAR(br_deltas[c]);
            else if (br_ret_l != NULL)
               free(br_ret_l[c]);
            free(br_v[c]);
         }
         free(conds); free(br_deltas); free(touched_sigs);
         free(br_v); free(br_ret); free(br_ret_l); free(br_has_ret); free(br_ret_g);
         free(base_ret_l); free(br_exit);
         free(br_lexit); free(br_lnext);
         free(base_v); free(base_is_ci); free(base_ci);
         return false;
      }

   case T_CASE:
   case T_MATCH_CASE:
      {
         const bool is_match = (tree_kind(s) == T_MATCH_CASE);
         int32_t sel = vc_lower_expr(ctx, tree_value(s), use_ssa);
         if (sel < 0)
            return false;
         const uint32_t sel_w = ctx->r->verts.items[sel].width;
         const unsigned nv = ctx->vars.count;
         const int nalts = tree_stmts(s);
         const bool in_fn = (ctx->cur_frame != NULL);

         int32_t *base_v = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
         bool *base_is_ci = xcalloc_array(MAX(1u, nv), sizeof(bool));
         int64_t *base_ci = xcalloc_array(MAX(1u, nv), sizeof(int64_t));
         for (unsigned i = 0; i < nv; i++) {
            base_v[i] = ctx->vars.items[i].cur_v;
            base_is_ci[i] = ctx->vars.items[i].is_const_int;
            base_ci[i] = ctx->vars.items[i].const_ival;
         }

         const int32_t base_ret_v = in_fn ? ctx->cur_frame->ret_v : -1;
         const bool base_has_ret = in_fn ? ctx->cur_frame->has_ret : false;
         const int32_t base_ret_g = in_fn ? ctx->cur_frame->ret_guard : -1;
         int32_t *base_ret_l = NULL;
         if (in_fn && ctx->cur_frame->ret_nleaves > 0 && ctx->cur_frame->ret_leaves != NULL) {
            const uint32_t rnl = ctx->cur_frame->ret_nleaves;
            base_ret_l = xmalloc_array(rnl, sizeof(int32_t));
            memcpy(base_ret_l, ctx->cur_frame->ret_leaves, rnl * sizeof(int32_t));
         }

         int32_t base_lexit[16], base_lnext[16];
         int32_t (*br_lexit)[16] = NULL;
         int32_t (*br_lnext)[16] = NULL;
         const unsigned ldepth = ctx->loop_depth;
         if (ldepth > 0) {
            for (unsigned li = 0; li < ldepth; li++) {
               base_lexit[li] = ctx->loop_stack[li].exit_v;
               base_lnext[li] = ctx->loop_stack[li].next_v;
            }
            br_lexit = xmalloc_array(MAX(1, nalts), sizeof(*br_lexit));
            br_lnext = xmalloc_array(MAX(1, nalts), sizeof(*br_lnext));
         }
         const int32_t base_exit = ctx->loop_exit_v;
         unsigned mw_base = ctx->pending_memwrs.count;
         unsigned *mw_lo = xcalloc_array(MAX(1, nalts), sizeof(unsigned));
         unsigned *mw_hi = xcalloc_array(MAX(1, nalts), sizeof(unsigned));

         int32_t *alt_cond = xmalloc_array(nalts, sizeof(int32_t));
         vc_sig_delta_list_t *br_deltas = in_fn ? NULL
            : xcalloc_array(MAX(1, nalts), sizeof(vc_sig_delta_list_t));
         int32_t *touched_sigs = NULL;
         unsigned n_touched = 0, c_touched = 0;
         const uint32_t case_touch_epoch = in_fn ? 0u : ++ctx->sig_touch_cur;
         const unsigned sig_u_base = ctx->sig_undo.count;
         const unsigned sig_w_base = ctx->sig_wr_log.count;
         if (!in_fn)
            ctx->sig_undo_depth++;
         int32_t **br_v = xcalloc_array(nalts, sizeof(int32_t *));
         int32_t *br_ret = in_fn ? xmalloc_array(nalts, sizeof(int32_t)) : NULL;
         int32_t **br_ret_l = (in_fn && ctx->cur_frame->ret_nleaves > 0)
            ? xcalloc_array(nalts, sizeof(int32_t *)) : NULL;
         bool *br_has_ret = in_fn ? xcalloc_array(nalts, sizeof(bool)) : NULL;
         int32_t *br_ret_g = in_fn ? xmalloc_array(nalts, sizeof(int32_t)) : NULL;
         const int32_t saved_pc = ctx->path_cond;
         int others_idx = -1;

         // Track exhaustive coverage for bounded integer subtypes
         bool track_exh = false;
         int64_t exh_lo = 0, exh_hi = 0;
         uint64_t exh_cov[64];
         uint64_t exh_span = 0;
         {
            type_t sel_t = tree_type(tree_value(s));
            if (sel_t != NULL && type_is_integer(sel_t) && !is_match) {
               range_kind_t sdir = RANGE_TO;
               if (vc_eval_range(ctx, range_of(sel_t, 0), &exh_lo, &exh_hi, &sdir)) {
                  if (sdir == RANGE_DOWNTO) { int64_t t = exh_lo; exh_lo = exh_hi; exh_hi = t; }
                  int64_t diff = 0;
                  if (exh_hi >= exh_lo
                      && !__builtin_sub_overflow(exh_hi, exh_lo, &diff)
                      && diff < 4096) {
                     exh_span = (uint64_t)diff + 1u;
                     memset(exh_cov, 0, sizeof(exh_cov));
                     track_exh = true;
                  }
               }
            }
         }

         for (int a = 0; a < nalts; a++) {
            tree_t alt = tree_stmt(s, a);
            const int nch = tree_choices(alt);
            int32_t cond = -1;
            bool is_others = (nch == 0);
            for (int k = 0; k < nch; k++) {
               tree_t ch = tree_choice(alt, k);
               if (tree_ranges(ch) > 0) {
                  tree_t rng = tree_range(ch, 0);
                  int64_t lo = 0, hi = 0;
                  range_kind_t cdir = RANGE_TO;
                  if (!vc_eval_range(ctx, rng, &lo, &hi, &cdir))
                     goto case_fail;
                  if (cdir == RANGE_DOWNTO) { int64_t t = lo; lo = hi; hi = t; }
                  if (lo > hi) {
                     // Null range covers nothing
                     int32_t f_v = vc_const_u64(ctx->r, 1, false, true, 0, 0);
                     cond = (cond < 0) ? f_v : vc_binary(ctx->r, CORE_OP_OR, 1,
                                                         false, true, cond, f_v);
                     continue;
                  }
                  if (track_exh) {
                     int64_t cl = MAX(lo, exh_lo);
                     int64_t ch_hi = MIN(hi, exh_hi);
                     for (int64_t v = cl; v <= ch_hi; v++) {
                        uint64_t bi = (uint64_t)(v - exh_lo);
                        exh_cov[bi >> 6] |= (1ULL << (bi & 63u));
                     }
                  }
                  const bool sgn = ctx->r->verts.items[sel].is_signed != 0;
                  int32_t lo_v = vc_const_u64(ctx->r, sel_w, sgn, true, (uint64_t)lo, 0);
                  int32_t hi_v = vc_const_u64(ctx->r, sel_w, sgn, true, (uint64_t)hi, 0);
                  int32_t ge = vc_binary(ctx->r, CORE_OP_GE, 1, sgn, true, sel, lo_v);
                  int32_t le = vc_binary(ctx->r, CORE_OP_LE, 1, sgn, true, sel, hi_v);
                  int32_t inr = vc_binary(ctx->r, CORE_OP_AND, 1, false, true, ge, le);
                  cond = (cond < 0) ? inr : vc_binary(ctx->r, CORE_OP_OR, 1,
                                                      false, true, cond, inr);
               }
               else if (tree_has_name(ch)) {
                  int32_t eq = -1;
                  if (track_exh) {
                     int64_t cval = 0;
                     if (vc_eval_const_int(ctx, tree_name(ch), &cval)) {
                        if (cval >= exh_lo && cval <= exh_hi) {
                           uint64_t bi = (uint64_t)(cval - exh_lo);
                           exh_cov[bi >> 6] |= (1ULL << (bi & 63u));
                        }
                     }
                     else
                        track_exh = false;
                  }
                  const uint32_t nw = core_nwords(sel_w);
                  if (is_match && nw <= 8) {
                     uint64_t pa[8], mw[8];
                     if (vc_parse_std_match_const(tree_name(ch), sel_w,
                                                  pa, mw, nw)) {
                        int32_t m_v = vc_const_words(ctx->r, sel_w, false, true,
                                                     mw, NULL, nw);
                        int32_t p_v = vc_const_words(ctx->r, sel_w, false, true,
                                                     pa, NULL, nw);
                        int32_t masked = vc_binary(
                           ctx->r, CORE_OP_AND, sel_w, false,
                           ctx->r->verts.items[sel].is_two_state != 0,
                           sel, m_v);
                        eq = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true,
                                       masked, p_v);
                     }
                  }
                  if (eq < 0) {
                     int32_t cv = vc_lower_expr(ctx, tree_name(ch), false);
                     if (cv < 0)
                        goto case_fail;
                     cv = vc_resize(ctx->r, cv, sel_w, false);
                     eq = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true,
                                    sel, cv);
                  }
                  cond = (cond < 0) ? eq : vc_binary(ctx->r, CORE_OP_OR, 1,
                                                     false, true, cond, eq);
               }
               else {
                  is_others = true;
                  others_idx = a;
                  break;
               }
            }
            if (is_others)
               others_idx = a;
            alt_cond[a] = is_others ? -1 : cond;

            const unsigned br_u_lo = ctx->sig_undo.count;
            const unsigned br_w_lo = ctx->sig_wr_log.count;
            if (in_fn) {
               ctx->cur_frame->has_ret = base_has_ret;
               ctx->cur_frame->ret_v = base_ret_v;
               ctx->cur_frame->ret_guard = base_ret_g;
               if (base_ret_l != NULL)
                  memcpy(ctx->cur_frame->ret_leaves, base_ret_l,
                         ctx->cur_frame->ret_nleaves * sizeof(int32_t));
            }
            for (unsigned i = 0; i < nv; i++) {
               ctx->vars.items[i].cur_v = base_v[i];
               ctx->vars.items[i].is_const_int = base_is_ci[i];
               ctx->vars.items[i].const_ival = base_ci[i];
            }
            ctx->loop_exit_v = base_exit;
            for (unsigned li = 0; li < ldepth; li++) {
               ctx->loop_stack[li].exit_v = base_lexit[li];
               ctx->loop_stack[li].next_v = base_lnext[li];
            }

            if (alt_cond[a] >= 0) {
               ctx->path_cond = (saved_pc >= 0)
                  ? vc_binary(ctx->r, CORE_OP_AND, 1, false,
                              (ctx->r->verts.items[saved_pc].is_two_state != 0)
                              && (ctx->r->verts.items[alt_cond[a]].is_two_state != 0),
                              saved_pc, alt_cond[a])
                  : alt_cond[a];
            }
            else {
               ctx->path_cond = saved_pc;
            }
            mw_lo[a] = ctx->pending_memwrs.count;
            const bool ok_alt = vc_lower_stmt_list(ctx, alt, 0, tree_stmts(alt), use_ssa);
            ctx->path_cond = saved_pc;
            if (!ok_alt)
               goto case_fail;
            mw_hi[a] = ctx->pending_memwrs.count;
            if (ldepth > 0) {
               for (unsigned li = 0; li < ldepth; li++) {
                  br_lexit[a][li] = ctx->loop_stack[li].exit_v;
                  br_lnext[a][li] = ctx->loop_stack[li].next_v;
               }
            }

            if (!in_fn) {
               vc_sig_collect_branch(ctx, br_u_lo, br_w_lo, &br_deltas[a],
                                     &touched_sigs, &n_touched, &c_touched,
                                     case_touch_epoch);
            }
            else {
               br_ret[a] = ctx->cur_frame->ret_v;
               br_has_ret[a] = ctx->cur_frame->has_ret;
               br_ret_g[a] = ctx->cur_frame->ret_guard;
               if (br_ret_l != NULL && ctx->cur_frame->has_ret) {
                  const uint32_t rnl = ctx->cur_frame->ret_nleaves;
                  br_ret_l[a] = xmalloc_array(rnl, sizeof(int32_t));
                  memcpy(br_ret_l[a], ctx->cur_frame->ret_leaves, rnl * sizeof(int32_t));
               }
            }
            br_v[a] = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
            for (unsigned i = 0; i < nv; i++)
               br_v[a][i] = ctx->vars.items[i].cur_v;
         }

         if (!in_fn)
            ctx->sig_undo_depth--;

         if (others_idx < 0 && track_exh && exh_span > 0 && nalts > 0) {
            bool all_cov = true;
            const uint64_t full_w = exh_span >> 6;
            for (uint64_t wi = 0; wi < full_w; wi++) {
               if (exh_cov[wi] != UINT64_MAX) { all_cov = false; break; }
            }
            const uint64_t rem = exh_span & 63u;
            if (all_cov && rem > 0) {
               const uint64_t mask = (1ULL << rem) - 1ULL;
               if ((exh_cov[full_w] & mask) != mask)
                  all_cov = false;
            }
            if (all_cov)
               others_idx = nalts - 1;
         }

         if (!in_fn) {
            for (unsigned ti = 0; ti < n_touched; ti++) {
               const int32_t i = touched_sigs[ti];
               const vc_sig_t *sg = &(ctx->sigs.items[i]);
               const int32_t bv = ctx->sig_val[i];
               const vc_sig_delta_t *od = (others_idx >= 0)
                  ? vc_find_sig_delta(&br_deltas[others_idx], i) : NULL;
               int32_t cur = od ? od->val : bv;
               if (cur < 0)
                  cur = vc_net_rd(ctx->r, sg->net_id);
               for (int a = nalts - 1; a >= 0; a--) {
                  if (a == others_idx || alt_cond[a] < 0)
                     continue;
                  const vc_sig_delta_t *ad = vc_find_sig_delta(&br_deltas[a], i);
                  int32_t tv = ad ? ad->val : bv;
                  if (tv < 0)
                     tv = (bv >= 0) ? bv : vc_net_rd(ctx->r, sg->net_id);
                  if (tv != cur) {
                     const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                        && (ctx->r->verts.items[cur].is_two_state != 0);
                     cur = vc_mux(ctx->r, alt_cond[a], tv, cur, sg->ti.width,
                                  sg->ti.is_signed, ts);
                  }
               }
               uint32_t m_lo = sg->ti.width, m_hi = 0;
               bool m_wh = false;
               for (int a = 0; a < nalts; a++) {
                  const vc_sig_delta_t *ad = vc_find_sig_delta(&br_deltas[a], i);
                  if (ad != NULL) {
                     if (ad->whole) m_wh = true;
                     if (ad->lo < m_lo) m_lo = ad->lo;
                     if (ad->hi > m_hi) m_hi = ad->hi;
                  }
               }
               vc_sig_undo_save(ctx, i);
               ctx->sig_val[i] = cur;
               vc_note_sig_write_range(ctx, i, m_lo, m_hi, m_wh);
            }
         }
         else if (br_ret_l != NULL) {
            const uint32_t rnl = ctx->cur_frame->ret_nleaves;
            bool any_ret = (others_idx >= 0 && br_has_ret[others_idx]);
            for (int a = 0; a < nalts; a++)
               if (br_has_ret[a]) any_ret = true;
            if (any_ret) {
               for (uint32_t k = 0; k < rnl; k++) {
                  int32_t cur_rk = (others_idx >= 0 && br_has_ret[others_idx])
                     ? br_ret_l[others_idx][k] : ctx->cur_frame->ret_leaves[k];
                  for (int a = nalts - 1; a >= 0; a--) {
                     if (a == others_idx || alt_cond[a] < 0 || !br_has_ret[a])
                        continue;
                     int32_t tv = br_ret_l[a][k];
                     if (cur_rk < 0)
                        cur_rk = tv;
                     else if (tv >= 0 && tv != cur_rk) {
                        const uint32_t rw = ctx->r->verts.items[tv].width;
                        const bool rsgn = ctx->r->verts.items[tv].is_signed != 0;
                        int32_t fr = vc_resize(ctx->r, cur_rk, rw, rsgn);
                        const bool ts = (ctx->r->verts.items[tv].is_two_state != 0)
                           && (ctx->r->verts.items[fr].is_two_state != 0);
                        cur_rk = vc_mux(ctx->r, alt_cond[a], tv, fr, rw, rsgn, ts);
                     }
                  }
                  ctx->cur_frame->ret_leaves[k] = cur_rk;
               }
               ctx->cur_frame->has_ret = true;
            }
         }
         else {
            int32_t cur_ret = (others_idx >= 0 && br_has_ret[others_idx])
               ? br_ret[others_idx] : -1;
            bool any_ret = (cur_ret >= 0);
            for (int a = nalts - 1; a >= 0; a--) {
               if (a == others_idx || alt_cond[a] < 0 || !br_has_ret[a])
                  continue;
               if (cur_ret < 0) {
                  cur_ret = br_ret[a];
                  any_ret = true;
               }
               else {
                  const uint32_t rw = ctx->r->verts.items[br_ret[a]].width;
                  const bool rsgn = ctx->r->verts.items[br_ret[a]].is_signed != 0;
                  int32_t fr = vc_resize(ctx->r, cur_ret, rw, rsgn);
                  const bool ts = (ctx->r->verts.items[br_ret[a]].is_two_state != 0)
                     && (ctx->r->verts.items[fr].is_two_state != 0);
                  cur_ret = vc_mux(ctx->r, alt_cond[a], br_ret[a], fr, rw, rsgn, ts);
                  any_ret = true;
               }
            }
            if (any_ret) {
               ctx->cur_frame->ret_v = cur_ret;
               ctx->cur_frame->has_ret = true;
            }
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
                  ctx->vars.items[i].is_const_int = false;
               }
            }
            ctx->vars.items[i].cur_v = cur;
         }

         if (in_fn) {
            bool any_rg = (base_ret_g >= 0);
            for (int a = 0; a < nalts; a++)
               if (br_ret_g[a] >= 0) any_rg = true;
            if (any_rg) {
               int32_t cur_rg = (others_idx >= 0 && br_ret_g[others_idx] >= 0)
                  ? br_ret_g[others_idx]
                  : (others_idx >= 0 ? vc_const_u64(ctx->r, 1, false, true, 0, 0)
                     : (base_ret_g >= 0 ? base_ret_g
                        : vc_const_u64(ctx->r, 1, false, true, 0, 0)));
               for (int a = nalts - 1; a >= 0; a--) {
                  if (a == others_idx || alt_cond[a] < 0)
                     continue;
                  int32_t trg = (br_ret_g[a] >= 0)
                     ? br_ret_g[a] : vc_const_u64(ctx->r, 1, false, true, 0, 0);
                  if (trg != cur_rg)
                     cur_rg = vc_mux(ctx->r, alt_cond[a], trg, cur_rg, 1, false, true);
               }
               ctx->cur_frame->ret_guard = cur_rg;
            }
            else
               ctx->cur_frame->ret_guard = -1;
         }

         if (ldepth > 0) {
            for (unsigned li = 0; li < ldepth; li++) {
               bool any_ex = (base_lexit[li] >= 0);
               bool any_nx = (base_lnext[li] >= 0);
               for (int a = 0; a < nalts; a++) {
                  if (br_lexit[a][li] >= 0) any_ex = true;
                  if (br_lnext[a][li] >= 0) any_nx = true;
               }
               if (any_ex) {
                  int32_t cur_ex = (others_idx >= 0) ? br_lexit[others_idx][li] : base_lexit[li];
                  if (cur_ex < 0)
                     cur_ex = vc_const_u64(ctx->r, 1, false, true, 0, 0);
                  for (int a = nalts - 1; a >= 0; a--) {
                     if (a == others_idx || alt_cond[a] < 0)
                        continue;
                     int32_t tex = (br_lexit[a][li] >= 0)
                        ? br_lexit[a][li] : vc_const_u64(ctx->r, 1, false, true, 0, 0);
                     if (tex != cur_ex)
                        cur_ex = vc_mux(ctx->r, alt_cond[a], tex, cur_ex, 1, false, true);
                  }
                  ctx->loop_stack[li].exit_v = cur_ex;
               }
               else
                  ctx->loop_stack[li].exit_v = -1;

               if (any_nx) {
                  int32_t cur_nx = (others_idx >= 0) ? br_lnext[others_idx][li] : base_lnext[li];
                  if (cur_nx < 0)
                     cur_nx = vc_const_u64(ctx->r, 1, false, true, 0, 0);
                  for (int a = nalts - 1; a >= 0; a--) {
                     if (a == others_idx || alt_cond[a] < 0)
                        continue;
                     int32_t tnx = (br_lnext[a][li] >= 0)
                        ? br_lnext[a][li] : vc_const_u64(ctx->r, 1, false, true, 0, 0);
                     if (tnx != cur_nx)
                        cur_nx = vc_mux(ctx->r, alt_cond[a], tnx, cur_nx, 1, false, true);
                  }
                  ctx->loop_stack[li].next_v = cur_nx;
               }
               else
                  ctx->loop_stack[li].next_v = -1;
            }
            ctx->loop_exit_v = ctx->loop_stack[ldepth - 1].exit_v;
         }

         if (ctx->pending_memwrs.count > mw_base) {
            int32_t not_named = -1;
            for (int a = 0; a < nalts; a++) {
               if (a == others_idx || alt_cond[a] < 0)
                  continue;
               for (unsigned k = mw_lo[a]; k < mw_hi[a]; k++) {
                  vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
                  mw->en_v = (mw->en_v < 0) ? alt_cond[a]
                     : vc_binary(ctx->r, CORE_OP_AND, 1, false, true,
                                 alt_cond[a], mw->en_v);
               }
               int32_t nc = vc_unary(ctx->r, CORE_OP_LNOT, 1, false, true, alt_cond[a]);
               not_named = (not_named < 0) ? nc
                  : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, not_named, nc);
            }
            if (others_idx >= 0 && not_named >= 0) {
               for (unsigned k = mw_lo[others_idx]; k < mw_hi[others_idx]; k++) {
                  vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
                  mw->en_v = (mw->en_v < 0) ? not_named
                     : vc_binary(ctx->r, CORE_OP_AND, 1, false, true,
                                 not_named, mw->en_v);
               }
            }
         }

         for (int a = 0; a < nalts; a++) {
            if (!in_fn)
               ACLEAR(br_deltas[a]);
            else if (br_ret_l != NULL)
               free(br_ret_l[a]);
            free(br_v[a]);
         }
         free(alt_cond); free(br_deltas); free(touched_sigs);
         free(br_v); free(br_ret); free(br_ret_l); free(br_has_ret); free(br_ret_g);
         free(base_ret_l); free(br_lexit); free(br_lnext); free(mw_lo); free(mw_hi);
         free(base_v); free(base_is_ci); free(base_ci);
         return true;

      case_fail:
         if (!in_fn) {
            ctx->sig_undo_depth--;
            ctx->sig_wr_log.count = sig_w_base;
            vc_sig_undo_rollback(ctx, sig_u_base);
         }
         for (int a = 0; a < nalts; a++) {
            if (!in_fn)
               ACLEAR(br_deltas[a]);
            else if (br_ret_l != NULL)
               free(br_ret_l[a]);
            free(br_v[a]);
         }
         free(alt_cond); free(br_deltas); free(touched_sigs);
         free(br_v); free(br_ret); free(br_ret_l); free(br_has_ret); free(br_ret_g);
         free(base_ret_l); free(br_lexit); free(br_lnext); free(mw_lo); free(mw_hi);
         free(base_v); free(base_is_ci); free(base_ci);
         return vc_fail(ctx, "unsupported case statement");
      }

   default:
      return vc_fail_at(ctx, "unsupported statement kind", s);
   }
}

static bool vc_lower_stmt_list(vc_ctx_t *ctx, tree_t container,
                               int start_idx, int end_idx, bool use_ssa)
{
   for (int i = start_idx; i < end_idx; i++) {
      tree_t s = tree_stmt(container, i);
      if (tree_kind(s) == T_WAIT)
         return vc_fail_at(ctx, "unexpected wait inside statement list", s);
      int32_t skip_v = -1;
      if (ctx->loop_depth > 0) {
         const vc_loop_frame_t *lf = &(ctx->loop_stack[ctx->loop_depth - 1]);
         if (lf->exit_v >= 0 && lf->next_v >= 0)
            skip_v = vc_binary(ctx->r, CORE_OP_OR, 1, false, true,
                               lf->exit_v, lf->next_v);
         else if (lf->exit_v >= 0)
            skip_v = lf->exit_v;
         else if (lf->next_v >= 0)
            skip_v = lf->next_v;
      }
      if (ctx->cur_frame != NULL && ctx->cur_frame->ret_guard >= 0) {
         int32_t rg = ctx->cur_frame->ret_guard;
         skip_v = (skip_v < 0) ? rg
            : vc_binary(ctx->r, CORE_OP_OR, 1, false, true, skip_v, rg);
      }
      if (skip_v < 0) {
         if (!vc_lower_stmt(ctx, s, use_ssa))
            return false;
         continue;
      }
      const core_vert_t *sv = &(ctx->r->verts.items[skip_v]);
      if (sv->op == CORE_OP_CONST && sv->is_two_state
          && (ctx->r->const_a.items[sv->const_off] & 1u) != 0)
         continue;   // statically skipped rest of iteration / returned

      const unsigned nv = ctx->vars.count;
      const bool in_fn = (ctx->cur_frame != NULL);
      const unsigned ns = ctx->sigs.count;
      int32_t *prev_v = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
      int32_t *prev_s = in_fn ? NULL : xmalloc_array(MAX(1u, ns), sizeof(int32_t));
      for (unsigned k = 0; k < nv; k++)
         prev_v[k] = ctx->vars.items[k].cur_v;
      if (!in_fn)
         memcpy(prev_s, ctx->sig_val, ns * sizeof(int32_t));

      int32_t run_v = vc_unary(ctx->r, CORE_OP_LNOT, 1, false,
                               sv->is_two_state != 0, skip_v);
      const int32_t saved_pc = ctx->path_cond;
      ctx->path_cond = (saved_pc >= 0)
         ? vc_binary(ctx->r, CORE_OP_AND, 1, false,
                     (ctx->r->verts.items[saved_pc].is_two_state != 0)
                     && (ctx->r->verts.items[run_v].is_two_state != 0),
                     saved_pc, run_v)
         : run_v;
      const unsigned mw_lo = ctx->pending_memwrs.count;
      const bool ok = vc_lower_stmt(ctx, s, use_ssa);
      ctx->path_cond = saved_pc;
      if (ok) {
         for (unsigned k = mw_lo; k < ctx->pending_memwrs.count; k++) {
            vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
            mw->en_v = (mw->en_v < 0) ? run_v
               : vc_binary(ctx->r, CORE_OP_AND, 1, false, true, run_v, mw->en_v);
         }
         for (unsigned k = 0; k < nv; k++) {
            vc_var_t *vr = &(ctx->vars.items[k]);
            if (vr->cur_v != prev_v[k] && vr->cur_v >= 0 && prev_v[k] >= 0) {
               const bool ts = (ctx->r->verts.items[vr->cur_v].is_two_state != 0)
                  && (ctx->r->verts.items[prev_v[k]].is_two_state != 0);
               vr->cur_v = vc_mux(ctx->r, run_v, vr->cur_v, prev_v[k],
                                  vr->ti.width, vr->ti.is_signed, ts);
               vr->is_const_int = false;
            }
         }
         if (!in_fn) {
            for (unsigned k = 0; k < ns; k++) {
               if (ctx->sig_val[k] != prev_s[k] && ctx->sig_val[k] >= 0) {
                  const vc_sig_t *sg = &(ctx->sigs.items[k]);
                  int32_t pv = (prev_s[k] >= 0)
                     ? prev_s[k] : vc_net_rd(ctx->r, sg->net_id);
                  const bool ts = (ctx->r->verts.items[ctx->sig_val[k]].is_two_state != 0)
                     && (ctx->r->verts.items[pv].is_two_state != 0);
                  vc_sig_undo_save(ctx, (int32_t)k);
                  ctx->sig_val[k] = vc_mux(ctx->r, run_v, ctx->sig_val[k], pv,
                                           sg->ti.width, sg->ti.is_signed, ts);
               }
            }
         }
      }
      free(prev_v);
      free(prev_s);
      if (!ok)
         return false;
   }
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Disjoint Slice Driver Attachment & Final Assembly

static bool vc_attach_comb_driver(vc_ctx_t *ctx, int32_t sidx, int32_t val_v,
                                  uint32_t lo, uint32_t hi, bool is_whole)
{
   vc_sig_t *sg = &(ctx->sigs.items[sidx]);
   const int32_t nid = core_net_find(ctx->r, sg->net_id);
   core_net_t *net = &(ctx->r->nets.items[nid]);

   if (is_whole || (lo == 0 && hi == sg->ti.width)) {
      if (sg->driven_whole || sg->driven_by_ff || sg->has_slice_drv)
         return vc_fail(ctx, "multiple drivers on comb signal");
      sg->driven_whole = true;
      sg->driver_count++;
      net->driver_v = val_v;
      net->flags |= CORE_NET_PROC_COMB;
      return true;
   }

   if (sg->driven_whole || sg->driven_by_ff)
      return vc_fail(ctx, "slice write conflicts with whole driver");

   const uint32_t w = hi - lo;
   // Check disjointness against existing slice_wrs
   for (unsigned k = 0; k < net->slice_wrs.count; k++) {
      const core_slice_wr_t *sw = &(net->slice_wrs.items[k]);
      if (lo < sw->lo + sw->width && sw->lo < hi)
         return vc_fail(ctx, "overlapping slice drivers on signal");
   }

   int32_t slice_v = (ctx->r->verts.items[val_v].width == w)
      ? val_v : vc_extract(ctx->r, val_v, lo, w);
   core_slice_wr_t sw = { .lo = lo, .width = w, .val_v = slice_v };
   APUSH(net->slice_wrs, sw);
   sg->has_slice_drv = true;
   sg->driver_count++;
   net->flags |= CORE_NET_PROC_COMB;
   return true;
}

static int vc_cmp_slice_wr_lo(const void *a, const void *b)
{
   const core_slice_wr_t *sa = a;
   const core_slice_wr_t *sb = b;
   if (sa->lo < sb->lo) return -1;
   if (sa->lo > sb->lo) return 1;
   return 0;
}

static bool vc_finalize_slice_drivers(vc_ctx_t *ctx)
{
   for (unsigned i = 0; i < ctx->sigs.count; i++) {
      vc_sig_t *sg = &(ctx->sigs.items[i]);
      if (!sg->has_slice_drv)
         continue;
      const int32_t nid = core_net_find(ctx->r, sg->net_id);
      core_net_t *net = &(ctx->r->nets.items[nid]);
      if (net->slice_wrs.count == 0)
         continue;

      const unsigned nsw = net->slice_wrs.count;
      const uint32_t net_w = net->width;
      core_slice_wr_t *sorted = xmalloc_array(nsw, sizeof(core_slice_wr_t));
      memcpy(sorted, net->slice_wrs.items, nsw * sizeof(core_slice_wr_t));
      qsort(sorted, nsw, sizeof(core_slice_wr_t), vc_cmp_slice_wr_lo);

      // Start from init_v (or 'U'/0 default) only if there are undriven gaps
      bool has_gap = (sorted[0].lo > 0);
      uint32_t prev_hi = 0;
      for (unsigned k = 0; k < nsw; k++) {
         if (sorted[k].lo > prev_hi)
            has_gap = true;
         prev_hi = sorted[k].lo + sorted[k].width;
      }
      if (prev_hi < net_w)
         has_gap = true;

      int32_t base_v = net->init_v;
      if (has_gap && base_v < 0) {
         if (net->is_two_state)
            base_v = vc_const_u64(ctx->r, net_w, net->is_signed, true, 0, 0);
         else
            base_v = vc_const_all_u(ctx->r, net_w);
      }

      // Assemble one flat MSB-first CORE_OP_CONCAT (depth 1, no PART_INSERT chain)
      const unsigned max_parts = nsw * 2u + 1u;
      int32_t *parts = xmalloc_array(max_parts, sizeof(int32_t));
      unsigned nparts = 0;
      bool all_2s = true;
      uint32_t cursor_hi = net_w;
      for (int k = (int)nsw - 1; k >= 0; k--) {
         const uint32_t s_lo = sorted[k].lo;
         const uint32_t s_hi = s_lo + sorted[k].width;
         if (s_hi < cursor_hi) {
            int32_t gv = vc_extract(ctx->r, base_v, s_hi, cursor_hi - s_hi);
            parts[nparts++] = gv;
            if (!ctx->r->verts.items[gv].is_two_state)
               all_2s = false;
         }
         parts[nparts++] = sorted[k].val_v;
         if (!ctx->r->verts.items[sorted[k].val_v].is_two_state)
            all_2s = false;
         cursor_hi = s_lo;
      }
      if (cursor_hi > 0) {
         int32_t gv = vc_extract(ctx->r, base_v, 0, cursor_hi);
         parts[nparts++] = gv;
         if (!ctx->r->verts.items[gv].is_two_state)
            all_2s = false;
      }

      int32_t cur = vc_concat(ctx->r, parts, nparts, net_w, all_2s);
      free(parts);
      free(sorted);
      net = &(ctx->r->nets.items[nid]);
      net->driver_v = cur;
      ACLEAR(net->slice_wrs);
   }
   return true;
}

static uint32_t vc_state_flags(const vc_type_info_t *ti)
{
   uint32_t fl = 0;
   if (ti->elem_kind == VISIG_STD_LOGIC)
      fl |= CORE_VS_STD_LOGIC;
   if (ti->is_scalar_int)
      fl |= CORE_VS_SCALAR_INT;
   if (ti->is_two_state)
      fl |= CORE_VS_TWO_STATE;
   return fl;
}

////////////////////////////////////////////////////////////////////////////////
// Clocked Process Edge Recognition

typedef struct {
   bool        matched;
   int32_t     clk_sig_idx;
   uint32_t    clk_bit;
   core_edge_t edge;
   uint8_t     clk_t0;
} vc_edge_match_t;

static bool vc_resolve_1bit_sig_ref(vc_ctx_t *ctx, tree_t e,
                                    int32_t *sidx_out, uint32_t *bit_out)
{
   if (e == NULL)
      return false;
   if (bit_out != NULL) *bit_out = 0;
   if (tree_kind(e) == T_REF) {
      const int32_t sidx = vc_find_sig_idx(ctx, tree_ref(e));
      if (sidx >= 0 && ctx->sigs.items[sidx].ti.width == 1) {
         *sidx_out = sidx;
         return true;
      }
      return false;
   }
   if (tree_kind(e) == T_RECORD_REF) {
      uint32_t lstart = 0, lcnt = 0;
      if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, e,
                                    &lstart, &lcnt, NULL)
          && lcnt == 1 && ctx->sigs.items[lstart].ti.width == 1) {
         *sidx_out = (int32_t)lstart;
         return true;
      }
      return false;
   }
   if (tree_kind(e) == T_ARRAY_REF && tree_params(e) == 1) {
      // Scalarized array leaf first
      uint32_t lstart = 0, lcnt = 0;
      if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, e,
                                    &lstart, &lcnt, NULL)
          && lcnt == 1 && ctx->sigs.items[lstart].ti.width == 1) {
         *sidx_out = (int32_t)lstart;
         return true;
      }
      // Bit-select from a 1D vector signal: clks(0) or rec.clks(0)
      tree_t base_e = tree_value(e);
      int64_t cidx = 0;
      if (!vc_eval_const_int(ctx, tree_value(tree_param(e, 0)), &cidx))
         return false;
      if (vc_resolve_sig_leaf_range(ctx, ctx->cur_block, base_e,
                                    &lstart, &lcnt, NULL) && lcnt == 1) {
         const vc_sig_t *sg = &(ctx->sigs.items[lstart]);
         if (sg->ti.is_vector) {
            int64_t bit = vc_idx_to_bit(&sg->ti, cidx);
            if (bit >= 0 && bit < (int64_t)sg->ti.width) {
               *sidx_out = (int32_t)lstart;
               if (bit_out != NULL) *bit_out = (uint32_t)bit;
               return true;
            }
         }
      }
   }
   return false;
}

static bool vc_exprs_same_sig_ref(tree_t a, tree_t b)
{
   if (a == NULL || b == NULL || tree_kind(a) != tree_kind(b))
      return false;
   if (tree_kind(a) == T_REF)
      return tree_ref(a) == tree_ref(b);
   if (tree_kind(a) == T_RECORD_REF)
      return tree_ref(a) == tree_ref(b)
         && vc_exprs_same_sig_ref(tree_value(a), tree_value(b));
   if (tree_kind(a) == T_ARRAY_REF && tree_params(a) == tree_params(b)) {
      if (!vc_exprs_same_sig_ref(tree_value(a), tree_value(b)))
         return false;
      for (int i = 0; i < tree_params(a); i++) {
         int64_t va = 0, vb = 0;
         if (!folded_int(tree_value(tree_param(a, i)), &va)
             || !folded_int(tree_value(tree_param(b, i)), &vb)
             || va != vb)
            return false;
      }
      return true;
   }
   return false;
}

static bool vc_match_clk_edge(vc_ctx_t *ctx, tree_t cond, vc_edge_match_t *out)
{
   memset(out, 0, sizeof(*out));
   if (cond == NULL || tree_kind(cond) != T_FCALL)
      return false;

   tree_t fn = tree_ref(cond);
   const char *fname = istr(tree_ident(fn));
   const int nparams = tree_params(cond);

   if (nparams == 1 && (strcasecmp(fname, "RISING_EDGE") == 0
                        || strcasecmp(fname, "FALLING_EDGE") == 0)) {
      tree_t arg = tree_value(tree_param(cond, 0));
      int32_t sidx = -1;
      uint32_t bit = 0;
      if (!vc_resolve_1bit_sig_ref(ctx, arg, &sidx, &bit))
         return false;
      out->matched = true;
      out->clk_sig_idx = sidx;
      out->clk_bit = bit;
      out->edge = (strcasecmp(fname, "RISING_EDGE") == 0)
         ? CORE_EDGE_POS : CORE_EDGE_NEG;
      out->clk_t0 = CORE_CLK_VHDL_RISING;
      return true;
   }

   if (nparams == 2 && strcmp(fname, "\"and\"") == 0) {
      tree_t p0 = tree_value(tree_param(cond, 0));
      tree_t p1 = tree_value(tree_param(cond, 1));
      tree_t attr = NULL, other = NULL;
      if (tree_kind(p0) == T_ATTR_REF) { attr = p0; other = p1; }
      else if (tree_kind(p1) == T_ATTR_REF) { attr = p1; other = p0; }
      if (attr == NULL || tree_subkind(attr) != ATTR_EVENT)
         return false;
      tree_t clk_e = tree_name(attr);
      int32_t sidx = -1;
      uint32_t bit = 0;
      if (!vc_resolve_1bit_sig_ref(ctx, clk_e, &sidx, &bit))
         return false;
      const bool is_std = (ctx->sigs.items[sidx].ti.elem_kind == VISIG_STD_LOGIC);
      const bool is_bool = (ctx->sigs.items[sidx].ti.elem_kind == VISIG_BOOL);
      core_edge_t edge = CORE_EDGE_NONE;

      if (is_bool && vc_exprs_same_sig_ref(other, clk_e)) {
         edge = CORE_EDGE_POS;
      }
      else if (tree_kind(other) == T_FCALL) {
         const char *oname = istr(tree_ident(tree_ref(other)));
         if (is_bool && strcmp(oname, "\"not\"") == 0 && tree_params(other) == 1
             && vc_exprs_same_sig_ref(tree_value(tree_param(other, 0)), clk_e)) {
            edge = CORE_EDGE_NEG;
         }
         else if ((strcmp(oname, "\"=\"") == 0 || strcmp(oname, "\"/=\"") == 0)
                  && tree_params(other) == 2) {
            const bool is_neq = (oname[1] == '/');
            tree_t e0 = tree_value(tree_param(other, 0));
            tree_t e1 = tree_value(tree_param(other, 1));
            tree_t lit = NULL;
            if (vc_exprs_same_sig_ref(e0, clk_e)) lit = e1;
            else if (vc_exprs_same_sig_ref(e1, clk_e)) lit = e0;
            if (lit != NULL && tree_kind(lit) == T_REF
                && tree_kind(tree_ref(lit)) == T_ENUM_LIT) {
               int64_t ord = tree_pos(tree_ref(lit));
               if (is_std) {
                  if (ord == 3) edge = is_neq ? CORE_EDGE_NEG : CORE_EDGE_POS;
                  else if (ord == 2) edge = is_neq ? CORE_EDGE_POS : CORE_EDGE_NEG;
               }
               else {
                  if (ord == 1) edge = is_neq ? CORE_EDGE_NEG : CORE_EDGE_POS;
                  else if (ord == 0) edge = is_neq ? CORE_EDGE_POS : CORE_EDGE_NEG;
               }
            }
         }
      }
      if (edge == CORE_EDGE_NONE)
         return false;
      out->matched = true;
      out->clk_sig_idx = sidx;
      out->clk_bit = bit;
      out->edge = edge;
      out->clk_t0 = CORE_CLK_VHDL_EVENT1;
      return true;
   }

   return false;
}

static bool vc_match_arst_cond(vc_ctx_t *ctx, tree_t cond,
                               int32_t *rst_sig_out, uint32_t *rst_bit_out,
                               core_edge_t *rst_edge_out)
{
   if (cond == NULL)
      return false;
   if (rst_bit_out != NULL) *rst_bit_out = 0;

   // Plain boolean reset: `if rst then`
   int32_t sidx = -1;
   uint32_t bit = 0;
   if (vc_resolve_1bit_sig_ref(ctx, cond, &sidx, &bit)
       && ctx->sigs.items[sidx].ti.elem_kind == VISIG_BOOL) {
      *rst_sig_out = sidx;
      if (rst_bit_out != NULL) *rst_bit_out = bit;
      *rst_edge_out = CORE_EDGE_POS;
      return true;
   }

   if (tree_kind(cond) != T_FCALL)
      return false;
   const char *fname = istr(tree_ident(tree_ref(cond)));

   // Const-guarded async reset: `if async_reset and rst = '0'` with async_reset=true
   if (strcmp(fname, "\"and\"") == 0 && tree_params(cond) == 2) {
      tree_t e0 = tree_value(tree_param(cond, 0));
      tree_t e1 = tree_value(tree_param(cond, 1));
      bool b0 = false, b1 = false;
      if (vc_eval_const_bool(ctx, e0, &b0) && b0)
         return vc_match_arst_cond(ctx, e1, rst_sig_out, rst_bit_out, rst_edge_out);
      if (vc_eval_const_bool(ctx, e1, &b1) && b1)
         return vc_match_arst_cond(ctx, e0, rst_sig_out, rst_bit_out, rst_edge_out);
      return false;
   }

   // Inverted reset: `if not rst then`
   if (strcmp(fname, "\"not\"") == 0 && tree_params(cond) == 1) {
      tree_t arg = tree_value(tree_param(cond, 0));
      if (vc_resolve_1bit_sig_ref(ctx, arg, &sidx, &bit)
          && ctx->sigs.items[sidx].ti.elem_kind == VISIG_BOOL) {
         *rst_sig_out = sidx;
         if (rst_bit_out != NULL) *rst_bit_out = bit;
         *rst_edge_out = CORE_EDGE_NEG;
         return true;
      }
      return false;
   }

   if ((strcmp(fname, "\"=\"") != 0 && strcmp(fname, "\"/=\"") != 0)
       || tree_params(cond) != 2)
      return false;
   const bool is_neq = (fname[1] == '/');
   tree_t e0 = tree_value(tree_param(cond, 0));
   tree_t e1 = tree_value(tree_param(cond, 1));
   tree_t sig_e = NULL, lit_e = NULL;
   if (tree_kind(e1) == T_REF && tree_kind(tree_ref(e1)) == T_ENUM_LIT) {
      sig_e = e0; lit_e = e1;
   }
   else if (tree_kind(e0) == T_REF && tree_kind(tree_ref(e0)) == T_ENUM_LIT) {
      sig_e = e1; lit_e = e0;
   }
   if (sig_e == NULL || !vc_resolve_1bit_sig_ref(ctx, sig_e, &sidx, &bit))
      return false;
   const int64_t ord = tree_pos(tree_ref(lit_e));
   const bool is_std = (ctx->sigs.items[sidx].ti.elem_kind == VISIG_STD_LOGIC);
   core_edge_t edge = CORE_EDGE_NONE;
   if (is_std) {
      if (ord == 3) edge = is_neq ? CORE_EDGE_NEG : CORE_EDGE_POS;
      else if (ord == 2) edge = is_neq ? CORE_EDGE_POS : CORE_EDGE_NEG;
   }
   else {
      if (ord == 1) edge = is_neq ? CORE_EDGE_NEG : CORE_EDGE_POS;
      else if (ord == 0) edge = is_neq ? CORE_EDGE_POS : CORE_EDGE_NEG;
   }
   if (edge == CORE_EDGE_NONE)
      return false;
   *rst_sig_out = sidx;
   if (rst_bit_out != NULL) *rst_bit_out = bit;
   *rst_edge_out = edge;
   return true;
}

static bool vc_init_proc_vars(vc_ctx_t *ctx, tree_t proc)
{
   ACLEAR(ctx->vars);
   if (ctx->var_map != NULL) {
      hash_free(ctx->var_map);
      ctx->var_map = NULL;
   }
   ACLEAR(ctx->var_decls);
   if (ctx->var_decl_map != NULL) {
      hash_free(ctx->var_decl_map);
      ctx->var_decl_map = NULL;
   }
   const int ndecls = tree_decls(proc);
   if (ndecls == 0)
      return true;
   ctx->var_map = hash_new(MAX(8, ndecls * 2));
   ctx->var_decl_map = hash_new(MAX(8, ndecls * 2));
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(proc, i);
      if (tree_kind(d) == T_CONST_DECL || tree_kind(d) == T_TYPE_DECL
          || tree_kind(d) == T_SUBTYPE_DECL || tree_kind(d) == T_FUNC_DECL
          || tree_kind(d) == T_FUNC_BODY)
         continue;
      if (tree_kind(d) != T_VAR_DECL)
         return vc_fail(ctx, "unsupported process decl");
      vc_type_info_t ti;
      if (vc_classify_type_ctx(ctx, tree_type(d), &ti)) {
         vc_var_t v = { .decl = d, .ti = ti, .cur_v = -1, .ff_nid = -1 };
         if (tree_has_value(d)) {
            v.cur_v = vc_lower_expr(ctx, tree_value(d), false);
            if (v.cur_v < 0)
               return false;
         }
         else if (v.ti.is_two_state)
            v.cur_v = vc_const_u64(ctx->r, v.ti.width, v.ti.is_signed, true, 0, 0);
         else
            v.cur_v = vc_const_all_u(ctx->r, v.ti.width);
         const uintptr_t idx = ctx->vars.count;
         APUSH(ctx->vars, v);
         hash_put(ctx->var_map, d, (void *)(idx + 1));
      }
      else {
         const uint32_t vstart = ctx->vars.count;
         if (!vc_expand_var_leaves(ctx, d, tree_type(d), 0, false))
            return false;
         const uint32_t vcnt = ctx->vars.count - vstart;
         vc_decl_entry_t vde = {
            .decl       = d,
            .type       = tree_type(d),
            .leaf_start = vstart,
            .n_leaves   = vcnt,
         };
         const uintptr_t didx = ctx->var_decls.count;
         APUSH(ctx->var_decls, vde);
         hash_put(ctx->var_decl_map, d, (void *)(didx + 1));
         if (tree_has_value(d)
             && !vc_lower_composite_assign_ex(ctx, vstart, vcnt,
                                              tree_type(d), tree_value(d),
                                              true, false))
            return false;
      }
   }
   return true;
}

// Check whether a T_PROCESS is a read-only observer (contains report/assert/
// file I/O and NO T_SIGNAL_ASSIGN).
static bool vc_stmt_has_sig_assign(tree_t s)
{
   if (s == NULL)
      return false;
   switch (tree_kind(s)) {
   case T_SIGNAL_ASSIGN:
      return true;
   case T_PCALL:
      {
         if (!tree_has_ref(s))
            return true;
         tree_t fn = tree_ref(s);
         const tree_kind_t fk = tree_kind(fn);
         if (fk != T_PROC_DECL && fk != T_PROC_BODY)
            return true;
         const int np = tree_ports(fn);
         for (int i = 0; i < np; i++) {
            tree_t f = tree_port(fn, i);
            const port_mode_t pm = tree_subkind(f);
            if ((pm == PORT_OUT || pm == PORT_INOUT)
                && tree_class(f) == C_SIGNAL)
               return true;
         }
         return false;
      }
   case T_IF:
      for (int i = 0; i < tree_conds(s); i++) {
         tree_t c = tree_cond(s, i);
         for (int j = 0; j < tree_stmts(c); j++)
            if (vc_stmt_has_sig_assign(tree_stmt(c, j)))
               return true;
      }
      return false;
   case T_CASE:
   case T_MATCH_CASE:
   case T_FOR:
   case T_WHILE:
   case T_LOOP:
   case T_SEQUENCE:
      for (int j = 0; j < tree_stmts(s); j++)
         if (vc_stmt_has_sig_assign(tree_stmt(s, j)))
            return true;
      return false;
   default:
      return false;
   }
}

static bool vc_stmt_has_obs_side_effect(tree_t s)
{
   if (s == NULL)
      return false;
   switch (tree_kind(s)) {
   case T_REPORT:
   case T_ASSERT:
   case T_PCALL:
      return true;
   case T_IF:
      for (int i = 0; i < tree_conds(s); i++) {
         tree_t c = tree_cond(s, i);
         for (int j = 0; j < tree_stmts(c); j++)
            if (vc_stmt_has_obs_side_effect(tree_stmt(c, j)))
               return true;
      }
      return false;
   case T_CASE:
   case T_MATCH_CASE:
   case T_FOR:
   case T_WHILE:
   case T_LOOP:
   case T_SEQUENCE:
      for (int j = 0; j < tree_stmts(s); j++)
         if (vc_stmt_has_obs_side_effect(tree_stmt(s, j)))
            return true;
      return false;
   default:
      return false;
   }
}

static bool vc_proc_is_readonly_observer(tree_t proc)
{
   bool has_obs = false;
   const int nstmts = tree_stmts(proc);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(proc, i);
      if (vc_stmt_has_sig_assign(s))
         return false;
      if (vc_stmt_has_obs_side_effect(s))
         has_obs = true;
   }
   return has_obs;
}

typedef struct {
   vc_ctx_t *ctx;
   tree_t    block;
   hset_t   *seen_nids;
   hset_t   *seen_subps;
} vc_obs_mat_ctx_t;

static void vc_add_cutout_shell_chain(vc_ctx_t *ctx, tree_t blk)
{
   while (blk != NULL && blk != ctx->root_block) {
      bool found = false;
      for (unsigned i = 0; i < ctx->r->cutout_shells.count; i++) {
         if (ctx->r->cutout_shells.items[i] == blk) {
            found = true;
            break;
         }
      }
      if (!found)
         APUSH(ctx->r->cutout_shells, blk);
      blk = hash_get(ctx->block_parent, blk);
   }
}

static inline bool vc_dump_enabled(int min_level);

static void vc_obs_mat_visit(tree_t t, void *arg)
{
   vc_obs_mat_ctx_t *mc = arg;
   const tree_kind_t tk = tree_kind(t);
   if (tk == T_FCALL || tk == T_PCALL) {
      if (!tree_has_ref(t)) {
         mc->ctx->obs_unsafe = true;
         vc_note_unpromotable_block(mc->ctx, mc->block);
         return;
      }
      tree_t fn = tree_ref(t);
      const tree_kind_t fk = tree_kind(fn);
      if (fk == T_FUNC_BODY || fk == T_PROC_BODY) {
         if (mc->seen_subps == NULL || hset_contains(mc->seen_subps, fn))
            return;
         hset_insert(mc->seen_subps, fn);
         const int nstmts = tree_stmts(fn);
         for (int i = 0; i < nstmts; i++)
            tree_visit(tree_stmt(fn, i), vc_obs_mat_visit, mc);
         return;
      }
      if (fk == T_FUNC_DECL || fk == T_PROC_DECL) {
         const char *fn_full = tree_has_ident2(fn)
            ? istr(tree_ident2(fn)) : istr(tree_ident(fn));
         const bool is_std_pkg = strncmp(fn_full, "STD.", 4) == 0
            || strncmp(fn_full, "IEEE.", 5) == 0
            || strncmp(fn_full, "NVC.", 4) == 0;
         if (!is_std_pkg) {
            tree_t cont = tree_container(fn);
            const bool is_pure_pkg_fn = (fk == T_FUNC_DECL)
               && !(tree_flags(fn) & (TREE_F_IMPURE | TREE_F_IMPURE_FILE
                                      | TREE_F_IMPURE_SHARED))
               && cont != NULL
               && (tree_kind(cont) == T_PACKAGE
                   || tree_kind(cont) == T_PACK_BODY);
            if (!is_pure_pkg_fn) {
               if (vc_dump_enabled(1))
                  printf("VHDL-CORE: obs_unsafe fn=%s fk=%d impure=%d cont=%d\n",
                         fn_full, (int)fk,
                         !!(tree_flags(fn) & TREE_F_IMPURE),
                         cont ? (int)tree_kind(cont) : -1);
               mc->ctx->obs_unsafe = true;
               vc_note_unpromotable_block(mc->ctx, mc->block);
            }
         }
      }
      return;
   }
   if (tk != T_REF || !tree_has_ref(t))
      return;
   tree_t d = tree_ref(t);
   if (tree_kind(d) != T_SIGNAL_DECL && tree_kind(d) != T_PORT_DECL)
      return;
   vc_decl_entry_t *de = vc_find_decl_in_block(mc->ctx, mc->block, d);
   if (de == NULL)
      return;
   if (de->is_mem) {
      mc->ctx->obs_unsafe = true;
      vc_note_unpromotable_block(mc->ctx, de->owner_block ?: mc->block);
      return;
   }
   if (de->owner_block != mc->ctx->root_block)
      vc_add_cutout_shell_chain(mc->ctx, de->owner_block);
   for (uint32_t k = 0; k < de->n_leaves; k++) {
      const vc_sig_t *sg = &(mc->ctx->sigs.items[de->leaf_start + k]);
      const int32_t nid = core_net_find(mc->ctx->r, sg->net_id);
      if ((mc->ctx->r->nets.items[nid].flags & CORE_NET_INPUT) != 0)
         continue;
      if (mc->ctx->cutout_drv_nids != NULL
          && hset_contains(mc->ctx->cutout_drv_nids, (void *)(intptr_t)(nid + 1)))
         continue;
      if (hset_contains(mc->seen_nids, (void *)(intptr_t)(nid + 1)))
         continue;
      hset_insert(mc->seen_nids, (void *)(intptr_t)(nid + 1));
      mc->ctx->r->nets.items[nid].flags |= CORE_NET_MATERIALISED;
      mc->ctx->r->n_materialised++;
      core_mat_t cm = {
         .raw_nid = nid,
         .nelems  = 1,
         .block   = sg->owner_block,
      };
      core_vhdl_bind_t vb = {
         .decl        = sg->decl,
         .owner_block = sg->owner_block,
         .path_len    = sg->path_len,
      };
      for (uint8_t pi = 0; pi < sg->path_len; pi++)
         vb.field_path[pi] = sg->field_path[pi];
      while (mc->ctx->r->vhdl_mat_binds.count < mc->ctx->r->mat_nets.count) {
         core_vhdl_bind_t z = {0};
         APUSH(mc->ctx->r->vhdl_mat_binds, z);
      }
      APUSH(mc->ctx->r->mat_nets, cm);
      APUSH(mc->ctx->r->vhdl_mat_binds, vb);
   }
}

typedef struct {
   tree_t vdecl;
   bool   written;
} vc_var_wr_ctx_t;

static void vc_ast_var_wr_cb(tree_t t, void *arg)
{
   vc_var_wr_ctx_t *wc = arg;
   if (wc->written)
      return;
   if (tree_kind(t) == T_VAR_ASSIGN) {
      tree_t tgt = tree_target(t);
      while (tgt != NULL && (tree_kind(tgt) == T_ARRAY_REF
                             || tree_kind(tgt) == T_ARRAY_SLICE
                             || tree_kind(tgt) == T_RECORD_REF))
         tgt = tree_value(tgt);
      if (tgt != NULL && tree_kind(tgt) == T_REF && tree_has_ref(tgt)
          && tree_ref(tgt) == wc->vdecl)
         wc->written = true;
   }
   else if (tree_kind(t) == T_PCALL) {
      const int np = tree_params(t);
      for (int i = 0; i < np; i++) {
         tree_t arg_e = tree_value(tree_param(t, i));
         while (arg_e != NULL && (tree_kind(arg_e) == T_ARRAY_REF
                                  || tree_kind(arg_e) == T_ARRAY_SLICE
                                  || tree_kind(arg_e) == T_RECORD_REF))
            arg_e = tree_value(arg_e);
         if (arg_e != NULL && tree_kind(arg_e) == T_REF && tree_has_ref(arg_e)
             && tree_ref(arg_e) == wc->vdecl)
            wc->written = true;
      }
   }
}

static bool vc_ast_var_is_assigned(tree_t proc, tree_t vdecl)
{
   vc_var_wr_ctx_t wc = { .vdecl = vdecl, .written = false };
   tree_visit(proc, vc_ast_var_wr_cb, &wc);
   return wc.written;
}

typedef struct {
   int32_t  vid;
   uint32_t qlo;
   uint32_t qhi;
} vc_sent_key_t;

#define VC_SENT_MEMO_CAP 2048u

static bool vc_sent_memo_mark(vc_sent_key_t *memo, int32_t vid,
                              uint32_t qlo, uint32_t qhi)
{
   uint32_t h = ((uint32_t)vid * 2654435761u)
      ^ (qlo * 2246822519u) ^ (qhi * 3266489917u);
   uint32_t idx = h & (VC_SENT_MEMO_CAP - 1u);
   for (uint32_t p = 0; p < 16u; p++) {
      vc_sent_key_t *e = &(memo[(idx + p) & (VC_SENT_MEMO_CAP - 1u)]);
      if (e->vid == vid && e->qlo == qlo && e->qhi == qhi)
         return true;   // already visited and known false
      if (e->vid < 0) {
         e->vid = vid;
         e->qlo = qlo;
         e->qhi = qhi;
         return false;
      }
   }
   return false;
}

static bool vc_range_uses_sentinel(const core_region_t *r, int32_t vid,
                                   int32_t sent_vid, uint32_t qlo,
                                   uint32_t qhi, unsigned *budget,
                                   vc_sent_key_t *memo,
                                   const uint64_t *sent_bloom,
                                   unsigned sent_base, uint64_t sent_bit)
{
   if (vid < 0 || qlo >= qhi)
      return false;
   if (vid == sent_vid)
      return true;
   if (sent_bloom != NULL
       && (vid < (int32_t)sent_base
           || (sent_bloom[vid - sent_base] & sent_bit) == 0))
      return false;
   if (memo != NULL && vc_sent_memo_mark(memo, vid, qlo, qhi))
      return false;
   if (*budget == 0)
      return true;   // conservative
   (*budget)--;
   const core_vert_t *v = &(r->verts.items[vid]);
   switch (v->op) {
   case CORE_OP_CONST:
   case CORE_OP_NET_RD:
   case CORE_OP_OPAQUE:
      return false;
   case CORE_OP_MEM_RD:
      if (v->b >= 0
          && vc_range_uses_sentinel(r, v->b, sent_vid, 0,
                                    r->verts.items[v->b].width, budget, memo,
                                    sent_bloom, sent_base, sent_bit))
         return true;
      if (v->c >= 0
          && vc_range_uses_sentinel(r, v->c, sent_vid, 0,
                                    r->verts.items[v->c].width, budget, memo,
                                    sent_bloom, sent_base, sent_bit))
         return true;
      return false;
   case CORE_OP_PART_INSERT: {
      const uint32_t ilo = v->bit_lo;
      const uint32_t ihi = ilo + v->ins_width;
      // Check inserted value only on the overlapping range
      const uint32_t olo = MAX(qlo, ilo);
      const uint32_t ohi = MIN(qhi, ihi);
      if (olo < ohi
          && vc_range_uses_sentinel(r, v->b, sent_vid, olo - ilo, ohi - ilo,
                                    budget, memo, sent_bloom, sent_base,
                                    sent_bit))
         return true;
      // Check base only on uncovered portions below and above the insert
      if (qlo < ilo
          && vc_range_uses_sentinel(r, v->a, sent_vid, qlo, MIN(qhi, ilo),
                                    budget, memo, sent_bloom, sent_base,
                                    sent_bit))
         return true;
      if (qhi > ihi
          && vc_range_uses_sentinel(r, v->a, sent_vid, MAX(qlo, ihi), qhi,
                                    budget, memo, sent_bloom, sent_base,
                                    sent_bit))
         return true;
      return false;
   }
   case CORE_OP_EXTRACT: {
      const uint32_t elo = v->bit_lo;
      return vc_range_uses_sentinel(r, v->a, sent_vid, elo + qlo, elo + qhi,
                                    budget, memo, sent_bloom, sent_base,
                                    sent_bit);
   }
   case CORE_OP_MUX_IF: {
      const uint32_t cw = (v->a >= 0) ? r->verts.items[v->a].width : 0;
      if (vc_range_uses_sentinel(r, v->a, sent_vid, 0, cw, budget, memo,
                                 sent_bloom, sent_base, sent_bit))
         return true;
      if (vc_range_uses_sentinel(r, v->b, sent_vid, qlo, qhi, budget, memo,
                                 sent_bloom, sent_base, sent_bit))
         return true;
      if (vc_range_uses_sentinel(r, v->c, sent_vid, qlo, qhi, budget, memo,
                                 sent_bloom, sent_base, sent_bit))
         return true;
      return false;
   }
   default:
      if (v->a >= 0
          && vc_range_uses_sentinel(r, v->a, sent_vid, 0,
                                    r->verts.items[v->a].width, budget, memo,
                                    sent_bloom, sent_base, sent_bit))
         return true;
      if (v->b >= 0
          && vc_range_uses_sentinel(r, v->b, sent_vid, 0,
                                    r->verts.items[v->b].width, budget, memo,
                                    sent_bloom, sent_base, sent_bit))
         return true;
      if (v->c >= 0
          && vc_range_uses_sentinel(r, v->c, sent_vid, 0,
                                    r->verts.items[v->c].width, budget, memo,
                                    sent_bloom, sent_base, sent_bit))
         return true;
      if (v->nargs > 0 && v->arg_off + v->nargs <= r->arg_pool.count) {
         for (uint32_t k = 0; k < v->nargs; k++) {
            int32_t av = r->arg_pool.items[v->arg_off + k];
            if (av >= 0
                && vc_range_uses_sentinel(r, av, sent_vid, 0,
                                          r->verts.items[av].width, budget,
                                          memo, sent_bloom, sent_base,
                                          sent_bit))
               return true;
         }
      }
      return false;
   }
}

static bool vc_lower_process(vc_ctx_t *ctx, tree_t proc)
{
   const int nstmts = tree_stmts(proc);
   if (nstmts == 0)
      return true;

   // Reject any nested T_WAIT inside compound statements (P0-2)
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(proc, i);
      if (tree_kind(s) != T_WAIT && vc_proc_has_wait(s))
         return vc_fail(ctx, "nested wait in process");
   }

   // Check wait structure:
   // 1) Normal sensitivity wait at end (or init-only bare `wait;` with constant assigns)
   // 2) Single `wait until <edge>` clocked process (at stmt 0 or stmt nstmts-1)
   int body_start = 0;
   int body_end = nstmts;
   bool is_init_only = false;
   bool is_wait_clk = false;
   tree_t wait_clk_cond = NULL;
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(proc, i);
      if (tree_kind(s) == T_WAIT) {
         if (tree_has_delay(s))
            return vc_fail(ctx, "non-sensitivity wait");
         if (tree_has_value(s)) {
            if (is_wait_clk || (i != 0 && i != nstmts - 1))
               return vc_fail(ctx, "non-sensitivity wait");
            is_wait_clk = true;
            wait_clk_cond = tree_value(s);
            if (i == 0)
               body_start = 1;
            else
               body_end = i;
         }
         else {
            if (is_wait_clk || i != nstmts - 1)
               return vc_fail(ctx, "non-sensitivity wait");
            if (tree_triggers(s) == 0)
               is_init_only = true;
            body_end = i;
         }
      }
   }
   if (body_end <= body_start)
      return true;

   if (!vc_init_proc_vars(ctx, proc))
      return false;

   ACLEAR(ctx->pending_guards);

   // Check for clocked process: single T_IF at top level or `wait until <edge>`
   vc_edge_match_t em = { 0 };
   int32_t rst_sidx = -1;
   uint32_t rst_bit = 0;
   core_edge_t rst_edge = CORE_EDGE_NONE;
   tree_t rst_branch = NULL;
   tree_t clk_container = NULL;
   tree_t clk_en_expr = NULL;
   int clk_start = 0, clk_end = 0;

   if (is_wait_clk) {
      if (!vc_match_clk_edge(ctx, wait_clk_cond, &em))
         return vc_fail_soft(ctx, "wait until non-clock condition");
      clk_container = proc;
      clk_start = body_start;
      clk_end = body_end;
   }
   else if (!is_init_only && body_end == 1 && tree_kind(tree_stmt(proc, 0)) == T_IF) {
      tree_t top_if = tree_stmt(proc, 0);
      const int nconds = tree_conds(top_if);
      if (nconds == 1 && tree_has_value(tree_cond(top_if, 0))) {
         tree_t c0v = tree_value(tree_cond(top_if, 0));
         if (vc_match_clk_edge(ctx, c0v, &em)) {
            clk_container = tree_cond(top_if, 0);
            clk_end = tree_stmts(clk_container);
         }
         else if (tree_kind(c0v) == T_FCALL && tree_params(c0v) == 2
                  && strcmp(istr(tree_ident(tree_ref(c0v))), "\"and\"") == 0) {
            tree_t a = tree_value(tree_param(c0v, 0));
            tree_t b = tree_value(tree_param(c0v, 1));
            if (vc_match_clk_edge(ctx, a, &em)) {
               clk_en_expr = b;
               clk_container = tree_cond(top_if, 0);
               clk_end = tree_stmts(clk_container);
            }
            else if (vc_match_clk_edge(ctx, b, &em)) {
               clk_en_expr = a;
               clk_container = tree_cond(top_if, 0);
               clk_end = tree_stmts(clk_container);
            }
         }
      }
      else if (nconds == 2
               && tree_has_value(tree_cond(top_if, 0))
               && tree_has_value(tree_cond(top_if, 1))) {
         bool arst_b = false;
         if (vc_eval_const_bool(ctx, tree_value(tree_cond(top_if, 0)), &arst_b)
             && !arst_b
             && vc_match_clk_edge(ctx, tree_value(tree_cond(top_if, 1)), &em)) {
            clk_container = tree_cond(top_if, 1);
            clk_end = tree_stmts(clk_container);
         }
         else if (vc_match_arst_cond(ctx, tree_value(tree_cond(top_if, 0)),
                                     &rst_sidx, &rst_bit, &rst_edge)
                  && vc_match_clk_edge(ctx, tree_value(tree_cond(top_if, 1)), &em)) {
            rst_branch = tree_cond(top_if, 0);
            clk_container = tree_cond(top_if, 1);
            clk_end = tree_stmts(clk_container);
         }
      }
   }

   if (clk_container != NULL) {
      {
         const unsigned ns = ctx->sigs.count;
         const unsigned nv = ctx->vars.count;
         int32_t *rst_vals = xmalloc_array(MAX(1u, ns), sizeof(int32_t));
         uint8_t *rst_wr   = xcalloc_array(MAX(1u, ns), 1);
         uint8_t *rst_wh   = xcalloc_array(MAX(1u, ns), 1);
         int32_t *var_rst  = xmalloc_array(MAX(1u, nv), sizeof(int32_t));
         for (unsigned i = 0; i < ns; i++) rst_vals[i] = -1;
         for (unsigned i = 0; i < nv; i++) var_rst[i] = -1;

         // Promote clocked local variables to implicit state FF nets
         for (unsigned i = 0; i < nv; i++) {
            vc_var_t *v = &(ctx->vars.items[i]);
            ident_t vn = ident_sprintf("%s.%s$v%u", istr(ctx->root_name),
                                       istr(tree_ident(proc)), i);
            uint32_t nfl = CORE_NET_FF
               | (v->ti.is_scalar_int ? CORE_NET_SCALAR_INT : 0u)
               | (v->ti.elem_kind == VISIG_STD_LOGIC ? CORE_NET_INIT_STD_U : 0u);
            v->ff_nid = vc_add_net(ctx->r, v->ti.width, v->ti.is_signed,
                                   v->ti.is_two_state, nfl, ctx->cur_block, vn);
            if (v->cur_v >= 0 && ctx->r->verts.items[v->cur_v].op == CORE_OP_CONST) {
               ctx->r->nets.items[v->ff_nid].init_v = v->cur_v;
               if (ctx->r->verts.items[v->cur_v].is_two_state != 0)
                  ctx->r->nets.items[v->ff_nid].flags &= ~CORE_NET_INIT_STD_U;
            }
         }

         if (rst_branch != NULL) {
            for (unsigned i = 0; i < ns; i++) ctx->sig_val[i] = -1;
            memset(ctx->sig_written, 0, ns);
            memset(ctx->sig_wr_whole, 0, ns);
            for (unsigned i = 0; i < nv; i++)
               ctx->vars.items[i].cur_v = vc_net_rd(ctx->r, ctx->vars.items[i].ff_nid);
            if (!vc_lower_stmt_list(ctx, rst_branch, 0, tree_stmts(rst_branch), false)) {
               free(rst_vals); free(rst_wr); free(rst_wh); free(var_rst);
               return false;
            }
            if (ctx->pending_guards.count > 0) {
               ACLEAR(ctx->pending_guards);
               free(rst_vals); free(rst_wr); free(rst_wh); free(var_rst);
               return vc_fail(ctx, "assert/report in async reset branch");
            }
            memcpy(rst_vals, ctx->sig_val, ns * sizeof(int32_t));
            memcpy(rst_wr, ctx->sig_written, ns);
            memcpy(rst_wh, ctx->sig_wr_whole, ns);
            for (unsigned i = 0; i < nv; i++)
               var_rst[i] = ctx->vars.items[i].cur_v;
         }

         for (unsigned i = 0; i < ns; i++) ctx->sig_val[i] = -1;
         memset(ctx->sig_written, 0, ns);
         memset(ctx->sig_wr_whole, 0, ns);
         for (unsigned i = 0; i < nv; i++)
            ctx->vars.items[i].cur_v = vc_net_rd(ctx->r, ctx->vars.items[i].ff_nid);

         ACLEAR(ctx->pending_memwrs);
         int32_t clk_en_v = -1;
         const int32_t saved_pc = ctx->path_cond;
         int32_t cur_pc = saved_pc;
         if (rst_sidx >= 0 && rst_edge != CORE_EDGE_NONE) {
            const vc_sig_t *rsg = &(ctx->sigs.items[rst_sidx]);
            int32_t rst_rd = vc_net_rd(ctx->r, rsg->net_id);
            if (rsg->ti.width > 1u)
               rst_rd = vc_extract(ctx->r, rst_rd, rst_bit, 1u);
            int32_t act_lvl = vc_const_u64(
               ctx->r, 1, false, true,
               rst_edge == CORE_EDGE_POS ? 1u : 0u, 0);
            int32_t r_act = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true,
                                      rst_rd, act_lvl);
            int32_t not_rst_v = vc_unary(ctx->r, CORE_OP_NOT, 1, false, true,
                                         r_act);
            cur_pc = (cur_pc >= 0)
               ? vc_binary(ctx->r, CORE_OP_AND, 1, false, true, cur_pc, not_rst_v)
               : not_rst_v;
         }
         if (clk_en_expr != NULL) {
            clk_en_v = vc_lower_expr(ctx, clk_en_expr, false);
            if (clk_en_v < 0) {
               free(rst_vals); free(rst_wr); free(rst_wh); free(var_rst);
               return false;
            }
            clk_en_v = vc_coerce_bool1(ctx, clk_en_v);
            if (!ctx->r->verts.items[clk_en_v].is_two_state)
               clk_en_v = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, clk_en_v);
            cur_pc = (cur_pc >= 0)
               ? vc_binary(ctx->r, CORE_OP_AND, 1, false, true, cur_pc, clk_en_v)
               : clk_en_v;
         }
         ctx->path_cond = cur_pc;
         ctx->in_clk_body = true;
         bool clk_ok = vc_lower_stmt_list(ctx, clk_container, clk_start,
                                          clk_end, false);
         ctx->in_clk_body = false;
         ctx->path_cond = saved_pc;
         if (!clk_ok) {
            free(rst_vals); free(rst_wr); free(rst_wh); free(var_rst);
            return false;
         }
         if (clk_en_v >= 0) {
            for (unsigned i = 0; i < ns; i++) {
               if (!ctx->sig_written[i] || ctx->sig_val[i] < 0)
                  continue;
               const vc_sig_t *sg = &(ctx->sigs.items[i]);
               int32_t pre_v = vc_net_rd(ctx->r, sg->net_id);
               if (ctx->sig_val[i] != pre_v) {
                  const bool ts = (ctx->r->verts.items[ctx->sig_val[i]].is_two_state != 0)
                     && (ctx->r->verts.items[pre_v].is_two_state != 0);
                  ctx->sig_val[i] = vc_mux(ctx->r, clk_en_v, ctx->sig_val[i],
                                           pre_v, sg->ti.width, sg->ti.is_signed, ts);
               }
            }
            for (unsigned i = 0; i < nv; i++) {
               vc_var_t *v = &(ctx->vars.items[i]);
               int32_t q_rd = vc_net_rd(ctx->r, v->ff_nid);
               if (v->cur_v >= 0 && v->cur_v != q_rd) {
                  const bool ts = (ctx->r->verts.items[v->cur_v].is_two_state != 0)
                     && (ctx->r->verts.items[q_rd].is_two_state != 0);
                  v->cur_v = vc_mux(ctx->r, clk_en_v, v->cur_v, q_rd,
                                    v->ti.width, v->ti.is_signed, ts);
               }
            }
            for (unsigned k = 0; k < ctx->pending_memwrs.count; k++) {
               vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
               mw->en_v = (mw->en_v < 0) ? clk_en_v
                  : vc_binary(ctx->r, CORE_OP_AND, 1, false, true,
                              clk_en_v, mw->en_v);
            }
         }

         const int32_t clk_nid = core_net_find(ctx->r, ctx->sigs.items[em.clk_sig_idx].net_id);
         ctx->r->nets.items[clk_nid].flags |= CORE_NET_CLOCK;
         const int32_t rst_nid = (rst_sidx >= 0)
            ? core_net_find(ctx->r, ctx->sigs.items[rst_sidx].net_id) : -1;
         if (rst_nid >= 0)
            ctx->r->nets.items[rst_nid].flags |= CORE_NET_ASYNC_RST;

         // Exact backward reachability closure for clocked local variables:
         // mark q_rd_k live iff reachable from signal next-states, resets,
         // mem writes, or guards (expanding q_rd_k -> vars[k].cur_v / var_rst[k]).
         uint8_t *var_live = (nv > 0) ? xcalloc_array(nv, 1) : NULL;
         if (nv > 0) {
            int32_t *q_rd_of = xmalloc_array(nv, sizeof(int32_t));
            for (unsigned k = 0; k < nv; k++)
               q_rd_of[k] = vc_net_rd(ctx->r, ctx->vars.items[k].ff_nid);
            const unsigned nverts = ctx->r->verts.count;
            uint8_t *vis = xcalloc_array(MAX(1u, nverts), 1);
            int32_t *vid_to_var = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
            for (unsigned vi = 0; vi < nverts; vi++)
               vid_to_var[vi] = -1;
            for (unsigned k = 0; k < nv; k++) {
               if (q_rd_of[k] >= 0 && (unsigned)q_rd_of[k] < nverts)
                  vid_to_var[q_rd_of[k]] = (int32_t)k;
            }
            A(int32_t) wl = AINIT;
#define VC_PUSH_LIVE(x) do { \
   const int32_t _x = (x); \
   if (_x >= 0 && (unsigned)_x < nverts && !vis[_x]) { \
      vis[_x] = 1; \
      APUSH(wl, _x); \
   } \
} while (0)
            for (unsigned si = 0; si < ns; si++)
               if (ctx->sig_written[si])
                  VC_PUSH_LIVE(ctx->sig_val[si]);
            for (unsigned si = 0; si < ns; si++)
               if (rst_wr[si])
                  VC_PUSH_LIVE(rst_vals[si]);
            for (unsigned k = 0; k < ctx->pending_memwrs.count; k++) {
               const vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
               VC_PUSH_LIVE(mw->en_v);
               VC_PUSH_LIVE(mw->addr_v);
               VC_PUSH_LIVE(mw->data_v);
            }
            for (unsigned k = 0; k < ctx->pending_guards.count; k++)
               VC_PUSH_LIVE(ctx->pending_guards.items[k]);

            while (wl.count > 0) {
               const int32_t vid = wl.items[--wl.count];
               const core_vert_t *ov = &(ctx->r->verts.items[vid]);
               if (ov->op == CORE_OP_CONST || ov->op == CORE_OP_OPAQUE)
                  continue;
               if (ov->op == CORE_OP_NET_RD) {
                  const int32_t vk = vid_to_var[vid];
                  if (vk >= 0 && !var_live[vk]) {
                     var_live[vk] = 1;
                     VC_PUSH_LIVE(ctx->vars.items[vk].cur_v);
                     if (var_rst[vk] >= 0)
                        VC_PUSH_LIVE(var_rst[vk]);
                  }
                  continue;
               }
               if (ov->op == CORE_OP_MEM_RD) {
                  VC_PUSH_LIVE(ov->b);
                  VC_PUSH_LIVE(ov->c);
                  continue;
               }
               VC_PUSH_LIVE(ov->a);
               VC_PUSH_LIVE(ov->b);
               VC_PUSH_LIVE(ov->c);
               if (ov->nargs > 0
                   && ov->arg_off + ov->nargs <= ctx->r->arg_pool.count) {
                  for (uint32_t k = 0; k < ov->nargs; k++)
                     VC_PUSH_LIVE(ctx->r->arg_pool.items[ov->arg_off + k]);
               }
            }
#undef VC_PUSH_LIVE
            ACLEAR(wl);
            free(vid_to_var);
            free(vis);
            free(q_rd_of);
         }

         // Emit FFs for promoted clocked local variables
         for (unsigned i = 0; i < nv; i++) {
            const vc_var_t *v = &(ctx->vars.items[i]);
            int32_t q_rd = vc_net_rd(ctx->r, v->ff_nid);
            if (v->cur_v == q_rd && (var_rst[i] < 0 || var_rst[i] == q_rd))
               continue;
            if (!var_live[i])
               continue;   // dead temporary / never reaches any output
            ctx->has_local_var_ff = true;
            ctx->n_local_var_ffs++;
            vc_note_unpromotable_block(ctx, ctx->cur_block);
            if (vc_dump_enabled(1))
               printf("VHDL-CORE: lvff in %s var=%s\n",
                      ctx->cur_block ? istr(tree_ident(ctx->cur_block)) : "?",
                      v->decl ? istr(tree_ident(v->decl)) : "?");
            int32_t rv = (rst_branch != NULL && var_rst[i] >= 0 && var_rst[i] != q_rd)
               ? var_rst[i] : -1;
            if (ctx->pending_guards.count > 0)
               ctx->r->nets.items[v->ff_nid].flags |= CORE_NET_GUARD_ROOT;
            int32_t dv = vc_wrap_pending_guards(ctx, v->cur_v);
            const int32_t fvid = vc_add_vert(ctx->r, CORE_OP_FF, v->ti.width,
                                             v->ti.is_signed, v->ti.is_two_state);
            core_ff_t ff = {
               .vert_id       = fvid,
               .net_id        = v->ff_nid,
               .clk_net       = clk_nid,
               .clk_bit       = em.clk_bit,
               .clk_edge      = em.edge,
               .clk_t0        = em.clk_t0,
               .rst_net       = (rv >= 0) ? rst_nid : -1,
               .rst_bit       = (rv >= 0) ? rst_bit : 0,
               .rst_edge      = (rv >= 0) ? rst_edge : CORE_EDGE_NONE,
               .rst_val_v     = rv,
               .en_v          = -1,
               .d_v           = dv,
               .xedge_rst_net = -1,
               .xedge_d_v     = -1,
            };
            ctx->r->verts.items[fvid].aux_id = (int32_t)ctx->r->ffs.count;
            ctx->r->verts.items[fvid].a = dv;
            ctx->r->verts.items[fvid].b = -1;
            ctx->r->verts.items[fvid].c = rv;
            APUSH(ctx->r->ffs, ff);
         }

         // Emit clocked memory writes (CORE_OP_MEM_WR)
         int32_t not_rst_v = -1;
         if (ctx->pending_memwrs.count > 0 && rst_nid >= 0
             && rst_edge != CORE_EDGE_NONE) {
            int32_t r_rd = vc_net_rd(ctx->r, rst_nid);
            if (ctx->r->nets.items[rst_nid].width > 1)
               r_rd = vc_extract(ctx->r, r_rd, rst_bit, 1);
            int32_t act_lvl = vc_const_u64(
               ctx->r, 1, false, true,
               rst_edge == CORE_EDGE_POS ? 1u : 0u, 0);
            int32_t r_act = vc_binary(ctx->r, CORE_OP_CEQ, 1, false, true,
                                      r_rd, act_lvl);
            not_rst_v = vc_unary(ctx->r, CORE_OP_NOT, 1, false, true, r_act);
         }
         for (unsigned k = 0; k < ctx->pending_memwrs.count; k++) {
            const vc_memwr_rec_t *mw = &(ctx->pending_memwrs.items[k]);
            int32_t en_v = (mw->en_v >= 0)
               ? mw->en_v : vc_const_u64(ctx->r, 1, false, true, 1, 0);
            if (not_rst_v >= 0) {
               const bool e2s = (ctx->r->verts.items[en_v].is_two_state != 0);
               en_v = vc_binary(ctx->r, CORE_OP_AND, 1, false, e2s,
                                not_rst_v, en_v);
            }
            en_v = vc_wrap_pending_guards(ctx, en_v);
            const int32_t mvid = vc_add_vert(ctx->r, CORE_OP_MEM_WR,
                                             mw->bit_width, false, false);
            core_memwr_t cmw = {
               .vert_id       = mvid,
               .mem_id        = mw->mem_nid,
               .clk_net       = clk_nid,
               .clk_bit       = em.clk_bit,
               .clk_edge      = em.edge,
               .clk_t0        = em.clk_t0,
               .rst_net       = -1,
               .rst_bit       = 0,
               .rst_edge      = CORE_EDGE_NONE,
               .xedge_rst_net = -1,
               .en_v          = en_v,
               .addr_v        = mw->addr_v,
               .data_v        = mw->data_v,
               .bit_lo        = mw->bit_lo,
               .bit_width     = mw->bit_width,
            };
            ctx->r->verts.items[mvid].aux_id = (int32_t)ctx->r->memwrs.count;
            ctx->r->verts.items[mvid].a = en_v;
            ctx->r->verts.items[mvid].b = mw->addr_v;
            ctx->r->verts.items[mvid].c = mw->data_v;
            APUSH(ctx->r->memwrs, cmw);
         }
         ACLEAR(ctx->pending_memwrs);
         free(var_live);
         free(var_rst);

         for (unsigned i = 0; i < ns; i++) {
            if (!ctx->sig_written[i] && !rst_wr[i])
               continue;
            vc_sig_t *sg = &(ctx->sigs.items[i]);
            const int32_t target_nid = core_net_find(ctx->r, sg->net_id);
            const bool is_slice_ff = !ctx->sig_wr_whole[i]
               && !rst_wh[i]
               && ctx->sig_written[i]
               && !(ctx->sig_wr_lo[i] == 0 && ctx->sig_wr_hi[i] == sg->ti.width);

            if (is_slice_ff) {
               // Synthetic per-slice FF net assembled into parent via slice_wrs
               const uint32_t lo = ctx->sig_wr_lo[i];
               const uint32_t hi = ctx->sig_wr_hi[i];
               const uint32_t sw = hi - lo;
               int32_t sub_nid = vc_add_net(ctx->r, sw, false,
                                            sg->ti.is_two_state,
                                            CORE_NET_FF
                                            | (sg->ti.elem_kind == VISIG_STD_LOGIC
                                               ? CORE_NET_INIT_STD_U : 0u),
                                            sg->owner_block,
                                            (vc_suppress_names > 0
                                             || ctx->r->nets.items[target_nid].hier_name == NULL)
                                            ? NULL
                                            : ident_sprintf("%s$sl%u_%u",
                                                            istr(ctx->r->nets.items[target_nid].hier_name),
                                                            lo, hi));
               if (ctx->pending_guards.count > 0)
                  ctx->r->nets.items[sub_nid].flags |= CORE_NET_GUARD_ROOT;
               int32_t d_v = vc_wrap_pending_guards(
                  ctx, vc_extract(ctx->r, ctx->sig_val[i], lo, sw));
               int32_t rv = (rst_wr[i] && rst_vals[i] >= 0)
                  ? vc_extract(ctx->r, rst_vals[i], lo, sw) : -1;
               const int32_t fvid = vc_add_vert(ctx->r, CORE_OP_FF, sw, false,
                                                sg->ti.is_two_state);
               core_ff_t ff = {
                  .vert_id       = fvid,
                  .net_id        = sub_nid,
                  .clk_net       = clk_nid,
                  .clk_bit       = em.clk_bit,
                  .clk_edge      = em.edge,
                  .clk_t0        = em.clk_t0,
                  .rst_net       = (rv >= 0) ? rst_nid : -1,
                  .rst_bit       = (rv >= 0) ? rst_bit : 0,
                  .rst_edge      = (rv >= 0) ? rst_edge : CORE_EDGE_NONE,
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
               {
                  vc_ff_bind_t fb = {
                     .sig_idx = (int32_t)i,
                     .net_id  = sub_nid,
                     .bit_off = sg->ti.width - (lo + sw),
                     .width   = sw,
                     .flags   = vc_state_flags(&sg->ti),
                  };
                  APUSH(ctx->ff_binds, fb);
               }
               if (!vc_attach_comb_driver(ctx, (int32_t)i,
                                          vc_net_rd(ctx->r, sub_nid),
                                          lo, hi, false)) {
                  free(rst_vals); free(rst_wr); free(rst_wh);
                  return false;
               }
               continue;
            }

            if (sg->driven_whole || sg->driven_by_ff || sg->has_slice_drv) {
               free(rst_vals); free(rst_wr); free(rst_wh);
               return vc_fail(ctx, "multiple drivers on FF signal");
            }
            sg->driven_by_ff = true;
            sg->driver_count++;
            ctx->r->nets.items[target_nid].flags |= CORE_NET_FF;

            int32_t d_v = ctx->sig_written[i]
               ? ctx->sig_val[i] : vc_net_rd(ctx->r, target_nid);
            if (ctx->pending_guards.count > 0)
               ctx->r->nets.items[target_nid].flags |= CORE_NET_GUARD_ROOT;
            d_v = vc_wrap_pending_guards(ctx, d_v);
            int32_t rv = (rst_wr[i] && rst_vals[i] >= 0) ? rst_vals[i] : -1;
            int32_t ff_rst_nid = (rv >= 0) ? rst_nid : -1;
            core_edge_t ff_rst_edge = (rv >= 0) ? rst_edge : CORE_EDGE_NONE;

            const int32_t fvid = vc_add_vert(ctx->r, CORE_OP_FF, sg->ti.width,
                                             sg->ti.is_signed,
                                             sg->ti.is_two_state);
            core_ff_t ff = {
               .vert_id       = fvid,
               .net_id        = target_nid,
               .clk_net       = clk_nid,
               .clk_bit       = em.clk_bit,
               .clk_edge      = em.edge,
               .clk_t0        = em.clk_t0,
               .rst_net       = ff_rst_nid,
               .rst_bit       = (rv >= 0) ? rst_bit : 0,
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
            {
               vc_ff_bind_t fb = {
                  .sig_idx = (int32_t)i,
                  .net_id  = target_nid,
                  .bit_off = 0,
                  .width   = sg->ti.width,
                  .flags   = vc_state_flags(&sg->ti),
               };
               APUSH(ctx->ff_binds, fb);
            }
         }

         free(rst_vals);
         free(rst_wr);
         free(rst_wh);
         if (ctx->pending_guards.count > 0) {
            ACLEAR(ctx->pending_guards);
            return vc_fail(ctx, "assert/report in clocked process without state");
         }
         return true;
      }
   }

   // Combinational (or init-only constant tie-off) process
   const unsigned ns = ctx->sigs.count;
   const unsigned nv = ctx->vars.count;
   int32_t *comb_sentinels = NULL;
   const unsigned sent_base = ctx->r->verts.count;
   unsigned sent_end = sent_base;
   if (!is_init_only && nv > 0) {
      comb_sentinels = xmalloc_array(nv, sizeof(int32_t));
      for (unsigned i = 0; i < nv; i++) {
         vc_var_t *v = &(ctx->vars.items[i]);
         if (vc_ast_var_is_assigned(proc, v->decl)) {
            comb_sentinels[i] = vc_add_vert(ctx->r, CORE_OP_OPAQUE,
                                            v->ti.width, v->ti.is_signed,
                                            v->ti.is_two_state);
            v->cur_v = comb_sentinels[i];
            v->is_const_int = false;
         }
         else
            comb_sentinels[i] = -1;
      }
      sent_end = ctx->r->verts.count;
   }
   for (unsigned i = 0; i < ns; i++) ctx->sig_val[i] = -1;
   memset(ctx->sig_written, 0, ns);
   memset(ctx->sig_wr_whole, 0, ns);

   if (!vc_lower_stmt_list(ctx, proc, 0, body_end, false)) {
      free(comb_sentinels);
      return false;
   }

   if (comb_sentinels != NULL && sent_end > sent_base) {
      const unsigned nsent = sent_end - sent_base;
      const unsigned nverts = ctx->r->verts.count;
      uint8_t *sent_ref = xcalloc_array(nsent, 1);
      uint64_t *sent_bloom = xcalloc_array(MAX(1u, nverts - sent_base),
                                           sizeof(uint64_t));
      bool bloom_ok = true;
      for (unsigned vi = 0; vi < nv; vi++) {
         const int32_t svid = comb_sentinels[vi];
         if (svid >= (int32_t)sent_base && svid < (int32_t)sent_end)
            sent_bloom[svid - sent_base] |= (1ULL << (vi & 63u));
      }
      // Single pass over only vertices created in this process
      for (unsigned i = sent_end; i < nverts; i++) {
         const core_vert_t *ov = &(ctx->r->verts.items[i]);
         if (ov->op == CORE_OP_CONST || ov->op == CORE_OP_OPAQUE
             || ov->op == CORE_OP_NET_RD)
            continue;
         uint64_t bm = 0;
         if (ov->op == CORE_OP_MEM_RD) {
            if (ov->b >= 0) {
               if ((unsigned)ov->b >= i) bloom_ok = false;
               else if (ov->b >= (int32_t)sent_base) {
                  if (ov->b < (int32_t)sent_end) sent_ref[ov->b - sent_base] = 1;
                  bm |= sent_bloom[ov->b - sent_base];
               }
            }
            if (ov->c >= 0) {
               if ((unsigned)ov->c >= i) bloom_ok = false;
               else if (ov->c >= (int32_t)sent_base) {
                  if (ov->c < (int32_t)sent_end) sent_ref[ov->c - sent_base] = 1;
                  bm |= sent_bloom[ov->c - sent_base];
               }
            }
            sent_bloom[i - sent_base] = bm;
            continue;
         }
         if (ov->a >= 0) {
            if ((unsigned)ov->a >= i) bloom_ok = false;
            else if (ov->a >= (int32_t)sent_base) {
               if (ov->a < (int32_t)sent_end) sent_ref[ov->a - sent_base] = 1;
               bm |= sent_bloom[ov->a - sent_base];
            }
         }
         if (ov->b >= 0) {
            if ((unsigned)ov->b >= i) bloom_ok = false;
            else if (ov->b >= (int32_t)sent_base) {
               if (ov->b < (int32_t)sent_end) sent_ref[ov->b - sent_base] = 1;
               bm |= sent_bloom[ov->b - sent_base];
            }
         }
         if (ov->c >= 0) {
            if ((unsigned)ov->c >= i) bloom_ok = false;
            else if (ov->c >= (int32_t)sent_base) {
               if (ov->c < (int32_t)sent_end) sent_ref[ov->c - sent_base] = 1;
               bm |= sent_bloom[ov->c - sent_base];
            }
         }
         if (ov->nargs > 0 && ov->arg_off + ov->nargs <= ctx->r->arg_pool.count) {
            for (uint32_t k = 0; k < ov->nargs; k++) {
               const int32_t av = ctx->r->arg_pool.items[ov->arg_off + k];
               if (av >= 0) {
                  if ((unsigned)av >= i) bloom_ok = false;
                  else if (av >= (int32_t)sent_base) {
                     if (av < (int32_t)sent_end) sent_ref[av - sent_base] = 1;
                     bm |= sent_bloom[av - sent_base];
                  }
               }
            }
         }
         sent_bloom[i - sent_base] = bm;
      }
      if (!bloom_ok) {
         free(sent_bloom);
         sent_bloom = NULL;
      }
      A(int32_t) wr_sigs = AINIT;
      for (unsigned si = 0; si < ns; si++) {
         if (!ctx->sig_written[si] || ctx->sig_val[si] < 0)
            continue;
         const int32_t sv = ctx->sig_val[si];
         if (sv >= (int32_t)sent_base && sv < (int32_t)sent_end)
            sent_ref[sv - sent_base] = 1;
         APUSH(wr_sigs, sv);
      }
      vc_sent_key_t *memo = NULL;
      for (unsigned vi = 0; vi < nv; vi++) {
         const int32_t svid = comb_sentinels[vi];
         if (svid < 0 || !sent_ref[svid - sent_base])
            continue;
         const uint64_t sbit = 1ULL << (vi & 63u);
         for (unsigned wi = 0; wi < wr_sigs.count; wi++) {
            const int32_t root_v = wr_sigs.items[wi];
            if (sent_bloom != NULL
                && (root_v < (int32_t)sent_base
                    || (sent_bloom[root_v - sent_base] & sbit) == 0))
               continue;
            if (memo == NULL)
               memo = xmalloc_array(VC_SENT_MEMO_CAP, sizeof(vc_sent_key_t));
            memset(memo, 0xff, VC_SENT_MEMO_CAP * sizeof(vc_sent_key_t));
            unsigned budget = 65536;
            const uint32_t sw = ctx->r->verts.items[root_v].width;
            if (vc_range_uses_sentinel(ctx->r, root_v, svid, 0, sw,
                                       &budget, memo, sent_bloom,
                                       sent_base, sbit)) {
               ACLEAR(wr_sigs);
               free(sent_ref);
               free(sent_bloom);
               free(memo);
               free(comb_sentinels);
               return vc_fail_at(ctx, "combinational variable read before write (latch)",
                                 proc);
            }
         }
         for (unsigned gi = 0; gi < ctx->pending_guards.count; gi++) {
            const int32_t gvid = ctx->pending_guards.items[gi];
            if (gvid < 0)
               continue;
            if (sent_bloom != NULL
                && (gvid < (int32_t)sent_base
                    || (sent_bloom[gvid - sent_base] & sbit) == 0))
               continue;
            if (memo == NULL)
               memo = xmalloc_array(VC_SENT_MEMO_CAP, sizeof(vc_sent_key_t));
            memset(memo, 0xff, VC_SENT_MEMO_CAP * sizeof(vc_sent_key_t));
            unsigned budget = 65536;
            const uint32_t gw = ctx->r->verts.items[gvid].width;
            if (vc_range_uses_sentinel(ctx->r, gvid, svid, 0, gw,
                                       &budget, memo, sent_bloom,
                                       sent_base, sbit)) {
               ACLEAR(wr_sigs);
               free(sent_ref);
               free(sent_bloom);
               free(memo);
               free(comb_sentinels);
               return vc_fail_at(ctx, "combinational variable read before write (latch)",
                                 proc);
            }
         }
         // Sentinel is proven dead in all outputs & guards: neutralize it to
         // a zero constant so core-sched never rejects it as a live opaque.
         core_vert_t *sv = &(ctx->r->verts.items[svid]);
         if (sv->op == CORE_OP_OPAQUE) {
            const uint32_t nw = core_nwords(sv->width);
            sv->op = CORE_OP_CONST;
            sv->const_off = ctx->r->const_a.count;
            sv->const_nwords = nw;
            sv->is_two_state = 1;
            sv->a = sv->b = sv->c = -1;
            for (uint32_t w = 0; w < nw; w++) {
               APUSH(ctx->r->const_a, 0);
               APUSH(ctx->r->const_b, 0);
            }
         }
      }
      ACLEAR(wr_sigs);
      free(sent_ref);
      free(sent_bloom);
      free(memo);
      free(comb_sentinels);
   }
   else if (comb_sentinels != NULL) {
      free(comb_sentinels);
   }

   for (unsigned i = 0; i < ns; i++) {
      if (!ctx->sig_written[i])
         continue;
      const vc_sig_t *sg = &(ctx->sigs.items[i]);
      const bool is_whole = (ctx->sig_wr_whole[i] != 0)
         || (ctx->sig_wr_lo[i] == 0 && ctx->sig_wr_hi[i] == sg->ti.width);
      int32_t val_v = ctx->sig_val[i];
      if (!is_whole) {
         // Extract slice BEFORE wrapping pending guards to avoid bogus SCCs (P1-15)
         const uint32_t w = ctx->sig_wr_hi[i] - ctx->sig_wr_lo[i];
         if (ctx->r->verts.items[val_v].width != w)
            val_v = vc_extract(ctx->r, val_v, ctx->sig_wr_lo[i], w);
      }
      if (!vc_attach_comb_driver(ctx, (int32_t)i, val_v,
                                 ctx->sig_wr_lo[i], ctx->sig_wr_hi[i],
                                 ctx->sig_wr_whole[i] != 0))
         return false;
   }
   if (ctx->pending_guards.count > 0) {
      // Attach comb assert/report guards to a dedicated un-DCEable synthetic
      // comb root so dead sig[0] or zero-write processes never drop guards.
      // Seed its base value with a 1-bit XOR reduction over guard trigger
      // inputs so multi-partition scheduling keeps sensitivity deps attached.
      int32_t seed_v = -1;
      for (unsigned gi = 0; gi < ctx->pending_guards.count; gi++) {
         const int32_t gv_id = ctx->pending_guards.items[gi];
         const int32_t tv = ctx->r->verts.items[gv_id].a;
         if (tv < 0)
            continue;
         int32_t b = tv;
         if (ctx->r->verts.items[b].width > 1u)
            b = vc_extract(ctx->r, b, 0, 1u);
         if (!ctx->r->verts.items[b].is_two_state)
            b = vc_unary(ctx->r, CORE_OP_COERCE_2S, 1, false, true, b);
         seed_v = (seed_v < 0)
            ? b : vc_binary(ctx->r, CORE_OP_XOR, 1, false, true, seed_v, b);
      }
      if (seed_v < 0)
         seed_v = vc_const_u64(ctx->r, 1, false, true, 0, 0);
      ident_t gn = ident_sprintf("%s.%s$grd", istr(ctx->root_name),
                                 istr(tree_ident(proc)));
      int32_t gnid = vc_add_net(ctx->r, 1, false, true,
                                CORE_NET_WRITABLE | CORE_NET_PROC_COMB
                                | CORE_NET_GUARD_ROOT,
                                ctx->cur_block, gn);
      int32_t gv = vc_wrap_pending_guards(ctx, seed_v);
      ctx->r->nets.items[gnid].driver_v = gv;
   }
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Hierarchical Port Map Binding (Child T_BLOCK -> Parent Signals)

static bool vc_connect_child_ports(vc_ctx_t *ctx, tree_t child)
{
   tree_t parent = (tree_t)hash_get(ctx->block_parent, child);
   const int nparams = tree_params(child);
   for (int i = 0; i < nparams; i++) {
      tree_t p = tree_param(child, i);
      tree_t actual = tree_value(p);
      if (tree_kind(actual) == T_OPEN)
         continue;

      ctx->cur_block = child;
      tree_t formal_e = NULL;
      tree_t fdecl = NULL;
      bool formal_is_slice = false;
      uint32_t f_lo = 0, f_hi = 0;

      if (tree_subkind(p) == P_POS) {
         fdecl = tree_port(child, tree_pos(p));
      }
      else {
         formal_e = tree_name(p);
         if (tree_kind(formal_e) == T_TYPE_CONV
             || tree_kind(formal_e) == T_CONV_FUNC)
            formal_e = tree_value(formal_e);
         if (tree_kind(formal_e) == T_REF)
            fdecl = tree_ref(formal_e);
         else if (tree_kind(formal_e) == T_ARRAY_REF
                  && tree_kind(tree_value(formal_e)) == T_REF) {
            fdecl = tree_ref(tree_value(formal_e));
            int32_t fsidx = vc_find_sig_in_block(ctx, child, fdecl);
            int64_t idx = 0;
            if (fsidx < 0
                || !vc_eval_const_int(ctx, tree_value(tree_param(formal_e, 0)), &idx))
               return vc_fail(ctx, "unsupported formal array ref");
            int64_t bit = vc_idx_to_bit(&(ctx->sigs.items[fsidx].ti), idx);
            if (bit < 0 || bit >= (int64_t)ctx->sigs.items[fsidx].ti.width)
               return vc_fail(ctx, "formal array ref OOB");
            formal_is_slice = true;
            f_lo = (uint32_t)bit;
            f_hi = f_lo + 1u;
         }
         else if (tree_kind(formal_e) == T_ARRAY_SLICE
                  && tree_kind(tree_value(formal_e)) == T_REF) {
            fdecl = tree_ref(tree_value(formal_e));
            int32_t fsidx = vc_find_sig_in_block(ctx, child, fdecl);
            tree_t rng = tree_range(formal_e, 0);
            int64_t l = 0, r = 0;
            if (fsidx < 0 || !vc_eval_range(ctx, rng, &l, &r, NULL))
               return vc_fail(ctx, "unsupported formal slice");
            const vc_type_info_t *fti = &(ctx->sigs.items[fsidx].ti);
            int64_t b0 = vc_idx_to_bit(fti, l), b1 = vc_idx_to_bit(fti, r);
            f_lo = (uint32_t)MIN(b0, b1);
            f_hi = (uint32_t)MAX(b0, b1) + 1u;
            formal_is_slice = !(f_lo == 0 && f_hi == fti->width);
         }
         else
            return vc_fail(ctx, "unsupported formal port map");
      }

      // Composite port map (whole record or unpacked array port)
      if (formal_e == NULL || tree_kind(formal_e) == T_REF || tree_kind(formal_e) == T_RECORD_REF) {
         tree_t fref = (formal_e != NULL) ? formal_e : NULL;
         uint32_t fstart = 0, fcnt = 0;
         type_t ftype = NULL;
         bool have_f = false;
         if (fref != NULL && tree_kind(fref) == T_RECORD_REF)
            have_f = vc_resolve_sig_leaf_range(ctx, child, fref, &fstart, &fcnt, &ftype);
         else if (fdecl != NULL) {
            vc_decl_entry_t *fde = vc_find_decl_in_block(ctx, child, fdecl);
            if (fde != NULL && !fde->is_mem && fde->n_leaves > 1) {
               fstart = fde->leaf_start;
               fcnt   = fde->n_leaves;
               ftype  = fde->type;
               have_f = true;
            }
         }
         if (have_f && fcnt > 1) {
            const port_mode_t cmode = ctx->sigs.items[fstart].port_mode;
            ctx->cur_block = parent;
            uint32_t astart = 0, acnt = 0;
            if (vc_resolve_sig_leaf_range(ctx, parent, actual, &astart, &acnt, NULL)
                && acnt == fcnt) {
               for (uint32_t k = 0; k < fcnt; k++) {
                  if (cmode == PORT_IN) {
                     const int32_t fnid = core_net_find(ctx->r, ctx->sigs.items[fstart + k].net_id);
                     const int32_t anid = core_net_find(ctx->r, ctx->sigs.items[astart + k].net_id);
                     if (fnid != anid
                         && ctx->sigs.items[fstart + k].ti.width == ctx->sigs.items[astart + k].ti.width
                         && ctx->sigs.items[fstart + k].ti.is_two_state == ctx->sigs.items[astart + k].ti.is_two_state) {
                        ctx->r->nets.items[fnid].alias_to = anid;
                        ctx->r->n_collapsed_nets++;
                     }
                     else {
                        int32_t av = vc_net_rd(ctx->r, anid);
                        av = vc_resize(ctx->r, av, ctx->sigs.items[fstart + k].ti.width,
                                       ctx->sigs.items[fstart + k].ti.is_signed);
                        if (!vc_attach_comb_driver(ctx, (int32_t)(fstart + k), av, 0,
                                                   ctx->sigs.items[fstart + k].ti.width, true))
                           return false;
                     }
                  }
                  else if (cmode == PORT_OUT || cmode == PORT_BUFFER) {
                     int32_t fv = vc_net_rd(ctx->r, ctx->sigs.items[fstart + k].net_id);
                     fv = vc_resize(ctx->r, fv, ctx->sigs.items[astart + k].ti.width,
                                    ctx->sigs.items[astart + k].ti.is_signed);
                     if (!vc_attach_comb_driver(ctx, (int32_t)(astart + k), fv, 0,
                                                ctx->sigs.items[astart + k].ti.width, true))
                        return false;
                     if (ctx->in_port_cutout) {
                        if (ctx->cutout_drv_nids == NULL)
                           ctx->cutout_drv_nids = hset_new(16);
                        const int32_t an = core_net_find(
                           ctx->r, ctx->sigs.items[astart + k].net_id);
                        hset_insert(ctx->cutout_drv_nids, (void *)(intptr_t)(an + 1));
                     }
                  }
                  else
                     return vc_fail(ctx, "inout composite child port");
               }
               continue;
            }
            // Composite IN port mapped to aggregate / constant
            if (cmode == PORT_IN) {
               for (uint32_t k = 0; k < fcnt; k++) {
                  ctx->sig_val[fstart + k] = -1;
                  ctx->sig_written[fstart + k] = 0;
                  ctx->sig_wr_whole[fstart + k] = 0;
               }
               if (!vc_lower_composite_assign(ctx, fstart, fcnt, ftype, actual, false))
                  return false;
               for (uint32_t k = 0; k < fcnt; k++) {
                  if (ctx->sig_written[fstart + k]) {
                     if (!vc_attach_comb_driver(ctx, (int32_t)(fstart + k),
                                                ctx->sig_val[fstart + k], 0,
                                                ctx->sigs.items[fstart + k].ti.width, true))
                        return false;
                  }
               }
               continue;
            }
            return vc_fail(ctx, "unsupported composite port map");
         }
      }

      const int32_t fsidx = (formal_e != NULL && tree_kind(formal_e) == T_RECORD_REF)
         ? ({ uint32_t s0 = 0, c0 = 0; vc_resolve_sig_leaf_range(ctx, child, formal_e, &s0, &c0, NULL) && c0 == 1 ? (int32_t)s0 : -1; })
         : vc_find_sig_in_block(ctx, child, fdecl);
      if (fsidx < 0)
         return vc_fail(ctx, "unregistered formal port");
      const port_mode_t mode = ctx->sigs.items[fsidx].port_mode;

      // Actual expressions are evaluated in the parent block's lexical scope
      ctx->cur_block = parent;

      if (mode == PORT_IN) {
         // Fast zero-cost alias when whole formal maps to whole actual signal
         if (!formal_is_slice && tree_kind(actual) == T_REF) {
            const int32_t asidx = vc_find_sig_idx(ctx, tree_ref(actual));
            if (asidx >= 0
                && ctx->sigs.items[asidx].ti.width == ctx->sigs.items[fsidx].ti.width
                && ctx->sigs.items[asidx].ti.is_two_state == ctx->sigs.items[fsidx].ti.is_two_state
                && !ctx->sigs.items[fsidx].driven_whole
                && !ctx->sigs.items[fsidx].has_slice_drv) {
               const int32_t fnid = core_net_find(ctx->r, ctx->sigs.items[fsidx].net_id);
               const int32_t anid = core_net_find(ctx->r, ctx->sigs.items[asidx].net_id);
               if (fnid != anid) {
                  ctx->r->nets.items[fnid].alias_to = anid;
                  ctx->r->n_collapsed_nets++;
               }
               continue;
            }
         }
         int32_t rhs = vc_lower_expr(ctx, actual, false);
         if (rhs < 0)
            return false;
         if (formal_is_slice) {
            if (!vc_attach_comb_driver(ctx, fsidx, rhs, f_lo, f_hi, false))
               return false;
         }
         else {
            rhs = vc_resize(ctx->r, rhs, ctx->sigs.items[fsidx].ti.width,
                            ctx->sigs.items[fsidx].ti.is_signed);
            if (!vc_attach_comb_driver(ctx, fsidx, rhs, 0,
                                       ctx->sigs.items[fsidx].ti.width, true))
               return false;
         }
      }
      else if (mode == PORT_OUT || mode == PORT_BUFFER) {
         int32_t fval = vc_net_rd(ctx->r, ctx->sigs.items[fsidx].net_id);
         if (formal_is_slice)
            fval = vc_extract(ctx->r, fval, f_lo, f_hi - f_lo);

         tree_t act = actual;
         if (tree_kind(act) == T_TYPE_CONV || tree_kind(act) == T_CONV_FUNC)
            act = tree_value(act);
         uint32_t astart = 0, acnt = 0;
         int32_t target_sidx = -1;
         bool target_whole = true;
         uint32_t target_lo = 0, target_width = 0;
         if (vc_resolve_sig_leaf_range(ctx, parent, act, &astart, &acnt, NULL)
             && acnt == 1) {
            const int32_t asidx = (int32_t)astart;
            target_sidx = asidx;
            fval = vc_resize(ctx->r, fval, ctx->sigs.items[asidx].ti.width,
                             ctx->sigs.items[asidx].ti.is_signed);
            if (!vc_attach_comb_driver(ctx, asidx, fval, 0,
                                       ctx->sigs.items[asidx].ti.width, true))
               return false;
         }
         else if (tree_kind(act) == T_REF) {
            const int32_t asidx = vc_find_sig_idx(ctx, tree_ref(act));
            if (asidx < 0)
               return vc_fail(ctx, "unknown actual out port");
            target_sidx = asidx;
            fval = vc_resize(ctx->r, fval, ctx->sigs.items[asidx].ti.width,
                             ctx->sigs.items[asidx].ti.is_signed);
            if (!vc_attach_comb_driver(ctx, asidx, fval, 0,
                                       ctx->sigs.items[asidx].ti.width, true))
               return false;
         }
         else if (tree_kind(act) == T_ARRAY_REF && tree_params(act) == 1) {
            uint32_t bs = 0, bc = 0;
            int64_t idx = 0;
            if (!vc_resolve_sig_leaf_range(ctx, parent, tree_value(act), &bs, &bc, NULL)
                || bc != 1
                || !vc_eval_const_int(ctx, tree_value(tree_param(act, 0)), &idx))
               return vc_fail_at(ctx, "unsupported actual array ref out", act);
            const int32_t asidx = (int32_t)bs;
            target_sidx = asidx;
            const vc_type_info_t *ati = &(ctx->sigs.items[asidx].ti);
            int64_t bit = vc_idx_to_bit(ati, idx);
            if (bit < 0 || bit >= (int64_t)ati->width)
               return vc_fail(ctx, "actual array ref out OOB");
            target_whole = (bit == 0 && ati->width == 1u);
            target_lo = (uint32_t)bit;
            target_width = 1u;
            if (!vc_attach_comb_driver(ctx, asidx, fval, (uint32_t)bit,
                                       (uint32_t)bit + 1u, target_whole))
               return false;
         }
         else if (tree_kind(act) == T_ARRAY_SLICE) {
            uint32_t bs = 0, bc = 0;
            tree_t rng = tree_range(act, 0);
            int64_t l = 0, r = 0;
            if (!vc_resolve_sig_leaf_range(ctx, parent, tree_value(act), &bs, &bc, NULL)
                || bc != 1 || !vc_eval_range(ctx, rng, &l, &r, NULL))
               return vc_fail_at(ctx, "unsupported actual slice out", act);
            const int32_t asidx = (int32_t)bs;
            target_sidx = asidx;
            const vc_type_info_t *ati = &(ctx->sigs.items[asidx].ti);
            int64_t b0 = vc_idx_to_bit(ati, l), b1 = vc_idx_to_bit(ati, r);
            uint32_t alo = (uint32_t)MIN(b0, b1);
            uint32_t ahi = (uint32_t)MAX(b0, b1) + 1u;
            target_whole = (alo == 0 && ahi == ati->width);
            target_lo = alo;
            target_width = ahi - alo;
            if (!vc_attach_comb_driver(ctx, asidx, fval, alo, ahi,
                                       target_whole))
               return false;
         }
         else
            return vc_fail(ctx, "unsupported actual out port");
         if (ctx->in_port_cutout && target_sidx >= 0) {
            if (target_whole) {
               if (ctx->cutout_drv_nids == NULL)
                  ctx->cutout_drv_nids = hset_new(16);
               const int32_t an = core_net_find(
                  ctx->r, ctx->sigs.items[target_sidx].net_id);
               hset_insert(ctx->cutout_drv_nids, (void *)(intptr_t)(an + 1));
            }
            else {
               const int32_t an = core_net_find(
                  ctx->r, ctx->sigs.items[target_sidx].net_id);
               bool seen = false;
               for (unsigned pi = 0; pi < ctx->cutout_partial_nids.count; pi++) {
                  if (ctx->cutout_partial_nids.items[pi] == an) {
                     seen = true;
                     break;
                  }
               }
               if (!seen)
                  APUSH(ctx->cutout_partial_nids, an);
               vc_cutout_slice_t cs = {
                  .nid   = an,
                  .lo    = target_lo,
                  .width = target_width,
               };
               APUSH(ctx->cutout_slices, cs);
               if (vc_dump_enabled(1))
                  printf("VHDL-CORE: cutout_partial_drv child=%s actual_sidx=%d\n",
                         child ? istr(tree_ident(child)) : "?", target_sidx);
            }
         }
      }
      else
         return vc_fail(ctx, "inout child port");
   }
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Hierarchical Subtree Region Builder (M3.2)

static bool vc_block_is_port_cutout_candidate_ex(tree_t block,
                                                 bool allow_input_only);

static bool vc_block_is_vlog_cutout(tree_t block)
{
   tree_t hier = tree_decl(block, 0);
   if (hier != NULL && tree_kind(hier) == T_HIER
       && tree_subkind(hier) == T_VERILOG)
      return true;
   const int nstmts = tree_stmts(block);
   if (nstmts == 1 && tree_kind(tree_stmt(block, 0)) == T_BLOCK) {
      tree_t ch = tree_stmt(block, 0);
      tree_t chier = tree_decl(ch, 0);
      if (chier != NULL && tree_kind(chier) == T_HIER
          && tree_subkind(chier) == T_VERILOG)
         return true;
   }
   return false;
}

static bool vc_vlog_block_is_cutout_candidate(tree_t block)
{
   return vc_block_is_vlog_cutout(block)
      && vc_block_is_port_cutout_candidate_ex(block, true);
}

#define VHDL_CORE_AUTO_MIN_FFS 256u

typedef A(tree_t) vc_tree_list_t;

typedef struct {
   core_region_t *r;
   vc_tree_list_t absorbed;
} vc_saved_reg_t;

typedef struct {
   hash_t *proc_cache;
   hash_t *prescan_cache;
   hash_t *ff_bound_cache;
   hset_t *lower_fail_blocks;
   hset_t *surgical_cutouts;
   hset_t *auto_reject_blocks;
   hash_t *auto_saved_regions;
   A(vc_saved_reg_t *) auto_saved_list;
} vc_walk_cache_t;

static vc_walk_cache_t *g_vc_walk_cache = NULL;

static unsigned vc_count_subtree_procs(tree_t block, bool *has_non_vhdl,
                                       bool *has_fused_vlog)
{
   if (g_vc_walk_cache != NULL && g_vc_walk_cache->proc_cache != NULL) {
      uintptr_t cached = (uintptr_t)hash_get(g_vc_walk_cache->proc_cache, block);
      if (cached != 0) {
         if ((cached & 2u) && has_non_vhdl != NULL)
            *has_non_vhdl = true;
         if ((cached & 4u) && has_fused_vlog != NULL)
            *has_fused_vlog = true;
         return (unsigned)(cached >> 3);
      }
   }
   bool loc_non = false, loc_fused = false;
   unsigned cnt = 0;
   if (vc_block_is_vlog_cutout(block)) {
      if (svcore_can_fuse_into_vhdl(block))
         loc_fused = true;
      else if (!vc_block_is_port_cutout_candidate_ex(block, true))
         loc_non = true;
   }
   else {
      const int nstmts = tree_stmts(block);
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(block, i);
         if (tree_kind(s) == T_PROCESS)
            cnt++;
         else if (tree_kind(s) == T_PSL_DIRECT)
            loc_non = true;
         else if (tree_kind(s) == T_BLOCK)
            cnt += vc_count_subtree_procs(s, &loc_non, &loc_fused);
      }
   }
   if (loc_non && has_non_vhdl != NULL)
      *has_non_vhdl = true;
   if (loc_fused && has_fused_vlog != NULL)
      *has_fused_vlog = true;
   if (g_vc_walk_cache != NULL && g_vc_walk_cache->proc_cache != NULL) {
      uintptr_t val = ((uintptr_t)cnt << 3) | (loc_fused ? 4u : 0u)
         | (loc_non ? 2u : 0u) | 1u;
      hash_put(g_vc_walk_cache->proc_cache, block, (void *)val);
   }
   return cnt;
}

static void vc_load_block_generics(vc_ctx_t *ctx, tree_t block)
{
   ACLEAR(ctx->gen_vals);
   if (ctx->gen_map != NULL) {
      hash_free(ctx->gen_map);
      ctx->gen_map = NULL;
   }
   if (ctx->gen_expr_map != NULL) {
      hash_free(ctx->gen_expr_map);
      ctx->gen_expr_map = NULL;
   }
   // Collect ancestor chain from outer_anc -> root -> block so outer generics resolve first
   tree_t chain[64];
   int depth = 0;
   for (tree_t cur = block; cur != NULL && depth < 32; ) {
      chain[depth++] = cur;
      cur = (ctx->block_parent != NULL)
         ? (tree_t)hash_get(ctx->block_parent, cur) : NULL;
   }
   for (int ai = 0; ai < ctx->n_outer_anc; ai++) {
      tree_t b = ctx->outer_anc[ai];
      const int ngens = tree_generics(b);
      const int ngmaps = tree_genmaps(b);
      for (int i = 0; i < ngmaps; i++) {
         tree_t gm = tree_genmap(b, i);
         tree_t gdecl = NULL;
         if (tree_subkind(gm) == P_POS && tree_pos(gm) < (unsigned)ngens)
            gdecl = tree_generic(b, tree_pos(gm));
         else if (tree_subkind(gm) == P_NAMED && tree_kind(tree_name(gm)) == T_REF)
            gdecl = tree_ref(tree_name(gm));
         if (gdecl != NULL) {
            if (ctx->gen_expr_map == NULL)
               ctx->gen_expr_map = hash_new(32);
            hash_put(ctx->gen_expr_map, gdecl, tree_value(gm));
            int64_t gv = 0;
            if (vc_eval_const_int(ctx, tree_value(gm), &gv)) {
               if (ctx->gen_map == NULL)
                  ctx->gen_map = hash_new(32);
               const uintptr_t idx = ctx->gen_vals.count;
               APUSH(ctx->gen_vals, gv);
               hash_put(ctx->gen_map, gdecl, (void *)(idx + 1));
            }
         }
      }
   }
   for (int ci = depth - 1; ci >= 0; ci--) {
      tree_t b = chain[ci];
      const int ngens = tree_generics(b);
      const int ngmaps = tree_genmaps(b);
      for (int i = 0; i < ngmaps; i++) {
         tree_t gm = tree_genmap(b, i);
         tree_t gdecl = NULL;
         if (tree_subkind(gm) == P_POS && tree_pos(gm) < (unsigned)ngens)
            gdecl = tree_generic(b, tree_pos(gm));
         else if (tree_subkind(gm) == P_NAMED && tree_kind(tree_name(gm)) == T_REF)
            gdecl = tree_ref(tree_name(gm));
         if (gdecl != NULL) {
            if (ctx->gen_expr_map == NULL)
               ctx->gen_expr_map = hash_new(32);
            hash_put(ctx->gen_expr_map, gdecl, tree_value(gm));
            int64_t gv = 0;
            if (vc_eval_const_int(ctx, tree_value(gm), &gv)) {
               if (ctx->gen_map == NULL)
                  ctx->gen_map = hash_new(32);
               const uintptr_t idx = ctx->gen_vals.count;
               APUSH(ctx->gen_vals, gv);
               hash_put(ctx->gen_map, gdecl, (void *)(idx + 1));
            }
         }
      }
   }
}

static bool vc_block_is_readonly_cutout(tree_t block)
{
   // Must have 0 output/inout/buffer ports
   const int nports = tree_ports(block);
   for (int i = 0; i < nports; i++) {
      if (tree_subkind(tree_port(block, i)) != PORT_IN)
         return false;
   }

   bool has_obs_or_file = false;
   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      if (tree_kind(tree_decl(block, i)) == T_FILE_DECL)
         has_obs_or_file = true;
   }

   bool has_child_block = false;
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_PROCESS) {
         bool p_has_file = false;
         const int pnd = tree_decls(s);
         for (int d = 0; d < pnd; d++) {
            if (tree_kind(tree_decl(s, d)) == T_FILE_DECL)
               p_has_file = true;
         }
         if (p_has_file) {
            has_obs_or_file = true;
            continue;
         }
         if (vc_proc_is_readonly_observer(s)) {
            has_obs_or_file = true;
            continue;
         }
         if (nports > 0)
            continue;   // Entity with 100% PORT_IN cannot drive parent signals
         return false;
      }
      else if (tree_kind(s) == T_BLOCK) {
         if (!vc_block_is_readonly_cutout(s))
            return false;
         has_child_block = true;
      }
      else if (tree_kind(s) == T_PSL_DIRECT)
         return false;
   }
   return has_obs_or_file || has_child_block;
}

static bool vc_block_is_port_cutout_candidate_ex(tree_t block,
                                                 bool allow_input_only)
{
   const int nports = tree_ports(block);
   if (nports == 0)
      return false;
   bool has_out = false;
   for (int i = 0; i < nports; i++) {
      const port_mode_t pm = tree_subkind(tree_port(block, i));
      if (pm == PORT_INOUT || pm == PORT_LINKAGE)
         return false;
      if (pm == PORT_OUT || pm == PORT_BUFFER)
         has_out = true;
   }
   return has_out || allow_input_only;
}

static bool vc_block_is_port_cutout_candidate(tree_t block)
{
   return vc_block_is_port_cutout_candidate_ex(block, false);
}

static bool vc_ast_type_has_std_logic(type_t t)
{
   if (t == NULL)
      return false;
   t = type_base_recur(t);
   if (type_is_enum(t)) {
      if (type_enum_literals(t) == 9) {
         ident_t id = type_ident(t);
         if (id != NULL && strstr(istr(id), "STD_ULOGIC") != NULL)
            return true;
      }
      return false;
   }
   if (type_is_array(t))
      return vc_ast_type_has_std_logic(type_elem(t));
   if (type_is_record(t)) {
      const int nf = type_fields(t);
      for (int i = 0; i < nf; i++)
         if (vc_ast_type_has_std_logic(tree_type(type_field(t, i))))
            return true;
   }
   return false;
}

static bool vc_ast_is_edge_cond(tree_t expr)
{
   if (expr == NULL)
      return false;
   const tree_kind_t k = tree_kind(expr);
   if (k == T_FCALL) {
      tree_t ref = tree_ref(expr);
      if (ref != NULL) {
         ident_t id = tree_ident2(ref);
         const char *s = id != NULL ? istr(id) : "";
         if (strstr(s, "RISING_EDGE") != NULL
             || strstr(s, "FALLING_EDGE") != NULL)
            return true;
      }
   }
   return false;
}

static bool vc_ast_is_reset_name(tree_t expr)
{
   if (expr == NULL)
      return false;
   if (tree_kind(expr) == T_REF) {
      const char *s = istr(tree_ident(expr));
      if (strcasestr(s, "rst") != NULL || strcasestr(s, "reset") != NULL)
         return true;
   }
   else if (tree_kind(expr) == T_FCALL) {
      const int np = tree_params(expr);
      for (int i = 0; i < np; i++)
         if (vc_ast_is_reset_name(tree_value(tree_param(expr, i))))
            return true;
   }
   return false;
}

static void vc_ast_assign_has_std_cb(tree_t t, void *arg)
{
   bool *hit = arg;
   if (*hit || tree_kind(t) != T_SIGNAL_ASSIGN)
      return;
   tree_t tgt = tree_target(t);
   if (tgt == NULL)
      return;
   // Unwrap indexed/slice/record targets to the declared signal
   while (tree_kind(tgt) == T_ARRAY_REF || tree_kind(tgt) == T_ARRAY_SLICE
          || tree_kind(tgt) == T_RECORD_REF)
      tgt = tree_value(tgt);
   if (tree_kind(tgt) == T_REF && tree_has_ref(tgt)) {
      tree_t decl = tree_ref(tgt);
      if (decl != NULL && tree_kind(decl) == T_SIGNAL_DECL
          && !tree_has_value(decl)
          && vc_ast_type_has_std_logic(tree_type(decl)))
         *hit = true;
   }
}

static bool vc_ast_block_has_dirty_state(tree_t block, const char **why_out)
{
   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(block, i);
      if (tree_kind(d) != T_SIGNAL_DECL || tree_has_value(d))
         continue;
      type_t dt = tree_type(d);
      if (type_is_array(dt) && dimension_of(dt) == 1
          && !type_is_unconstrained(dt)
          && !vc_type_is_bit_vector(dt)
          && vc_ast_type_has_std_logic(type_elem(dt))) {
         tree_t rng = range_of(dt, 0);
         int64_t l = 0, rr = 0;
         if (vc_range_is_explicit(rng)
             && folded_int(tree_left(rng), &l)
             && folded_int(tree_right(rng), &rr)) {
            const int64_t len = (tree_subkind(rng) == RANGE_TO)
               ? (rr - l + 1) : (l - rr + 1);
            if (len > 64 && len <= 65536) {
               if (why_out != NULL) *why_out = "unreset_mem";
               return true;
            }
         }
      }
   }

   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      const tree_kind_t sk = tree_kind(s);
      if (sk == T_BLOCK && tree_ports(s) == 0) {
         // Recurse into generate blocks (no ports); stop at entity instances
         if (vc_ast_block_has_dirty_state(s, why_out))
            return true;
      }
      else if (sk == T_PROCESS) {
         if (vc_proc_is_readonly_observer(s))
            continue;
         const int pns = tree_stmts(s);
         int body_end = pns;
         if (body_end > 0 && tree_kind(tree_stmt(s, body_end - 1)) == T_WAIT)
            body_end--;
         if (body_end == 1 && tree_kind(tree_stmt(s, 0)) == T_IF) {
            tree_t top_if = tree_stmt(s, 0);
            if (tree_conds(top_if) == 1
                && tree_has_value(tree_cond(top_if, 0))
                && vc_ast_is_edge_cond(tree_value(tree_cond(top_if, 0)))) {
               tree_t cb = tree_cond(top_if, 0);
               bool has_sync_rst = false;
               if (tree_stmts(cb) == 1
                   && tree_kind(tree_stmt(cb, 0)) == T_IF) {
                  tree_t inner = tree_stmt(cb, 0);
                  if (tree_conds(inner) >= 2
                      && tree_has_value(tree_cond(inner, 0))
                      && vc_ast_is_reset_name(tree_value(tree_cond(inner, 0))))
                     has_sync_rst = true;
               }
               if (!has_sync_rst) {
                  bool hit = false;
                  tree_visit(cb, vc_ast_assign_has_std_cb, &hit);
                  if (hit) {
                     if (why_out != NULL) *why_out = "unreset_ff";
                     return true;
                  }
               }
            }
         }
      }
   }
   return false;
}

static inline bool vc_dump_enabled(int min_level)
{
   if (vc_suppress_dump > 0)
      return false;
   const char *denv = getenv("NVC_VHDL_CORE_DUMP");
   return denv != NULL && atoi(denv) >= min_level;
}

static bool vc_block_is_dirty_state_cutout(tree_t block, const char **why_out)
{
   const char *en = getenv("NVC_VHDL_DIRTY_CUTOUT");
   if (en == NULL || en[0] != '1')
      return false;
   if (!vc_block_is_port_cutout_candidate(block))
      return false;
   return vc_ast_block_has_dirty_state(block, why_out);
}

static bool vc_prescan_block(tree_t block, bool is_root,
                             const char **reason_out);
static bool vc_block_uses_root_9s_port(vc_ctx_t *ctx, tree_t block);
static unsigned vc_ast_block_max_ffs_ex(tree_t block, hset_t *skip_cutouts);

#define VC_MAX_9S_PERIPH_CUTOUTS 16u

static bool vc_collect_subtree_blocks(vc_ctx_t *ctx, tree_t block, tree_t parent)
{
   APUSH(ctx->r->blocks, block);
   if (parent != NULL)
      hash_put(ctx->block_parent, block, parent);
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_BLOCK) {
         const char *child_reason = NULL;
         if (vc_block_is_vlog_cutout(s) && svcore_can_fuse_into_vhdl(s)) {
            APUSH(ctx->fused_vlog_children, s);
            hash_put(ctx->block_parent, s, block);
            continue;
         }
         if (vc_vlog_block_is_cutout_candidate(s)) {
            tree_t sh = tree_decl(s, 0);
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            APUSH(ctx->port_cutouts, s);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         if (vc_block_is_readonly_cutout(s)) {
            tree_t sh = tree_decl(s, 0);
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         const char *dirty_why = NULL;
         if (vc_block_is_dirty_state_cutout(s, &dirty_why)) {
            tree_t sh = tree_decl(s, 0);
            if (vc_dump_enabled(1))
               printf("VHDL-CORE: dirty cutout %s (%s)\n",
                      (sh != NULL && tree_kind(sh) == T_HIER)
                      ? istr(tree_ident(sh)) : istr(tree_ident(s)),
                      dirty_why ?: "?");
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            APUSH(ctx->port_cutouts, s);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         if (ctx->root_9s_open_ports != NULL
             && ctx->n_9s_periph_cutouts < VC_MAX_9S_PERIPH_CUTOUTS
             && vc_block_is_port_cutout_candidate(s)
             && vc_block_uses_root_9s_port(ctx, s)
             && vc_ast_block_max_ffs_ex(s, NULL) <= 128u) {
            ctx->n_9s_periph_cutouts++;
            tree_t sh = tree_decl(s, 0);
            if (vc_dump_enabled(1))
               printf("VHDL-CORE: 9s peripheral cutout %s for %s\n",
                      (sh != NULL && tree_kind(sh) == T_HIER)
                      ? istr(tree_ident(sh)) : istr(tree_ident(s)),
                      istr(ctx->root_name));
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            APUSH(ctx->port_cutouts, s);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         if (ctx->forced_cutouts != NULL
             && hset_contains(ctx->forced_cutouts, s)
             && vc_block_is_port_cutout_candidate(s)) {
            tree_t sh = tree_decl(s, 0);
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            APUSH(ctx->port_cutouts, s);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         if (g_vc_walk_cache != NULL && g_vc_walk_cache->surgical_cutouts != NULL
             && hset_contains(g_vc_walk_cache->surgical_cutouts, s)
             && vc_block_is_port_cutout_candidate(s)) {
            tree_t sh = tree_decl(s, 0);
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            APUSH(ctx->port_cutouts, s);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         if (!vc_prescan_block(s, false, &child_reason)
             && (child_reason == NULL
                 || (strcmp(child_reason, "report/assert in RTL process") != 0
                     && strcmp(child_reason, "unreset_ff") != 0
                     && strcmp(child_reason, "unreset_mem") != 0))
             && vc_block_is_port_cutout_candidate(s)) {
            tree_t sh = tree_decl(s, 0);
            core_cutout_t co = {
               .block     = s,
               .hier_name = (sh != NULL && tree_kind(sh) == T_HIER)
                            ? tree_ident(sh) : tree_ident(s),
            };
            APUSH(ctx->r->cutouts, co);
            APUSH(ctx->port_cutouts, s);
            hash_put(ctx->block_parent, s, block);
            vc_add_cutout_shell_chain(ctx, block);
            continue;
         }
         if (!vc_collect_subtree_blocks(ctx, s, block))
            return false;
      }
   }
   return true;
}

static bool vc_expand_sig_leaves_ex(vc_ctx_t *ctx, tree_t block, ident_t bname,
                                    tree_t decl, type_t t, bool is_port,
                                    bool is_root, bool is_cutout_port,
                                    port_mode_t pmode, int *path,
                                    uint8_t path_len, ident_t name_pfx)
{
   if (path_len >= CORE_VHDL_BIND_MAX_DEPTH)
      return vc_fail(ctx, "composite nesting depth exceeded");

   vc_type_info_t ti;
   if (vc_classify_type_ctx(ctx, t, &ti)) {
      vc_sig_t sg = {
         .decl         = decl,
         .owner_block  = block,
         .ti           = ti,
         .path_len     = path_len,
         .is_port      = is_port,
         .is_root_port = is_root || is_cutout_port,
         .port_mode    = pmode,
      };
      for (uint8_t k = 0; k < path_len; k++)
         sg.field_path[k] = path[k];

      const bool is_boundary = is_root || is_cutout_port;
      const bool region_in = is_cutout_port ? (pmode != PORT_IN) : (pmode == PORT_IN);

      uint32_t nfl = 0;
      if (is_boundary)
         nfl |= region_in ? CORE_NET_INPUT : CORE_NET_OUTPUT;
      if (ti.is_scalar_int)
         nfl |= CORE_NET_SCALAR_INT;
      if (ti.elem_kind == VISIG_STD_LOGIC)
         nfl |= CORE_NET_INIT_STD_U;

      sg.net_id = vc_add_net(ctx->r, ti.width, ti.is_signed, ti.is_two_state,
                             nfl, block, name_pfx);
      APUSH(ctx->sigs, sg);

      if (is_boundary) {
         core_vhdl_bind_t bind = {
            .decl        = decl,
            .owner_block = block,
            .path_len    = path_len,
         };
         for (uint8_t k = 0; k < path_len; k++)
            bind.field_path[k] = path[k];
         if (region_in) {
            APUSH(ctx->r->inputs, sg.net_id);
            APUSH(ctx->r->input_ports, NULL);
            APUSH(ctx->r->vhdl_in_binds, bind);
         }
         else {
            APUSH(ctx->r->outputs, sg.net_id);
            APUSH(ctx->r->output_ports, NULL);
            APUSH(ctx->r->vhdl_out_binds, bind);
         }
      }
      return true;
   }

   if (type_is_record(t)) {
      type_t base = type_base_recur(t);
      const int nf = type_fields(base);
      for (int i = 0; i < nf; i++) {
         tree_t f = type_field(base, i);
         path[path_len] = i;
         ident_t fn = (name_pfx != NULL && vc_suppress_names == 0)
            ? ident_prefix(name_pfx, tree_ident(f), '.') : NULL;
         if (!vc_expand_sig_leaves_ex(ctx, block, bname, decl, tree_type(f),
                                      is_port, is_root, is_cutout_port, pmode,
                                      path, path_len + 1, fn))
            return false;
      }
      return true;
   }

   if (type_is_array(t) && !type_is_unconstrained(t)) {
      const unsigned nd = dimension_of(t);
      if (nd == 0 || nd > 4)
         return vc_fail(ctx, "unsupported composite array dims");
      int64_t total = 1;
      for (unsigned d = 0; d < nd; d++) {
         tree_t r = range_of(t, d);
         int64_t l = 0, rr = 0;
         range_kind_t dir = RANGE_TO;
         if (!vc_eval_range(ctx, r, &l, &rr, &dir))
            return vc_fail_at(ctx, "unconstrained composite array", decl);
         const int64_t len = (dir == RANGE_TO)
            ? (rr - l + 1) : (l - rr + 1);
         if (len == 0)
            return true;   // null array range -> 0 leaves
         if (len < 0 || len > 64)
            return vc_fail(ctx, "composite array too large");
         total *= len;
         if (total > 64)
            return vc_fail(ctx, "composite array too large");
      }
      type_t elem = type_elem(t);
      for (int64_t e = 0; e < total; e++) {
         path[path_len] = -(int)(e + 1);
         ident_t en = (name_pfx != NULL && vc_suppress_names == 0)
            ? ident_sprintf("%s(%d)", istr(name_pfx), (int)e) : NULL;
         if (!vc_expand_sig_leaves_ex(ctx, block, bname, decl, elem,
                                      is_port, is_root, is_cutout_port, pmode,
                                      path, path_len + 1, en))
            return false;
      }
      return true;
   }

   return vc_fail(ctx, is_port ? "unsupported port type" : "unsupported signal type");
}

static bool vc_expand_sig_leaves(vc_ctx_t *ctx, tree_t block, ident_t bname,
                                 tree_t decl, type_t t, bool is_port,
                                 bool is_root, port_mode_t pmode,
                                 int *path, uint8_t path_len, ident_t name_pfx)
{
   return vc_expand_sig_leaves_ex(ctx, block, bname, decl, t, is_port, is_root,
                                  false, pmode, path, path_len, name_pfx);
}

static bool vc_register_cutout_ports_ex(vc_ctx_t *ctx, tree_t block,
                                        bool is_cutout)
{
   vc_load_block_generics(ctx, block);
   tree_t hier = tree_decl(block, 0);
   ident_t bname = (hier != NULL && tree_kind(hier) == T_HIER)
      ? tree_ident(hier) : tree_ident(block);

   const int nports = tree_ports(block);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(block, i);
      if (tree_class(p) == C_VARIABLE)
         return vc_fail(ctx, "variable port on cutout");
      const port_mode_t pmode = tree_subkind(p);
      if (pmode == PORT_INOUT || pmode == PORT_LINKAGE)
         return vc_fail(ctx, "inout port on cutout");
      if (is_cutout && pmode == PORT_IN && tree_has_value(p)) {
         // Skip T_OPEN / unconnected PORT_IN on cutout so child retains its
         // VHDL default initializer rather than getting a bogus external net.
         bool connected = false;
         const int nparams = tree_params(block);
         for (int pi = 0; pi < nparams; pi++) {
            tree_t mp = tree_param(block, pi);
            tree_t formal = (tree_subkind(mp) == P_POS)
               ? tree_port(block, (int)tree_pos(mp))
               : ((tree_kind(tree_name(mp)) == T_REF) ? tree_ref(tree_name(mp)) : NULL);
            if (formal == p) {
               if (tree_kind(tree_value(mp)) != T_OPEN)
                  connected = true;
               break;
            }
         }
         if (!connected)
            continue;
      }
      type_t dt = tree_type(p);
      ident_t hname = (vc_suppress_names > 0)
         ? NULL : ident_prefix(bname, tree_ident(p), '.');
      const uint32_t start = ctx->sigs.count;
      int path[CORE_VHDL_BIND_MAX_DEPTH] = { 0 };
      if (!vc_expand_sig_leaves_ex(ctx, block, bname, p, dt, is_cutout, false,
                                   is_cutout, pmode, path, 0, hname))
         return false;
      const uint32_t count = ctx->sigs.count - start;
      vc_decl_entry_t de = {
         .decl        = p,
         .owner_block = block,
         .type        = dt,
         .leaf_start  = start,
         .n_leaves    = count,
      };
      const uintptr_t didx = ctx->sig_decls.count;
      APUSH(ctx->sig_decls, de);
      vc_put_decl_in_block(ctx, block, p, didx);
   }
   return true;
}

static bool vc_register_cutout_ports(vc_ctx_t *ctx, tree_t block)
{
   return vc_register_cutout_ports_ex(ctx, block, true);
}

static bool vc_classify_packed_record(vc_ctx_t *ctx, type_t t,
                                      vc_type_info_t *out, uint32_t depth)
{
   if (t == NULL || !type_is_record(t) || depth >= CORE_VHDL_BIND_MAX_DEPTH)
      return false;
   type_t base = type_base_recur(t);
   const int nf = type_fields(base);
   if (nf <= 0)
      return false;
   uint32_t total_w = 0;
   bool all_2s = true;
   bool any_std = false;
   for (int i = 0; i < nf; i++) {
      type_t ft = tree_type(type_field(base, i));
      vc_type_info_t fti;
      if (!vc_classify_type_ctx(ctx, ft, &fti)
          && !vc_classify_packed_record(ctx, ft, &fti, depth + 1))
         return false;
      if (fti.width == 0 || fti.width > VC_MAX_WIDTH - total_w)
         return false;
      total_w += fti.width;
      if (!fti.is_two_state)
         all_2s = false;
      if (fti.elem_kind == VISIG_STD_LOGIC)
         any_std = true;
   }
   memset(out, 0, sizeof(*out));
   out->elem_kind    = any_std ? VISIG_STD_LOGIC : VISIG_BIT;
   out->is_vector    = true;
   out->is_two_state = all_2s;
   out->byte_size    = 1;
   out->width        = total_w;
   out->left         = (int64_t)total_w - 1;
   out->right        = 0;
   return true;
}

static bool vc_rec_field_bit_range(vc_ctx_t *ctx, type_t rec_type, tree_t fdecl,
                                   uint32_t *bit_lo_out, uint32_t *bit_w_out,
                                   vc_type_info_t *fti_out)
{
   if (rec_type == NULL || !type_is_record(rec_type))
      return false;
   type_t base = type_base_recur(rec_type);
   const int nf = type_fields(base);
   uint32_t off = 0;
   for (int i = 0; i < nf; i++) {
      tree_t f = type_field(base, i);
      type_t ft = tree_type(f);
      vc_type_info_t fti;
      if (!vc_classify_type_ctx(ctx, ft, &fti)
          && !vc_classify_packed_record(ctx, ft, &fti, 1))
         return false;
      if (f == fdecl || tree_ident(f) == tree_ident(fdecl)) {
         *bit_lo_out = off;
         *bit_w_out  = fti.width;
         if (fti_out != NULL) *fti_out = fti;
         return true;
      }
      off += fti.width;
   }
   return false;
}

static void vc_copy_bits_words(uint64_t *dst_a, uint64_t *dst_b, uint32_t dst_lo,
                               const uint64_t *src_a, const uint64_t *src_b,
                               uint32_t width)
{
   for (uint32_t b = 0; b < width; b++) {
      const uint64_t av = (src_a[b >> 6] >> (b & 63u)) & 1u;
      const uint64_t bv = src_b ? ((src_b[b >> 6] >> (b & 63u)) & 1u) : 0u;
      const uint32_t db = dst_lo + b;
      const uint64_t mask = UINT64_C(1) << (db & 63u);
      if (av) dst_a[db >> 6] |= mask;
      else    dst_a[db >> 6] &= ~mask;
      if (dst_b != NULL) {
         if (bv) dst_b[db >> 6] |= mask;
         else    dst_b[db >> 6] &= ~mask;
      }
   }
}

static bool vc_eval_mem_elem_words(vc_ctx_t *ctx, tree_t expr, type_t et,
                                   bool is_rec, uint32_t width, uint32_t nw,
                                   uint64_t *a_out, uint64_t *b_out,
                                   bool *clean_out)
{
   if (expr == NULL)
      return false;
   while (tree_kind(expr) == T_QUALIFIED)
      expr = tree_value(expr);
   if (tree_kind(expr) == T_REF && tree_kind(tree_ref(expr)) == T_CONST_DECL
       && tree_has_value(tree_ref(expr)))
      return vc_eval_mem_elem_words(ctx, tree_value(tree_ref(expr)), et,
                                    is_rec, width, nw, a_out, b_out, clean_out);

   memset(a_out, 0, nw * sizeof(uint64_t));
   if (b_out != NULL)
      memset(b_out, 0, nw * sizeof(uint64_t));
   *clean_out = true;

   if (is_rec && type_is_record(et) && tree_kind(expr) == T_AGGREGATE) {
      type_t base = type_base_recur(et);
      const int nf = type_fields(base);
      bool *done = xcalloc_array(MAX(1, nf), sizeof(bool));
      tree_t others_e = NULL;
      uint32_t *foff = xcalloc_array(MAX(1, nf), sizeof(uint32_t));
      uint32_t *fw = xcalloc_array(MAX(1, nf), sizeof(uint32_t));
      vc_type_info_t *fti = xcalloc_array(MAX(1, nf), sizeof(vc_type_info_t));
      bool *frec = xcalloc_array(MAX(1, nf), sizeof(bool));
      uint32_t cur_off = 0;
      for (int i = 0; i < nf; i++) {
         type_t ft = tree_type(type_field(base, i));
         if (!vc_classify_type_ctx(ctx, ft, &fti[i])) {
            if (!vc_classify_packed_record(ctx, ft, &fti[i], 1)) {
               free(done); free(foff); free(fw); free(fti); free(frec);
               return false;
            }
            frec[i] = true;
         }
         foff[i] = cur_off;
         fw[i] = fti[i].width;
         cur_off += fti[i].width;
      }

      const int na = tree_assocs(expr);
      int pos = 0;
      bool ok = true;
      for (int ai = 0; ai < na && ok; ai++) {
         tree_t a = tree_assoc(expr, ai);
         tree_t av = tree_value(a);
         switch (tree_subkind(a)) {
         case A_POS:
            if (pos >= nf) { ok = false; break; }
            {
               const uint32_t fnw = core_nwords(fw[pos]);
               uint64_t *fa = xcalloc_array(fnw, sizeof(uint64_t));
               uint64_t *fb = b_out ? xcalloc_array(fnw, sizeof(uint64_t)) : NULL;
               bool fclean = true;
               ok = vc_eval_mem_elem_words(ctx, av, tree_type(type_field(base, pos)),
                                           frec[pos], fw[pos], fnw, fa, fb, &fclean);
               if (ok) {
                  vc_copy_bits_words(a_out, b_out, foff[pos], fa, fb, fw[pos]);
                  if (!fclean) *clean_out = false;
                  done[pos] = true;
               }
               free(fa); free(fb);
               pos++;
            }
            break;
         case A_NAMED:
            {
               tree_t nm = tree_name(a);
               int fi = -1;
               if (tree_kind(nm) == T_REF) {
                  for (int k = 0; k < nf; k++) {
                     tree_t f = type_field(base, k);
                     if (f == tree_ref(nm) || tree_ident(f) == tree_ident(tree_ref(nm))) {
                        fi = k;
                        break;
                     }
                  }
               }
               if (fi < 0) { ok = false; break; }
               const uint32_t fnw = core_nwords(fw[fi]);
               uint64_t *fa = xcalloc_array(fnw, sizeof(uint64_t));
               uint64_t *fb = b_out ? xcalloc_array(fnw, sizeof(uint64_t)) : NULL;
               bool fclean = true;
               ok = vc_eval_mem_elem_words(ctx, av, tree_type(type_field(base, fi)),
                                           frec[fi], fw[fi], fnw, fa, fb, &fclean);
               if (ok) {
                  vc_copy_bits_words(a_out, b_out, foff[fi], fa, fb, fw[fi]);
                  if (!fclean) *clean_out = false;
                  done[fi] = true;
               }
               free(fa); free(fb);
            }
            break;
         case A_OTHERS:
            others_e = av;
            break;
         default:
            ok = false;
            break;
         }
      }
      if (ok) {
         for (int k = 0; k < nf && ok; k++) {
            if (done[k])
               continue;
            if (others_e == NULL) { ok = false; break; }
            const uint32_t fnw = core_nwords(fw[k]);
            uint64_t *fa = xcalloc_array(fnw, sizeof(uint64_t));
            uint64_t *fb = b_out ? xcalloc_array(fnw, sizeof(uint64_t)) : NULL;
            bool fclean = true;
            ok = vc_eval_mem_elem_words(ctx, others_e, tree_type(type_field(base, k)),
                                        frec[k], fw[k], fnw, fa, fb, &fclean);
            if (ok) {
               vc_copy_bits_words(a_out, b_out, foff[k], fa, fb, fw[k]);
               if (!fclean) *clean_out = false;
            }
            free(fa); free(fb);
         }
      }
      free(done); free(foff); free(fw); free(fti); free(frec);
      return ok;
   }

   if (is_rec)
      return false;

   // Scalar or 1D vector constant element
   const unsigned sv_verts = ctx->r->verts.count;
   const unsigned sv_ca = ctx->r->const_a.count;
   const unsigned sv_cb = ctx->r->const_b.count;
   const bool sv_fail = ctx->failed;
   const char *sv_why = ctx->fail_reason;
   tree_t sv_node = ctx->fail_node;
   const uint32_t sv_hint = ctx->agg_width_hint;
   ctx->agg_width_hint = width;

   int32_t ev = vc_lower_expr(ctx, expr, false);
   bool ok = false;
   if (ev >= 0 && !ctx->failed) {
      const core_vert_t *cv = &(ctx->r->verts.items[ev]);
      if (cv->op == CORE_OP_CONST) {
         const uint32_t cnw = cv->const_nwords;
         for (uint32_t w = 0; w < nw && w < cnw; w++) {
            const uint64_t wm = vc_mask64(width > w * 64u ? width - w * 64u : 0);
            a_out[w] = ctx->r->const_a.items[cv->const_off + w] & wm;
            const uint64_t bw = ctx->r->const_b.items[cv->const_off + w] & wm;
            if (b_out != NULL)
               b_out[w] = bw;
            if (bw != 0)
               *clean_out = false;
         }
         ok = true;
      }
   }

   ctx->r->verts.count = sv_verts;
   ctx->r->const_a.count = sv_ca;
   ctx->r->const_b.count = sv_cb;
   ctx->failed = sv_fail;
   ctx->fail_reason = sv_why;
   ctx->fail_node = sv_node;
   ctx->agg_width_hint = sv_hint;
   return ok;
}

static bool vc_fill_mem_init_rec(vc_ctx_t *ctx, tree_t iv,
                                 const vc_decl_entry_t *de, uint32_t dim,
                                 uint64_t base_idx, uint64_t *init_a,
                                 uint64_t *init_b, bool *all_clean)
{
   if (iv == NULL)
      return false;
   while (tree_kind(iv) == T_QUALIFIED)
      iv = tree_value(iv);
   if (tree_kind(iv) == T_REF && tree_kind(tree_ref(iv)) == T_CONST_DECL
       && tree_has_value(tree_ref(iv)))
      return vc_fill_mem_init_rec(ctx, tree_value(tree_ref(iv)), de, dim,
                                  base_idx, init_a, init_b, all_clean);

   const uint32_t w = de->mem_elem_ti.width;
   const uint32_t nw = core_nwords(w);
   if (dim == de->mem_ndims) {
      bool eclean = true;
      bool ok = vc_eval_mem_elem_words(ctx, iv, type_elem(de->type),
                                       de->mem_is_rec, w, nw,
                                       init_a + base_idx * nw,
                                       init_b ? (init_b + base_idx * nw) : NULL,
                                       &eclean);
      if (ok && !eclean)
         *all_clean = false;
      return ok;
   }

   const uint32_t len = de->mem_dim_len[dim];
   const int64_t l = de->mem_dim_left[dim];
   const bool asc = de->mem_dim_asc[dim];
   uint64_t stride = 1;
   for (uint32_t d = dim + 1; d < de->mem_ndims; d++)
      stride *= de->mem_dim_len[d];

   if (tree_kind(iv) == T_STRING && dim + 1u == de->mem_ndims
       && !de->mem_is_rec && w == 1) {
      if ((uint32_t)tree_chars(iv) != len)
         return false;
      for (uint32_t i = 0; i < len; i++) {
         int64_t ord = tree_pos(tree_ref(tree_char(iv, i)));
         uint64_t a = 0, b = 0;
         if (de->mem_elem_ti.elem_kind == VISIG_STD_LOGIC) {
            if (!vc_std_lit_to_ab(ord, &a, &b))
               return false;
         }
         else {
            a = (ord != 0) ? 1u : 0u;
         }
         init_a[(base_idx + i) * nw] = a;
         if (init_b != NULL)
            init_b[(base_idx + i) * nw] = b;
         if (b != 0)
            *all_clean = false;
      }
      return true;
   }

   if (tree_kind(iv) != T_AGGREGATE)
      return false;

   bool *filled = xcalloc_array(len, sizeof(bool));
   tree_t others_e = NULL;
   const int na = tree_assocs(iv);
   int64_t pos = 0;
   bool ok = true;

   for (int ai = 0; ai < na && ok; ai++) {
      tree_t as = tree_assoc(iv, ai);
      tree_t av = tree_value(as);
      switch (tree_subkind(as)) {
      case A_POS:
         if (pos >= (int64_t)len) { ok = false; break; }
         ok = vc_fill_mem_init_rec(ctx, av, de, dim + 1,
                                   base_idx + (uint64_t)pos * stride,
                                   init_a, init_b, all_clean);
         if (ok) filled[pos] = true;
         pos++;
         break;
      case A_NAMED:
         {
            int64_t idx = 0;
            if (!vc_eval_const_int(ctx, tree_name(as), &idx)) { ok = false; break; }
            int64_t p = asc ? (idx - l) : (l - idx);
            if (p < 0 || p >= (int64_t)len) { ok = false; break; }
            ok = vc_fill_mem_init_rec(ctx, av, de, dim + 1,
                                      base_idx + (uint64_t)p * stride,
                                      init_a, init_b, all_clean);
            if (ok) filled[p] = true;
         }
         break;
      case A_RANGE:
         {
            tree_t rng = tree_range(as, 0);
            int64_t rl = 0, rr = 0;
            if (!vc_eval_range(ctx, rng, &rl, &rr, NULL)) { ok = false; break; }
            int64_t lo = MIN(rl, rr), hi = MAX(rl, rr);
            for (int64_t k = lo; k <= hi && ok; k++) {
               int64_t p = asc ? (k - l) : (l - k);
               if (p < 0 || p >= (int64_t)len) { ok = false; break; }
               ok = vc_fill_mem_init_rec(ctx, av, de, dim + 1,
                                         base_idx + (uint64_t)p * stride,
                                         init_a, init_b, all_clean);
               if (ok) filled[p] = true;
            }
         }
         break;
      case A_OTHERS:
         others_e = av;
         break;
      default:
         ok = false;
         break;
      }
   }

   if (ok) {
      bool have_o_tmpl = false;
      uint64_t *o_a = NULL, *o_b = NULL;
      bool o_clean = true;
      for (uint32_t p = 0; p < len && ok; p++) {
         if (filled[p])
            continue;
         if (others_e == NULL) { ok = false; break; }
         if (!have_o_tmpl) {
            o_a = xcalloc_array(stride * nw, sizeof(uint64_t));
            o_b = init_b ? xcalloc_array(stride * nw, sizeof(uint64_t)) : NULL;
            ok = vc_fill_mem_init_rec(ctx, others_e, de, dim + 1, 0,
                                      o_a, o_b, &o_clean);
            have_o_tmpl = ok;
         }
         if (ok) {
            memcpy(init_a + (base_idx + (uint64_t)p * stride) * nw,
                   o_a, stride * nw * sizeof(uint64_t));
            if (init_b != NULL)
               memcpy(init_b + (base_idx + (uint64_t)p * stride) * nw,
                      o_b, stride * nw * sizeof(uint64_t));
            if (!o_clean)
               *all_clean = false;
         }
      }
      free(o_a);
      free(o_b);
   }
   free(filled);
   return ok;
}

static int32_t vc_compute_md_mem_addr(vc_ctx_t *ctx, const vc_decl_entry_t *de,
                                      tree_t aref, bool use_ssa)
{
   const int np = tree_params(aref);
   if (np != (int)de->mem_ndims || np <= 0 || np > 4)
      return -1;
   int32_t addr = -1;
   int32_t oob_any = -1;
   for (int d = 0; d < np; d++) {
      int32_t idx_v = vc_lower_expr(ctx, tree_value(tree_param(aref, d)), use_ssa);
      if (idx_v < 0)
         return -1;
      idx_v = vc_resize(ctx->r, idx_v, 32, true);
      int32_t l_v = vc_const_u64(ctx->r, 32, true, true,
                                 (uint64_t)de->mem_dim_left[d], 0);
      int32_t pos_v = de->mem_dim_asc[d]
         ? vc_binary(ctx->r, CORE_OP_SUB, 32, true, true, idx_v, l_v)
         : vc_binary(ctx->r, CORE_OP_SUB, 32, true, true, l_v, idx_v);
      // Guard multi-dim indices per dimension so OOB column cannot alias next row (P1-10)
      if (np > 1) {
         const bool pts = (ctx->r->verts.items[pos_v].is_two_state != 0);
         int32_t len_c = vc_const_u64(ctx->r, 32, false, true,
                                      (uint64_t)de->mem_dim_len[d], 0);
         int32_t oob_d = vc_binary(ctx->r, CORE_OP_GE, 1, false, pts, pos_v, len_c);
         oob_any = (oob_any < 0) ? oob_d
            : vc_binary(ctx->r, CORE_OP_OR, 1, false,
                        (ctx->r->verts.items[oob_any].is_two_state != 0) && pts,
                        oob_any, oob_d);
      }
      if (addr < 0) {
         addr = pos_v;
      }
      else {
         int32_t len_v = vc_const_u64(ctx->r, 32, true, true,
                                      (uint64_t)de->mem_dim_len[d], 0);
         int32_t scaled = vc_binary(ctx->r, CORE_OP_MUL, 32, true, true,
                                    addr, len_v);
         addr = vc_binary(ctx->r, CORE_OP_ADD, 32, true, true, scaled, pos_v);
      }
   }
   if (oob_any >= 0) {
      if (ctx->path_cond >= 0)
         oob_any = vc_binary(
            ctx->r, CORE_OP_AND, 1, false,
            (ctx->r->verts.items[ctx->path_cond].is_two_state != 0)
            && (ctx->r->verts.items[oob_any].is_two_state != 0),
            ctx->path_cond, oob_any);
      int32_t g = vc_add_vert(ctx->r, CORE_OP_GUARD, 32, true,
                              ctx->r->verts.items[addr].is_two_state != 0);
      ctx->r->verts.items[g].subkind = CORE_GUARD_RANGE_OOB;
      ctx->r->verts.items[g].a = oob_any;
      ctx->r->verts.items[g].b = addr;
      if (!ctx->r->verts.items[oob_any].is_two_state)
         ctx->r->verts.items[g].flags |= CORE_VERT_GUARD_ON_X;
      addr = g;
   }
   return addr;
}

static bool vc_register_one_decl(vc_ctx_t *ctx, tree_t block, ident_t bname,
                                 tree_t d, bool is_port, bool is_root)
{
   port_mode_t pmode = is_port ? tree_subkind(d) : PORT_IN;
   if (is_port && (pmode == PORT_INOUT || pmode == PORT_LINKAGE))
      return vc_fail(ctx, "inout port");

   type_t dt = tree_type(d);
   ident_t hname = (vc_suppress_names > 0)
      ? NULL : ident_prefix(bname, tree_ident(d), '.');

   // Check for inferred 1D/multi-dim RAM/ROM memory (non-port signal:
   // 65..65536 elements of scalar, enum, vector <= 4096 bits, or packed record;
   // exclude 1D standard bit-vectors such as std_ulogic_vector(255 downto 0))
   if (!is_port && type_is_array(dt) && !type_is_unconstrained(dt)
       && !vc_type_is_bit_vector(dt)) {
      const unsigned nd = dimension_of(dt);
      type_t elem = type_elem(dt);
      vc_type_info_t eti;
      bool is_rec = false;
      bool elem_ok = vc_classify_type_ctx(ctx, elem, &eti);
      if (!elem_ok) {
         elem_ok = vc_classify_packed_record(ctx, elem, &eti, 0);
         is_rec = elem_ok;
      }
      if (nd >= 1 && nd <= 4 && elem_ok && eti.width > 0 && eti.width <= VC_MAX_WIDTH) {
         int64_t total_len = 1;
         int64_t dl[4] = { 0 }, dr[4] = { 0 };
         uint32_t dlen[4] = { 0 };
         bool dasc[4] = { false };
         bool dims_ok = true;
         for (unsigned di = 0; di < nd && dims_ok; di++) {
            tree_t rng = range_of(dt, di);
            range_kind_t dir = RANGE_TO;
            if (!vc_eval_range(ctx, rng, &dl[di], &dr[di], &dir)) {
               dims_ok = false;
               break;
            }
            dasc[di] = (dir == RANGE_TO);
            int64_t ln = dasc[di] ? (dr[di] - dl[di] + 1) : (dl[di] - dr[di] + 1);
            if (ln <= 0 || ln > 65536) {
               dims_ok = false;
               break;
            }
            dlen[di] = (uint32_t)ln;
            total_len *= ln;
            if (total_len > 65536)
               dims_ok = false;
         }
         if (dims_ok && total_len > 64 && total_len <= 65536) {
            vc_decl_entry_t de = {
               .decl         = d,
               .owner_block  = block,
               .type         = dt,
               .is_mem       = true,
               .mem_is_rec   = is_rec,
               .mem_depth    = (uint32_t)total_len,
               .mem_left     = dl[0],
               .mem_right    = dr[0],
               .mem_asc      = dasc[0],
               .mem_ndims    = (uint8_t)nd,
               .mem_rec_type = is_rec ? elem : NULL,
               .mem_elem_ti  = eti,
            };
            for (unsigned di = 0; di < nd; di++) {
               de.mem_dim_left[di]  = dl[di];
               de.mem_dim_right[di] = dr[di];
               de.mem_dim_len[di]   = dlen[di];
               de.mem_dim_asc[di]   = dasc[di];
            }

            uint64_t *init_a = NULL;
            uint64_t *init_b = NULL;
            bool has_init = false;
            bool all_clean = true;
            if (tree_has_value(d)) {
               const uint32_t nw = core_nwords(eti.width);
               init_a = xcalloc_array((size_t)total_len * nw, sizeof(uint64_t));
               init_b = eti.is_two_state
                  ? NULL : xcalloc_array((size_t)total_len * nw, sizeof(uint64_t));
               if (!vc_fill_mem_init_rec(ctx, tree_value(d), &de, 0, 0,
                                         init_a, init_b, &all_clean)) {
                  free(init_a);
                  free(init_b);
                  if (((ctx->r->flags & CORE_REG_VHDL) != 0)
                      || ctx->is_fused_child) {
                     // Defer non-constant/function-computed VHDL memory init
                     // to runtime vhdl_core_pack_state(), which copies the
                     // exact kernel-elaborated memory contents.
                     init_a = NULL;
                     init_b = NULL;
                     has_init = false;
                     all_clean = false;
                     ctx->r->flags |= CORE_REG_VHDL_DEF_9S_INIT;
                  }
                  else {
                     vc_fail_at(ctx, "inferred memory with initializer", d);
                     return false;
                  }
               }
               else
                  has_init = true;
            }

            uint32_t mfl = 0u;
            if ((!has_init || !all_clean) && eti.elem_kind == VISIG_STD_LOGIC)
               mfl |= CORE_NET_INIT_STD_U;
            int32_t mnid = vc_add_net(ctx->r, eti.width, eti.is_signed,
                                      eti.is_two_state, mfl, block, hname);
            core_net_t *mn = &(ctx->r->nets.items[mnid]);
            mn->is_mem       = true;
            mn->has_mem_init = has_init;
            mn->mem_init_a   = init_a;
            mn->mem_init_b   = init_b;
            mn->mem_depth    = (uint32_t)total_len;
            mn->mem_lo       = (nd == 1) ? (dasc[0] ? dl[0] : dr[0]) : 0;
            mn->mem_up       = (nd == 1) ? dasc[0] : true;
            APUSH(ctx->r->memories, mnid);

            de.mem_nid = mnid;
            const uintptr_t didx = ctx->sig_decls.count;
            APUSH(ctx->sig_decls, de);
            vc_put_decl_in_block(ctx, block, d, didx);
            return true;
         }
      }
   }

   const uint32_t start = ctx->sigs.count;
   int path[CORE_VHDL_BIND_MAX_DEPTH] = { 0 };
   if (!vc_expand_sig_leaves(ctx, block, bname, d, dt, is_port, is_root, pmode,
                             path, 0, hname))
      return false;
   const uint32_t count = ctx->sigs.count - start;

   vc_decl_entry_t de = {
      .decl        = d,
      .owner_block = block,
      .type        = dt,
      .leaf_start  = start,
      .n_leaves    = count,
   };
   const uintptr_t didx = ctx->sig_decls.count;
   APUSH(ctx->sig_decls, de);
   vc_put_decl_in_block(ctx, block, d, didx);

   // Apply scalar/vector initial value if present for non-PORT_IN decls.
   // PORT_IN defaults are deferred until after vc_connect_child_ports() so
   // connected child ports declaring ':=' 'L'/'H'/'Z' are not falsely rejected.
   if (count == 1 && !type_is_record(dt) && !(is_port && pmode == PORT_IN)
       && tree_has_value(d)) {
      const bool prev_failed = ctx->failed;
      int32_t iv = vc_lower_expr(ctx, tree_value(d), false);
      if (iv < 0) {
         if (!prev_failed && ctx->failed
             && (((ctx->r->flags & CORE_REG_VHDL) != 0) || ctx->is_fused_child)
             && ctx->fail_reason != NULL
             && (strcmp(ctx->fail_reason, "9-state std_logic literal") == 0
                 || strcmp(ctx->fail_reason, "9-state std_logic enum literal") == 0)) {
            // Defer Tier-B ('Z','W','L','H','-') initial value to runtime
            // vhdl_core_pack_state(), which snapshots exact 9-state bytes.
            ctx->r->flags |= CORE_REG_VHDL_DEF_9S_INIT;
            ctx->failed = false;
            ctx->fail_reason = NULL;
            ctx->fail_node = NULL;
         }
         else
            return false;
      }
      else {
         core_net_t *net = &(ctx->r->nets.items[ctx->sigs.items[start].net_id]);
         net->init_v = iv;
         if (ctx->r->verts.items[iv].is_two_state != 0)
            net->flags &= ~CORE_NET_INIT_STD_U;
      }
   }
   return true;
}

static bool vc_register_block_sigs(vc_ctx_t *ctx, tree_t block, bool is_root)
{
   vc_load_block_generics(ctx, block);
   tree_t hier = tree_decl(block, 0);
   ident_t bname = (hier != NULL && tree_kind(hier) == T_HIER)
      ? tree_ident(hier) : tree_ident(block);

   const int nports = tree_ports(block);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(block, i);
      if (tree_class(p) == C_VARIABLE)
         return vc_fail(ctx, "variable port");
      if (!vc_register_one_decl(ctx, block, bname, p, true, is_root))
         return false;
   }

   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(block, i);
      if (tree_kind(d) != T_SIGNAL_DECL)
         continue;
      if (!vc_register_one_decl(ctx, block, bname, d, false, false))
         return false;
   }

   return true;
}

static bool vc_is_std_match_pat(tree_t t)
{
   return t != NULL && (tree_kind(t) == T_STRING
                        || tree_kind(t) == T_QUALIFIED
                        || tree_kind(t) == T_AGGREGATE);
}

static void vc_prescan_collect_skip(tree_t t, void *arg)
{
   hset_t *skip = arg;
   if (tree_kind(t) == T_REF)
      hset_insert(skip, t);
}

static void vc_prescan_mark_std_match_cb(tree_t t, void *arg)
{
   hset_t *skip = arg;
   if (tree_kind(t) == T_FCALL && tree_params(t) == 2) {
      tree_t fn = tree_ref(t);
      if (fn != NULL && strcasecmp(istr(tree_ident(fn)), "STD_MATCH") == 0) {
         tree_t p1 = tree_value(tree_param(t, 1));
         if (vc_is_std_match_pat(p1))
            tree_visit(p1, vc_prescan_collect_skip, skip);
      }
   }
}

typedef struct {
   const char *fail_reason;
   hset_t     *skip_refs;
} vc_prescan_ctx_t;

static void vc_prescan_proc_cb(tree_t t, void *arg)
{
   vc_prescan_ctx_t *ps = arg;
   if (ps->fail_reason != NULL)
      return;

   switch (tree_kind(t)) {
   case T_REPORT:
   case T_ASSERT:
      // Lowered as transactional CORE_OP_GUARD(CORE_GUARD_ASSERT) inside RTL procs
      break;
   case T_REF:
      {
         if (ps->skip_refs != NULL && hset_contains(ps->skip_refs, t))
            return;
         tree_t decl = tree_ref(t);
         if (decl != NULL && tree_kind(decl) == T_ENUM_LIT) {
            type_t base = type_base_recur(tree_type(t));
            const well_known_t wk = is_well_known(type_ident(base));
            if ((wk == W_IEEE_ULOGIC || wk == W_IEEE_LOGIC)
                && tree_pos(decl) >= 4)
               ps->fail_reason = "9-state std_logic enum literal";
         }
      }
      break;
   default:
      break;
   }
}

static bool vc_prescan_block_impl(tree_t block, bool is_root,
                                  const char **reason_out);

static bool vc_prescan_block(tree_t block, bool is_root,
                             const char **reason_out)
{
   if (g_vc_walk_cache != NULL && g_vc_walk_cache->prescan_cache != NULL) {
      void *c = hash_get(g_vc_walk_cache->prescan_cache, block);
      if (c != NULL) {
         if (c == (void *)(uintptr_t)1)
            return true;
         if (reason_out != NULL)
            *reason_out = (const char *)c;
         return false;
      }
   }
   const char *loc_reason = NULL;
   const bool ok = vc_prescan_block_impl(block, is_root, &loc_reason);
   if (g_vc_walk_cache != NULL && g_vc_walk_cache->prescan_cache != NULL) {
      hash_put(g_vc_walk_cache->prescan_cache, block,
               ok ? (void *)(uintptr_t)1
                  : (void *)(loc_reason ?: "unknown"));
   }
   if (!ok && reason_out != NULL)
      *reason_out = loc_reason;
   return ok;
}

static bool vc_prescan_block_impl(tree_t block, bool is_root,
                                  const char **reason_out)
{
   const int nports = tree_ports(block);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(block, i);
      if (tree_class(p) == C_VARIABLE) {
         *reason_out = "variable port";
         return false;
      }
      const port_mode_t pmode = tree_subkind(p);
      if (pmode == PORT_INOUT || pmode == PORT_LINKAGE) {
         *reason_out = "inout port";
         return false;
      }
   }

   const int ndecls = tree_decls(block);
   (void)ndecls;

   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      const tree_kind_t sk = tree_kind(s);
      if (sk == T_BLOCK) {
         if (vc_block_is_vlog_cutout(s) && svcore_can_fuse_into_vhdl(s))
            continue;
         if (vc_block_is_readonly_cutout(s))
            continue;
         if (vc_block_is_dirty_state_cutout(s, NULL))
            continue;
         const char *child_reason = NULL;
         if (!vc_prescan_block(s, false, &child_reason)) {
            if ((child_reason == NULL
                 || (strcmp(child_reason, "report/assert in RTL process") != 0
                     && strcmp(child_reason, "unreset_ff") != 0
                     && strcmp(child_reason, "unreset_mem") != 0))
                && vc_block_is_port_cutout_candidate(s))
               continue;
            *reason_out = child_reason;
            return false;
         }
      }
      else if (sk == T_PROCESS) {
         if (vc_proc_is_readonly_observer(s))
            continue;
         const int pnd = tree_decls(s);
         for (int di = 0; di < pnd; di++) {
            tree_t pd = tree_decl(s, di);
            const tree_kind_t pk = tree_kind(pd);
            if (pk == T_CONST_DECL || pk == T_TYPE_DECL || pk == T_SUBTYPE_DECL
                || pk == T_FUNC_DECL || pk == T_FUNC_BODY)
               continue;
            if (pk != T_VAR_DECL) {
               *reason_out = "unsupported process decl";
               return false;
            }
         }
         hset_t *skip_refs = hset_new(16);
         tree_visit(s, vc_prescan_mark_std_match_cb, skip_refs);
         vc_prescan_ctx_t ps = { .fail_reason = NULL, .skip_refs = skip_refs };
         tree_visit(s, vc_prescan_proc_cb, &ps);
         hset_free(skip_refs);
         if (ps.fail_reason != NULL) {
            *reason_out = ps.fail_reason;
            return false;
         }
      }
   }
   return true;
}

static bool vc_record_vhdl_state_binds(vc_ctx_t *ctx,
                                       unsigned base_ffs,
                                       unsigned base_mems,
                                       unsigned base_latches,
                                       unsigned sv_ffs,
                                       unsigned sv_mems,
                                       unsigned sv_latches,
                                       bool set_promotable_flag)
{
   core_region_t *r = ctx->r;
   bool ok = true;
   for (unsigned bi = 0; bi < ctx->ff_binds.count; bi++) {
      const vc_ff_bind_t *fb = &(ctx->ff_binds.items[bi]);
      const vc_sig_t *sg = &(ctx->sigs.items[fb->sig_idx]);
      core_vhdl_state_bind_t sb = { 0 };
      sb.kind  = CORE_VHDL_STATE_FF;
      sb.width = fb->width;
      sb.nwords = core_nwords(fb->width);
      sb.flags = fb->flags;
      for (uint8_t k = 0; k < sg->path_len; k++)
         if (sg->field_path[k] < 0)
            sb.flags |= CORE_VS_ARRAY_ELEM;
      sb.net_id = fb->net_id;
      sb.mem_idx = -1;
      sb.bind.decl = sg->decl;
      sb.bind.owner_block = sg->owner_block;
      sb.bind.path_len = sg->path_len;
      for (uint8_t k = 0; k < sg->path_len; k++)
         sb.bind.field_path[k] = sg->field_path[k];
      sb.bind.bit_off = fb->bit_off;
      APUSH(r->vhdl_state_binds, sb);
   }
   for (unsigned mi = base_mems; mi < r->memories.count; mi++) {
      const int32_t nid = r->memories.items[mi];
      if (r->nets.items[core_net_find(r, nid)].flags & CORE_NET_SV_SIG)
         continue;
      const vc_decl_entry_t *found = NULL;
      for (unsigned di = 0; di < ctx->sig_decls.count; di++) {
         const vc_decl_entry_t *de = &(ctx->sig_decls.items[di]);
         if (de->is_mem && core_net_find(r, de->mem_nid) == core_net_find(r, nid)) {
            found = de;
            break;
         }
      }
      if (found == NULL || found->mem_is_rec) {
         if (vc_dump_enabled(1))
            printf("VHDL-CORE: unpromotable %s: unbound/packed mem %s\n",
                   istr(r->root_name),
                   r->nets.items[core_net_find(r, nid)].hier_name
                   ? istr(r->nets.items[core_net_find(r, nid)].hier_name) : "?");
         vc_note_unpromotable_block(ctx, (found != NULL && found->owner_block != NULL)
                                         ? found->owner_block : ctx->root_block);
         ok = false;
         continue;
      }
      const vc_type_info_t *eti = &(found->mem_elem_ti);
      core_vhdl_state_bind_t sb = { 0 };
      sb.kind = CORE_VHDL_STATE_MEM;
      sb.width = eti->width;
      sb.nwords = core_nwords(eti->width);
      sb.flags = CORE_VS_MEM | vc_state_flags(eti);
      sb.net_id = -1;
      sb.mem_idx = (int32_t)mi;
      sb.elem_stride = eti->is_scalar_int
         ? (uint32_t)eti->byte_size
         : (uint32_t)eti->byte_size * eti->width;
      sb.depth = found->mem_depth;
      sb.bind.decl = found->decl;
      sb.bind.owner_block = found->owner_block;
      APUSH(r->vhdl_state_binds, sb);
   }
   (void)sv_mems;
   if (ctx->obs_unsafe) {
      if (vc_dump_enabled(1))
         printf("VHDL-CORE: unpromotable %s: observer reads memory or impure subprogram\n",
                istr(r->root_name));
      ok = false;
   }
   if (ctx->cutout_partial_drv) {
      if (vc_dump_enabled(1))
         printf("VHDL-CORE: unpromotable %s: cutout PORT_OUT drives partial sub-slice\n",
                istr(r->root_name));
      vc_note_unpromotable_block(ctx, ctx->root_block);
      ok = false;
   }
   if (ctx->has_local_var_ff)
      ok = false;
   const unsigned vhdl_ffs = (r->ffs.count - base_ffs) - sv_ffs;
   if (vhdl_ffs != ctx->ff_binds.count) {
      if (vc_dump_enabled(1))
         printf("VHDL-CORE: unpromotable %s: ffs=%u != binds=%u\n",
                istr(r->root_name), vhdl_ffs, ctx->ff_binds.count);
      if (vhdl_ffs != ctx->ff_binds.count + ctx->n_local_var_ffs)
         vc_note_unpromotable_block(ctx, ctx->root_block);
      ok = false;
   }
   const unsigned vhdl_latches = (r->latches.count - base_latches) - sv_latches;
   if (vhdl_latches != 0) {
      vc_note_unpromotable_block(ctx, ctx->root_block);
      ok = false;
   }
   if (set_promotable_flag) {
      if (r->vhdl_fusion_unpromotable)
         vc_note_unpromotable_block(ctx, ctx->root_block);
      if (ok && !r->vhdl_fusion_unpromotable)
         r->flags |= CORE_REG_VHDL_PROMOTABLE;
      else
         r->flags &= ~CORE_REG_VHDL_PROMOTABLE;
   }
   else if (!ok) {
      r->vhdl_fusion_unpromotable = true;
      r->flags &= ~CORE_REG_VHDL_PROMOTABLE;
   }
   return ok;
}

static bool vc_flatten_fused_vlog_children(vc_ctx_t *ctx,
                                           unsigned *sv_ffs_out,
                                           unsigned *sv_mems_out,
                                           unsigned *sv_latches_out)
{
   unsigned sv_ffs = 0, sv_mems = 0, sv_latches = 0;
   for (unsigned fi = 0; fi < ctx->fused_vlog_children.count; fi++) {
      tree_t vs = ctx->fused_vlog_children.items[fi];
      const unsigned nports = (unsigned)tree_ports(vs);
      int32_t *port_nids = nports > 0
         ? xmalloc_array(nports, sizeof(int32_t)) : NULL;
      for (unsigned p = 0; p < nports; p++) {
         tree_t pd = tree_port(vs, (int)p);
         const int32_t sidx = vc_find_sig_in_block(ctx, vs, pd);
         port_nids[p] = (sidx >= 0) ? ctx->sigs.items[sidx].net_id : -1;
      }
      const unsigned pf = ctx->r->ffs.count;
      const unsigned pm = ctx->r->memories.count;
      const unsigned pl = ctx->r->latches.count;
      const bool ok = svcore_flatten_into_vhdl_region(
         ctx->r, vs, port_nids, nports, NULL);
      free(port_nids);
      if (!ok)
         return vc_fail(ctx, "sv child fusion failed");
      sv_ffs += ctx->r->ffs.count - pf;
      sv_mems += ctx->r->memories.count - pm;
      sv_latches += ctx->r->latches.count - pl;
      ctx->r->flags |= CORE_REG_MIXED_FUSED;
   }
   if (sv_ffs_out) *sv_ffs_out = sv_ffs;
   if (sv_mems_out) *sv_mems_out = sv_mems;
   if (sv_latches_out) *sv_latches_out = sv_latches;
   return true;
}

static bool vc_connect_shim_to_vhdl(vc_ctx_t *ctx, tree_t b_shim,
                                    tree_t b_vhdl,
                                    const int32_t *shim_port_nids,
                                    unsigned n_shim_ports)
{
   core_region_t *r = ctx->r;
   ctx->cur_block = b_vhdl;
   vc_load_block_generics(ctx, b_vhdl);

   const int nparams = tree_params(b_vhdl);
   for (int i = 0; i < nparams; i++) {
      tree_t p = tree_param(b_vhdl, i);
      tree_t formal_e = NULL;
      tree_t fdecl = NULL;
      if (tree_subkind(p) == P_POS) {
         fdecl = tree_port(b_vhdl, tree_pos(p));
      }
      else {
         formal_e = tree_name(p);
         while (tree_kind(formal_e) == T_TYPE_CONV
                || tree_kind(formal_e) == T_CONV_FUNC)
            formal_e = tree_value(formal_e);
         if (tree_kind(formal_e) == T_REF)
            fdecl = tree_ref(formal_e);
      }

      uint32_t fstart = 0, fcnt = 0;
      if (formal_e != NULL && tree_kind(formal_e) != T_REF) {
         if (!vc_resolve_sig_leaf_range(ctx, b_vhdl, formal_e,
                                        &fstart, &fcnt, NULL) || fcnt != 1)
            return vc_fail_at(ctx, "unsupported fused formal port", formal_e);
      }
      else if (fdecl != NULL) {
         const int32_t sidx = vc_find_sig_in_block(ctx, b_vhdl, fdecl);
         if (sidx < 0)
            return vc_fail(ctx, "unregistered fused formal port");
         fstart = (uint32_t)sidx;
         fcnt = 1;
      }
      else
         return vc_fail(ctx, "unsupported fused formal port");

      tree_t actual = tree_value(p);
      if (tree_kind(actual) == T_OPEN)
         continue;
      while (tree_kind(actual) == T_CONV_FUNC
             || tree_kind(actual) == T_TYPE_CONV)
         actual = tree_value(actual);

      int32_t snid = -1;
      uint32_t bit_lo = 0, bit_w = 0;
      bool is_whole = true;

      if (tree_kind(actual) == T_REF) {
         tree_t vp = tree_ref(actual);
         if (b_shim != NULL) {
            for (unsigned k = 0; k < n_shim_ports; k++) {
               if (tree_port(b_shim, (int)k) == vp) {
                  snid = shim_port_nids[k];
                  break;
               }
            }
         }
         if (snid < 0)
            return vc_fail_at(ctx, "unmapped shim port", actual);
         bit_lo = 0;
         bit_w = r->nets.items[core_net_find(r, snid)].width;
      }
      else if (tree_kind(actual) == T_ARRAY_REF && tree_params(actual) == 1
               && tree_kind(tree_value(actual)) == T_REF) {
         tree_t vp = tree_ref(tree_value(actual));
         if (b_shim != NULL) {
            for (unsigned k = 0; k < n_shim_ports; k++) {
               if (tree_port(b_shim, (int)k) == vp) {
                  snid = shim_port_nids[k];
                  break;
               }
            }
         }
         int64_t idx = 0;
         if (snid < 0 || !vc_eval_const_int(ctx, tree_value(tree_param(actual, 0)), &idx))
            return vc_fail_at(ctx, "unsupported shim array ref", actual);
         const uint32_t aw = r->nets.items[core_net_find(r, snid)].width;
         if (idx < 0 || (uint64_t)idx >= aw)
            return vc_fail_at(ctx, "shim array ref out of bounds", actual);
         bit_lo = (uint32_t)idx;
         bit_w = 1;
         is_whole = (bit_lo == 0 && aw == 1u);
      }
      else if (tree_kind(actual) == T_ARRAY_SLICE
               && tree_kind(tree_value(actual)) == T_REF) {
         tree_t vp = tree_ref(tree_value(actual));
         if (b_shim != NULL) {
            for (unsigned k = 0; k < n_shim_ports; k++) {
               if (tree_port(b_shim, (int)k) == vp) {
                  snid = shim_port_nids[k];
                  break;
               }
            }
         }
         int64_t l = 0, rr = 0;
         if (snid < 0 || !vc_eval_range(ctx, tree_range(actual, 0), &l, &rr, NULL))
            return vc_fail_at(ctx, "unsupported shim slice", actual);
         const int64_t lo = MIN(l, rr), hi = MAX(l, rr);
         const uint32_t aw = r->nets.items[core_net_find(r, snid)].width;
         if (lo < 0 || (uint64_t)hi >= aw)
            return vc_fail_at(ctx, "shim slice out of bounds", actual);
         bit_lo = (uint32_t)lo;
         bit_w = (uint32_t)(hi - lo + 1);
         is_whole = (bit_lo == 0 && bit_w == aw);
      }
      else
         return vc_fail_at(ctx, "unsupported shim port expr", actual);

      snid = core_net_find(r, snid);
      const vc_sig_t *fsg = &(ctx->sigs.items[fstart]);
      const int32_t fnid = core_net_find(r, fsg->net_id);
      const port_mode_t mode = fsg->port_mode;
      const bool same_lang = (r->nets.items[snid].flags & CORE_NET_SV_SIG)
         == (r->nets.items[fnid].flags & CORE_NET_SV_SIG);

      if (mode == PORT_IN) {
         if (same_lang
             && is_whole
             && r->nets.items[snid].width == fsg->ti.width
             && r->nets.items[snid].is_two_state == fsg->ti.is_two_state
             && !fsg->driven_whole && !fsg->has_slice_drv && snid != fnid) {
            r->nets.items[fnid].alias_to = snid;
            r->n_collapsed_nets++;
         }
         else {
            int32_t v = vc_net_rd(r, snid);
            if (!is_whole)
               v = vc_extract(r, v, bit_lo, bit_w);
            if (fsg->ti.is_two_state && r->verts.items[v].is_two_state == 0)
               v = vc_unary(r, CORE_OP_COERCE_2S,
                            r->verts.items[v].width,
                            r->verts.items[v].is_signed != 0, true, v);
            v = vc_resize(r, v, fsg->ti.width, fsg->ti.is_signed);
            if (!vc_attach_comb_driver(ctx, (int32_t)fstart, v, 0,
                                       fsg->ti.width, true))
               return false;
         }
      }
      else if (mode == PORT_OUT || mode == PORT_BUFFER) {
         int32_t v = vc_net_rd(r, fnid);
         if (r->nets.items[snid].is_two_state
             && r->verts.items[v].is_two_state == 0)
            v = vc_unary(r, CORE_OP_COERCE_2S,
                         r->verts.items[v].width,
                         r->verts.items[v].is_signed != 0, true, v);
         else if (!r->nets.items[snid].is_two_state
                  && (r->nets.items[snid].flags & CORE_NET_SV_SIG)
                  && !(r->nets.items[fnid].flags & CORE_NET_SV_SIG)
                  && r->verts.items[v].is_two_state == 0) {
            // Map VHDL 'U' (0,1) -> SV 'X' (1,1) via v | (v ^ v)
            const uint32_t vw = r->verts.items[v].width;
            const int32_t xv = vc_binary(r, CORE_OP_XOR, vw, false, false, v, v);
            v = vc_binary(r, CORE_OP_OR, vw, false, false, v, xv);
         }
         v = vc_resize(r, v, bit_w, fsg->ti.is_signed);
         if (is_whole) {
            if (same_lang
                && r->nets.items[snid].driver_v < 0
                && r->nets.items[snid].slice_wrs.count == 0
                && r->nets.items[snid].width == fsg->ti.width
                && r->nets.items[snid].is_two_state == fsg->ti.is_two_state
                && !(r->nets.items[snid].flags & (CORE_NET_INPUT | CORE_NET_OUTPUT))
                && snid != fnid) {
               r->nets.items[snid].alias_to = fnid;
               r->n_collapsed_nets++;
            }
            else
               r->nets.items[snid].driver_v = v;
         }
         else {
            core_slice_wr_t swr = {
               .lo    = bit_lo,
               .width = bit_w,
               .val_v = v,
            };
            APUSH(r->nets.items[snid].slice_wrs, swr);
         }
      }
      else
         return vc_fail(ctx, "inout fused port");
   }
   return true;
}

static void vc_materialise_wave_sigs(vc_ctx_t *ctx)
{
   if (!access_has_wave_specs()
       || !(((ctx->r->flags & CORE_REG_VHDL) != 0) || ctx->is_fused_child))
      return;
   core_region_t *r = ctx->r;
   hset_t *wseen = hset_new(32);
   for (unsigned mi = 0; mi < r->mat_nets.count; mi++) {
      const int32_t mn = core_net_find(r, r->mat_nets.items[mi].raw_nid);
      hset_insert(wseen, (void *)(intptr_t)(mn + 1));
   }
   LOCAL_TEXT_BUF wpath = tb_new();
   LOCAL_TEXT_BUF wnorm = tb_new();
   for (unsigned di = 0; di < ctx->sig_decls.count; di++) {
      const vc_decl_entry_t *de = &(ctx->sig_decls.items[di]);
      if (de->decl == NULL || de->owner_block == NULL)
         continue;
      tree_t bh = tree_decl(de->owner_block, 0);
      if (bh == NULL || tree_kind(bh) != T_HIER)
         continue;
      tb_rewind(wpath);
      tb_printf(wpath, "%s.%s", istr(tree_ident(bh)), istr(tree_ident(de->decl)));
      tb_rewind(wnorm);
      access_normalise(tb_get(wpath), wnorm);
      if (access_match_path_ex(tb_get(wnorm), true, NULL) == ACCESS_NONE)
         continue;
      if (de->owner_block != ctx->root_block)
         vc_add_cutout_shell_chain(ctx, de->owner_block);
      if (de->is_mem) {
         const int32_t nid = core_net_find(r, de->mem_nid);
         if (hset_contains(wseen, (void *)(intptr_t)(nid + 1)))
            continue;
         hset_insert(wseen, (void *)(intptr_t)(nid + 1));
         r->nets.items[nid].flags |= CORE_NET_MATERIALISED;
         r->n_materialised++;
         core_mat_t cm = {
            .raw_nid   = nid,
            .nelems    = de->mem_depth,
            .is_mem    = true,
            .dump_only = true,
            .block     = de->owner_block,
         };
         core_vhdl_bind_t vb = {
            .decl        = de->decl,
            .owner_block = de->owner_block,
         };
         while (r->vhdl_mat_binds.count < r->mat_nets.count) {
            core_vhdl_bind_t z = {0};
            APUSH(r->vhdl_mat_binds, z);
         }
         APUSH(r->mat_nets, cm);
         APUSH(r->vhdl_mat_binds, vb);
      }
      else {
         for (uint32_t k = 0; k < de->n_leaves; k++) {
            const vc_sig_t *sg = &(ctx->sigs.items[de->leaf_start + k]);
            const int32_t nid = core_net_find(r, sg->net_id);
            if ((r->nets.items[nid].flags & CORE_NET_INPUT) != 0)
               continue;
            if (ctx->cutout_drv_nids != NULL
                && hset_contains(ctx->cutout_drv_nids, (void *)(intptr_t)(nid + 1)))
               continue;
            if (hset_contains(wseen, (void *)(intptr_t)(nid + 1)))
               continue;
            hset_insert(wseen, (void *)(intptr_t)(nid + 1));
            r->nets.items[nid].flags |= CORE_NET_MATERIALISED;
            r->n_materialised++;
            core_mat_t cm = {
               .raw_nid   = nid,
               .nelems    = 1,
               .dump_only = true,
               .block     = sg->owner_block,
            };
            core_vhdl_bind_t vb = {
               .decl        = sg->decl,
               .owner_block = sg->owner_block,
               .path_len    = sg->path_len,
            };
            for (uint8_t pi = 0; pi < sg->path_len; pi++)
               vb.field_path[pi] = sg->field_path[pi];
            while (r->vhdl_mat_binds.count < r->mat_nets.count) {
               core_vhdl_bind_t z = {0};
               APUSH(r->vhdl_mat_binds, z);
            }
            APUSH(r->mat_nets, cm);
            APUSH(r->vhdl_mat_binds, vb);
         }
      }
   }
   hset_free(wseen);
}

static bool vc_flatten_into_region_impl(core_region_t *r, tree_t b_shim,
                                        tree_t b_vhdl,
                                        const int32_t *shim_port_nids,
                                        unsigned n_shim_ports,
                                        hset_t *absorbed_blocks,
                                        bool is_probe)
{
   const unsigned base_blocks = r->blocks.count;
   const unsigned base_ffs = r->ffs.count;
   const unsigned base_mems = r->memories.count;
   const unsigned base_latches = r->latches.count;

   vc_ctx_t ctx = {
      .r              = r,
      .root_block     = r->root_block,
      .root_name      = r->root_name,
      .block_sig_maps = hash_new(32),
      .block_parent   = hash_new(32),
      .cur_block      = b_vhdl,
      .path_cond      = -1,
      .is_fused_child = true,
      .absorbed_blocks = absorbed_blocks,
   };

   if (!vc_collect_subtree_blocks(&ctx, b_vhdl, NULL))
      goto cleanup;

   for (unsigned bi = base_blocks; bi < r->blocks.count; bi++) {
      if (!vc_register_block_sigs(&ctx, r->blocks.items[bi], false))
         goto cleanup;
   }
   for (unsigned ci = 0; ci < ctx.port_cutouts.count; ci++) {
      if (!vc_register_cutout_ports(&ctx, ctx.port_cutouts.items[ci]))
         goto cleanup;
   }
   for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++) {
      if (!vc_register_cutout_ports_ex(&ctx, ctx.fused_vlog_children.items[fi],
                                       false))
         goto cleanup;
   }

   ctx.sig_val      = xmalloc_array(MAX(1u, ctx.sigs.count), sizeof(int32_t));
   ctx.sig_written  = xcalloc_array(MAX(1u, ctx.sigs.count), 1);
   ctx.sig_wr_lo    = xcalloc_array(MAX(1u, ctx.sigs.count), sizeof(uint32_t));
   ctx.sig_wr_hi    = xcalloc_array(MAX(1u, ctx.sigs.count), sizeof(uint32_t));
   ctx.sig_wr_whole = xcalloc_array(MAX(1u, ctx.sigs.count), 1);

   if (!is_probe) {
      if (!vc_connect_shim_to_vhdl(&ctx, b_shim, b_vhdl,
                                   shim_port_nids, n_shim_ports))
         goto cleanup;
   }
   else {
      // Dry-run: perform the same formal, mode, actual, and bounds checks
      // as vc_connect_shim_to_vhdl so real flattening cannot fail mid-way.
      ctx.cur_block = b_vhdl;
      vc_load_block_generics(&ctx, b_vhdl);
      const int nparams = tree_params(b_vhdl);
      for (int i = 0; i < nparams; i++) {
         tree_t p = tree_param(b_vhdl, i);
         tree_t formal_e = NULL;
         tree_t fdecl = NULL;
         if (tree_subkind(p) == P_POS) {
            fdecl = tree_port(b_vhdl, tree_pos(p));
         }
         else {
            formal_e = tree_name(p);
            while (tree_kind(formal_e) == T_TYPE_CONV
                   || tree_kind(formal_e) == T_CONV_FUNC)
               formal_e = tree_value(formal_e);
            if (tree_kind(formal_e) == T_REF)
               fdecl = tree_ref(formal_e);
         }

         uint32_t fstart = 0, fcnt = 0;
         if (formal_e != NULL && tree_kind(formal_e) != T_REF) {
            if (!vc_resolve_sig_leaf_range(&ctx, b_vhdl, formal_e,
                                           &fstart, &fcnt, NULL) || fcnt != 1) {
               vc_fail_at(&ctx, "unsupported fused formal port", formal_e);
               goto cleanup;
            }
         }
         else if (fdecl != NULL) {
            const int32_t sidx = vc_find_sig_in_block(&ctx, b_vhdl, fdecl);
            if (sidx < 0) {
               vc_fail(&ctx, "unregistered fused formal port");
               goto cleanup;
            }
            fstart = (uint32_t)sidx;
         }
         else {
            vc_fail(&ctx, "unsupported fused formal port");
            goto cleanup;
         }

         tree_t actual = tree_value(p);
         if (tree_kind(actual) == T_OPEN)
            continue;
         while (tree_kind(actual) == T_CONV_FUNC
                || tree_kind(actual) == T_TYPE_CONV)
            actual = tree_value(actual);

         const port_mode_t fmode = ctx.sigs.items[fstart].port_mode;
         if (fmode != PORT_IN && fmode != PORT_OUT && fmode != PORT_BUFFER) {
            vc_fail(&ctx, "inout fused port");
            goto cleanup;
         }

         if (tree_kind(actual) == T_REF)
            continue;
         if (tree_kind(actual) == T_ARRAY_REF && tree_params(actual) == 1
             && tree_kind(tree_value(actual)) == T_REF) {
            int64_t idx = 0;
            if (vc_eval_const_int(&ctx, tree_value(tree_param(actual, 0)), &idx)) {
               vc_type_info_t ati = { 0 };
               if (idx >= 0
                   && (!vc_expr_type_info(&ctx, tree_value(actual), &ati)
                       || (uint64_t)idx < ati.width))
                  continue;
            }
         }
         if (tree_kind(actual) == T_ARRAY_SLICE
             && tree_kind(tree_value(actual)) == T_REF) {
            int64_t l = 0, rr = 0;
            if (vc_eval_range(&ctx, tree_range(actual, 0), &l, &rr, NULL)) {
               const int64_t lo = MIN(l, rr), hi = MAX(l, rr);
               vc_type_info_t ati = { 0 };
               if (lo >= 0
                   && (!vc_expr_type_info(&ctx, tree_value(actual), &ati)
                       || (uint64_t)hi < ati.width))
                  continue;
            }
         }
         vc_fail_at(&ctx, "unsupported shim port expr", actual);
         goto cleanup;
      }
   }

   for (unsigned bi = base_blocks + 1; bi < r->blocks.count; bi++) {
      vc_load_block_generics(&ctx, r->blocks.items[bi]);
      if (!vc_connect_child_ports(&ctx, r->blocks.items[bi]))
         goto cleanup;
   }
   for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++) {
      tree_t vs = ctx.fused_vlog_children.items[fi];
      vc_load_block_generics(&ctx, vs);
      if (!vc_connect_child_ports(&ctx, vs))
         goto cleanup;
   }
   ctx.in_port_cutout = true;
   for (unsigned ci = 0; ci < ctx.port_cutouts.count; ci++) {
      vc_load_block_generics(&ctx, ctx.port_cutouts.items[ci]);
      if (!vc_connect_child_ports(&ctx, ctx.port_cutouts.items[ci]))
         goto cleanup;
   }
   ctx.in_port_cutout = false;

   // Mirror Step 3b: lower default initializers for open child PORT_IN ports
   // and deferred composite / 1-field record signal declarations.
   for (unsigned di = 0; di < ctx.sig_decls.count; di++) {
      const vc_decl_entry_t *de = &(ctx.sig_decls.items[di]);
      if (de->is_mem || !tree_has_value(de->decl))
         continue;
      const bool is_open_port_in = (de->owner_block != b_vhdl
                                    && tree_kind(de->decl) == T_PORT_DECL
                                    && tree_subkind(de->decl) == PORT_IN);
      const bool is_comp_sig =
         (de->n_leaves > 1
          || (de->n_leaves == 1 && de->type != NULL && type_is_record(de->type)))
         && !(tree_kind(de->decl) == T_PORT_DECL
              && tree_subkind(de->decl) == PORT_IN);
      if (!is_open_port_in && !is_comp_sig)
         continue;
      bool is_cutout = false;
      for (unsigned ci = 0; ci < ctx.port_cutouts.count; ci++) {
         if (ctx.port_cutouts.items[ci] == de->owner_block) {
            is_cutout = true;
            break;
         }
      }
      if (is_cutout)
         continue;
      bool any_open = false;
      for (uint32_t k = 0; k < de->n_leaves; k++) {
         const core_net_t *net =
            &(r->nets.items[ctx.sigs.items[de->leaf_start + k].net_id]);
         if (net->alias_to < 0 && net->driver_v < 0
             && net->slice_wrs.count == 0 && net->init_v < 0) {
            any_open = true;
            break;
         }
      }
      if (!any_open)
         continue;
      ctx.cur_block = de->owner_block;
      vc_load_block_generics(&ctx, de->owner_block);
      if (de->n_leaves == 1 && (de->type == NULL || !type_is_record(de->type))) {
         const uint32_t saved_hint = ctx.agg_width_hint;
         const int32_t dn = ctx.sigs.items[de->leaf_start].net_id;
         if (dn >= 0 && (unsigned)dn < r->nets.count)
            ctx.agg_width_hint = r->nets.items[dn].width;
         int32_t iv = vc_lower_expr(&ctx, tree_value(de->decl), false);
         ctx.agg_width_hint = saved_hint;
         if (iv < 0)
            goto cleanup;
         core_net_t *net = &(r->nets.items[ctx.sigs.items[de->leaf_start].net_id]);
         net->init_v = iv;
         if (r->verts.items[iv].is_two_state != 0)
            net->flags &= ~CORE_NET_INIT_STD_U;
      }
      else {
         for (uint32_t k = 0; k < de->n_leaves; k++)
            ctx.sig_val[de->leaf_start + k] = -1;
         if (!vc_lower_composite_assign(&ctx, de->leaf_start, de->n_leaves,
                                        de->type, tree_value(de->decl), false))
            goto cleanup;
         for (uint32_t k = 0; k < de->n_leaves; k++) {
            core_net_t *net =
               &(r->nets.items[ctx.sigs.items[de->leaf_start + k].net_id]);
            const int32_t iv = ctx.sig_val[de->leaf_start + k];
            if (net->alias_to < 0 && net->driver_v < 0
                && net->slice_wrs.count == 0 && net->init_v < 0 && iv >= 0) {
               net->init_v = iv;
               if (r->verts.items[iv].is_two_state != 0)
                  net->flags &= ~CORE_NET_INIT_STD_U;
            }
         }
      }
   }

   const unsigned n_vhdl_blocks = r->blocks.count;
   unsigned sv_ffs = 0, sv_mems = 0, sv_latches = 0;
   if (!is_probe) {
      if (!vc_flatten_fused_vlog_children(&ctx, &sv_ffs, &sv_mems, &sv_latches))
         goto cleanup;
   }

   hset_t *obs_mat_seen = hset_new(16);
   hset_t *obs_subp_seen = hset_new(16);
   for (unsigned bi = base_blocks; bi < n_vhdl_blocks; bi++) {
      tree_t b = r->blocks.items[bi];
      ctx.cur_block = b;
      vc_load_block_generics(&ctx, b);
      const int nstmts = tree_stmts(b);
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(b, i);
         if (tree_kind(s) == T_PROCESS) {
            if (vc_proc_is_readonly_observer(s)) {
               APUSH(r->vhdl_obs_procs, s);
               vc_obs_mat_ctx_t omc = {
                  .ctx        = &ctx,
                  .block      = b,
                  .seen_nids  = obs_mat_seen,
                  .seen_subps = obs_subp_seen,
               };
               tree_visit(s, vc_obs_mat_visit, &omc);
               continue;
            }
            if (!vc_lower_process(&ctx, s)) {
               hset_free(obs_mat_seen);
               hset_free(obs_subp_seen);
               goto cleanup;
            }
         }
      }
   }
   hset_free(obs_mat_seen);
   hset_free(obs_subp_seen);
   if (!is_probe)
      vc_materialise_wave_sigs(&ctx);

   if (!vc_finalize_slice_drivers(&ctx))
      goto cleanup;

   if (!is_probe)
      (void)vc_record_vhdl_state_binds(&ctx, base_ffs, base_mems, base_latches,
                                       sv_ffs, sv_mems, sv_latches, false);

   if (!is_probe && absorbed_blocks != NULL) {
      for (unsigned bi = base_blocks; bi < r->blocks.count; bi++)
         hset_insert(absorbed_blocks, r->blocks.items[bi]);
      for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++)
         hset_insert(absorbed_blocks, ctx.fused_vlog_children.items[fi]);
   }

cleanup:
   free(ctx.sig_val);
   free(ctx.sig_written);
   free(ctx.sig_wr_lo);
   free(ctx.sig_wr_hi);
   free(ctx.sig_wr_whole);
   ACLEAR(ctx.sig_undo);
   ACLEAR(ctx.sig_wr_log);
   free(ctx.sig_touch_gen);
   ACLEAR(ctx.sigs);
   ACLEAR(ctx.sig_decls);
   ACLEAR(ctx.pending_memwrs);
   ACLEAR(ctx.pending_guards);
   ACLEAR(ctx.ff_binds);
   ACLEAR(ctx.vars);
   ACLEAR(ctx.var_decls);
   ACLEAR(ctx.port_cutouts);
   ACLEAR(ctx.unpromotable_blocks);
   ACLEAR(ctx.fused_vlog_children);
   if (ctx.cutout_drv_nids != NULL)
      hset_free(ctx.cutout_drv_nids);
   ACLEAR(ctx.cutout_partial_nids);
   ACLEAR(ctx.cutout_slices);
   if (ctx.root_9s_open_ports != NULL)
      hset_free(ctx.root_9s_open_ports);
   ACLEAR(ctx.gen_vals);
   if (ctx.gen_map != NULL)
      hash_free(ctx.gen_map);
   if (ctx.gen_expr_map != NULL)
      hash_free(ctx.gen_expr_map);
   if (ctx.block_parent != NULL)
      hash_free(ctx.block_parent);
   if (ctx.block_sig_maps != NULL)
      hash_free(ctx.block_sig_maps);
   for (unsigned i = 0; i < ctx.owned_sig_maps.count; i++)
      hash_free(ctx.owned_sig_maps.items[i]);
   ACLEAR(ctx.owned_sig_maps);
   if (ctx.var_map != NULL)
      hash_free(ctx.var_map);
   if (ctx.var_decl_map != NULL)
      hash_free(ctx.var_decl_map);

   return !ctx.failed;
}

bool vhdl_core_can_fuse_into_sv(tree_t b_vhdl)
{
   if (b_vhdl == NULL || tree_kind(b_vhdl) != T_BLOCK)
      return false;
   if (!vhdl_core_is_enabled(NULL) || vc_block_is_readonly_cutout(b_vhdl))
      return false;

   tree_t hier = tree_decl(b_vhdl, 0);
   if (hier == NULL || tree_kind(hier) != T_HIER
       || tree_subkind(hier) == T_VERILOG)
      return false;

   const int nports = tree_ports(b_vhdl);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(b_vhdl, i);
      if (tree_class(p) == C_VARIABLE)
         return false;
      const port_mode_t pmode = tree_subkind(p);
      if (pmode == PORT_INOUT || pmode == PORT_LINKAGE)
         return false;
      if (type_is_real(tree_type(p)))
         return false;
   }

   const char *reason = NULL;
   if (!vc_prescan_block(b_vhdl, true, &reason))
      return false;

   core_region_t *probe = xcalloc(sizeof(core_region_t));
   probe->root_block = b_vhdl;
   probe->root_name  = tree_ident(hier);
   probe->flags      = CORE_REG_VHDL;

   vc_suppress_dump++;
   vc_suppress_names++;
   const bool ok = vc_flatten_into_region_impl(probe, NULL, b_vhdl, NULL, 0,
                                               NULL, true);
   vc_suppress_names--;
   vc_suppress_dump--;
   core_region_free(probe);
   return ok;
}

bool vhdl_core_flatten_into_region(core_region_t *r, tree_t b_shim,
                                   tree_t b_vhdl,
                                   const int32_t *shim_port_nids,
                                   unsigned n_shim_ports,
                                   hset_t *absorbed_blocks)
{
   if (r == NULL || b_vhdl == NULL)
      return false;
   return vc_flatten_into_region_impl(r, b_shim, b_vhdl, shim_port_nids,
                                      n_shim_ports, absorbed_blocks, false);
}

#define VC_MAX_SURGICAL_CUTOUTS 24u
#define VC_MAX_PROC_CUTOUTS     4u

static bool vc_expr_has_9s_ext_lit(tree_t e, unsigned depth)
{
   if (e == NULL || depth > 8u)
      return false;
   while (tree_kind(e) == T_QUALIFIED || tree_kind(e) == T_TYPE_CONV)
      e = tree_value(e);
   switch (tree_kind(e)) {
   case T_REF:
      {
         tree_t d = tree_has_ref(e) ? tree_ref(e) : NULL;
         if (d != NULL && tree_kind(d) == T_ENUM_LIT) {
            type_t base = type_base_recur(tree_type(e));
            const well_known_t wk = is_well_known(type_ident(base));
            if ((wk == W_IEEE_ULOGIC || wk == W_IEEE_LOGIC)
                && tree_pos(d) >= 4)
               return true;
         }
         return false;
      }
   case T_STRING:
      {
         const int n = tree_chars(e);
         for (int i = 0; i < n; i++) {
            tree_t ch = tree_char(e, i);
            tree_t d = (ch != NULL && tree_has_ref(ch)) ? tree_ref(ch) : NULL;
            if (d != NULL && tree_kind(d) == T_ENUM_LIT && tree_pos(d) >= 4) {
               type_t base = type_base_recur(tree_type(ch));
               const well_known_t wk = is_well_known(type_ident(base));
               if (wk == W_IEEE_ULOGIC || wk == W_IEEE_LOGIC)
                  return true;
            }
         }
         return false;
      }
   case T_AGGREGATE:
      {
         const int na = tree_assocs(e);
         for (int i = 0; i < na; i++) {
            tree_t a = tree_assoc(e, i);
            if (tree_has_value(a)
                && vc_expr_has_9s_ext_lit(tree_value(a), depth + 1u))
               return true;
         }
         return false;
      }
   default:
      return false;
   }
}

static unsigned vc_ast_block_max_ffs_cap(tree_t block, unsigned cap);

static void vc_collect_root_9s_open_ports(vc_ctx_t *ctx, tree_t root)
{
   if (vc_ast_block_max_ffs_cap(root, 512u) < 512u)
      return;
   const int nports = tree_ports(root);
   if (nports <= 0)
      return;
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(root, i);
      if (tree_subkind(p) != PORT_IN || !tree_has_value(p))
         continue;
      if (!vc_expr_has_9s_ext_lit(tree_value(p), 0))
         continue;
      if (ctx->root_9s_open_ports == NULL)
         ctx->root_9s_open_ports = hset_new(16);
      hset_insert(ctx->root_9s_open_ports, tree_ident(p));
      if (vc_dump_enabled(1))
         printf("VHDL-CORE: root 9s default port %s on %s\n",
                istr(tree_ident(p)), istr(ctx->root_name));
   }
}

static tree_t vc_unwrap_sig_base_decl(tree_t e)
{
   while (e != NULL) {
      const tree_kind_t k = tree_kind(e);
      if (k == T_QUALIFIED || k == T_TYPE_CONV || k == T_CONV_FUNC
          || k == T_ARRAY_REF || k == T_ARRAY_SLICE || k == T_RECORD_REF)
         e = tree_value(e);
      else if (k == T_REF && tree_has_ref(e))
         return tree_ref(e);
      else
         return NULL;
   }
   return NULL;
}

static bool vc_block_uses_root_9s_port(vc_ctx_t *ctx, tree_t block)
{
   if (ctx->root_9s_open_ports == NULL)
      return false;
   const int nports = tree_ports(block);
   const int nparams = tree_params(block);
   for (int pi = 0; pi < nparams; pi++) {
      tree_t mp = tree_param(block, pi);
      if (!tree_has_value(mp) || tree_kind(tree_value(mp)) == T_OPEN)
         continue;
      tree_t formal = (tree_subkind(mp) == P_POS)
         ? (tree_pos(mp) < (unsigned)nports ? tree_port(block, (int)tree_pos(mp)) : NULL)
         : ((tree_has_name(mp) && tree_kind(tree_name(mp)) == T_REF
             && tree_has_ref(tree_name(mp)))
            ? tree_ref(tree_name(mp)) : NULL);
      if (formal == NULL || tree_subkind(formal) != PORT_IN)
         continue;
      tree_t base_decl = vc_unwrap_sig_base_decl(tree_value(mp));
      if (base_decl != NULL && tree_kind(base_decl) == T_PORT_DECL
          && tree_subkind(base_decl) == PORT_IN
          && hset_contains(ctx->root_9s_open_ports, tree_ident(base_decl)))
         return true;
   }
   return false;
}

static bool vc_verify_cutout_partial_nids(vc_ctx_t *ctx)
{
   core_region_t *r = ctx->r;
   for (unsigned i = 0; i < ctx->cutout_partial_nids.count; i++) {
      const int32_t nid = core_net_find(r, ctx->cutout_partial_nids.items[i]);
      const core_net_t *net = &(r->nets.items[nid]);
      if (net->driver_v >= 0 || (net->flags & (CORE_NET_FF | CORE_NET_LATCH)) != 0) {
         if (vc_dump_enabled(1))
            printf("VHDL-CORE: cutout_partial_drv reject nid=%d (drv=%d flags=0x%x)\n",
                   nid, net->driver_v, net->flags);
         return false;
      }
      if ((net->flags & (CORE_NET_OUTPUT | CORE_NET_INPUT)) != 0) {
         if (vc_dump_enabled(1))
            printf("VHDL-CORE: cutout_partial_drv reject nid=%d (io flags=0x%x)\n",
                   nid, net->flags);
         return false;
      }
      const unsigned nsw = net->slice_wrs.count;
      for (unsigned a = 0; a < nsw; a++) {
         const uint32_t a_lo = net->slice_wrs.items[a].lo;
         const uint32_t a_hi = a_lo + net->slice_wrs.items[a].width;
         for (unsigned b = a + 1u; b < nsw; b++) {
            const uint32_t b_lo = net->slice_wrs.items[b].lo;
            const uint32_t b_hi = b_lo + net->slice_wrs.items[b].width;
            if (a_lo < b_hi && b_lo < a_hi) {
               if (vc_dump_enabled(1))
                  printf("VHDL-CORE: cutout_partial_drv reject nid=%d (overlap [%u,%u) vs [%u,%u))\n",
                         nid, a_lo, a_hi, b_lo, b_hi);
               return false;
            }
         }
      }
      // If a cutout/observer reads this partially cutout-driven signal, replace
      // the whole-signal materialisation with per-slice materialisations of
      // ONLY the non-cutout slices (via core_vhdl_bind_t.bit_off) so svcore
      // never double-drives cutout-owned bit ranges in the kernel.
      if ((net->flags & CORE_NET_MATERIALISED) != 0) {
         core_vhdl_bind_t base_vb = { 0 };
         bool found_mat = false;
         unsigned dst = 0;
         for (unsigned mi = 0; mi < r->mat_nets.count; mi++) {
            const int32_t mn = core_net_find(r, r->mat_nets.items[mi].raw_nid);
            if (mn == nid) {
               if (!found_mat && mi < r->vhdl_mat_binds.count) {
                  base_vb = r->vhdl_mat_binds.items[mi];
                  found_mat = true;
               }
               if (r->n_materialised > 0)
                  r->n_materialised--;
               continue;
            }
            r->mat_nets.items[dst] = r->mat_nets.items[mi];
            if (mi < r->vhdl_mat_binds.count)
               r->vhdl_mat_binds.items[dst] = r->vhdl_mat_binds.items[mi];
            dst++;
         }
         r->mat_nets.count = dst;
         if (r->vhdl_mat_binds.count > dst)
            r->vhdl_mat_binds.count = dst;
         if (!found_mat || base_vb.decl == NULL) {
            if (vc_dump_enabled(1))
               printf("VHDL-CORE: cutout_partial_drv reject nid=%d (no mat bind)\n", nid);
            return false;
         }
         r->nets.items[nid].flags &= ~CORE_NET_MATERIALISED;
         const uint32_t nw = r->nets.items[nid].width;
         const bool n_signed = r->nets.items[nid].is_signed;
         const bool n_2s = r->nets.items[nid].is_two_state;
         const uint32_t n_extra_fl = r->nets.items[nid].flags
            & (CORE_NET_INIT_STD_U | CORE_NET_SCALAR_INT);
         tree_t owner_blk = base_vb.owner_block;
         const unsigned n_sw = r->nets.items[nid].slice_wrs.count;
         for (unsigned a = 0; a < n_sw; a++) {
            const core_slice_wr_t sw = r->nets.items[nid].slice_wrs.items[a];
            bool is_co = false;
            for (unsigned ci = 0; ci < ctx->cutout_slices.count; ci++) {
               const vc_cutout_slice_t cs = ctx->cutout_slices.items[ci];
               if (cs.nid == nid && cs.lo == sw.lo && cs.width == sw.width) {
                  is_co = true;
                  break;
               }
            }
            if (is_co)
               continue;
            const int32_t snid = vc_add_net(r, sw.width, n_signed, n_2s,
                                            CORE_NET_MATERIALISED | n_extra_fl,
                                            owner_blk, NULL);
            r->nets.items[snid].driver_v = sw.val_v;
            r->n_materialised++;
            core_mat_t cm = {
               .raw_nid = snid,
               .nelems  = 1,
               .block   = owner_blk,
            };
            core_vhdl_bind_t vb = base_vb;
            vb.bit_off = base_vb.bit_off + (nw - (sw.lo + sw.width));
            APUSH(r->mat_nets, cm);
            APUSH(r->vhdl_mat_binds, vb);
         }
         if (vc_dump_enabled(1))
            printf("VHDL-CORE: cutout_partial_drv split-mat nid=%d (slices=%u)\n",
                   nid, n_sw);
      }
   }
   return true;
}

static bool vc_is_forced_cutout_proc(const vc_ctx_t *ctx, tree_t p)
{
   for (unsigned i = 0; i < ctx->n_forced_cutout_procs; i++)
      if (ctx->forced_cutout_procs[i] == p)
         return true;
   return false;
}

typedef struct {
   vc_ctx_t *ctx;
   hset_t   *wr_nids;
   bool      ok;
} vc_proc_wr_ctx_t;

static void vc_proc_wr_visit_cb(tree_t t, void *arg)
{
   vc_proc_wr_ctx_t *wc = arg;
   if (!wc->ok || tree_kind(t) != T_SIGNAL_ASSIGN)
      return;
   tree_t tgt = tree_target(t);
   while (tgt != NULL && (tree_kind(tgt) == T_ARRAY_REF
                          || tree_kind(tgt) == T_ARRAY_SLICE))
      tgt = tree_value(tgt);
   uint32_t start = 0, cnt = 0;
   if (tgt == NULL
       || !vc_resolve_sig_leaf_range(wc->ctx, wc->ctx->root_block, tgt,
                                     &start, &cnt, NULL)) {
      wc->ok = false;
      return;
   }
   core_region_t *r = wc->ctx->r;
   for (uint32_t k = 0; k < cnt; k++) {
      const vc_sig_t *sg = &(wc->ctx->sigs.items[start + k]);
      const int32_t nid = core_net_find(r, sg->net_id);
      core_net_t *net = &(r->nets.items[nid]);
      if (net->is_mem) {
         wc->ok = false;
         return;
      }
      hset_insert(wc->wr_nids, (void *)(intptr_t)(nid + 1));
      if ((net->flags & CORE_NET_INPUT) != 0)
         continue;
      if ((net->flags & CORE_NET_OUTPUT) != 0) {
         unsigned dst = 0;
         for (unsigned oi = 0; oi < r->outputs.count; oi++) {
            if (core_net_find(r, r->outputs.items[oi]) == nid)
               continue;
            r->outputs.items[dst] = r->outputs.items[oi];
            r->output_ports.items[dst] = r->output_ports.items[oi];
            r->vhdl_out_binds.items[dst] = r->vhdl_out_binds.items[oi];
            dst++;
         }
         r->outputs.count = dst;
         r->output_ports.count = dst;
         r->vhdl_out_binds.count = dst;
         net->flags &= ~CORE_NET_OUTPUT;
      }
      if ((net->flags & CORE_NET_MATERIALISED) != 0) {
         unsigned mdst = 0;
         for (unsigned mi = 0; mi < r->mat_nets.count; mi++) {
            if (core_net_find(r, r->mat_nets.items[mi].raw_nid) == nid) {
               if (r->n_materialised > 0)
                  r->n_materialised--;
               continue;
            }
            r->mat_nets.items[mdst] = r->mat_nets.items[mi];
            if (mi < r->vhdl_mat_binds.count)
               r->vhdl_mat_binds.items[mdst] = r->vhdl_mat_binds.items[mi];
            mdst++;
         }
         r->mat_nets.count = mdst;
         if (r->vhdl_mat_binds.count > mdst)
            r->vhdl_mat_binds.count = mdst;
         net->flags &= ~CORE_NET_MATERIALISED;
      }
      net->flags |= CORE_NET_INPUT;
      core_vhdl_bind_t bind = {
         .decl        = sg->decl,
         .owner_block = sg->owner_block,
         .path_len    = sg->path_len,
      };
      for (uint8_t pi = 0; pi < sg->path_len; pi++)
         bind.field_path[pi] = sg->field_path[pi];
      APUSH(r->inputs, nid);
      APUSH(r->input_ports, NULL);
      APUSH(r->vhdl_in_binds, bind);
   }
}

static bool vc_collect_proc_wr_nids(vc_ctx_t *ctx, tree_t proc, hset_t *wr_nids)
{
   vc_proc_wr_ctx_t wc = {
      .ctx     = ctx,
      .wr_nids = wr_nids,
      .ok      = true,
   };
   tree_visit(proc, vc_proc_wr_visit_cb, &wc);
   return wc.ok;
}

static bool vc_check_no_proc_wr_conflict(core_region_t *r, hset_t *wr_nids)
{
   if (wr_nids == NULL)
      return true;
   for (unsigned nid = 0; nid < r->nets.count; nid++) {
      if (!hset_contains(wr_nids, (void *)(intptr_t)(nid + 1)))
         continue;
      const core_net_t *net = &(r->nets.items[nid]);
      if (net->driver_v >= 0 || net->slice_wrs.count > 0
          || (net->flags & (CORE_NET_FF | CORE_NET_LATCH)) != 0)
         return false;
   }
   return true;
}

static tree_t vc_find_cutout_ancestor(tree_t start, tree_t root,
                                      hash_t *block_parent,
                                      hset_t *forced_cutouts)
{
   tree_t p = start;
   while (p != NULL && p != root) {
      if (vc_block_is_port_cutout_candidate(p)) {
         if (forced_cutouts != NULL && hset_contains(forced_cutouts, p))
            return NULL;
         return p;
      }
      p = (block_parent != NULL) ? hash_get(block_parent, p) : NULL;
   }
   return NULL;
}

static bool vc_block_under_any(tree_t start, tree_t root, hash_t *block_parent,
                               const tree_t *cands, unsigned n_cands)
{
   tree_t p = start;
   while (p != NULL && p != root) {
      for (unsigned i = 0; i < n_cands; i++)
         if (cands[i] == p)
            return true;
      p = (block_parent != NULL) ? hash_get(block_parent, p) : NULL;
   }
   return false;
}

static core_region_t *vc_try_lower_subtree_inner(tree_t root, unsigned min_procs,
                                                 const tree_t *outer_anc,
                                                 int n_outer_anc,
                                                 hset_t *absorbed_blocks,
                                                 vc_tree_list_t *out_absorbed,
                                                 hset_t *forced_cutouts,
                                                 tree_t *forced_list,
                                                 unsigned *forced_count_io,
                                                 tree_t *forced_procs,
                                                 unsigned *forced_procs_cnt_io,
                                                 bool *retry_out,
                                                 tree_t *fail_block_out,
                                                 bool *fail_hard_out)
{
   *retry_out = false;
   *fail_block_out = NULL;
   *fail_hard_out = false;

   if (vc_block_is_readonly_cutout(root))
      return NULL;

   bool has_non_vhdl = false;
   bool has_fused_vlog = false;
   const unsigned n_procs = vc_count_subtree_procs(root, &has_non_vhdl,
                                                   &has_fused_vlog);
   const unsigned eff_min = has_fused_vlog ? 1u : min_procs;
   if (has_non_vhdl || n_procs < eff_min || n_procs == 0)
      return NULL;

   tree_t hier = tree_decl(root, 0);
   if (hier == NULL || tree_kind(hier) != T_HIER
       || tree_subkind(hier) == T_VERILOG)
      return NULL;

   const char *flt = getenv("NVC_VHDL_CORE_FILTER");
   if (flt != NULL && flt[0] != '\0' && strstr(istr(tree_ident(hier)), flt) == NULL)
      return NULL;

   // If any PORT_IN of `root` has a non-simple expression in its port map
   // (e.g. `In_Valid => a and b`), NVC lowers the implicit driver process inside
   // `root`'s scope, which would be muted when `root` promotes to svcore.
   for (int pi = 0; pi < tree_params(root); pi++) {
      tree_t p = tree_param(root, pi);
      if (!tree_has_value(p))
         continue;
      int ppos = -1;
      if (tree_subkind(p) == P_POS)
         ppos = (int)tree_pos(p);
      else if (tree_subkind(p) == P_NAMED && tree_has_name(p)) {
         tree_t nm = tree_name(p);
         if (tree_kind(nm) == T_REF && tree_has_ref(nm)) {
            tree_t fd = tree_ref(nm);
            if (tree_kind(fd) == T_PORT_DECL && tree_subkind(fd) != PORT_IN)
               continue;
         }
      }
      if (ppos >= 0 && ppos < tree_ports(root)
          && tree_subkind(tree_port(root, ppos)) != PORT_IN)
         continue;
      tree_t val = tree_value(p);
      while (tree_kind(val) == T_QUALIFIED || tree_kind(val) == T_TYPE_CONV
             || tree_kind(val) == T_INERTIAL)
         val = tree_value(val);
      const tree_kind_t vk = tree_kind(val);
      if (vk == T_FCALL) {
         if (vc_dump_enabled(1))
            printf("VHDL-CORE: reject %s (port-map expr on root PORT_IN)\n",
                   istr(tree_ident(hier)));
         return NULL;
      }
   }

   const char *prescan_reason = NULL;
   if (!vc_prescan_block(root, true, &prescan_reason)) {
      if (vc_dump_enabled(1))
         printf("VHDL-CORE: reject %s (%s [prescan])\n",
                istr(tree_ident(hier)), prescan_reason ?: "unknown");
      return NULL;
   }

   core_region_t *r = xcalloc(sizeof(core_region_t));
   r->root_block = root;
   r->root_name  = tree_ident(hier);
   r->flags      = CORE_REG_VHDL;
   bool batch_abort = false;

   vc_ctx_t ctx = {
      .r                     = r,
      .root_block            = root,
      .root_name             = r->root_name,
      .block_sig_maps        = hash_new(64),
      .block_parent          = hash_new(64),
      .cur_block             = root,
      .outer_anc             = outer_anc,
      .n_outer_anc           = n_outer_anc,
      .path_cond             = -1,
      .absorbed_blocks       = absorbed_blocks,
      .forced_cutouts        = forced_cutouts,
      .forced_cutout_procs   = forced_procs,
      .n_forced_cutout_procs = forced_procs_cnt_io ? *forced_procs_cnt_io : 0u,
   };

   // 0. Identify open root PORT_INs with 9-state ('Z'/'W'/'L'/'H'/'-') defaults
   //    on large regions so tiny peripheral child blocks stay in Mode B / kernel.
   vc_collect_root_9s_open_ports(&ctx, root);

   // 1. Collect all blocks in subtree
   if (!vc_collect_subtree_blocks(&ctx, root, NULL))
      goto cleanup;

   // 2. Register ports & local signals of all blocks (root first)
   tree_t batch_cands[VC_MAX_SURGICAL_CUTOUTS];
   unsigned n_batch = 0;
   ctx.fail_allow_cache = true;
   for (unsigned bi = 0; bi < r->blocks.count; bi++) {
      tree_t b = r->blocks.items[bi];
      if (n_batch > 0 && vc_block_under_any(b, root, ctx.block_parent,
                                            batch_cands, n_batch))
         continue;
      ctx.cur_block = b;
      if (!vc_register_block_sigs(&ctx, b, bi == 0)) {
         if (forced_cutouts != NULL && forced_count_io != NULL && b != root) {
            tree_t fblk = (ctx.fail_block != NULL) ? ctx.fail_block : b;
            tree_t cand = vc_find_cutout_ancestor(fblk, root, ctx.block_parent,
                                                  forced_cutouts);
            if (cand != NULL) {
               bool dup = false;
               for (unsigned di = 0; di < n_batch; di++)
                  if (batch_cands[di] == cand) { dup = true; break; }
               if (!dup) {
                  if (*forced_count_io + n_batch >= VC_MAX_SURGICAL_CUTOUTS) {
                     batch_abort = true;
                     break;
                  }
                  batch_cands[n_batch++] = cand;
               }
               ctx.failed = false;
               ctx.fail_reason = NULL;
               ctx.fail_node = NULL;
               ctx.fail_block = NULL;
               ctx.fail_hard = false;
               continue;
            }
         }
         batch_abort = true;
         break;
      }
   }
   if (batch_abort)
      goto cleanup;
   if (n_batch > 0)
      goto batch_retry;
   for (unsigned ci = 0; ci < ctx.port_cutouts.count; ci++) {
      tree_t co = ctx.port_cutouts.items[ci];
      ctx.cur_block = hash_get(ctx.block_parent, co) ?: root;
      if (!vc_register_cutout_ports(&ctx, co))
         goto cleanup;
   }
   for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++) {
      tree_t fc = ctx.fused_vlog_children.items[fi];
      ctx.cur_block = hash_get(ctx.block_parent, fc) ?: root;
      if (!vc_register_cutout_ports_ex(&ctx, fc, false))
         goto cleanup;
   }

   ctx.sig_val      = xmalloc_array(MAX(1u, ctx.sigs.count), sizeof(int32_t));
   ctx.sig_written  = xcalloc_array(MAX(1u, ctx.sigs.count), 1);
   ctx.sig_wr_lo    = xcalloc_array(MAX(1u, ctx.sigs.count), sizeof(uint32_t));
   ctx.sig_wr_hi    = xcalloc_array(MAX(1u, ctx.sigs.count), sizeof(uint32_t));
   ctx.sig_wr_whole = xcalloc_array(MAX(1u, ctx.sigs.count), 1);

   // 3. Connect child port maps across hierarchy (top-down so IN aliases chain)
   for (unsigned bi = 1; bi < r->blocks.count; bi++) {
      tree_t b = r->blocks.items[bi];
      if (n_batch > 0 && vc_block_under_any(b, root, ctx.block_parent,
                                            batch_cands, n_batch))
         continue;
      ctx.cur_block = b;
      vc_load_block_generics(&ctx, b);
      if (!vc_connect_child_ports(&ctx, b)) {
         if (forced_cutouts != NULL && forced_count_io != NULL && b != root) {
            tree_t fblk = (ctx.fail_block != NULL) ? ctx.fail_block : b;
            tree_t cand = vc_find_cutout_ancestor(fblk, root, ctx.block_parent,
                                                  forced_cutouts);
            if (cand != NULL) {
               bool dup = false;
               for (unsigned di = 0; di < n_batch; di++)
                  if (batch_cands[di] == cand) { dup = true; break; }
               if (!dup) {
                  if (*forced_count_io + n_batch >= VC_MAX_SURGICAL_CUTOUTS) {
                     batch_abort = true;
                     break;
                  }
                  batch_cands[n_batch++] = cand;
               }
               ctx.failed = false;
               ctx.fail_reason = NULL;
               ctx.fail_node = NULL;
               ctx.fail_block = NULL;
               ctx.fail_hard = false;
               continue;
            }
         }
         batch_abort = true;
         break;
      }
   }
   if (batch_abort)
      goto cleanup;
   if (n_batch > 0)
      goto batch_retry;
   for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++) {
      tree_t vs = ctx.fused_vlog_children.items[fi];
      ctx.cur_block = vs;
      vc_load_block_generics(&ctx, vs);
      if (!vc_connect_child_ports(&ctx, vs))
         goto cleanup;
   }
   ctx.in_port_cutout = true;
   for (unsigned ci = 0; ci < ctx.port_cutouts.count; ci++) {
      ctx.cur_block = ctx.port_cutouts.items[ci];
      vc_load_block_generics(&ctx, ctx.port_cutouts.items[ci]);
      if (!vc_connect_child_ports(&ctx, ctx.port_cutouts.items[ci]))
         goto cleanup;
   }
   ctx.in_port_cutout = false;

   // 3z. Flatten any fused SV children directly into this region
   const unsigned n_vhdl_blocks = r->blocks.count;
   unsigned sv_ffs = 0, sv_mems = 0, sv_latches = 0;
   if (!vc_flatten_fused_vlog_children(&ctx, &sv_ffs, &sv_mems, &sv_latches))
      goto cleanup;

   // 3a. Drop cutout PORT_IN outputs that alias directly to a region PORT_IN:
   // those signals are already driven externally (e.g. clk/rst), so re-driving
   // them as region outputs would publish a laggy copy onto the input signal.
   {
      unsigned dst = 0;
      for (unsigned oi = 0; oi < r->outputs.count; oi++) {
         const int32_t onid = r->outputs.items[oi];
         const int32_t rnid = core_net_find(r, onid);
         if (r->vhdl_out_binds.items[oi].owner_block != root
             && rnid != onid
             && ((r->nets.items[rnid].flags & CORE_NET_INPUT)
                 || (ctx.cutout_drv_nids != NULL
                     && hset_contains(ctx.cutout_drv_nids,
                                      (void *)(intptr_t)(rnid + 1))))) {
            r->nets.items[onid].flags &= ~CORE_NET_OUTPUT;
            continue;
         }
         r->outputs.items[dst] = onid;
         r->output_ports.items[dst] = r->output_ports.items[oi];
         r->vhdl_out_binds.items[dst] = r->vhdl_out_binds.items[oi];
         dst++;
      }
      r->outputs.count = dst;
      r->output_ports.count = dst;
      r->vhdl_out_binds.count = dst;
   }

   // 3b. Lower default initializers for open (unconnected) child PORT_IN ports
   // and deferred composite (count > 1) non-PORT_IN signal declarations.
   for (unsigned di = 0; di < ctx.sig_decls.count; di++) {
      const vc_decl_entry_t *de = &(ctx.sig_decls.items[di]);
      if (de->is_mem || !tree_has_value(de->decl))
         continue;
      const bool is_open_port_in = (de->owner_block != root
                                    && tree_kind(de->decl) == T_PORT_DECL
                                    && tree_subkind(de->decl) == PORT_IN);
      const bool is_comp_sig =
         (de->n_leaves > 1
          || (de->n_leaves == 1 && de->type != NULL && type_is_record(de->type)))
         && !(tree_kind(de->decl) == T_PORT_DECL
              && tree_subkind(de->decl) == PORT_IN);
      if (!is_open_port_in && !is_comp_sig)
         continue;
      bool is_cutout = false;
      for (unsigned ci = 0; ci < ctx.port_cutouts.count; ci++) {
         if (ctx.port_cutouts.items[ci] == de->owner_block) {
            is_cutout = true;
            break;
         }
      }
      if (is_cutout)
         continue;
      bool any_open = false;
      for (uint32_t k = 0; k < de->n_leaves; k++) {
         const core_net_t *net =
            &(r->nets.items[ctx.sigs.items[de->leaf_start + k].net_id]);
         if (net->alias_to < 0 && net->driver_v < 0
             && net->slice_wrs.count == 0 && net->init_v < 0) {
            any_open = true;
            break;
         }
      }
      if (!any_open)
         continue;
      ctx.cur_block = de->owner_block;
      vc_load_block_generics(&ctx, de->owner_block);
      if (de->n_leaves == 1 && (de->type == NULL || !type_is_record(de->type))) {
         const uint32_t saved_hint = ctx.agg_width_hint;
         const int32_t dn = ctx.sigs.items[de->leaf_start].net_id;
         if (dn >= 0 && (unsigned)dn < r->nets.count)
            ctx.agg_width_hint = r->nets.items[dn].width;
         int32_t iv = vc_lower_expr(&ctx, tree_value(de->decl), false);
         ctx.agg_width_hint = saved_hint;
         if (iv < 0)
            goto cleanup;
         core_net_t *net = &(r->nets.items[ctx.sigs.items[de->leaf_start].net_id]);
         net->init_v = iv;
         if (r->verts.items[iv].is_two_state != 0)
            net->flags &= ~CORE_NET_INIT_STD_U;
      }
      else {
         for (uint32_t k = 0; k < de->n_leaves; k++)
            ctx.sig_val[de->leaf_start + k] = -1;
         if (!vc_lower_composite_assign(&ctx, de->leaf_start, de->n_leaves,
                                        de->type, tree_value(de->decl), false))
            goto cleanup;
         for (uint32_t k = 0; k < de->n_leaves; k++) {
            core_net_t *net =
               &(r->nets.items[ctx.sigs.items[de->leaf_start + k].net_id]);
            const int32_t iv = ctx.sig_val[de->leaf_start + k];
            if (net->alias_to < 0 && net->driver_v < 0
                && net->slice_wrs.count == 0 && net->init_v < 0 && iv >= 0) {
               net->init_v = iv;
               if (r->verts.items[iv].is_two_state != 0)
                  net->flags &= ~CORE_NET_INIT_STD_U;
            }
         }
      }
   }

   // 4. Lower all processes in all blocks (coexisting read-only observers on root)
   hset_t *obs_mat_seen = hset_new(16);
   hset_t *obs_subp_seen = hset_new(16);
   hset_t *cutout_proc_wr_nids = NULL;
   tree_t new_cutout_procs[VC_MAX_PROC_CUTOUTS];
   unsigned n_new_cutout_procs = 0;

   if (ctx.n_forced_cutout_procs > 0) {
      cutout_proc_wr_nids = hset_new(32);
      ctx.cur_block = root;
      vc_load_block_generics(&ctx, root);
      for (unsigned pi = 0; pi < ctx.n_forced_cutout_procs; pi++) {
         if (!vc_collect_proc_wr_nids(&ctx, ctx.forced_cutout_procs[pi],
                                      cutout_proc_wr_nids)) {
            hset_free(cutout_proc_wr_nids);
            cutout_proc_wr_nids = NULL;
            hset_free(obs_mat_seen);
            hset_free(obs_subp_seen);
            vc_fail(&ctx, "process cutout target unresolved");
            batch_abort = true;
            goto cleanup;
         }
      }
   }

   // Materialise any signals read by carved-out read-only child blocks
   // (port_cutouts interact strictly via bound ports; skip scanning them!)
   for (unsigned ci = 0; ci < r->cutouts.count; ci++) {
      tree_t cb = r->cutouts.items[ci].block;
      tree_t pblk = hash_get(ctx.block_parent, cb);
      if (pblk == NULL)
         pblk = root;
      vc_obs_mat_ctx_t omc = {
         .ctx        = &ctx,
         .block      = pblk,
         .seen_nids  = obs_mat_seen,
         .seen_subps = obs_subp_seen,
      };
      if (vc_is_port_cutout(&ctx, cb)) {
         // Port cutouts interact strictly via bound ports — never scan their
         // interior AST (which falsely sets ctx.obs_unsafe). Only visit port-map
         // actuals so parent/wrapper signals driving cutout PORT_INs are kept
         // materialised without inspecting cutout internals.
         const int nparams = tree_params(cb);
         for (int pi = 0; pi < nparams; pi++) {
            tree_t p = tree_param(cb, pi);
            if (tree_has_value(p))
               tree_visit_only(tree_value(p), vc_obs_mat_visit, &omc, T_REF);
         }
         continue;
      }
      tree_visit_only(cb, vc_obs_mat_visit, &omc, T_REF);
      tree_visit_only(cb, vc_obs_mat_visit, &omc, T_FCALL);
      tree_visit_only(cb, vc_obs_mat_visit, &omc, T_PCALL);
   }
   for (unsigned bi = 0; bi < n_vhdl_blocks; bi++) {
      tree_t b = r->blocks.items[bi];
      if (n_batch > 0 && vc_block_under_any(b, root, ctx.block_parent,
                                            batch_cands, n_batch))
         continue;
      ctx.cur_block = b;
      vc_load_block_generics(&ctx, b);
      const int nstmts = tree_stmts(b);
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(b, i);
         if (tree_kind(s) == T_PROCESS) {
            if (b == root && vc_is_forced_cutout_proc(&ctx, s)) {
               APUSH(r->vhdl_obs_procs, s);
               vc_obs_mat_ctx_t omc = {
                  .ctx        = &ctx,
                  .block      = b,
                  .seen_nids  = obs_mat_seen,
                  .seen_subps = obs_subp_seen,
               };
               tree_visit(s, vc_obs_mat_visit, &omc);
               continue;
            }
            if (vc_proc_is_readonly_observer(s)) {
               if (b == root)
                  APUSH(r->vhdl_obs_procs, s);
               vc_obs_mat_ctx_t omc = {
                  .ctx        = &ctx,
                  .block      = b,
                  .seen_nids  = obs_mat_seen,
                  .seen_subps = obs_subp_seen,
               };
               tree_visit(s, vc_obs_mat_visit, &omc);
               continue;
            }
            const bool prev_lvff = ctx.has_local_var_ff;
            if (!vc_lower_process(&ctx, s)) {
               if (forced_cutouts != NULL && forced_count_io != NULL
                   && b != root) {
                  tree_t fblk = (ctx.fail_block != NULL) ? ctx.fail_block : b;
                  tree_t cand = vc_find_cutout_ancestor(fblk, root,
                                                        ctx.block_parent,
                                                        forced_cutouts);
                  if (cand != NULL) {
                     bool dup = false;
                     for (unsigned di = 0; di < n_batch; di++)
                        if (batch_cands[di] == cand) { dup = true; break; }
                     if (!dup) {
                        if (*forced_count_io + n_batch >= VC_MAX_SURGICAL_CUTOUTS) {
                           batch_abort = true;
                           break;
                        }
                        batch_cands[n_batch++] = cand;
                     }
                     ctx.failed = false;
                     ctx.fail_reason = NULL;
                     ctx.fail_node = NULL;
                     ctx.fail_block = NULL;
                     ctx.fail_hard = false;
                     ACLEAR(ctx.pending_memwrs);
                     ACLEAR(ctx.pending_guards);
                     break;
                  }
               }
               batch_abort = true;
               break;
            }
            if (b == root && !prev_lvff && ctx.has_local_var_ff
                && forced_procs != NULL && forced_procs_cnt_io != NULL
                && *forced_procs_cnt_io + n_new_cutout_procs < VC_MAX_PROC_CUTOUTS) {
               new_cutout_procs[n_new_cutout_procs++] = s;
            }
         }
      }
      if (batch_abort)
         break;
   }
   hset_free(obs_mat_seen);
   hset_free(obs_subp_seen);
   if (!vc_check_no_proc_wr_conflict(r, cutout_proc_wr_nids)) {
      hset_free(cutout_proc_wr_nids);
      cutout_proc_wr_nids = NULL;
      vc_fail(&ctx, "process cutout signal conflict");
      batch_abort = true;
      goto cleanup;
   }
   if (cutout_proc_wr_nids != NULL) {
      hset_free(cutout_proc_wr_nids);
      cutout_proc_wr_nids = NULL;
   }
   if (batch_abort)
      goto cleanup;
   if (n_batch > 0) {
   batch_retry:
      for (unsigned ni = 0; ni < n_batch; ni++) {
         hset_insert(forced_cutouts, batch_cands[ni]);
         if (forced_list != NULL)
            forced_list[*forced_count_io] = batch_cands[ni];
         if (g_vc_walk_cache != NULL && g_vc_walk_cache->surgical_cutouts != NULL)
            hset_insert(g_vc_walk_cache->surgical_cutouts, batch_cands[ni]);
         (*forced_count_io)++;
         if (vc_dump_enabled(1)) {
            tree_t ch = tree_decl(batch_cands[ni], 0);
            printf("VHDL-CORE: surgical cutout (batch fail) %s for %s\n",
                   (ch != NULL && tree_kind(ch) == T_HIER)
                   ? istr(tree_ident(ch)) : istr(tree_ident(batch_cands[ni])),
                   istr(r->root_name));
         }
      }
      *retry_out = true;
      ctx.failed = true;
      ctx.fail_reason = "surgical retry (batch fail)";
      goto cleanup;
   }
   ctx.cur_block = root;
   vc_materialise_wave_sigs(&ctx);

   // 5. Verify any partial cutout slice drivers are disjoint and never published
   if (ctx.cutout_partial_nids.count > 0 && !vc_verify_cutout_partial_nids(&ctx))
      ctx.cutout_partial_drv = true;

   // Assemble disjoint slice drivers into canonical driver_v
   if (!vc_finalize_slice_drivers(&ctx))
      goto cleanup;

   // 6. Record lossless state bindings for runtime Mode-B <-> core switching.
   // Every FF must correspond to a VHDL or SV signal leaf; process-local clocked
   // variables have no rt_signal_t and make the region stay in Mode B.
   (void)vc_record_vhdl_state_binds(&ctx, 0, 0, 0,
                                    sv_ffs, sv_mems, sv_latches, true);
   ctx.cur_block = root;

   ctx.fail_allow_cache = false;
   if (r->cutouts.count > 0 && r->ffs.count == 0 && r->memories.count == 0) {
      vc_fail(&ctx, "cutout-only wrapper region");
      goto cleanup;
   }

   // Case B: If unpromotable solely due to cutoutable descendant(s), retry
   // with those descendants carved out as port_cutouts.
   if (!(r->flags & CORE_REG_VHDL_PROMOTABLE)
       && ctx.unpromotable_blocks.count > 0
       && forced_cutouts != NULL && forced_count_io != NULL
       && *forced_count_io < VC_MAX_SURGICAL_CUTOUTS) {
      tree_t new_cands[VC_MAX_SURGICAL_CUTOUTS];
      unsigned n_new = 0;
      bool all_ok = true;
      for (unsigned ui = 0; ui < ctx.unpromotable_blocks.count; ui++) {
         tree_t ub = ctx.unpromotable_blocks.items[ui];
         tree_t cand = vc_find_cutout_ancestor(ub, root, ctx.block_parent,
                                               forced_cutouts);
         if (cand == NULL) {
            all_ok = false;
            break;
         }
         bool dup = false;
         for (unsigned di = 0; di < n_new; di++)
            if (new_cands[di] == cand) { dup = true; break; }
         if (!dup) {
            if (*forced_count_io + n_new >= VC_MAX_SURGICAL_CUTOUTS) {
               all_ok = false;
               break;
            }
            new_cands[n_new++] = cand;
         }
      }
      if (all_ok && n_new > 0) {
         for (unsigned ni = 0; ni < n_new; ni++) {
            hset_insert(forced_cutouts, new_cands[ni]);
            if (forced_list != NULL)
               forced_list[*forced_count_io] = new_cands[ni];
            (*forced_count_io)++;
            if (vc_dump_enabled(1)) {
               tree_t ch = tree_decl(new_cands[ni], 0);
               printf("VHDL-CORE: surgical cutout (unpromotable) %s for %s\n",
                      (ch != NULL && tree_kind(ch) == T_HIER)
                      ? istr(tree_ident(ch)) : istr(tree_ident(new_cands[ni])),
                      istr(r->root_name));
            }
         }
         *retry_out = true;
         ctx.failed = true;
         ctx.fail_reason = "surgical retry (unpromotable)";
         goto cleanup;
      }
   }

   // Case C: If unpromotable solely due to root T_PROCESS(es) with local-var FFs,
   // retry with those process(es) left unmuted in Mode B / kernel.
   if (!(r->flags & CORE_REG_VHDL_PROMOTABLE)
       && n_new_cutout_procs > 0
       && !ctx.cutout_partial_drv
       && !ctx.obs_unsafe
       && forced_procs != NULL && forced_procs_cnt_io != NULL
       && *forced_procs_cnt_io + n_new_cutout_procs <= VC_MAX_PROC_CUTOUTS) {
      for (unsigned pi = 0; pi < n_new_cutout_procs; pi++) {
         forced_procs[*forced_procs_cnt_io] = new_cutout_procs[pi];
         (*forced_procs_cnt_io)++;
         if (vc_dump_enabled(1))
            printf("VHDL-CORE: surgical proc cutout %s for %s\n",
                   new_cutout_procs[pi] ? istr(tree_ident(new_cutout_procs[pi])) : "?",
                   istr(r->root_name));
      }
      *retry_out = true;
      ctx.failed = true;
      ctx.fail_reason = "surgical retry (proc cutout)";
      goto cleanup;
   }

   // Smart --vhdl-engine=auto filtering: do not dual-lower regions that cannot
   // promote, are too small to amortize boundary cost, or whose dirty-state
   // cutouts leave excessive boundary fanout relative to clean FFs.
   // (--vhdl-engine=core forces lowering for tests and opt-in use.)
   if (opt_get_int(OPT_VHDL_ENGINE) == VHDL_ENGINE_AUTO) {
      if (!(r->flags & CORE_REG_VHDL_PROMOTABLE))
         vc_fail(&ctx, "unpromotable in auto mode");
      else if (!(r->flags & CORE_REG_MIXED_FUSED)) {
         const uint32_t n_io = r->inputs.count + r->outputs.count;
         if (r->ffs.count < 256u || r->ffs.count < 4u * n_io)
            vc_fail(&ctx, "too few FFs in auto mode");
      }
   }

cleanup:
   // Case A: Lowering failed inside a cutoutable descendant block; retry with
   // that descendant carved out as a port_cutout.
   if (ctx.failed && !(*retry_out)
       && ctx.fail_block != NULL && ctx.fail_block != root
       && forced_cutouts != NULL && forced_count_io != NULL
       && *forced_count_io < VC_MAX_SURGICAL_CUTOUTS
       && ctx.fail_reason != NULL
       && strcmp(ctx.fail_reason, "unpromotable in auto mode") != 0
       && strcmp(ctx.fail_reason, "too few FFs in auto mode") != 0
       && strcmp(ctx.fail_reason, "cutout-only wrapper region") != 0
       && !batch_abort) {
      tree_t cand = vc_find_cutout_ancestor(ctx.fail_block, root,
                                            ctx.block_parent, forced_cutouts);
      if (cand != NULL) {
         hset_insert(forced_cutouts, cand);
         if (forced_list != NULL)
            forced_list[*forced_count_io] = cand;
         if (g_vc_walk_cache != NULL && g_vc_walk_cache->surgical_cutouts != NULL)
            hset_insert(g_vc_walk_cache->surgical_cutouts, cand);
         (*forced_count_io)++;
         *retry_out = true;
         if (vc_dump_enabled(1)) {
            tree_t ch = tree_decl(cand, 0);
            printf("VHDL-CORE: surgical cutout (fail) %s for %s (%s)\n",
                   (ch != NULL && tree_kind(ch) == T_HIER)
                   ? istr(tree_ident(ch)) : istr(tree_ident(cand)),
                   istr(r->root_name), ctx.fail_reason);
         }
      }
   }
   free(ctx.sig_val);
   free(ctx.sig_written);
   free(ctx.sig_wr_lo);
   free(ctx.sig_wr_hi);
   free(ctx.sig_wr_whole);
   ACLEAR(ctx.sig_undo);
   ACLEAR(ctx.sig_wr_log);
   free(ctx.sig_touch_gen);
   ACLEAR(ctx.sigs);
   ACLEAR(ctx.sig_decls);
   ACLEAR(ctx.pending_memwrs);
   ACLEAR(ctx.pending_guards);
   ACLEAR(ctx.ff_binds);
   ACLEAR(ctx.vars);
   ACLEAR(ctx.var_decls);
   ACLEAR(ctx.port_cutouts);
   ACLEAR(ctx.unpromotable_blocks);
   ACLEAR(ctx.fused_vlog_children);
   if (ctx.cutout_drv_nids != NULL)
      hset_free(ctx.cutout_drv_nids);
   ACLEAR(ctx.cutout_partial_nids);
   ACLEAR(ctx.cutout_slices);
   if (ctx.root_9s_open_ports != NULL)
      hset_free(ctx.root_9s_open_ports);
   ACLEAR(ctx.gen_vals);
   if (ctx.gen_map != NULL)
      hash_free(ctx.gen_map);
   if (ctx.gen_expr_map != NULL)
      hash_free(ctx.gen_expr_map);
   if (ctx.block_parent != NULL)
      hash_free(ctx.block_parent);
   if (ctx.block_sig_maps != NULL)
      hash_free(ctx.block_sig_maps);
   for (unsigned i = 0; i < ctx.owned_sig_maps.count; i++)
      hash_free(ctx.owned_sig_maps.items[i]);
   ACLEAR(ctx.owned_sig_maps);
   if (ctx.var_map != NULL)
      hash_free(ctx.var_map);
   if (ctx.var_decl_map != NULL)
      hash_free(ctx.var_decl_map);

   if (ctx.failed) {
      if (!(*retry_out)) {
         if (ctx.fail_hard && ctx.fail_block != NULL) {
            *fail_block_out = ctx.fail_block;
            *fail_hard_out = true;
         }
         if (vc_dump_enabled(1)) {
            if (vc_dump_enabled(2) && ctx.fail_node != NULL) {
               const loc_t *fl = tree_loc(ctx.fail_node);
               const char *fn = fl ? loc_file_str(fl) : NULL;
               const char *bn = fn ? (strrchr(fn, '/') ? strrchr(fn, '/') + 1 : fn) : "?";
               printf("VHDL-CORE: reject %s (%s: kind=%s %s:%u)\n",
                      istr(r->root_name), ctx.fail_reason ?: "unknown",
                      tree_kind_str(tree_kind(ctx.fail_node)),
                      bn, fl ? fl->first_line : 0u);
            }
            else
               printf("VHDL-CORE: reject %s (%s)\n", istr(r->root_name),
                      ctx.fail_reason ?: "unknown");
         }
      }
      core_region_free(r);
      return NULL;
   }

   if (vc_dump_enabled(1))
      printf("VHDL-CORE: lowered %s (blocks=%u procs=%u nets=%u collapsed=%u ffs=%u in=%u out=%u promotable=%d lvff=%d ffb=%u lat=%u%s)\n",
             istr(r->root_name), r->blocks.count, n_procs, r->nets.count,
             r->n_collapsed_nets, r->ffs.count, r->inputs.count, r->outputs.count,
             !!(r->flags & CORE_REG_VHDL_PROMOTABLE), (int)ctx.has_local_var_ff,
             ctx.ff_binds.count, r->latches.count,
             (r->flags & CORE_REG_MIXED_FUSED) ? " mixed_fused=1" : "");
   if (absorbed_blocks != NULL) {
      for (unsigned bi = 0; bi < r->blocks.count; bi++)
         hset_insert(absorbed_blocks, r->blocks.items[bi]);
      for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++)
         hset_insert(absorbed_blocks, ctx.fused_vlog_children.items[fi]);
   }
   if (out_absorbed != NULL) {
      for (unsigned bi = 0; bi < r->blocks.count; bi++)
         APUSH(*out_absorbed, r->blocks.items[bi]);
      for (unsigned fi = 0; fi < ctx.fused_vlog_children.count; fi++)
         APUSH(*out_absorbed, ctx.fused_vlog_children.items[fi]);
   }
   return r;
}

static unsigned vc_ast_block_max_ffs_ex(tree_t block, hset_t *skip_cutouts);

static core_region_t *vc_try_lower_subtree_ex(tree_t root, unsigned min_procs,
                                              const tree_t *outer_anc,
                                              int n_outer_anc,
                                              hset_t *absorbed_blocks,
                                              vc_tree_list_t *out_absorbed)
{
   hset_t *forced = hset_new(16);
   tree_t forced_list[VC_MAX_SURGICAL_CUTOUTS];
   unsigned n_forced = 0;
   tree_t forced_procs[VC_MAX_PROC_CUTOUTS];
   unsigned n_forced_procs = 0;
   core_region_t *res = NULL;
   const bool is_auto = (opt_get_int(OPT_VHDL_ENGINE) == VHDL_ENGINE_AUTO);
   bool has_non_vhdl = false, has_fused_vlog = false;
   if (is_auto)
      (void)vc_count_subtree_procs(root, &has_non_vhdl, &has_fused_vlog);
   const unsigned max_attempts = VC_MAX_SURGICAL_CUTOUTS + VC_MAX_PROC_CUTOUTS;
   for (unsigned attempt = 0; attempt <= max_attempts; attempt++) {
      bool retry = false;
      tree_t fb = NULL;
      bool fhard = false;
      if (out_absorbed != NULL)
         out_absorbed->count = 0;
      res = vc_try_lower_subtree_inner(root, min_procs, outer_anc, n_outer_anc,
                                       absorbed_blocks, out_absorbed,
                                       forced, forced_list,
                                       &n_forced, forced_procs, &n_forced_procs,
                                       &retry, &fb, &fhard);
      if (res != NULL || !retry) {
         if (res != NULL && g_vc_walk_cache != NULL
             && g_vc_walk_cache->surgical_cutouts != NULL) {
            for (unsigned i = 0; i < n_forced; i++)
               hset_insert(g_vc_walk_cache->surgical_cutouts, forced_list[i]);
         }
         if (res == NULL && fhard && fb != NULL
             && g_vc_walk_cache != NULL
             && g_vc_walk_cache->lower_fail_blocks != NULL)
            hset_insert(g_vc_walk_cache->lower_fail_blocks, fb);
         break;
      }
      if (is_auto && !has_fused_vlog
          && vc_ast_block_max_ffs_ex(root, forced) < VHDL_CORE_AUTO_MIN_FFS)
         break;
   }
   hset_free(forced);
   return res;
}

static core_region_t *vc_try_lower_subtree(tree_t root, unsigned min_procs,
                                           const tree_t *outer_anc,
                                           int n_outer_anc,
                                           hset_t *absorbed_blocks)
{
   return vc_try_lower_subtree_ex(root, min_procs, outer_anc, n_outer_anc,
                                  absorbed_blocks, NULL);
}

static void vc_free_region(core_region_t *r)
{
   core_region_free(r);
}

#define VHDL_CORE_AUTO_MIN_FFS 256u
static unsigned vc_ast_block_max_ffs(tree_t block);
static bool vc_subtree_has_hard_fail(tree_t block);

static void vc_walk_blocks(tree_t block, unsigned min_procs,
                           core_design_t **design_io, tree_t top,
                           tree_t *anc, int n_anc, hset_t *absorbed_blocks)
{
   if (absorbed_blocks != NULL && hset_contains(absorbed_blocks, block))
      return;

   tree_t hier = tree_decl(block, 0);
   const bool is_vlog = (hier != NULL && tree_kind(hier) == T_HIER
                         && tree_subkind(hier) == T_VERILOG);

   if (!is_vlog && tree_ports(block) > 0) {
      bool skip_auto = false;
      if (opt_get_int(OPT_VHDL_ENGINE) == VHDL_ENGINE_AUTO) {
         if (g_vc_walk_cache != NULL && g_vc_walk_cache->auto_saved_regions != NULL) {
            vc_saved_reg_t *sv = hash_get(g_vc_walk_cache->auto_saved_regions, block);
            if (sv != NULL && sv->r != NULL) {
               core_region_t *r = sv->r;
               sv->r = NULL;
               if (absorbed_blocks != NULL) {
                  for (unsigned ai = 0; ai < sv->absorbed.count; ai++)
                     hset_insert(absorbed_blocks, sv->absorbed.items[ai]);
               }
               if (*design_io == NULL) {
                  *design_io = xcalloc(sizeof(core_design_t));
                  (*design_io)->top = top;
               }
               r->id = (int32_t)(*design_io)->regions.count;
               APUSH((*design_io)->regions, r);
               return;
            }
         }
         if (g_vc_walk_cache != NULL && g_vc_walk_cache->auto_reject_blocks != NULL
             && hset_contains(g_vc_walk_cache->auto_reject_blocks, block)) {
            skip_auto = true;
         }
         else {
            bool has_non_vhdl = false, has_fused_vlog = false;
            (void)vc_count_subtree_procs(block, &has_non_vhdl, &has_fused_vlog);
            if (!has_fused_vlog) {
               if (vc_ast_block_max_ffs(block) < VHDL_CORE_AUTO_MIN_FFS
                   || vc_subtree_has_hard_fail(block))
                  skip_auto = true;
            }
         }
      }
      if (!skip_auto) {
         core_region_t *r = vc_try_lower_subtree(block, min_procs, anc, n_anc,
                                                 absorbed_blocks);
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
   }

   if (n_anc < 64)
      anc[n_anc] = block;
   const int next_n = (n_anc < 64) ? (n_anc + 1) : n_anc;

   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_BLOCK)
         vc_walk_blocks(s, min_procs, design_io, top, anc, next_n,
                        absorbed_blocks);
   }
}

static unsigned vc_ast_type_max_leaves(type_t t, unsigned depth)
{
   if (t == NULL || depth >= CORE_VHDL_BIND_MAX_DEPTH)
      return VHDL_CORE_AUTO_MIN_FFS;
   if (!type_is_record(t) && (!type_is_array(t) || vc_type_is_bit_vector(t)))
      return 1u;
   if (type_is_record(t)) {
      type_t base = type_base_recur(t);
      const int nf = type_fields(base);
      unsigned sum = 0;
      for (int i = 0; i < nf; i++) {
         sum += vc_ast_type_max_leaves(tree_type(type_field(base, i)),
                                       depth + 1);
         if (sum >= VHDL_CORE_AUTO_MIN_FFS)
            return VHDL_CORE_AUTO_MIN_FFS;
      }
      return sum;
   }
   if (type_is_array(t) && !type_is_unconstrained(t)) {
      const unsigned nd = dimension_of(t);
      int64_t total = 1;
      for (unsigned d = 0; d < nd; d++) {
         tree_t r = range_of(t, d);
         int64_t l = 0, rr = 0;
         if (!vc_range_is_explicit(r)
             || !folded_int(tree_left(r), &l)
             || !folded_int(tree_right(r), &rr))
            return VHDL_CORE_AUTO_MIN_FFS;
         const int64_t len = (tree_subkind(r) == RANGE_TO)
            ? (rr - l + 1) : (l - rr + 1);
         if (len <= 0)
            return 0u;
         if (len >= (int64_t)VHDL_CORE_AUTO_MIN_FFS)
            return VHDL_CORE_AUTO_MIN_FFS;
         total *= len;
         if (total >= (int64_t)VHDL_CORE_AUTO_MIN_FFS)
            return VHDL_CORE_AUTO_MIN_FFS;
      }
      const unsigned elem = vc_ast_type_max_leaves(type_elem(t), depth + 1);
      if (elem == 0u)
         return 0u;
      if ((uint64_t)total * (uint64_t)elem >= VHDL_CORE_AUTO_MIN_FFS)
         return VHDL_CORE_AUTO_MIN_FFS;
      return (unsigned)(total * (int64_t)elem);
   }
   return VHDL_CORE_AUTO_MIN_FFS;
}

typedef struct {
   bool has_edge;
   bool has_loop_or_pcall;
   bool has_non_trail_wait;
} vc_ast_proc_scan_t;

static void vc_ast_proc_scan_cb(tree_t t, void *arg)
{
   vc_ast_proc_scan_t *st = arg;
   switch (tree_kind(t)) {
   case T_IF:
      if (!st->has_edge) {
         const int nc = tree_conds(t);
         for (int i = 0; i < nc; i++) {
            tree_t c = tree_cond(t, i);
            if (tree_has_value(c) && vc_ast_is_edge_cond(tree_value(c))) {
               st->has_edge = true;
               break;
            }
         }
      }
      break;
   case T_FCALL:
      if (!st->has_edge && vc_ast_is_edge_cond(t))
         st->has_edge = true;
      break;
   case T_FOR:
   case T_WHILE:
   case T_PCALL:
      st->has_loop_or_pcall = true;
      break;
   case T_WAIT:
      if (tree_has_value(t))
         st->has_non_trail_wait = true;
      break;
   case T_ATTR_REF:
      if (tree_subkind(t) == ATTR_EVENT)
         st->has_edge = true;
      break;
   default:
      break;
   }
}

static void vc_ast_count_ff_assigns_cb(tree_t t, void *arg)
{
   unsigned *sum = arg;
   if (*sum >= VHDL_CORE_AUTO_MIN_FFS)
      return;
   if (tree_kind(t) != T_SIGNAL_ASSIGN)
      return;
   tree_t tgt = tree_target(t);
   const tree_kind_t tk = tree_kind(tgt);
   if (tk == T_ARRAY_SLICE
       && vc_type_is_bit_vector(tree_type(tree_value(tgt)))) {
      (*sum)++;
      return;
   }
   if (tk == T_ARRAY_REF) {
      type_t bt = tree_type(tree_value(tgt));
      if (vc_type_is_bit_vector(bt)) {
         (*sum)++;
         return;
      }
      bool all_const = true;
      const int np = tree_params(tgt);
      for (int i = 0; i < np; i++) {
         int64_t tmp = 0;
         if (!folded_int(tree_value(tree_param(tgt, i)), &tmp)) {
            all_const = false;
            break;
         }
      }
      if (!all_const) {
         const unsigned bleaves = vc_ast_type_max_leaves(bt, 0);
         *sum += (bleaves > 0u) ? bleaves : 1u;
         if (*sum >= VHDL_CORE_AUTO_MIN_FFS)
            *sum = VHDL_CORE_AUTO_MIN_FFS;
         return;
      }
   }
   const unsigned leaves = vc_ast_type_max_leaves(tree_type(tgt), 0);
   *sum += (leaves > 0u) ? leaves : 1u;
   if (*sum >= VHDL_CORE_AUTO_MIN_FFS)
      *sum = VHDL_CORE_AUTO_MIN_FFS;
}

static void vc_ast_count_ff_assigns_cap_cb(tree_t t, void *arg)
{
   unsigned *st = arg;   // [0] = sum, [1] = cap
   if (st[0] >= st[1])
      return;
   if (tree_kind(t) != T_SIGNAL_ASSIGN)
      return;
   tree_t tgt = tree_target(t);
   const tree_kind_t tk = tree_kind(tgt);
   if (tk == T_ARRAY_SLICE
       && vc_type_is_bit_vector(tree_type(tree_value(tgt)))) {
      st[0]++;
      return;
   }
   if (tk == T_ARRAY_REF) {
      type_t bt = tree_type(tree_value(tgt));
      if (vc_type_is_bit_vector(bt)) {
         st[0]++;
         return;
      }
      bool all_const = true;
      const int np = tree_params(tgt);
      for (int i = 0; i < np; i++) {
         int64_t tmp = 0;
         if (!folded_int(tree_value(tree_param(tgt, i)), &tmp)) {
            all_const = false;
            break;
         }
      }
      if (!all_const) {
         const unsigned bleaves = vc_ast_type_max_leaves(bt, 0);
         st[0] += (bleaves > 0u) ? bleaves : 1u;
         if (st[0] >= st[1])
            st[0] = st[1];
         return;
      }
   }
   const unsigned leaves = vc_ast_type_max_leaves(tree_type(tgt), 0);
   st[0] += (leaves > 0u) ? leaves : 1u;
   if (st[0] >= st[1])
      st[0] = st[1];
}

static unsigned vc_ast_block_max_ffs_cap(tree_t block, unsigned cap)
{
   unsigned sum = 0;
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts && sum < cap; i++) {
      tree_t s = tree_stmt(block, i);
      const tree_kind_t sk = tree_kind(s);
      if (sk == T_BLOCK) {
         if (vc_block_is_vlog_cutout(s) || vc_block_is_readonly_cutout(s)
             || vc_block_is_dirty_state_cutout(s, NULL))
            continue;
         sum += vc_ast_block_max_ffs_cap(s, cap - sum);
      }
      else if (sk == T_PROCESS) {
         if (vc_proc_is_readonly_observer(s))
            continue;
         vc_ast_proc_scan_t st = { 0 };
         tree_visit(s, vc_ast_proc_scan_cb, &st);
         if (!st.has_edge && !st.has_non_trail_wait)
            continue;
         if (st.has_loop_or_pcall) {
            sum = cap;
            break;
         }
         unsigned sc[2] = { sum, cap };
         tree_visit(s, vc_ast_count_ff_assigns_cap_cb, sc);
         sum = sc[0];
      }
   }
   return (sum > cap) ? cap : sum;
}

static unsigned vc_ast_block_max_ffs_ex(tree_t block, hset_t *skip_cutouts)
{
   const bool use_cache = (skip_cutouts == NULL);
   if (use_cache && g_vc_walk_cache != NULL
       && g_vc_walk_cache->ff_bound_cache != NULL) {
      uintptr_t cached =
         (uintptr_t)hash_get(g_vc_walk_cache->ff_bound_cache, block);
      if (cached != 0)
         return (unsigned)(cached - 1u);
   }

   unsigned sum = 0;
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts && sum < VHDL_CORE_AUTO_MIN_FFS; i++) {
      tree_t s = tree_stmt(block, i);
      const tree_kind_t sk = tree_kind(s);
      if (sk == T_BLOCK) {
         if (skip_cutouts != NULL && hset_contains(skip_cutouts, s))
            continue;
         if (g_vc_walk_cache != NULL && g_vc_walk_cache->surgical_cutouts != NULL
             && hset_contains(g_vc_walk_cache->surgical_cutouts, s))
            continue;
         if (vc_block_is_vlog_cutout(s) || vc_block_is_readonly_cutout(s)
             || vc_block_is_dirty_state_cutout(s, NULL))
            continue;
         sum += vc_ast_block_max_ffs_ex(s, skip_cutouts);
      }
      else if (sk == T_PROCESS) {
         if (vc_proc_is_readonly_observer(s))
            continue;
         vc_ast_proc_scan_t st = { 0 };
         tree_visit(s, vc_ast_proc_scan_cb, &st);
         // Pure combinational processes never create FFs even if they loop
         // or call pure helper procedures.
         if (!st.has_edge && !st.has_non_trail_wait)
            continue;
         if (st.has_loop_or_pcall) {
            sum = VHDL_CORE_AUTO_MIN_FFS;
            break;
         }
         tree_visit(s, vc_ast_count_ff_assigns_cb, &sum);
      }
   }
   if (sum > VHDL_CORE_AUTO_MIN_FFS)
      sum = VHDL_CORE_AUTO_MIN_FFS;

   if (use_cache && g_vc_walk_cache != NULL
       && g_vc_walk_cache->ff_bound_cache != NULL)
      hash_put(g_vc_walk_cache->ff_bound_cache, block,
               (void *)(uintptr_t)(sum + 1u));
   return sum;
}

static unsigned vc_ast_block_max_ffs(tree_t block)
{
   return vc_ast_block_max_ffs_ex(block, NULL);
}

static bool vc_subtree_has_hard_fail(tree_t block)
{
   if (g_vc_walk_cache == NULL || g_vc_walk_cache->lower_fail_blocks == NULL)
      return false;
   if (hset_contains(g_vc_walk_cache->lower_fail_blocks, block))
      return true;
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) != T_BLOCK)
         continue;
      if (vc_block_is_vlog_cutout(s) || vc_block_is_readonly_cutout(s)
          || vc_block_is_dirty_state_cutout(s, NULL))
         continue;
      if (vc_block_is_port_cutout_candidate(s))
         continue;
      if (vc_subtree_has_hard_fail(s))
         return true;
   }
   return false;
}

static bool vc_block_has_eligible(tree_t block, unsigned min_procs,
                                  tree_t *anc, int n_anc)
{
   tree_t hier = tree_decl(block, 0);
   const bool is_vlog = (hier != NULL && tree_kind(hier) == T_HIER
                         && tree_subkind(hier) == T_VERILOG);
   const bool is_auto = (opt_get_int(OPT_VHDL_ENGINE) == VHDL_ENGINE_AUTO);

   if (!is_auto && !is_vlog && !vc_block_is_readonly_cutout(block)
       && tree_ports(block) > 0 && hier != NULL && tree_kind(hier) == T_HIER) {
      bool has_non_vhdl = false;
      bool has_fused_vlog = false;
      const unsigned n_procs = vc_count_subtree_procs(block, &has_non_vhdl,
                                                      &has_fused_vlog);
      const unsigned eff_min = has_fused_vlog ? 1u : min_procs;
      if (!has_non_vhdl && n_procs >= eff_min && n_procs > 0) {
         const char *flt = getenv("NVC_VHDL_CORE_FILTER");
         if (flt == NULL || flt[0] == '\0'
             || strstr(istr(tree_ident(hier)), flt) != NULL) {
            const char *reason = NULL;
            if (vc_prescan_block(block, true, &reason))
               return true;
         }
      }
   }

   if (n_anc < 64)
      anc[n_anc] = block;
   const int next_n = (n_anc < 64) ? (n_anc + 1) : n_anc;

   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) == T_BLOCK
          && vc_block_has_eligible(s, min_procs, anc, next_n))
         return true;
   }

   if (is_auto && !is_vlog && !vc_block_is_readonly_cutout(block)
       && tree_ports(block) > 0 && hier != NULL && tree_kind(hier) == T_HIER) {
      bool has_non_vhdl = false;
      bool has_fused_vlog = false;
      const unsigned n_procs = vc_count_subtree_procs(block, &has_non_vhdl,
                                                      &has_fused_vlog);
      const unsigned eff_min = has_fused_vlog ? 1u : min_procs;
      if (!has_non_vhdl && n_procs >= eff_min && n_procs > 0) {
         const char *flt = getenv("NVC_VHDL_CORE_FILTER");
         if (flt == NULL || flt[0] == '\0'
             || strstr(istr(tree_ident(hier)), flt) != NULL) {
            if (!has_fused_vlog) {
               if (vc_ast_block_max_ffs(block) < VHDL_CORE_AUTO_MIN_FFS)
                  return false;
               if (vc_subtree_has_hard_fail(block))
                  return false;
            }
            const char *reason = NULL;
            if (vc_prescan_block(block, true, &reason)) {
               vc_saved_reg_t *sv = xcalloc(sizeof(vc_saved_reg_t));
               vc_suppress_dump++;
               core_region_t *probe =
                  vc_try_lower_subtree_ex(block, min_procs, anc, n_anc, NULL,
                                          &sv->absorbed);
               vc_suppress_dump--;
               if (probe != NULL) {
                  if (g_vc_walk_cache != NULL
                      && g_vc_walk_cache->auto_saved_regions != NULL) {
                     sv->r = probe;
                     hash_put(g_vc_walk_cache->auto_saved_regions, block, sv);
                     APUSH(g_vc_walk_cache->auto_saved_list, sv);
                  }
                  else {
                     ACLEAR(sv->absorbed);
                     free(sv);
                     vc_free_region(probe);
                  }
                  return true;
               }
               ACLEAR(sv->absorbed);
               free(sv);
               if (g_vc_walk_cache != NULL
                   && g_vc_walk_cache->auto_reject_blocks != NULL)
                  hset_insert(g_vc_walk_cache->auto_reject_blocks, block);
            }
         }
      }
   }
   return false;
}

static tree_t g_last_wc_top = NULL;
static int g_last_wc_eng = -1;
static vc_walk_cache_t g_last_wc = { 0 };
static bool g_last_wc_valid = false;

static void vc_walk_cache_free(vc_walk_cache_t *wc)
{
   if (wc->proc_cache != NULL) hash_free(wc->proc_cache);
   if (wc->prescan_cache != NULL) hash_free(wc->prescan_cache);
   if (wc->ff_bound_cache != NULL) hash_free(wc->ff_bound_cache);
   if (wc->lower_fail_blocks != NULL) hset_free(wc->lower_fail_blocks);
   if (wc->surgical_cutouts != NULL) hset_free(wc->surgical_cutouts);
   if (wc->auto_reject_blocks != NULL) hset_free(wc->auto_reject_blocks);
   if (wc->auto_saved_regions != NULL) hash_free(wc->auto_saved_regions);
   for (unsigned i = 0; i < wc->auto_saved_list.count; i++) {
      vc_saved_reg_t *sv = wc->auto_saved_list.items[i];
      if (sv->r != NULL)
         vc_free_region(sv->r);
      ACLEAR(sv->absorbed);
      free(sv);
   }
   ACLEAR(wc->auto_saved_list);
   memset(wc, 0, sizeof(*wc));
}

void vhdl_core_reset_cache(void)
{
   if (g_last_wc_valid) {
      vc_walk_cache_free(&g_last_wc);
      g_last_wc_valid = false;
      g_last_wc_top = NULL;
      g_last_wc_eng = -1;
   }
}

static bool vc_subtree_has_vlog_child(tree_t block)
{
   if (block == NULL || tree_kind(block) != T_BLOCK)
      return false;
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) != T_BLOCK)
         continue;
      if (vc_block_is_vlog_cutout(s) || vc_subtree_has_vlog_child(s))
         return true;
   }
   return false;
}

bool vhdl_core_has_eligible_subtree(tree_t top)
{
   assert(tree_kind(top) == T_ELAB);

   if (g_last_wc_valid) {
      vc_walk_cache_free(&g_last_wc);
      g_last_wc_valid = false;
      g_last_wc_top = NULL;
   }

   const int eng = opt_get_int(OPT_VHDL_ENGINE);
   const int ntops = tree_stmts(top);
   if (eng == VHDL_ENGINE_AUTO) {
      bool any_vlog = false;
      for (int i = 0; i < ntops; i++) {
         tree_t s = tree_stmt(top, i);
         if (tree_kind(s) == T_BLOCK && vc_subtree_has_vlog_child(s)) {
            any_vlog = true;
            break;
         }
      }
      if (!any_vlog)
         return false;
   }
   const unsigned min_procs = (eng == VHDL_ENGINE_CORE)
      ? 1u : VHDL_CORE_AUTO_MIN_PROCS;

   vc_walk_cache_t wc = {
      .proc_cache         = hash_new(256),
      .prescan_cache      = hash_new(256),
      .ff_bound_cache     = hash_new(256),
      .lower_fail_blocks  = hset_new(64),
      .surgical_cutouts   = hset_new(64),
      .auto_reject_blocks = hset_new(64),
      .auto_saved_regions = hash_new(32),
   };
   vc_walk_cache_t *prev_wc = g_vc_walk_cache;
   g_vc_walk_cache = &wc;

   bool found = false;
   tree_t anc[64];
   for (int i = 0; i < ntops; i++) {
      tree_t s = tree_stmt(top, i);
      if (tree_kind(s) == T_BLOCK
          && (eng != VHDL_ENGINE_AUTO || vc_subtree_has_vlog_child(s))
          && vc_block_has_eligible(s, min_procs, anc, 0)) {
         found = true;
         break;
      }
   }
   g_vc_walk_cache = prev_wc;
   if (found) {
      g_last_wc = wc;
      g_last_wc_top = top;
      g_last_wc_eng = eng;
      g_last_wc_valid = true;
   }
   else {
      vc_walk_cache_free(&wc);
   }
   return found;
}

void vhdl_core_build_regions_ex(tree_t top, core_design_t **design_io,
                                hset_t *absorbed_blocks)
{
   assert(tree_kind(top) == T_ELAB);

   const int eng = opt_get_int(OPT_VHDL_ENGINE);
   const int ntops = tree_stmts(top);
   if (eng == VHDL_ENGINE_AUTO) {
      bool any_vlog = false;
      for (int i = 0; i < ntops; i++) {
         tree_t s = tree_stmt(top, i);
         if (tree_kind(s) == T_BLOCK && vc_subtree_has_vlog_child(s)) {
            any_vlog = true;
            break;
         }
      }
      if (!any_vlog) {
         if (g_last_wc_valid) {
            vc_walk_cache_free(&g_last_wc);
            g_last_wc_valid = false;
            g_last_wc_top = NULL;
            g_last_wc_eng = -1;
         }
         return;
      }
   }
   const unsigned min_procs = (eng == VHDL_ENGINE_CORE)
      ? 1u : VHDL_CORE_AUTO_MIN_PROCS;

   vc_walk_cache_t wc;
   if (g_last_wc_valid && g_last_wc_top == top && g_last_wc_eng == eng) {
      wc = g_last_wc;
      memset(&g_last_wc, 0, sizeof(g_last_wc));
      g_last_wc_valid = false;
      g_last_wc_top = NULL;
      g_last_wc_eng = -1;
   }
   else {
      if (g_last_wc_valid) {
         vc_walk_cache_free(&g_last_wc);
         g_last_wc_valid = false;
         g_last_wc_top = NULL;
      }
      wc = (vc_walk_cache_t){
         .proc_cache         = hash_new(256),
         .prescan_cache      = hash_new(256),
         .ff_bound_cache     = hash_new(256),
         .lower_fail_blocks  = hset_new(64),
         .surgical_cutouts   = hset_new(64),
         .auto_reject_blocks = hset_new(64),
         .auto_saved_regions = hash_new(32),
      };
   }
   vc_walk_cache_t *prev_wc = g_vc_walk_cache;
   g_vc_walk_cache = &wc;

   tree_t anc[64];
   for (int i = 0; i < ntops; i++) {
      tree_t s = tree_stmt(top, i);
      if (tree_kind(s) == T_BLOCK
          && (eng != VHDL_ENGINE_AUTO || vc_subtree_has_vlog_child(s)))
         vc_walk_blocks(s, min_procs, design_io, top, anc, 0, absorbed_blocks);
   }
   g_vc_walk_cache = prev_wc;
   vc_walk_cache_free(&wc);
   if (absorbed_blocks != NULL && *design_io != NULL)
      svcore_remove_absorbed_regions(*design_io, absorbed_blocks);
}

void vhdl_core_build_regions(tree_t top, core_design_t **design_io)
{
   vhdl_core_build_regions_ex(top, design_io, NULL);
}

bool vhdl_core_block_is_cutout(tree_t block)
{
   return block != NULL && tree_kind(block) == T_BLOCK
      && vc_block_is_readonly_cutout(block);
}

bool vhdl_core_block_is_dirty_cutout(tree_t block)
{
   return block != NULL && tree_kind(block) == T_BLOCK
      && vc_block_is_dirty_state_cutout(block, NULL);
}

bool vhdl_core_proc_is_observer(tree_t proc)
{
   return proc != NULL && tree_kind(proc) == T_PROCESS
      && vc_proc_is_readonly_observer(proc);
}
