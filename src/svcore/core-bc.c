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
#include "hash.h"
#include "jit/jit.h"
#include "jit/jit-cache.h"
#include "option.h"
#include "svcore/core-bc.h"
#include "svcore/core-ir.h"
#include "thread.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

STATIC_ASSERT((int)CORE_CK_NORMAL == (int)V_CASE_NORMAL);
STATIC_ASSERT((int)CORE_CK_X      == (int)V_CASE_X);
STATIC_ASSERT((int)CORE_CK_Z      == (int)V_CASE_Z);
STATIC_ASSERT((int)CORE_BC_EDGE_NONE == (int)CORE_EDGE_NONE);
STATIC_ASSERT((int)CORE_BC_EDGE_POS  == (int)CORE_EDGE_POS);
STATIC_ASSERT((int)CORE_BC_EDGE_NEG  == (int)CORE_EDGE_NEG);
STATIC_ASSERT((int)CORE_BC_ARM_PREDS    == (int)CORE_ARM_PREDS);
STATIC_ASSERT((int)CORE_BC_ARM_PAT_LOOP == (int)CORE_ARM_PAT_LOOP);
STATIC_ASSERT((int)CORE_BC_ARM_PAT_ROM  == (int)CORE_ARM_PAT_ROM);

void core_bc_buf_free(core_bc_buf_t *b)
{
   if (b == NULL)
      return;
   free(b->shapes);
   free(b->ins);
   free(b->u32_pool);
   free(b->u64_pool);
   free(b->scc_outs);
   memset(b, 0, sizeof(*b));
}

const char *core_bc_op_name(core_bc_op_t op)
{
   switch (op) {
   case CBC_CONST:          return "CONST";
   case CBC_LOAD_STATE:     return "LOAD_STATE";
   case CBC_STORE_STATE:    return "STORE_STATE";
   case CBC_STORE_NEXT:     return "STORE_NEXT";
   case CBC_MEM_RD:         return "MEM_RD";
   case CBC_MEM_WR:         return "MEM_WR";
   case CBC_RST_ACTIVE:     return "RST_ACTIVE";
   case CBC_BAIL_ANY_X:     return "BAIL_ANY_X";
   case CBC_BAIL_IF:        return "BAIL_IF";
   case CBC_LATCH_UPD:      return "LATCH_UPD";
   case CBC_NOT:            return "NOT";
   case CBC_LNOT:           return "LNOT";
   case CBC_NEG:            return "NEG";
   case CBC_ABS:            return "ABS";
   case CBC_COERCE_2S:      return "COERCE_2S";
   case CBC_TRI0:           return "TRI0";
   case CBC_TRI1:           return "TRI1";
   case CBC_RED_AND:        return "RED_AND";
   case CBC_RED_OR:         return "RED_OR";
   case CBC_RED_XOR:        return "RED_XOR";
   case CBC_RED_NAND:       return "RED_NAND";
   case CBC_RED_NOR:        return "RED_NOR";
   case CBC_RED_XNOR:       return "RED_XNOR";
   case CBC_ZEXT:           return "ZEXT";
   case CBC_SEXT:           return "SEXT";
   case CBC_AND:            return "AND";
   case CBC_OR:             return "OR";
   case CBC_XOR:            return "XOR";
   case CBC_XNOR:           return "XNOR";
   case CBC_ADD:            return "ADD";
   case CBC_SUB:            return "SUB";
   case CBC_MUL:            return "MUL";
   case CBC_DIV:            return "DIV";
   case CBC_MOD:            return "MOD";
   case CBC_VMOD:           return "VMOD";
   case CBC_SHL:            return "SHL";
   case CBC_SHR:            return "SHR";
   case CBC_ASHR:           return "ASHR";
   case CBC_ROL:            return "ROL";
   case CBC_ROR:            return "ROR";
   case CBC_SHIFT_C:        return "SHIFT_C";
   case CBC_EQ:             return "EQ";
   case CBC_NEQ:            return "NEQ";
   case CBC_CEQ:            return "CEQ";
   case CBC_CNEQ:           return "CNEQ";
   case CBC_LT:             return "LT";
   case CBC_LE:             return "LE";
   case CBC_GT:             return "GT";
   case CBC_GE:             return "GE";
   case CBC_LAND:           return "LAND";
   case CBC_LOR:            return "LOR";
   case CBC_MUX_IF:         return "MUX_IF";
   case CBC_TERNARY:        return "TERNARY";
   case CBC_CASE_MATCH:     return "CASE_MATCH";
   case CBC_CASE_SEL:       return "CASE_SEL";
   case CBC_CASE_ARM_PREDS: return "CASE_ARM_PREDS";
   case CBC_CASE_ARM_PAT:   return "CASE_ARM_PAT";
   case CBC_CONST_LUT:      return "CONST_LUT";
   case CBC_EXTRACT:        return "EXTRACT";
   case CBC_DYN_EXTRACT:    return "DYN_EXTRACT";
   case CBC_CONCAT:         return "CONCAT";
   case CBC_PART_INSERT:    return "PART_INSERT";
   case CBC_DYN_INSERT:     return "DYN_INSERT";
   case CBC_FF_EN_RST:      return "FF_EN_RST";
   default:                 return "?";
   }
}

////////////////////////////////////////////////////////////////////////////////
// Buffer append helpers

#define BC_GROW(ptr, cap, need, type) do { \
   if ((need) > (cap)) { \
      uint32_t ncap_ = (cap) ? (cap) * 2u : 64u; \
      while (ncap_ < (need)) ncap_ *= 2u; \
      (ptr) = xrealloc_array((ptr), ncap_, sizeof(type)); \
      (cap) = ncap_; \
   } \
} while (0)

static inline uint32_t bc_push_ins(core_bc_buf_t *b, const core_bc_ins_t *ins)
{
   const uint32_t idx = b->n_ins++;
   BC_GROW(b->ins, b->cap_ins, b->n_ins, core_bc_ins_t);
   b->ins[idx] = *ins;
   return idx;
}

static inline uint32_t bc_push_u32(core_bc_buf_t *b, uint32_t v)
{
   const uint32_t idx = b->n_u32++;
   BC_GROW(b->u32_pool, b->cap_u32, b->n_u32, uint32_t);
   b->u32_pool[idx] = v;
   return idx;
}

static inline uint32_t bc_push_u64(core_bc_buf_t *b, uint64_t v)
{
   const uint32_t idx = b->n_u64++;
   BC_GROW(b->u64_pool, b->cap_u64, b->n_u64, uint64_t);
   b->u64_pool[idx] = v;
   return idx;
}

static inline uint32_t bc_push_scc_out(core_bc_buf_t *b, const core_bc_scc_out_t *so)
{
   const uint32_t idx = b->n_scc_outs++;
   BC_GROW(b->scc_outs, b->cap_scc_outs, b->n_scc_outs, core_bc_scc_out_t);
   b->scc_outs[idx] = *so;
   return idx;
}

static inline uint32_t bc_push_shape(core_bc_buf_t *b, const core_bc_shape_t *sh)
{
   const uint32_t idx = b->n_shapes++;
   BC_GROW(b->shapes, b->cap_shapes, b->n_shapes, core_bc_shape_t);
   b->shapes[idx] = *sh;
   return idx;
}

////////////////////////////////////////////////////////////////////////////////
// Lock-Free, Thread-Safe Bytecode Interpreter

typedef struct {
   uint64_t *a;
   uint64_t *b;
   uint32_t  width;
   uint32_t  nw;
   uint8_t   is_x;
   uint8_t   is_2s;
} bc_val_t;

static inline uint64_t interp_or_a(const bc_val_t *v)
{
   uint64_t acc = v->a[0];
   for (uint32_t i = 1; i < v->nw; i++) acc |= v->a[i];
   return acc;
}

static inline uint64_t interp_or_b(const bc_val_t *v, bool is_4s)
{
   if (!is_4s) return 0;
   uint64_t acc = v->b[0];
   for (uint32_t i = 1; i < v->nw; i++) acc |= v->b[i];
   return acc;
}

static inline bool interp_def1(const bc_val_t *v, bool is_4s)
{
   if (!is_4s) return interp_or_a(v) != 0;
   uint64_t acc = 0;
   for (uint32_t i = 0; i < v->nw; i++) acc |= v->a[i] & ~v->b[i];
   return acc != 0;
}

static inline bool interp_def0(const bc_val_t *v, bool is_4s)
{
   if (!is_4s) return interp_or_a(v) == 0;
   uint64_t acc = 0;
   for (uint32_t i = 0; i < v->nw; i++) acc |= v->a[i] | v->b[i];
   return acc == 0;
}

static inline uint64_t interp_sext64(uint64_t x, uint32_t w)
{
   if (w == 0 || w >= 64u) return x;
   const uint32_t sh = 64u - w;
   return (uint64_t)(((int64_t)(x << sh)) >> sh);
}

static inline uint64_t interp_shift_w(uint64_t x, uint64_t sh, int dir)
{
   if (sh >= 64u) return (dir == 2 && (int64_t)x < 0) ? UINT64_MAX : 0;
   if (dir == 0) return x << sh;
   if (dir == 1) return x >> sh;
   return (uint64_t)(((int64_t)x) >> sh);
}

static void interp_shift_plane(const uint64_t *src, uint32_t width, uint32_t nw,
                               uint64_t sh_lo, bool sh_hi_nz, int dir,
                               uint64_t fill_word, uint64_t *dst)
{
   if (sh_hi_nz || sh_lo >= width) {
      const uint64_t pad = (dir == 2) ? fill_word : 0;
      for (uint32_t i = 0; i < nw; i++)
         dst[i] = pad & core_bc_word_mask(width, i);
      return;
   }
   if (nw == 1) {
      uint64_t x = (dir == 2) ? interp_sext64(src[0], width) : src[0];
      dst[0] = interp_shift_w(x, sh_lo, dir) & core_bc_word_mask(width, 0);
      return;
   }
   const uint32_t wsh = (uint32_t)(sh_lo / 64u);
   const uint32_t bsh = (uint32_t)(sh_lo & 63u);
   const uint64_t pad = (dir == 2) ? fill_word : 0;
   uint64_t top_ext = src[nw - 1u];
   if (dir == 2 && (width & 63u) != 0)
      top_ext |= fill_word & ~core_bc_mask64(width & 63u);

   if (dir == 0) {
      for (uint32_t i = 0; i < nw; i++) {
         if (i < wsh) { dst[i] = 0; continue; }
         const uint32_t si = i - wsh;
         uint64_t v = bsh == 0 ? src[si] : (src[si] << bsh);
         if (bsh != 0 && si > 0)
            v |= src[si - 1u] >> (64u - bsh);
         dst[i] = v & core_bc_word_mask(width, i);
      }
   }
   else {
      for (uint32_t i = 0; i < nw; i++) {
         const uint32_t si = i + wsh;
         if (si >= nw) { dst[i] = pad & core_bc_word_mask(width, i); continue; }
         uint64_t cur = (si == nw - 1u) ? top_ext : src[si];
         uint64_t v = bsh == 0 ? cur : (cur >> bsh);
         if (bsh != 0) {
            uint64_t nxt = (si + 1u < nw)
               ? ((si + 1u == nw - 1u) ? top_ext : src[si + 1u]) : pad;
            v |= nxt << (64u - bsh);
         }
         dst[i] = v & core_bc_word_mask(width, i);
      }
   }
}

static void interp_add(const uint64_t *la, const uint64_t *ra,
                       uint32_t width, uint32_t nw, uint64_t *out)
{
   uint64_t carry = 0;
   for (uint32_t i = 0; i < nw; i++) {
      uint64_t s1 = la[i] + ra[i];
      uint64_t c1 = s1 < la[i] ? 1u : 0u;
      uint64_t s2 = s1 + carry;
      uint64_t c2 = s2 < s1 ? 1u : 0u;
      carry = c1 | c2;
      out[i] = s2 & core_bc_word_mask(width, i);
   }
}

static void interp_sub(const uint64_t *la, const uint64_t *ra,
                       uint32_t width, uint32_t nw, uint64_t *out)
{
   uint64_t borrow = 0;
   for (uint32_t i = 0; i < nw; i++) {
      uint64_t b1 = la[i] < ra[i] ? 1u : 0u;
      uint64_t d1 = la[i] - ra[i];
      uint64_t b2 = d1 < borrow ? 1u : 0u;
      uint64_t d2 = d1 - borrow;
      borrow = b1 | b2;
      out[i] = d2 & core_bc_word_mask(width, i);
   }
}

static void interp_mul(const uint64_t *la, const uint64_t *ra,
                       uint32_t width, uint32_t nw, uint64_t *out)
{
   if (nw == 1) {
      out[0] = (la[0] * ra[0]) & core_bc_word_mask(width, 0);
      return;
   }
   const uint32_t nl = nw * 2u;
   uint64_t stk[48];
   uint64_t *buf = nl * 3u <= 48u ? stk : xmalloc_array(nl * 3u, sizeof(uint64_t));
   uint64_t *al = buf, *bl = buf + nl, *acc = buf + 2u * nl;
   for (uint32_t i = 0; i < nw; i++) {
      al[2u * i]      = la[i] & UINT32_MAX;
      al[2u * i + 1u] = la[i] >> 32;
      bl[2u * i]      = ra[i] & UINT32_MAX;
      bl[2u * i + 1u] = ra[i] >> 32;
      acc[2u * i]     = 0;
      acc[2u * i + 1u] = 0;
   }
   for (uint32_t i = 0; i < nl; i++) {
      uint64_t carry = 0;
      for (uint32_t j = 0; i + j < nl; j++) {
         uint64_t sum = acc[i + j] + al[i] * bl[j] + carry;
         acc[i + j] = sum & UINT32_MAX;
         carry = sum >> 32;
      }
   }
   for (uint32_t i = 0; i < nw; i++)
      out[i] = (acc[2u * i] | (acc[2u * i + 1u] << 32)) & core_bc_word_mask(width, i);
   if (buf != stk) free(buf);
}

static bool interp_cmp(core_bc_op_t op, const uint64_t *la, const uint64_t *ra,
                       uint32_t width, uint32_t nw, bool is_signed)
{
   if (nw == 1) {
      if (is_signed) {
         int64_t ls = (int64_t)interp_sext64(la[0], width);
         int64_t rs = (int64_t)interp_sext64(ra[0], width);
         switch (op) {
         case CBC_LT: return ls < rs;
         case CBC_LE: return ls <= rs;
         case CBC_GT: return ls > rs;
         case CBC_GE: return ls >= rs;
         default: should_not_reach_here();
         }
      }
      switch (op) {
      case CBC_LT: return la[0] < ra[0];
      case CBC_LE: return la[0] <= ra[0];
      case CBC_GT: return la[0] > ra[0];
      case CBC_GE: return la[0] >= ra[0];
      default: should_not_reach_here();
      }
   }
   const bool swap = (op == CBC_GT || op == CBC_LE);
   const bool inv  = (op == CBC_LE || op == CBC_GE);
   const uint64_t *xa = swap ? ra : la;
   const uint64_t *ya = swap ? la : ra;
   const uint64_t sign_bit = UINT64_C(1) << ((width - 1u) & 63u);
   bool less = false;
   for (uint32_t i = 0; i < nw; i++) {
      uint64_t xv = xa[i], yv = ya[i];
      if (is_signed && i == nw - 1u) {
         xv ^= sign_bit;
         yv ^= sign_bit;
      }
      less = (xv < yv) || (xv == yv && less);
   }
   return inv ? !less : less;
}

static inline void interp_wdirty_mark(uint64_t *wdirty_bmap,
                                      uint32_t *wdirty_list,
                                      uint32_t slot, uint64_t diff)
{
   if (diff == 0 || wdirty_bmap == NULL || wdirty_list == NULL)
      return;
   const uint32_t bm_idx = slot >> 6;
   const uint64_t bm_bit = UINT64_C(1) << (slot & 63u);
   if ((wdirty_bmap[bm_idx] & bm_bit) == 0) {
      wdirty_bmap[bm_idx] |= bm_bit;
      const uint32_t next_cnt = wdirty_list[0] + 1u;
      wdirty_list[next_cnt] = slot;
      wdirty_list[0] = next_cnt;
   }
}

static inline uint32_t interp_slot(const core_bc_shape_t *sh,
                                   const uint32_t *smap, uint32_t r)
{
   return (sh->flags & CBC_SHAPE_SMAP) ? smap[r] : r;
}

static inline uint64_t interp_pat_match_loop_2s(uint64_t sel_a,
                                                const uint64_t *masks,
                                                const uint64_t *vals,
                                                uint32_t narms)
{
   for (uint32_t k = 0; k < narms; k++) {
      if ((sel_a & masks[k]) == vals[k])
         return k;
   }
   return narms;
}

static inline uint64_t interp_pat_match_loop_4s(uint64_t sel_a, uint64_t sel_b,
                                                uint32_t sel_width, uint8_t ck,
                                                const uint64_t *pa,
                                                const uint64_t *pb,
                                                uint32_t narms)
{
   const uint64_t wm = core_bc_word_mask(sel_width, 0);
   for (uint32_t k = 0; k < narms; k++) {
      uint64_t diff;
      if (ck == CORE_CK_NORMAL) {
         diff = (sel_a ^ pa[k]) | (sel_b ^ pb[k]);
      }
      else if (ck == CORE_CK_Z) {
         const uint64_t zs = ~sel_a & sel_b;
         const uint64_t zp = ~pa[k] & pb[k];
         const uint64_t cmp = ~(zs | zp) & wm;
         diff = ((sel_a ^ pa[k]) | (sel_b ^ pb[k])) & cmp;
      }
      else {
         const uint64_t cmp = ~(sel_b | pb[k]) & wm;
         diff = (sel_a ^ pa[k]) & cmp;
      }
      if (diff == 0)
         return k;
   }
   return narms;
}

int64_t core_bc_interp(const core_bc_view_t *view, uint32_t shape_idx,
                       bool is_4s, bool wdirty,
                       uint64_t *state_a, uint64_t *state_b,
                       uint64_t *next_a, uint64_t *next_b,
                       uint64_t *const *mem_a, uint64_t *const *mem_b,
                       uint64_t *const *mem_clean,
                       uint64_t *wdirty_bmap, uint32_t *wdirty_list,
                       const uint32_t *smap)
{
   const core_bc_shape_t *sh = &(view->shapes[shape_idx]);
   const core_bc_ins_t *ins_base = view->ins + sh->ins_off;
   const uint32_t *u32p = view->u32_pool + sh->u32_off;
   const uint64_t *u64p = view->u64_pool + sh->u64_off;
   const core_bc_scc_out_t *scc_outs = view->scc_outs + sh->scc_out_off;
   const uint32_t n_regs = sh->n_regs;
   const bool is_vhdl = (sh->flags & CBC_SHAPE_VHDL) != 0;
   const bool two_state_reg = (sh->flags & CBC_SHAPE_TWO_STATE_REG) != 0;
   const bool is_scc = (sh->kind == CBC_UNIT_SCC);
   const bool is_mw = (sh->kind == CBC_UNIT_MW);
   const bool is_comb = (sh->kind == CBC_UNIT_COMB);
   const bool is_ff = (sh->kind == CBC_UNIT_FF);
   const bool step_gated = (sh->flags & CBC_SHAPE_STEP_GATED) != 0;
   const bool ff_always_chg = (sh->flags & CBC_SHAPE_FF_ALWAYS_CHG) != 0;

   // Compute total word count needed for registers
   uint32_t tot_words = 0;
   for (uint32_t i = 0; i < sh->n_ins; i++) {
      if (ins_base[i].dst != CORE_BC_NO_REG)
         tot_words += core_bc_nwords(ins_base[i].width);
   }
   uint32_t scc_words = 0;
   for (uint32_t k = 0; k < sh->n_scc_outs; k++)
      scc_words += core_bc_nwords(scc_outs[k].width);

   const uint32_t planes = is_4s ? 2u : 1u;
   const size_t reg_words_tot = (size_t)tot_words * planes;
   const size_t scc_words_tot = (size_t)scc_words * planes * 2u; // init + cur

   bc_val_t  stk_regs[64];
   uint64_t  stk_words[256];
   uint64_t  stk_scc[64];
   uint64_t *stk_scc_ptr[32];

   bc_val_t *regs = n_regs <= 64u ? stk_regs
      : xmalloc_array(MAX(1u, n_regs), sizeof(bc_val_t));
   uint64_t *wbuf = reg_words_tot <= 256u ? stk_words
      : xmalloc_array(MAX(1u, reg_words_tot), sizeof(uint64_t));
   uint64_t *scc_w = scc_words_tot <= 64u ? stk_scc
      : xmalloc_array(MAX(1u, scc_words_tot), sizeof(uint64_t));
   uint64_t **scc_init_a = NULL, **scc_init_b = NULL;
   uint64_t **scc_cur_a = NULL, **scc_cur_b = NULL;
   uint64_t **scc_ptrs_buf = NULL;
   if (is_scc && sh->n_scc_outs > 0) {
      const uint32_t ns = sh->n_scc_outs;
      scc_ptrs_buf = ns * 4u <= 32u ? stk_scc_ptr
         : xmalloc_array(ns * 4u, sizeof(uint64_t *));
      scc_init_a = scc_ptrs_buf;
      scc_init_b = scc_ptrs_buf + ns;
      scc_cur_a  = scc_ptrs_buf + 2u * ns;
      scc_cur_b  = scc_ptrs_buf + 3u * ns;

      uint32_t off = 0;
      for (uint32_t k = 0; k < ns; k++) {
         const uint32_t nw = core_bc_nwords(scc_outs[k].width);
         scc_init_a[k] = scc_w + off; off += nw;
         scc_cur_a[k]  = scc_w + off; off += nw;
         if (is_4s) {
            scc_init_b[k] = scc_w + off; off += nw;
            scc_cur_b[k]  = scc_w + off; off += nw;
         }
         const uint32_t sl = interp_slot(sh, smap, scc_outs[k].slot);
         for (uint32_t w = 0; w < nw; w++) {
            scc_init_a[k][w] = state_a[sl + w];
            scc_cur_a[k][w]  = state_a[sl + w];
            if (is_4s) {
               scc_init_b[k][w] = state_b[sl + w];
               scc_cur_b[k][w]  = state_b[sl + w];
            }
         }
      }
   }

   // Assign word slices to registers
   uint64_t *wp = wbuf;
   for (uint32_t i = 0; i < sh->n_ins; i++) {
      const uint32_t d = ins_base[i].dst;
      if (d == CORE_BC_NO_REG) continue;
      const uint32_t w = ins_base[i].width > 0 ? ins_base[i].width : 1u;
      const uint32_t nw = core_bc_nwords(w);
      regs[d].width = w;
      regs[d].nw    = nw;
      regs[d].a     = wp; wp += nw;
      regs[d].b     = is_4s ? wp : NULL;
      if (is_4s) wp += nw;
      regs[d].is_x  = 0;
      regs[d].is_2s = 0;
   }

   int64_t ret = 0;
   uint64_t any_out_b = 0, any_out_u = 0, any_ieee_warn = 0, any_vhdl_trap = 0;
   uint64_t any_chg = 0, any_b_chg = 0;
   uint64_t chg_grp[CORE_BC_MAX_CHG_GROUPS];
   const uint32_t n_chg_groups = sh->n_chg_groups;
   if (n_chg_groups > 0)
      memset(chg_grp, 0, n_chg_groups * sizeof(uint64_t));
   uint64_t mw_en_mask = 0;
   const uint32_t max_iters = is_scc ? CORE_BC_SCC_MAX_ITERS : 1u;
   const bool track_changed =
      is_comb ? (n_chg_groups > 0 || !step_gated || is_4s)
      : (sh->kind == CBC_UNIT_LATCH || is_scc) ? true
      : (is_ff && !is_4s && !ff_always_chg) ? true
      : false;

   for (uint32_t iter = 0; iter < max_iters; iter++) {
      any_out_b = 0;
      any_out_u = 0;
      any_ieee_warn = 0;
      any_vhdl_trap = 0;
      any_chg = 0;
      any_b_chg = 0;
      mw_en_mask = 0;

      for (uint32_t pc = 0; pc < sh->n_ins; pc++) {
         const core_bc_ins_t *in = &ins_base[pc];
         bc_val_t *dst = in->dst != CORE_BC_NO_REG ? &regs[in->dst] : NULL;
         const uint32_t width = dst ? dst->width : in->width;
         const uint32_t nw = dst ? dst->nw : core_bc_nwords(width);

         switch ((core_bc_op_t)in->op) {
         case CBC_CONST:
            {
               const uint64_t *ca = u64p + in->a;
               const bool c2s = (in->flags & CBC_F_CONST_2S) != 0;
               const uint64_t *cb = c2s ? NULL : (u64p + in->b);
               uint64_t hb = 0;
               for (uint32_t w = 0; w < nw; w++) {
                  dst->a[w] = ca[w];
                  uint64_t bv = c2s ? 0 : cb[w];
                  if (is_4s) dst->b[w] = bv;
                  hb |= bv;
               }
               dst->is_2s = (hb == 0);
               dst->is_x  = (!is_4s && hb != 0) ? 1u : 0u;
            }
            break;

         case CBC_LOAD_STATE:
            {
               const bool is2s = (in->flags & CBC_F_IS_2S) != 0;
               dst->is_2s = is2s ? 1u : 0u;
               dst->is_x = 0;
               if (is_scc && (in->flags & CBC_F_SCC_FB)) {
                  const uint32_t k = in->c;
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = scc_cur_a[k][w];
                     if (is_4s) dst->b[w] = is2s ? 0 : scc_cur_b[k][w];
                  }
               }
               else {
                  const uint32_t sl = interp_slot(sh, smap, in->a);
                  uint64_t ab = 0;
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = state_a[sl + w];
                     if (is_4s) dst->b[w] = is2s ? 0 : state_b[sl + w];
                     else if (!is2s && (in->flags & CBC_F_GUARDED) && state_b != NULL)
                        ab |= state_b[sl + w];
                  }
                  if (!is_4s && !is2s && (in->flags & CBC_F_GUARDED) && state_b != NULL)
                     dst->is_x = (ab != 0) ? 1u : 0u;
               }
            }
            break;

         case CBC_BAIL_ANY_X:
            if (!is_4s) {
               const uint32_t *list = u32p + in->a;
               for (uint32_t k = 0; k < in->b; k++) {
                  if (regs[list[k]].is_x) { ret = 1; goto done; }
               }
            }
            break;

         case CBC_BAIL_IF:
            {
               const bc_val_t *cv = &regs[in->a];
               const bool on_x = (in->flags & CBC_F_GUARD_ON_X) != 0;
               const bool is_warn = (in->subkind == CBC_GUARD_IEEE_WARN);
               if (!is_4s) {
                  if (cv->is_x) {
                     if (on_x && !is_warn) { ret = -(int64_t)(1 + in->subkind); goto done; }
                     ret = 1;
                     goto done;
                  }
                  if ((cv->a[0] & 1u) != 0) {
                     if (is_warn) {
                        if (is_vhdl)
                           any_ieee_warn = 1;
                        else {
                           ret = 1;
                           goto done;
                        }
                     }
                     else {
                        ret = -(int64_t)(1 + in->subkind);
                        goto done;
                     }
                  }
               }
               else {
                  const bool fire = on_x
                     ? (((cv->a[0] | cv->b[0]) & 1u) != 0)
                     : (((cv->a[0] & ~cv->b[0]) & 1u) != 0);
                  if (fire) {
                     if (is_warn)
                        any_ieee_warn = 1;
                     else {
                        ret = -(int64_t)(1 + in->subkind);
                        goto done;
                     }
                  }
               }
            }
            break;

         case CBC_STORE_STATE:
            {
               const bc_val_t *sv = &regs[in->b];
               const bool defer = (in->flags & CBC_F_STORE_DEFER) != 0;
               if (!is_4s && !defer && sv->is_x) { ret = 1; goto done; }
               const uint32_t sl = interp_slot(sh, smap, in->a);
               const bool c2s = is_4s && (in->flags & CBC_F_COERCE_2S) != 0;
               const bool pub = wdirty && ((sh->flags & CBC_SHAPE_WDIRTY_ALL)
                                           || (in->flags & CBC_F_WDIRTY_PUB));
               const uint8_t grp = in->subkind;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  const uint64_t na = (c2s ? (sv->a[w] & ~sv->b[w]) : sv->a[w]) & wm;
                  const uint64_t nb = is_4s ? (c2s ? 0 : (sv->b[w] & wm)) : 0;
                  uint64_t wd = 0;
                  const bool need_diff = pub || (track_changed && grp != CORE_BC_CHG_SINK);
                  if (!is_4s) {
                     if (need_diff) {
                        wd = state_a[sl + w] ^ na;
                        if (track_changed) {
                           if (grp < n_chg_groups) chg_grp[grp] |= wd;
                           else if (grp == CORE_BC_CHG_SCALAR) any_chg |= wd;
                        }
                     }
                     state_a[sl + w] = na;
                  }
                  else {
                     if (track_changed) {
                        const uint64_t old_b = state_b[sl + w];
                        const uint64_t xb = old_b ^ nb;
                        any_b_chg |= xb & nb;
                        if (need_diff) {
                           wd = (state_a[sl + w] ^ na) | xb;
                           if (grp < n_chg_groups) chg_grp[grp] |= wd;
                           else if (grp == CORE_BC_CHG_SCALAR) any_chg |= wd;
                        }
                     }
                     else if (pub) {
                        wd = (state_a[sl + w] ^ na) | (state_b[sl + w] ^ nb);
                     }
                     state_a[sl + w] = na;
                     state_b[sl + w] = nb;
                     any_out_b |= nb;
                     if (is_vhdl)
                        any_out_u |= (~na & nb);
                  }
                  if (pub)
                     interp_wdirty_mark(wdirty_bmap, wdirty_list, sl + w, wd);
               }
            }
            break;

         case CBC_LATCH_UPD:
            {
               const uint32_t sl = interp_slot(sh, smap, in->a);
               const bc_val_t *en = &regs[in->b];
               const bc_val_t *dv = &regs[in->c];
               const bool en_t = interp_def1(en, is_4s);
               if (!is_4s && (en->is_x || (en_t && dv->is_x))) { ret = 1; goto done; }
               const bool c2s = is_4s && (in->flags & CBC_F_COERCE_2S) != 0;
               const bool pub = wdirty && ((sh->flags & CBC_SHAPE_WDIRTY_ALL)
                                           || (in->flags & CBC_F_WDIRTY_PUB));
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t old_a = state_a[sl + w];
                  const uint64_t da = c2s ? (dv->a[w] & ~dv->b[w]) : dv->a[w];
                  const uint64_t na = en_t ? da : old_a;
                  uint64_t wd = old_a ^ na;
                  any_chg |= wd;
                  state_a[sl + w] = na;
                  if (is_4s) {
                     const uint64_t old_b = state_b[sl + w];
                     const uint64_t db = c2s ? 0 : dv->b[w];
                     const uint64_t nb = en_t ? db : old_b;
                     const uint64_t xb = old_b ^ nb;
                     any_b_chg |= xb & nb;
                     any_chg |= xb;
                     wd |= xb;
                     state_b[sl + w] = nb;
                     any_out_b |= nb;
                     if (is_vhdl)
                        any_out_u |= (~na & nb);
                  }
                  if (pub)
                     interp_wdirty_mark(wdirty_bmap, wdirty_list, sl + w, wd);
               }
            }
            break;

         case CBC_FF_EN_RST:
            {
               const uint32_t *a = u32p + in->a;
               const bc_val_t *dv = &regs[a[0]];
               const bool has_en  = (in->flags & 1u) != 0;
               const bool has_rst = (in->flags & 2u) != 0;
               uint8_t cur_x = dv->is_x;
               if (has_en) {
                  const bc_val_t *en = &regs[a[1]];
                  const bc_val_t *qv = &regs[a[2]];
                  const bool en_t = interp_def1(en, is_4s);
                  if (!is_4s)
                     cur_x = en->is_x || (en_t && dv->is_x);
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = en_t ? dv->a[w] : qv->a[w];
                     if (is_4s) dst->b[w] = en_t ? dv->b[w] : qv->b[w];
                  }
               }
               else {
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = dv->a[w];
                     if (is_4s) dst->b[w] = dv->b[w];
                  }
               }
               if (has_rst) {
                  const bc_val_t *ra = &regs[a[3]];
                  const bc_val_t *rv = &regs[a[4]];
                  const bool rst_t = interp_def1(ra, is_4s);
                  if (!is_4s)
                     cur_x = rst_t ? rv->is_x : cur_x;
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = rst_t ? rv->a[w] : dst->a[w];
                     if (is_4s) dst->b[w] = rst_t ? rv->b[w] : dst->b[w];
                  }
               }
               dst->is_x = cur_x;
            }
            break;

         case CBC_RST_ACTIVE:
            {
               const bc_val_t *rv = &regs[in->a];
               const uint32_t rw = in->b / 64u, rb = in->b & 63u;
               const uint64_t ba = (rv->a[rw] >> rb) & 1u;
               const bool pos = (in->subkind == CORE_BC_EDGE_POS);
               if (!is_4s) {
                  dst->a[0] = pos ? ba : (ba ^ 1u);
               }
               else {
                  const uint64_t bb = (rv->b[rw] >> rb) & 1u;
                  dst->a[0] = pos ? (ba & ~bb) : (((ba | bb) == 0) ? 1u : 0u);
                  dst->b[0] = 0;
               }
               dst->is_2s = 1;
               dst->is_x = 0;
            }
            break;

         case CBC_STORE_NEXT:
            {
               const bc_val_t *sv = &regs[in->b];
               if (!is_4s && sv->is_x) { ret = 1; goto done; }
               const uint32_t noff = interp_slot(sh, smap, in->a);
               const bool c2s = is_4s && (in->flags & CBC_F_COERCE_2S) != 0;
               const bc_val_t *old_q = (!is_4s && in->c != CORE_BC_NO_REG)
                  ? &regs[in->c] : NULL;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t na = c2s ? (sv->a[w] & ~sv->b[w]) : sv->a[w];
                  next_a[noff + w] = na;
                  if (old_q != NULL && track_changed)
                     any_chg |= na ^ old_q->a[w];
                  else if (is_4s) {
                     const uint64_t nb = c2s ? 0 : sv->b[w];
                     next_b[noff + w] = nb;
                     any_out_b |= nb;
                     if (is_vhdl)
                        any_out_u |= (~na & nb);
                  }
               }
            }
            break;

         case CBC_MEM_RD:
            {
               const uint32_t midx = interp_slot(sh, smap, in->a);
               const bc_val_t *av = &regs[in->b];
               const uint32_t *mp = u32p + in->c;
               const uint32_t mem_depth = mp[0];
               const uint32_t guard_reg = mp[1];
               const bool oob_zero = two_state_reg || (in->flags & CBC_F_OOB_ZERO) != 0;
               const bool inv = (in->flags & CBC_F_MEM_INV) != 0;
               const bool pow2_ok = (in->flags & CBC_F_POW2_INBOUNDS) != 0;
               const bool guarded = !is_4s && !oob_zero && inv
                  && (in->flags & CBC_F_GUARDED_MEM_RD) != 0 && guard_reg != CORE_BC_NO_REG;

               if (guarded) {
                  const bc_val_t *gv = &regs[guard_reg];
                  if (gv->is_x) { ret = 1; goto done; }
                  bool g_act = (gv->a[0] != 0);
                  if (in->flags & CBC_F_GUARD_INV) g_act = !g_act;
                  if (!g_act) {
                     for (uint32_t w = 0; w < nw; w++) dst->a[w] = 0;
                     dst->is_x = 0;
                     break;
                  }
               }

               bool in_b_raw = true;
               if (!pow2_ok) {
                  if (av->nw > 1) {
                     uint64_t hi = 0;
                     for (uint32_t i = 1; i < av->nw; i++) hi |= av->a[i];
                     in_b_raw = (hi == 0) && (av->a[0] < mem_depth);
                  }
                  else {
                     in_b_raw = (av->a[0] < mem_depth);
                  }
               }
               const bool addr_has_b = is_4s && (interp_or_b(av, true) != 0);
               const bool in_b = in_b_raw && !addr_has_b;
               if (is_4s && is_vhdl && !addr_has_b && !in_b_raw)
                  any_vhdl_trap = 1;

               if (!is_4s) {
                  if (av->is_x) { ret = 1; goto done; }
                  if (!oob_zero && !in_b) { ret = 1; goto done; }
               }

               const uint64_t safe_idx = (is_4s || (oob_zero && !pow2_ok))
                  ? (in_b ? av->a[0] : 0) : av->a[0];
               const uint64_t *ma_ptr = mem_a[midx];
               const size_t base_off = (size_t)safe_idx * (size_t)nw;

               if (!is_4s) {
                  if (!oob_zero && inv) {
                     const uint64_t *mc_ptr = mem_clean[midx];
                     const uint64_t blk = safe_idx >> 6;
                     const bool is_clean = (mc_ptr[blk >> 6] & (UINT64_C(1) << (blk & 63u))) != 0;
                     if (!is_clean) {
                        const uint64_t *mb_ptr = mem_b[midx];
                        uint64_t any_mb = 0;
                        for (uint32_t w = 0; w < nw; w++) {
                           const uint64_t wm = core_bc_word_mask(width, w);
                           any_mb |= (mb_ptr[base_off + w] ^ wm) & wm;
                        }
                        if (any_mb != 0) { ret = 1; goto done; }
                     }
                  }
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     const uint64_t raw_a = ma_ptr[base_off + w];
                     const uint64_t la = (inv ? (raw_a ^ wm) : raw_a) & wm;
                     dst->a[w] = (oob_zero && !pow2_ok) ? (in_b ? la : 0) : la;
                  }
                  dst->is_x = 0;
               }
               else {
                  const uint64_t *mb_ptr = mem_b[midx];
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     const uint64_t raw_a = ma_ptr[base_off + w];
                     const uint64_t raw_b = mb_ptr[base_off + w];
                     const uint64_t la = (inv ? (raw_a ^ wm) : raw_a) & wm;
                     const uint64_t lb = (inv ? (raw_b ^ wm) : raw_b) & wm;
                     const uint64_t oob_v = oob_zero ? 0 : wm;
                     dst->a[w] = in_b ? la : oob_v;
                     dst->b[w] = in_b ? lb : oob_v;
                  }
                  dst->is_2s = !inv && oob_zero;
               }
            }
            break;

         case CBC_MEM_WR:
            {
               const uint32_t *mp = u32p + in->a;
               const uint32_t noff      = interp_slot(sh, smap, mp[0]);
               const uint32_t en_reg    = mp[1];
               const uint32_t addr_reg  = mp[2];
               const uint32_t data_reg  = mp[3];
               const uint32_t mem_depth = mp[4];
               const uint32_t chunk_bit = mp[5];
               const bool pow2_ok = (in->flags & CBC_F_POW2_INBOUNDS) != 0;
               const bool c2s = is_4s && (in->flags & CBC_F_COERCE_2S) != 0;

               bool en_t = true;
               uint8_t en_x = 0;
               if (en_reg != CORE_BC_NO_REG) {
                  en_t = interp_def1(&regs[en_reg], is_4s);
                  en_x = regs[en_reg].is_x;
               }
               const bc_val_t *av = &regs[addr_reg];
               const bc_val_t *dv = &regs[data_reg];

               bool addr_ok_raw = true;
               if (!pow2_ok) {
                  uint64_t hi = 0;
                  for (uint32_t k = 1; k < av->nw; k++) hi |= av->a[k];
                  addr_ok_raw = (hi == 0) && (av->a[0] < mem_depth);
               }
               const bool addr_has_b = is_4s && (interp_or_b(av, true) != 0);
               const bool addr_ok = addr_ok_raw && !addr_has_b;
               if (is_4s && is_vhdl && en_t && !addr_has_b && !addr_ok_raw)
                  any_vhdl_trap = 1;

               const bool valid = en_t && addr_ok;
               if (!is_4s && (en_x || (en_t && av->is_x) || (valid && dv->is_x))) {
                  ret = 1; goto done;
               }
               if (valid)
                  mw_en_mask |= UINT64_C(1) << chunk_bit;
               next_a[noff + 0] = valid ? 1u : 0u;
               next_a[noff + 1] = av->a[0];
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  const uint64_t da = (c2s ? (dv->a[w] & ~dv->b[w]) : dv->a[w]) & wm;
                  next_a[noff + 2u + w] = da;
                  if (is_4s)
                     next_b[noff + 2u + w] = c2s ? 0 : (dv->b[w] & wm);
               }
            }
            break;

         case CBC_COERCE_2S:
            {
               const bc_val_t *av = &regs[in->a];
               if (!is_4s) {
                  if (!(in->flags & CBC_F_4S_ONLY) && av->is_x) { ret = 1; goto done; }
                  for (uint32_t w = 0; w < nw; w++)
                     dst->a[w] = av->a[w] & core_bc_word_mask(width, w);
                  dst->is_x = (in->flags & CBC_F_4S_ONLY) ? av->is_x : 0;
               }
               else {
                  if ((in->flags & CBC_F_IEEE_WARN) && interp_or_b(av, true) != 0)
                     any_ieee_warn = 1;
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = (av->a[w] & ~av->b[w]) & core_bc_word_mask(width, w);
                     dst->b[w] = 0;
                  }
               }
               dst->is_2s = 1;
            }
            break;

         case CBC_TRI0:
         case CBC_TRI1:
            {
               const bc_val_t *av = &regs[in->a];
               const bool is_t1 = (in->op == CBC_TRI1);
               dst->is_x = av->is_x;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  if (!is_4s) {
                     dst->a[w] = av->a[w] & wm;
                  }
                  else {
                     dst->a[w] = (is_t1 ? (av->a[w] | av->b[w]) : av->a[w]) & wm;
                     dst->b[w] = (av->a[w] & av->b[w]) & wm;
                  }
               }
            }
            break;

         case CBC_NOT:
            {
               const bc_val_t *av = &regs[in->a];
               dst->is_x = av->is_x;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  if (!is_4s) dst->a[w] = (~av->a[w]) & wm;
                  else {
                     const uint64_t ab = av->b[w] & wm;
                     dst->b[w] = ab;
                     const bool vhdl_op = is_vhdl && (in->flags & CBC_F_SV_4S) == 0;
                     dst->a[w] = (vhdl_op ? (av->a[w] ^ ~ab) : ((~av->a[w]) | ab)) & wm;
                  }
               }
            }
            break;

         case CBC_LNOT:
         case CBC_RED_NOR:
            {
               const bc_val_t *av = &regs[in->a];
               const bool d1 = interp_def1(av, is_4s);
               dst->is_x = av->is_x;
               if (!is_4s) {
                  dst->a[0] = d1 ? 0 : 1u;
               }
               else {
                  const bool u = interp_or_b(av, true) != 0;
                  const bool rb = (!d1 && u);
                  dst->b[0] = rb ? 1u : 0u;
                  if (rb && is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                     bool any_u = false;
                     for (uint32_t w = 0; w < av->nw; w++) {
                        const uint64_t wm = core_bc_word_mask(av->width, w);
                        if (((~av->a[w] & av->b[w]) & wm) != 0) { any_u = true; break; }
                     }
                     dst->a[0] = any_u ? 0 : 1u;
                  }
                  else {
                     dst->a[0] = d1 ? 0 : 1u;
                  }
               }
            }
            break;

         case CBC_RED_OR:
            {
               const bc_val_t *av = &regs[in->a];
               const bool d1 = interp_def1(av, is_4s);
               dst->is_x = av->is_x;
               if (!is_4s) dst->a[0] = d1 ? 1u : 0u;
               else {
                  const bool u = interp_or_b(av, true) != 0;
                  const bool rb = (!d1 && u);
                  dst->b[0] = rb ? 1u : 0u;
                  if (rb && is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                     bool any_u = false;
                     for (uint32_t w = 0; w < av->nw; w++) {
                        const uint64_t wm = core_bc_word_mask(av->width, w);
                        if (((~av->a[w] & av->b[w]) & wm) != 0) { any_u = true; break; }
                     }
                     dst->a[0] = any_u ? 0 : 1u;
                  }
                  else {
                     dst->a[0] = (d1 || u) ? 1u : 0u;
                  }
               }
            }
            break;

         case CBC_RED_AND:
         case CBC_RED_NAND:
            {
               const bc_val_t *av = &regs[in->a];
               dst->is_x = av->is_x;
               uint64_t d0 = 0;
               for (uint32_t w = 0; w < av->nw; w++) {
                  const uint64_t wm = core_bc_word_mask(av->width, w);
                  const uint64_t z = is_4s ? (~av->a[w] & ~av->b[w]) : ~av->a[w];
                  d0 |= z & wm;
               }
               const bool any_d0 = (d0 != 0);
               if (!is_4s)
                  dst->a[0] = (in->op == CBC_RED_AND) ? (!any_d0 ? 1u : 0u) : (any_d0 ? 1u : 0u);
               else {
                  const bool u = interp_or_b(av, true) != 0;
                  const bool rb = (!any_d0 && u);
                  dst->b[0] = rb ? 1u : 0u;
                  if (rb && is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                     bool any_u = false;
                     for (uint32_t w = 0; w < av->nw; w++) {
                        const uint64_t wm = core_bc_word_mask(av->width, w);
                        if (((~av->a[w] & av->b[w]) & wm) != 0) { any_u = true; break; }
                     }
                     dst->a[0] = any_u ? 0 : 1u;
                  }
                  else {
                     dst->a[0] = (in->op == CBC_RED_AND) ? (!any_d0 ? 1u : 0u)
                        : ((any_d0 || u) ? 1u : 0u);
                  }
               }
            }
            break;

         case CBC_RED_XOR:
         case CBC_RED_XNOR:
            {
               const bc_val_t *av = &regs[in->a];
               dst->is_x = av->is_x;
               uint64_t p = 0;
               for (uint32_t w = 0; w < av->nw; w++) p ^= av->a[w];
               p = (uint64_t)(__builtin_popcountll(p) & 1);
               if (in->op == CBC_RED_XNOR) p ^= 1u;
               if (!is_4s) dst->a[0] = p;
               else {
                  const bool u = interp_or_b(av, true) != 0;
                  dst->b[0] = u ? 1u : 0u;
                  if (u && is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                     bool any_u = false;
                     for (uint32_t w = 0; w < av->nw; w++) {
                        const uint64_t wm = core_bc_word_mask(av->width, w);
                        if (((~av->a[w] & av->b[w]) & wm) != 0) { any_u = true; break; }
                     }
                     dst->a[0] = any_u ? 0 : 1u;
                  }
                  else {
                     dst->a[0] = u ? 1u : p;
                  }
               }
            }
            break;

         case CBC_NEG:
            {
               const bc_val_t *av = &regs[in->a];
               uint64_t zeros[16] = { 0 };
               uint64_t *z = nw <= 16u ? zeros : xcalloc_array(nw, sizeof(uint64_t));
               interp_sub(z, av->a, width, nw, dst->a);
               if (z != zeros) free(z);
               if (!is_4s) dst->is_x = av->is_x;
               else {
                  const bool u = interp_or_b(av, true) != 0;
                  if (u && (in->flags & CBC_F_IEEE_WARN))
                     any_ieee_warn = 1;
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     if (u) { dst->a[w] = wm; dst->b[w] = wm; }
                     else   { dst->b[w] = 0; }
                  }
               }
            }
            break;

         case CBC_ABS:
            {
               const bc_val_t *av = &regs[in->a];
               dst->is_2s = av->is_2s | ((in->flags & CBC_F_IS_2S) ? 1u : 0u);
               const uint32_t mb = (width - 1u) & 63u;
               const bool neg = ((av->a[nw - 1u] >> mb) & 1u) != 0;
               if (neg) {
                  uint64_t zeros[16] = { 0 };
                  uint64_t *z = nw <= 16u ? zeros : xcalloc_array(nw, sizeof(uint64_t));
                  interp_sub(z, av->a, width, nw, dst->a);
                  if (z != zeros) free(z);
               }
               else {
                  for (uint32_t w = 0; w < nw; w++)
                     dst->a[w] = av->a[w] & core_bc_word_mask(width, w);
               }
               if (!is_4s) dst->is_x = av->is_x;
               else {
                  const bool u = interp_or_b(av, true) != 0;
                  if (u && (in->flags & CBC_F_IEEE_WARN))
                     any_ieee_warn = 1;
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     if (u) { dst->a[w] = wm; dst->b[w] = wm; }
                     else   { dst->b[w] = 0; }
                  }
               }
            }
            break;

         case CBC_ZEXT:
            {
               const bc_val_t *av = &regs[in->a];
               dst->is_x = av->is_x;
               const uint32_t cp = MIN(av->nw, nw);
               for (uint32_t w = 0; w < cp; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  dst->a[w] = av->a[w] & wm;
                  if (is_4s) dst->b[w] = av->b[w] & wm;
               }
               for (uint32_t w = cp; w < nw; w++) {
                  dst->a[w] = 0;
                  if (is_4s) dst->b[w] = 0;
               }
            }
            break;

         case CBC_SEXT:
            {
               const bc_val_t *av = &regs[in->a];
               dst->is_x = av->is_x;
               const uint32_t sw = av->width;
               const uint32_t msb_w = (sw - 1u) / 64u, msb_b = (sw - 1u) & 63u;
               const uint64_t fa = 0u - ((av->a[msb_w] >> msb_b) & 1u);
               const uint64_t fb = is_4s ? (0u - ((av->b[msb_w] >> msb_b) & 1u)) : 0u;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  if (w < msb_w) {
                     dst->a[w] = av->a[w] & wm;
                     if (is_4s) dst->b[w] = av->b[w] & wm;
                  }
                  else if (w == msb_w) {
                     const uint32_t rem = sw & 63u;
                     const uint64_t hi_m = rem != 0 ? ~core_bc_mask64(rem) : 0;
                     dst->a[w] = (av->a[w] | (fa & hi_m)) & wm;
                     if (is_4s) dst->b[w] = (av->b[w] | (fb & hi_m)) & wm;
                  }
                  else {
                     dst->a[w] = fa & wm;
                     if (is_4s) dst->b[w] = fb & wm;
                  }
               }
            }
            break;

         case CBC_AND:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const bool b2s = (lv->is_2s && rv->is_2s) || (in->flags & CBC_F_IS_2S);
               dst->is_2s = b2s ? 1u : 0u;
               if (!is_4s) {
                  if (lv->is_x && !rv->is_x) dst->is_x = (interp_or_a(rv) != 0);
                  else if (!lv->is_x && rv->is_x) dst->is_x = (interp_or_a(lv) != 0);
                  else dst->is_x = lv->is_x | rv->is_x;
               }
               for (uint32_t w = 0; w < nw; w++) {
                  if (!is_4s || (lv->is_2s && rv->is_2s)) {
                     dst->a[w] = lv->a[w] & rv->a[w];
                     if (is_4s) dst->b[w] = 0;
                  }
                  else {
                     const uint64_t rb = (lv->b[w] & (rv->a[w] | rv->b[w]))
                        | (rv->b[w] & (lv->a[w] | lv->b[w]));
                     dst->b[w] = rb;
                     dst->a[w] = (is_vhdl && (in->flags & CBC_F_SV_4S) == 0)
                        ? (lv->a[w] & rv->a[w])
                        : ((lv->a[w] & rv->a[w]) | rb);
                  }
               }
            }
            break;

         case CBC_OR:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const bool b2s = (lv->is_2s && rv->is_2s) || (in->flags & CBC_F_IS_2S);
               dst->is_2s = b2s ? 1u : 0u;
               if (!is_4s) {
                  if (lv->is_x && !rv->is_x) {
                     uint64_t nr = 0;
                     for (uint32_t w = 0; w < nw; w++) nr |= (~rv->a[w]) & core_bc_word_mask(width, w);
                     dst->is_x = (nr != 0);
                  }
                  else if (!lv->is_x && rv->is_x) {
                     uint64_t nl = 0;
                     for (uint32_t w = 0; w < nw; w++) nl |= (~lv->a[w]) & core_bc_word_mask(width, w);
                     dst->is_x = (nl != 0);
                  }
                  else dst->is_x = lv->is_x | rv->is_x;
               }
               for (uint32_t w = 0; w < nw; w++) {
                  if (!is_4s || (lv->is_2s && rv->is_2s)) {
                     dst->a[w] = lv->a[w] | rv->a[w];
                     if (is_4s) dst->b[w] = 0;
                  }
                  else {
                     const uint64_t d1l = lv->a[w] & ~lv->b[w];
                     const uint64_t d1r = rv->a[w] & ~rv->b[w];
                     const uint64_t rb = (lv->b[w] & ~d1r) | (rv->b[w] & ~d1l);
                     dst->b[w] = rb;
                     if (is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                        const uint64_t has_u = (~lv->a[w] & lv->b[w]) | (~rv->a[w] & rv->b[w]);
                        dst->a[w] = d1l | d1r | (rb & ~has_u);
                     }
                     else {
                        dst->a[w] = d1l | d1r | rb;
                     }
                  }
               }
            }
            break;

         case CBC_XOR:
         case CBC_XNOR:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const bool b2s = (lv->is_2s && rv->is_2s) || (in->flags & CBC_F_IS_2S);
               dst->is_2s = b2s ? 1u : 0u;
               dst->is_x = lv->is_x | rv->is_x;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint64_t wm = core_bc_word_mask(width, w);
                  uint64_t x = lv->a[w] ^ rv->a[w];
                  if (in->op == CBC_XNOR) x = ~x;
                  if (!is_4s || (lv->is_2s && rv->is_2s)) {
                     dst->a[w] = x & wm;
                     if (is_4s) dst->b[w] = 0;
                  }
                  else {
                     const uint64_t rb = (lv->b[w] | rv->b[w]) & wm;
                     dst->b[w] = rb;
                     if (is_vhdl && (in->flags & CBC_F_SV_4S) == 0) {
                        const uint64_t has_u = (~lv->a[w] & lv->b[w]) | (~rv->a[w] & rv->b[w]);
                        dst->a[w] = ((x & ~rb) | (rb & ~has_u)) & wm;
                     }
                     else {
                        dst->a[w] = (x | rb) & wm;
                     }
                  }
               }
            }
            break;

         case CBC_ADD:
         case CBC_SUB:
         case CBC_MUL:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               if (in->op == CBC_ADD) interp_add(lv->a, rv->a, width, nw, dst->a);
               else if (in->op == CBC_SUB) interp_sub(lv->a, rv->a, width, nw, dst->a);
               else interp_mul(lv->a, rv->a, width, nw, dst->a);
               if (!is_4s) dst->is_x = lv->is_x | rv->is_x;
               else {
                  const bool u = (interp_or_b(lv, true) | interp_or_b(rv, true)) != 0;
                  if (u && (in->flags & CBC_F_IEEE_WARN))
                     any_ieee_warn = 1;
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     if (u) { dst->a[w] = wm; dst->b[w] = wm; }
                     else   { dst->b[w] = 0; }
                  }
               }
            }
            break;

         case CBC_DIV:
         case CBC_MOD:
         case CBC_VMOD:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const bool is_div = (in->op == CBC_DIV);
               const bool is_vmod = (in->op == CBC_VMOD);
               const bool is_sgn = (in->flags & CBC_F_SIGNED) != 0;
               const bool div_zero = (interp_or_a(rv) == 0);
               if (nw == 1) {
                  if (!is_4s) {
                     if (lv->is_x || rv->is_x) { ret = 1; goto done; }
                     if (!two_state_reg && div_zero) { ret = 1; goto done; }
                     if (!two_state_reg && !is_vmod && is_sgn && width == 64u
                         && lv->a[0] == (uint64_t)INT64_MIN && rv->a[0] == UINT64_MAX) {
                        ret = 1; goto done;
                     }
                     if (two_state_reg && div_zero) { dst->a[0] = 0; break; }
                     uint64_t q;
                     if (is_sgn) {
                        int64_t sl = (int64_t)interp_sext64(lv->a[0], width);
                        int64_t sr = (int64_t)interp_sext64(rv->a[0], width);
                        if (width == 64u && sl == INT64_MIN && sr == -1)
                           q = is_div ? (uint64_t)INT64_MIN : 0;
                        else if (is_div)
                           q = (uint64_t)(sl / sr);
                        else {
                           int64_t rem = sl % sr;
                           if (is_vmod && rem != 0 && ((sl < 0) != (sr < 0)))
                              q = (uint64_t)(rem + sr);
                           else
                              q = (uint64_t)rem;
                        }
                     }
                     else {
                        q = is_div ? (lv->a[0] / rv->a[0]) : (lv->a[0] % rv->a[0]);
                     }
                     dst->a[0] = q & core_bc_word_mask(width, 0);
                  }
                  else {
                     const bool op_u = ((lv->b[0] | rv->b[0]) != 0);
                     if (op_u && (in->flags & CBC_F_IEEE_WARN))
                        any_ieee_warn = 1;
                     if (is_vhdl && (in->flags & CBC_F_SV_4S) == 0 && !op_u && div_zero)
                        any_vhdl_trap = 1;
                     const bool bad = op_u || div_zero;
                     if (bad) {
                        const uint64_t bv = two_state_reg ? 0 : core_bc_word_mask(width, 0);
                        dst->a[0] = bv;
                        dst->b[0] = bv;
                     }
                     else {
                        uint64_t q;
                        if (is_sgn) {
                           int64_t sl = (int64_t)interp_sext64(lv->a[0], width);
                           int64_t sr = (int64_t)interp_sext64(rv->a[0], width);
                           if (width == 64u && sl == INT64_MIN && sr == -1)
                              q = is_div ? (uint64_t)INT64_MIN : 0;
                           else if (is_div)
                              q = (uint64_t)(sl / sr);
                           else {
                              int64_t rem = sl % sr;
                              if (is_vmod && rem != 0 && ((sl < 0) != (sr < 0)))
                                 q = (uint64_t)(rem + sr);
                              else
                                 q = (uint64_t)rem;
                           }
                        }
                        else {
                           q = is_div ? (lv->a[0] / rv->a[0]) : (lv->a[0] % rv->a[0]);
                        }
                        dst->a[0] = q & core_bc_word_mask(width, 0);
                        dst->b[0] = 0;
                     }
                  }
                  break;
               }
               // Multi-word restoring binary long division
               if (!is_4s && (lv->is_x || rv->is_x || (!two_state_reg && div_zero))) {
                  ret = 1; goto done;
               }
               const bool op_u = is_4s && (interp_or_b(lv, true) | interp_or_b(rv, true)) != 0;
               if (op_u && (in->flags & CBC_F_IEEE_WARN))
                  any_ieee_warn = 1;
               if (is_4s && is_vhdl && (in->flags & CBC_F_SV_4S) == 0 && !op_u && div_zero)
                  any_vhdl_trap = 1;
               const bool bad = div_zero || op_u;
               if (bad) {
                  const uint64_t bv = two_state_reg ? 0 : 1u;
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     dst->a[w] = bv ? wm : 0;
                     if (is_4s) dst->b[w] = bv ? wm : 0;
                  }
                  break;
               }
               uint64_t stk_d[64];
               uint64_t *dbuf = nw * 6u <= 64u ? stk_d : xcalloc_array(nw * 6u, sizeof(uint64_t));
               uint64_t *num_a = dbuf, *den_a = dbuf + nw, *zeros = dbuf + 2u * nw;
               uint64_t *qv = dbuf + 3u * nw, *rv_a = dbuf + 4u * nw, *sub = dbuf + 5u * nw;
               memset(zeros, 0, nw * sizeof(uint64_t));
               memset(qv, 0, nw * sizeof(uint64_t));
               memset(rv_a, 0, nw * sizeof(uint64_t));
               bool neg_l = false, neg_r = false;
               if (is_sgn) {
                  const uint32_t mb = (width - 1u) & 63u;
                  neg_l = ((lv->a[nw - 1u] >> mb) & 1u) != 0;
                  neg_r = ((rv->a[nw - 1u] >> mb) & 1u) != 0;
                  if (neg_l) interp_sub(zeros, lv->a, width, nw, num_a);
                  else       memcpy(num_a, lv->a, nw * sizeof(uint64_t));
                  if (neg_r) interp_sub(zeros, rv->a, width, nw, den_a);
                  else       memcpy(den_a, rv->a, nw * sizeof(uint64_t));
               }
               else {
                  memcpy(num_a, lv->a, nw * sizeof(uint64_t));
                  memcpy(den_a, rv->a, nw * sizeof(uint64_t));
               }
               for (int bi = (int)width - 1; bi >= 0; bi--) {
                  const uint32_t bw = (uint32_t)bi >> 6, bb = (uint32_t)bi & 63u;
                  uint64_t carry = (num_a[bw] >> bb) & 1u;
                  for (uint32_t i = 0; i < nw; i++) {
                     uint64_t nxt = rv_a[i] >> 63;
                     rv_a[i] = ((rv_a[i] << 1) | carry) & core_bc_word_mask(width, i);
                     carry = nxt;
                  }
                  if (interp_cmp(CBC_GE, rv_a, den_a, width, nw, false)) {
                     interp_sub(rv_a, den_a, width, nw, sub);
                     memcpy(rv_a, sub, nw * sizeof(uint64_t));
                     qv[bw] |= UINT64_C(1) << bb;
                  }
               }
               uint64_t *res_p = is_div ? qv : rv_a;
               bool rem_nz = false;
               if (!is_div) {
                  for (uint32_t i = 0; i < nw; i++)
                     if (rv_a[i] != 0) { rem_nz = true; break; }
               }
               if (is_sgn && (is_div ? (neg_l != neg_r) : neg_l))
                  interp_sub(zeros, res_p, width, nw, dst->a);
               else
                  memcpy(dst->a, res_p, nw * sizeof(uint64_t));
               if (is_sgn && is_vmod && rem_nz && (neg_l != neg_r)) {
                  interp_add(dst->a, rv->a, width, nw, sub);
                  memcpy(dst->a, sub, nw * sizeof(uint64_t));
               }
               if (is_4s)
                  memset(dst->b, 0, nw * sizeof(uint64_t));
               if (dbuf != stk_d) free(dbuf);
            }
            break;

         case CBC_ROL:
         case CBC_ROR:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const bool is_left = (in->op == CBC_ROL);
               const bool b_sgn = (in->flags & CBC_F_SIGNED) != 0;
               if (is_4s && interp_or_b(rv, true) != 0) {
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     dst->a[w] = wm;
                     dst->b[w] = wm;
                  }
                  break;
               }
               if (!is_4s) dst->is_x = lv->is_x | rv->is_x;
               if (width <= 1u) {
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     dst->a[w] = lv->a[w] & wm;
                     if (is_4s) dst->b[w] = lv->b[w] & wm;
                  }
                  break;
               }
               const uint32_t bnw = rv->nw;
               const uint32_t bw = rv->width;
               bool neg = false;
               uint64_t mstk[8], zstk[8] = { 0 };
               uint64_t *mag = bnw <= 8u ? mstk : xcalloc_array(bnw, sizeof(uint64_t));
               if (b_sgn) {
                  const uint32_t mb = (bw - 1u) & 63u;
                  neg = ((rv->a[bnw - 1u] >> mb) & 1u) != 0;
               }
               if (neg) {
                  uint64_t *zeros = bnw <= 8u ? zstk : xcalloc_array(bnw, sizeof(uint64_t));
                  interp_sub(zeros, rv->a, bw, bnw, mag);
                  if (zeros != zstk) free(zeros);
               }
               else {
                  memcpy(mag, rv->a, bnw * sizeof(uint64_t));
               }
               uint64_t m = 0;
               if ((width & (width - 1u)) == 0) {
                  m = mag[0] & (uint64_t)(width - 1u);
               }
               else {
                  const uint64_t w64 = width;
                  for (int bi = (int)bw - 1; bi >= 0; bi--) {
                     m = (m << 1) | ((mag[(uint32_t)bi >> 6] >> ((uint32_t)bi & 63u)) & 1u);
                     if (m >= w64) m -= w64;
                  }
               }
               if (mag != mstk) free(mag);
               const bool eff_left = is_left ^ neg;
               const uint32_t k = m == 0 ? 0u : (eff_left ? (uint32_t)m : (uint32_t)(width - m));
               if (k == 0u) {
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     dst->a[w] = lv->a[w] & wm;
                     if (is_4s) dst->b[w] = lv->b[w] & wm;
                  }
               }
               else {
                  uint64_t lbuf[16], hbuf[16];
                  uint64_t *lo = nw <= 16u ? lbuf : xcalloc_array(nw, sizeof(uint64_t));
                  uint64_t *hi = nw <= 16u ? hbuf : xcalloc_array(nw, sizeof(uint64_t));
                  interp_shift_plane(lv->a, width, nw, k, false, 0, 0, lo);
                  interp_shift_plane(lv->a, width, nw, width - k, false, 1, 0, hi);
                  for (uint32_t w = 0; w < nw; w++)
                     dst->a[w] = (lo[w] | hi[w]) & core_bc_word_mask(width, w);
                  if (is_4s) {
                     interp_shift_plane(lv->b, width, nw, k, false, 0, 0, lo);
                     interp_shift_plane(lv->b, width, nw, width - k, false, 1, 0, hi);
                     for (uint32_t w = 0; w < nw; w++)
                        dst->b[w] = (lo[w] | hi[w]) & core_bc_word_mask(width, w);
                  }
                  if (nw > 16u) { free(lo); free(hi); }
               }
            }
            break;

         case CBC_SHIFT_C:
            {
               const bc_val_t *lv = &regs[in->a];
               const int dir = in->subkind;
               const uint32_t mb = (width - 1u) & 63u;
               const uint64_t fa = (dir == 2) ? (0u - ((lv->a[nw - 1u] >> mb) & 1u)) : 0u;
               interp_shift_plane(lv->a, width, nw, in->b, in->c != 0, dir, fa, dst->a);
               if (!is_4s) dst->is_x = lv->is_x;
               else {
                  const uint64_t fb = (dir == 2) ? (0u - ((lv->b[nw - 1u] >> mb) & 1u)) : 0u;
                  interp_shift_plane(lv->b, width, nw, in->b, in->c != 0, dir, fb, dst->b);
               }
            }
            break;

         case CBC_SHL:
         case CBC_SHR:
         case CBC_ASHR:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const int dir = in->op == CBC_SHL ? 0 : (in->op == CBC_SHR ? 1 : 2);
               uint64_t hi = 0;
               for (uint32_t i = 1; i < rv->nw; i++) hi |= rv->a[i];
               const uint32_t mb = (width - 1u) & 63u;
               const uint64_t fa = (dir == 2) ? (0u - ((lv->a[nw - 1u] >> mb) & 1u)) : 0u;
               interp_shift_plane(lv->a, width, nw, rv->a[0], hi != 0, dir, fa, dst->a);
               if (!is_4s) dst->is_x = lv->is_x | rv->is_x;
               else {
                  const bool ru = interp_or_b(rv, true) != 0;
                  if (ru) {
                     for (uint32_t w = 0; w < nw; w++) {
                        const uint64_t wm = core_bc_word_mask(width, w);
                        dst->a[w] = wm; dst->b[w] = wm;
                     }
                  }
                  else {
                     const uint64_t fb = (dir == 2) ? (0u - ((lv->b[nw - 1u] >> mb) & 1u)) : 0u;
                     interp_shift_plane(lv->b, width, nw, rv->a[0], hi != 0, dir, fb, dst->b);
                  }
               }
            }
            break;

         case CBC_EQ:
         case CBC_NEQ:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               if (!is_4s) {
                  uint64_t d = 0;
                  for (uint32_t w = 0; w < lv->nw; w++) d |= lv->a[w] ^ rv->a[w];
                  dst->a[0] = (in->op == CBC_EQ) ? (d == 0) : (d != 0);
                  dst->is_x = lv->is_x | rv->is_x;
               }
               else {
                  uint64_t unk = 0, kd = 0;
                  for (uint32_t w = 0; w < lv->nw; w++) {
                     uint64_t uw = lv->b[w] | rv->b[w];
                     unk |= uw;
                     kd |= (lv->a[w] ^ rv->a[w]) & ~uw;
                  }
                  if (unk != 0 && (in->flags & CBC_F_IEEE_WARN))
                     any_ieee_warn = 1;
                  dst->a[0] = (in->op == CBC_EQ) ? (kd == 0) : ((kd | unk) != 0);
                  dst->b[0] = (kd == 0 && unk != 0) ? 1u : 0u;
               }
            }
            break;

         case CBC_CEQ:
         case CBC_CNEQ:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               if (!is_4s) {
                  const bool l_cx = (in->extra & 1u) != 0;
                  const bool r_cx = (in->extra & 2u) != 0;
                  if ((l_cx && (in->flags & CBC_F_RHS_2S)) || (r_cx && (in->flags & CBC_F_LHS_2S))) {
                     dst->a[0] = (in->op == CBC_CEQ) ? 0u : 1u;
                     dst->is_x = 0;
                     break;
                  }
                  if (l_cx != r_cx) {
                     dst->a[0] = (in->op == CBC_CEQ) ? 0u : 1u;
                     dst->is_x = l_cx ? rv->is_x : lv->is_x;
                     dst->is_2s = 1;
                     break;
                  }
                  uint64_t d = 0;
                  for (uint32_t w = 0; w < lv->nw; w++) d |= lv->a[w] ^ rv->a[w];
                  dst->a[0] = (in->op == CBC_CEQ) ? (d == 0) : (d != 0);
                  dst->is_x = lv->is_x | rv->is_x;
               }
               else {
                  uint64_t d = 0;
                  for (uint32_t w = 0; w < lv->nw; w++)
                     d |= (lv->a[w] ^ rv->a[w]) | (lv->b[w] ^ rv->b[w]);
                  dst->a[0] = (in->op == CBC_CEQ) ? (d == 0) : (d != 0);
                  dst->b[0] = 0;
               }
               dst->is_2s = 1;
            }
            break;

         case CBC_LT:
         case CBC_LE:
         case CBC_GT:
         case CBC_GE:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               const bool cmp = interp_cmp((core_bc_op_t)in->op, lv->a, rv->a,
                                           lv->width, lv->nw, (in->flags & CBC_F_SIGNED) != 0);
               if (!is_4s) {
                  dst->a[0] = cmp ? 1u : 0u;
                  dst->is_x = lv->is_x | rv->is_x;
               }
               else {
                  const bool u = (interp_or_b(lv, true) | interp_or_b(rv, true)) != 0;
                  if (u && (in->flags & CBC_F_IEEE_WARN))
                     any_ieee_warn = 1;
                  dst->a[0] = (u || cmp) ? 1u : 0u;
                  dst->b[0] = u ? 1u : 0u;
               }
            }
            break;

         case CBC_LAND:
         case CBC_LOR:
            {
               const bc_val_t *lv = &regs[in->a], *rv = &regs[in->b];
               if (!is_4s) {
                  const bool lt = interp_or_a(lv) != 0, rt = interp_or_a(rv) != 0;
                  dst->a[0] = (in->op == CBC_LAND) ? (lt && rt) : (lt || rt);
                  dst->is_x = lv->is_x | rv->is_x;
               }
               else {
                  const bool d1l = interp_def1(lv, true), d1r = interp_def1(rv, true);
                  const bool d0l = interp_def0(lv, true), d0r = interp_def0(rv, true);
                  const bool is_t = (in->op == CBC_LAND) ? (d1l && d1r) : (d1l || d1r);
                  const bool is_f = (in->op == CBC_LAND) ? (d0l || d0r) : (d0l && d0r);
                  dst->a[0] = !is_f ? 1u : 0u;
                  dst->b[0] = (!is_t && !is_f) ? 1u : 0u;
               }
            }
            break;

         case CBC_MUX_IF:
            {
               const bc_val_t *cv = &regs[in->a], *tv = &regs[in->b], *fv = &regs[in->c];
               const bool cond = interp_def1(cv, is_4s);
               dst->is_2s = (tv->is_2s && fv->is_2s) || (in->flags & CBC_F_IS_2S);
               for (uint32_t w = 0; w < nw; w++) {
                  dst->a[w] = cond ? tv->a[w] : fv->a[w];
                  if (is_4s) dst->b[w] = dst->is_2s ? 0 : (cond ? tv->b[w] : fv->b[w]);
               }
               if (!is_4s) dst->is_x = cv->is_x | (cond ? tv->is_x : fv->is_x);
            }
            break;

         case CBC_TERNARY:
            {
               const bc_val_t *cv = &regs[in->a], *tv = &regs[in->b], *fv = &regs[in->c];
               if (!is_4s) {
                  const bool cond = interp_or_a(cv) != 0;
                  for (uint32_t w = 0; w < nw; w++)
                     dst->a[w] = cond ? tv->a[w] : fv->a[w];
                  dst->is_x = cv->is_x | (cond ? tv->is_x : fv->is_x);
               }
               else if (cv->is_2s) {
                  const bool cond = interp_or_a(cv) != 0;
                  dst->is_2s = (tv->is_2s && fv->is_2s) || (in->flags & CBC_F_IS_2S);
                  for (uint32_t w = 0; w < nw; w++) {
                     dst->a[w] = cond ? tv->a[w] : fv->a[w];
                     dst->b[w] = dst->is_2s ? 0 : (cond ? tv->b[w] : fv->b[w]);
                  }
               }
               else {
                  const bool is_t = interp_def1(cv, true), is_f = interp_def0(cv, true);
                  for (uint32_t w = 0; w < nw; w++) {
                     if (is_t) { dst->a[w] = tv->a[w]; dst->b[w] = tv->b[w]; }
                     else if (is_f) { dst->a[w] = fv->a[w]; dst->b[w] = fv->b[w]; }
                     else {
                        uint64_t mb = tv->b[w] | fv->b[w] | (tv->a[w] ^ fv->a[w]);
                        dst->a[w] = tv->a[w] | mb;
                        dst->b[w] = mb;
                     }
                  }
               }
            }
            break;

         case CBC_CASE_MATCH:
            {
               const bc_val_t *sv = &regs[in->a];
               const uint8_t ck = in->subkind;
               if (!is_4s && (in->flags & CBC_F_PAT_CONST)) {
                  const uint64_t *pa = u64p + in->b;
                  const uint64_t *pb = pa + sv->nw;
                  uint64_t diff = 0;
                  bool imp = false;
                  for (uint32_t w = 0; w < sv->nw; w++) {
                     uint64_t cm = core_bc_word_mask(sv->width, w);
                     if (ck == CORE_CK_NORMAL) { if (pb[w] != 0) { imp = true; break; } }
                     else if (ck == CORE_CK_Z) {
                        if ((pa[w] & pb[w]) != 0) { imp = true; break; }
                        cm &= ~(~pa[w] & pb[w]);
                     }
                     else cm &= ~pb[w];
                     if (cm != 0) diff |= (sv->a[w] ^ (pa[w] & cm)) & cm;
                  }
                  dst->a[0] = (!imp && diff == 0) ? 1u : 0u;
                  dst->is_x = sv->is_x;
               }
               else if (!is_4s) {
                  const bc_val_t *pv = &regs[in->b];
                  uint64_t diff = 0;
                  for (uint32_t w = 0; w < sv->nw; w++) diff |= sv->a[w] ^ pv->a[w];
                  dst->a[0] = (diff == 0) ? 1u : 0u;
                  dst->is_x = sv->is_x | pv->is_x;
               }
               else {
                  const uint64_t *pa, *pb;
                  if (in->flags & CBC_F_PAT_CONST) {
                     pa = u64p + in->b;
                     pb = pa + sv->nw;
                  }
                  else {
                     pa = regs[in->b].a;
                     pb = regs[in->b].b;
                  }
                  uint64_t diff = 0;
                  for (uint32_t w = 0; w < sv->nw; w++) {
                     const uint64_t wm = core_bc_word_mask(sv->width, w);
                     if (ck == CORE_CK_NORMAL)
                        diff |= (sv->a[w] ^ pa[w]) | (sv->b[w] ^ pb[w]);
                     else if (ck == CORE_CK_Z) {
                        uint64_t zs = ~sv->a[w] & sv->b[w];
                        uint64_t zp = ~pa[w] & pb[w];
                        uint64_t cmp = ~(zs | zp) & wm;
                        diff |= ((sv->a[w] ^ pa[w]) | (sv->b[w] ^ pb[w])) & cmp;
                     }
                     else {
                        uint64_t cmp = ~(sv->b[w] | pb[w]) & wm;
                        diff |= (sv->a[w] ^ pa[w]) & cmp;
                     }
                  }
                  dst->a[0] = (diff == 0) ? 1u : 0u;
                  dst->b[0] = 0;
               }
               dst->is_2s = 1;
            }
            break;

         case CBC_CASE_SEL:
            {
               const uint32_t *args = u32p + in->a;
               const uint32_t narms = in->b;
               const bc_val_t *defv = &regs[args[0]];
               for (uint32_t w = 0; w < nw; w++) {
                  dst->a[w] = defv->a[w];
                  if (is_4s) dst->b[w] = defv->b[w];
               }
               dst->is_x = defv->is_x;
               for (int a = (int)narms - 1; a >= 0; a--) {
                  const bc_val_t *pr = &regs[args[1u + 2u * a]];
                  const bc_val_t *va = &regs[args[2u + 2u * a]];
                  const bool pt = interp_def1(pr, is_4s);
                  if (pt) {
                     for (uint32_t w = 0; w < nw; w++) {
                        dst->a[w] = va->a[w];
                        if (is_4s) dst->b[w] = va->b[w];
                     }
                     if (!is_4s) dst->is_x = va->is_x;
                  }
                  if (!is_4s) dst->is_x |= pr->is_x;
               }
            }
            break;

         case CBC_CASE_ARM_PREDS:
            {
               const uint32_t *args = u32p + in->a;
               const uint32_t np = in->b;
               uint64_t idx = np;
               uint8_t ix = 0;
               for (int a = (int)np - 1; a >= 0; a--) {
                  const bc_val_t *pr = &regs[args[a]];
                  if (interp_def1(pr, is_4s)) idx = (uint64_t)a;
                  if (!is_4s) ix |= pr->is_x;
               }
               dst->a[0] = idx;
               if (is_4s) dst->b[0] = 0;
               dst->is_x = ix;
               dst->is_2s = 1;
            }
            break;

         case CBC_CASE_ARM_PAT:
            {
               const bc_val_t *sv = &regs[in->a];
               const uint32_t *meta = u32p + in->c;
               const uint32_t sel_width = meta[0];
               const uint32_t narms = meta[1];
               const uint8_t ck = in->extra;
               const bool any_pat_b = (in->flags & CBC_F_ANY_PAT_B) != 0;
               const uint64_t *masks = u64p + in->b;
               const uint64_t *vals  = masks + narms;
               const uint64_t *pa    = vals + narms;
               const uint64_t *pb    = pa + narms;
               const uint64_t *rom   = pb + narms;
               const uint64_t wm = core_bc_word_mask(sel_width, 0);

               if (in->subkind == CORE_BC_ARM_PAT_ROM && sel_width <= 10u) {
                  const uint64_t sa = sv->a[0] & wm;
                  if (!is_4s || sv->b[0] == 0) {
                     dst->a[0] = rom[sa];
                     dst->is_x = sv->is_x;
                  }
                  else if (ck == CORE_CK_NORMAL && !any_pat_b) {
                     dst->a[0] = narms;
                  }
                  else {
                     dst->a[0] = interp_pat_match_loop_4s(
                        sv->a[0], sv->b[0], sel_width, ck, pa, pb, narms);
                  }
               }
               else {
                  if (!is_4s || sv->b[0] == 0) {
                     dst->a[0] = interp_pat_match_loop_2s(sv->a[0], masks, vals, narms);
                     dst->is_x = sv->is_x;
                  }
                  else {
                     dst->a[0] = interp_pat_match_loop_4s(
                        sv->a[0], sv->b[0], sel_width, ck, pa, pb, narms);
                  }
               }
               if (is_4s) dst->b[0] = 0;
               dst->is_2s = 1;
            }
            break;

         case CBC_CONST_LUT:
            {
               const bc_val_t *iv = &regs[in->a];
               const uint32_t *meta = u32p + in->b;
               const uint32_t nent = meta[0];
               const uint64_t *ta_base = u64p + meta[1];
               const bool l2s = (in->flags & CBC_F_IS_2S) != 0;
               const uint64_t *tb_base = l2s ? NULL : (u64p + meta[2]);
               const uint64_t idx = iv->a[0];
               uint64_t any_b = 0;
               for (uint32_t w = 0; w < nw; w++) {
                  dst->a[w] = ta_base[(size_t)w * nent + idx];
                  const uint64_t bv = l2s ? 0 : tb_base[(size_t)w * nent + idx];
                  if (is_4s) dst->b[w] = bv;
                  any_b |= bv;
               }
               dst->is_2s = l2s ? 1u : 0u;
               if (!is_4s) dst->is_x = iv->is_x | (any_b != 0);
            }
            break;

         case CBC_EXTRACT:
            {
               const bc_val_t *sv = &regs[in->a];
               const uint32_t lo = in->b;
               const bool oob = (lo + width > sv->width);
               dst->is_x = (!is_4s && !two_state_reg && oob) ? 1u : sv->is_x;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint32_t sb = lo + w * 64u;
                  const uint32_t sw = sb / 64u, bo = sb & 63u;
                  const uint64_t wm = core_bc_word_mask(width, w);
                  uint64_t va = 0, vb = 0;
                  if (sw < sv->nw) {
                     va = (bo == 0) ? sv->a[sw] : (sv->a[sw] >> bo);
                     if (is_4s) vb = (bo == 0) ? sv->b[sw] : (sv->b[sw] >> bo);
                     if (bo != 0 && sw + 1u < sv->nw) {
                        va |= sv->a[sw + 1u] << (64u - bo);
                        if (is_4s) vb |= sv->b[sw + 1u] << (64u - bo);
                     }
                  }
                  if (is_4s && !two_state_reg && sb + 64u > sv->width) {
                     uint64_t om = wm;
                     if (sb < sv->width) om = wm & ~core_bc_mask64(sv->width - sb);
                     va |= om; vb |= om;
                  }
                  dst->a[w] = va & wm;
                  if (is_4s) dst->b[w] = vb & wm;
               }
            }
            break;

         case CBC_DYN_EXTRACT:
            {
               const bc_val_t *sv = &regs[in->a], *iv = &regs[in->b];
               const bool oob_zero = two_state_reg || (in->flags & CBC_F_OOB_ZERO) != 0;
               const bool nonneg   = (in->flags & CBC_F_IDX_NONNEG) != 0;
               const bool full_ok_static = (in->flags & CBC_F_IDX_FULL_OK) != 0;

               const uint64_t s_idx = nonneg ? iv->a[0]
                  : ((iv->width < 64u) ? interp_sext64(iv->a[0], iv->width) : iv->a[0]);
               const bool is_neg = !nonneg && ((s_idx >> 63) != 0);
               bool hi_ok = true;
               if (!nonneg && iv->nw > 1) {
                  for (uint32_t i = 1; i < iv->nw; i++) {
                     const uint64_t exp = is_neg ? core_bc_word_mask(iv->width, i) : 0;
                     if (iv->a[i] != exp) { hi_ok = false; break; }
                  }
               }
               const uint64_t neg_idx = 0u - s_idx;
               const bool pos_ok = full_ok_static || (hi_ok && !is_neg && s_idx < sv->width);
               const bool neg_ok = !nonneg && hi_ok && is_neg && neg_idx < width;

               if (!is_4s) {
                  if (!oob_zero) {
                     const bool full_ok = full_ok_static
                        || (hi_ok && !is_neg && sv->width >= width
                            && s_idx < (uint64_t)(sv->width - width + 1u));
                     if (sv->is_x || iv->is_x || !full_ok) { ret = 1; goto done; }
                     uint64_t stk_sh[16];
                     uint64_t *sh = sv->nw <= 16u ? stk_sh : xmalloc_array(sv->nw, sizeof(uint64_t));
                     interp_shift_plane(sv->a, sv->width, sv->nw, s_idx, false, 1, 0, sh);
                     for (uint32_t w = 0; w < nw; w++)
                        dst->a[w] = (w < sv->nw ? sh[w] : 0) & core_bc_word_mask(width, w);
                     if (sh != stk_sh) free(sh);
                     break;
                  }
                  if (sv->is_x || iv->is_x) { ret = 1; goto done; }
                  if (pos_ok) {
                     uint64_t stk_sh[16];
                     uint64_t *sh = sv->nw <= 16u ? stk_sh : xmalloc_array(sv->nw, sizeof(uint64_t));
                     interp_shift_plane(sv->a, sv->width, sv->nw, s_idx, false, 1, 0, sh);
                     for (uint32_t w = 0; w < nw; w++)
                        dst->a[w] = (w < sv->nw ? sh[w] : 0) & core_bc_word_mask(width, w);
                     if (sh != stk_sh) free(sh);
                  }
                  else if (neg_ok) {
                     uint64_t stk_ns[32];
                     uint64_t *nbuf = nw * 2u <= 32u ? stk_ns : xmalloc_array(nw * 2u, sizeof(uint64_t));
                     uint64_t *nsrc = nbuf, *nsh = nbuf + nw;
                     for (uint32_t w = 0; w < nw; w++) nsrc[w] = w < sv->nw ? sv->a[w] : 0;
                     interp_shift_plane(nsrc, width, nw, neg_idx, false, 0, 0, nsh);
                     for (uint32_t w = 0; w < nw; w++)
                        dst->a[w] = nsh[w] & core_bc_word_mask(width, w);
                     if (nbuf != stk_ns) free(nbuf);
                  }
                  else {
                     for (uint32_t w = 0; w < nw; w++) dst->a[w] = 0;
                  }
                  break;
               }

               const bool idx_def = (interp_or_b(iv, true) == 0);
               if (is_vhdl && !oob_zero && idx_def) {
                  const bool full_ok = full_ok_static
                     || (hi_ok && !is_neg && sv->width >= width
                         && s_idx < (uint64_t)(sv->width - width + 1u));
                  if (!full_ok)
                     any_vhdl_trap = 1;
               }
               if (idx_def && pos_ok) {
                  uint64_t stk_sh[32];
                  uint64_t *sbuf = sv->nw * 2u <= 32u ? stk_sh : xmalloc_array(sv->nw * 2u, sizeof(uint64_t));
                  uint64_t *sha = sbuf, *shb = sbuf + sv->nw;
                  interp_shift_plane(sv->a, sv->width, sv->nw, s_idx, false, 1, 0, sha);
                  interp_shift_plane(sv->b, sv->width, sv->nw, s_idx, false, 1, 0, shb);
                  const uint64_t rem_bits = (uint64_t)sv->width - s_idx;
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     uint64_t pva = (w < sv->nw ? sha[w] : 0) & wm;
                     uint64_t pvb = (w < sv->nw ? shb[w] : 0) & wm;
                     if (!oob_zero && !full_ok_static) {
                        const uint32_t base_b = w * 64u;
                        if (base_b >= rem_bits) { pva |= wm; pvb |= wm; }
                        else if (base_b + 63u >= rem_bits) {
                           uint64_t pm = (UINT64_MAX << (rem_bits - base_b)) & wm;
                           pva |= pm; pvb |= pm;
                        }
                     }
                     dst->a[w] = pva;
                     dst->b[w] = pvb;
                  }
                  if (sbuf != stk_sh) free(sbuf);
               }
               else if (idx_def && neg_ok) {
                  uint64_t stk_ns[64];
                  uint64_t *nbuf = nw * 4u <= 64u ? stk_ns : xmalloc_array(nw * 4u, sizeof(uint64_t));
                  uint64_t *nsa = nbuf, *nsb = nbuf + nw, *na = nbuf + 2u * nw, *nb = nbuf + 3u * nw;
                  for (uint32_t w = 0; w < nw; w++) {
                     nsa[w] = w < sv->nw ? sv->a[w] : 0;
                     nsb[w] = w < sv->nw ? sv->b[w] : 0;
                  }
                  interp_shift_plane(nsa, width, nw, neg_idx, false, 0, 0, na);
                  interp_shift_plane(nsb, width, nw, neg_idx, false, 0, 0, nb);
                  const uint64_t hi_lim = neg_idx + (uint64_t)sv->width;
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t wm = core_bc_word_mask(width, w);
                     uint64_t nva = na[w] & wm, nvb = nb[w] & wm;
                     if (!oob_zero) {
                        const uint32_t base_b = w * 64u;
                        uint64_t lo_oob = 0, hi_oob = 0;
                        if (base_b < neg_idx) {
                           if (base_b + 63u < neg_idx) lo_oob = wm;
                           else lo_oob = ((UINT64_C(1) << (neg_idx - base_b)) - 1u) & wm;
                        }
                        if (base_b >= hi_lim) hi_oob = wm;
                        else if (base_b + 63u >= hi_lim)
                           hi_oob = (UINT64_MAX << (hi_lim - base_b)) & wm;
                        nva |= lo_oob | hi_oob;
                        nvb |= lo_oob | hi_oob;
                     }
                     dst->a[w] = nva;
                     dst->b[w] = nvb;
                  }
                  if (nbuf != stk_ns) free(nbuf);
               }
               else {
                  for (uint32_t w = 0; w < nw; w++) {
                     const uint64_t inv_v = oob_zero ? 0 : core_bc_word_mask(width, w);
                     dst->a[w] = inv_v;
                     dst->b[w] = inv_v;
                  }
               }
            }
            break;

         case CBC_CONCAT:
            {
               const uint32_t *args = u32p + in->a;
               const uint32_t nargs = in->b;
               for (uint32_t w = 0; w < nw; w++) {
                  dst->a[w] = 0;
                  if (is_4s) dst->b[w] = 0;
               }
               uint8_t ix = 0;
               uint32_t bit_pos = 0;
               for (int k = (int)nargs - 1; k >= 0; k--) {
                  const bc_val_t *ev = &regs[args[k]];
                  ix |= ev->is_x;
                  const uint32_t dw = bit_pos / 64u, db = bit_pos & 63u;
                  for (uint32_t j = 0; j < ev->nw && dw + j < nw; j++) {
                     dst->a[dw + j] |= (db == 0) ? ev->a[j] : (ev->a[j] << db);
                     if (is_4s)
                        dst->b[dw + j] |= (db == 0) ? ev->b[j] : (ev->b[j] << db);
                     if (db != 0 && dw + j + 1u < nw && j * 64u + (64u - db) < ev->width) {
                        dst->a[dw + j + 1u] |= ev->a[j] >> (64u - db);
                        if (is_4s) dst->b[dw + j + 1u] |= ev->b[j] >> (64u - db);
                     }
                  }
                  bit_pos += ev->width;
               }
               dst->a[nw - 1u] &= core_bc_word_mask(width, nw - 1u);
               if (is_4s) dst->b[nw - 1u] &= core_bc_word_mask(width, nw - 1u);
               dst->is_x = ix;
            }
            break;

         case CBC_PART_INSERT:
            {
               const bc_val_t *bv = &regs[in->a], *vv = &regs[in->b];
               const uint32_t *meta = u32p + in->c;
               const uint32_t lo = meta[0], ins_w = meta[1];
               dst->is_x = bv->is_x | vv->is_x;
               for (uint32_t w = 0; w < nw; w++) {
                  const uint32_t w_lo = w * 64u, w_hi = w_lo + 64u;
                  if (lo + ins_w <= w_lo || lo >= w_hi) {
                     dst->a[w] = bv->a[w];
                     if (is_4s) dst->b[w] = bv->b[w];
                     continue;
                  }
                  const uint32_t ov_lo = MAX(lo, w_lo), ov_hi = MIN(lo + ins_w, w_hi);
                  const uint32_t ov_bits = ov_hi - ov_lo, dst_sh = ov_lo - w_lo;
                  const uint64_t clr_m = ~(core_bc_mask64(ov_bits) << dst_sh);
                  const uint32_t src_b = ov_lo - lo;
                  const uint32_t sw = src_b / 64u, sb = src_b & 63u;
                  uint64_t ia = (sb == 0) ? vv->a[sw] : (vv->a[sw] >> sb);
                  uint64_t ib = is_4s ? ((sb == 0) ? vv->b[sw] : (vv->b[sw] >> sb)) : 0;
                  if (sb != 0 && sw + 1u < vv->nw && (64u - sb) < ov_bits) {
                     ia |= vv->a[sw + 1u] << (64u - sb);
                     if (is_4s) ib |= vv->b[sw + 1u] << (64u - sb);
                  }
                  ia = (ia & core_bc_mask64(ov_bits)) << dst_sh;
                  dst->a[w] = ((bv->a[w] & clr_m) | ia) & core_bc_word_mask(width, w);
                  if (is_4s) {
                     ib = (ib & core_bc_mask64(ov_bits)) << dst_sh;
                     dst->b[w] = ((bv->b[w] & clr_m) | ib) & core_bc_word_mask(width, w);
                  }
               }
            }
            break;

         case CBC_DYN_INSERT:
            {
               const bc_val_t *bv = &regs[in->a], *iv = &regs[in->b];
               const uint32_t *meta = u32p + in->c;
               const bc_val_t *vv = &regs[meta[0]];
               const uint32_t ins_w = meta[1];
               const bool nonneg = (in->flags & CBC_F_IDX_NONNEG) != 0;
               const uint64_t s_idx = nonneg ? iv->a[0]
                  : ((iv->width < 64u) ? interp_sext64(iv->a[0], iv->width) : iv->a[0]);
               const bool is_neg = !nonneg && ((s_idx >> 63) != 0);
               bool hi_ok = true;
               if (!nonneg && iv->nw > 1) {
                  for (uint32_t i = 1; i < iv->nw; i++) {
                     const uint64_t exp = is_neg ? core_bc_word_mask(iv->width, i) : 0;
                     if (iv->a[i] != exp) { hi_ok = false; break; }
                  }
               }
               const uint64_t neg_idx = 0u - s_idx;
               const bool idx_def = !is_4s || (interp_or_b(iv, true) == 0);
               const bool pos_ok = idx_def && hi_ok && !is_neg && s_idx < width;
               const bool neg_ok = !nonneg && idx_def && hi_ok && is_neg && neg_idx < ins_w;
               if (is_4s && is_vhdl && idx_def && !(pos_ok || neg_ok))
                  any_vhdl_trap = 1;

               const uint32_t sw = MAX(width, ins_w);
               const uint32_t snw = core_bc_nwords(sw);
               uint64_t stk_di[64];
               uint64_t *dbuf = snw * 6u <= 64u ? stk_di : xmalloc_array(snw * 6u, sizeof(uint64_t));
               uint64_t *m_src = dbuf, *va_src = dbuf + snw, *vb_src = dbuf + 2u * snw;
               uint64_t *m_sh = dbuf + 3u * snw, *va_sh = dbuf + 4u * snw, *vb_sh = dbuf + 5u * snw;
               for (uint32_t i = 0; i < snw; i++) {
                  const uint32_t lo_b = i * 64u;
                  uint64_t im = lo_b < ins_w ? ((ins_w - lo_b >= 64u) ? UINT64_MAX : core_bc_mask64(ins_w - lo_b)) : 0;
                  m_src[i] = im;
                  va_src[i] = i < vv->nw ? (vv->a[i] & im) : 0;
                  if (is_4s) vb_src[i] = i < vv->nw ? (vv->b[i] & im) : 0;
               }
               if (pos_ok) {
                  interp_shift_plane(m_src, width, nw, s_idx, false, 0, 0, m_sh);
                  interp_shift_plane(va_src, width, nw, s_idx, false, 0, 0, va_sh);
                  if (is_4s) interp_shift_plane(vb_src, width, nw, s_idx, false, 0, 0, vb_sh);
               }
               else if (neg_ok) {
                  interp_shift_plane(m_src, sw, snw, neg_idx, false, 1, 0, m_sh);
                  interp_shift_plane(va_src, sw, snw, neg_idx, false, 1, 0, va_sh);
                  if (is_4s) interp_shift_plane(vb_src, sw, snw, neg_idx, false, 1, 0, vb_sh);
               }
               else {
                  memset(m_sh, 0, nw * sizeof(uint64_t));
                  memset(va_sh, 0, nw * sizeof(uint64_t));
                  if (is_4s) memset(vb_sh, 0, nw * sizeof(uint64_t));
               }
               if (!is_4s) dst->is_x = bv->is_x | vv->is_x | iv->is_x;
               for (uint32_t i = 0; i < nw; i++) {
                  const uint64_t wm = core_bc_word_mask(width, i);
                  const uint64_t m = m_sh[i] & wm;
                  dst->a[i] = ((bv->a[i] & ~m) | (va_sh[i] & m)) & wm;
                  if (is_4s) dst->b[i] = ((bv->b[i] & ~m) | (vb_sh[i] & m)) & wm;
               }
               if (dbuf != stk_di) free(dbuf);
            }
            break;

         default:
            fatal_trace("core_bc_interp: unexpected op %u", in->op);
         }
      }

      if (is_scc) {
         // Check _2s bail before mutating any state or scc_cur!
         if (!is_4s) {
            for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
               const uint32_t r = scc_outs[k].reg;
               if (r != CORE_BC_NO_REG && regs[r].is_x) { ret = 1; goto done; }
            }
         }
         uint64_t conv_diff = 0;
         for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
            const core_bc_scc_out_t *so = &scc_outs[k];
            const bc_val_t *sv = &regs[so->reg];
            const uint32_t nw = core_bc_nwords(so->width);
            const bool c2s = is_4s && (so->flags & CBC_SCC_OUT_COERCE_2S) != 0;
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t wm = core_bc_word_mask(so->width, w);
               const uint64_t na = (c2s ? (sv->a[w] & ~sv->b[w]) : sv->a[w]) & wm;
               const uint64_t nb = is_4s ? (c2s ? 0 : (sv->b[w] & wm)) : 0;
               if (so->flags & CBC_SCC_OUT_CONV) {
                  conv_diff |= scc_cur_a[k][w] ^ na;
                  if (is_4s) conv_diff |= scc_cur_b[k][w] ^ nb;
               }
               scc_cur_a[k][w] = na;
               if (is_4s) scc_cur_b[k][w] = nb;
            }
         }
         if (conv_diff == 0)
            break;
      }
   }

   if (is_scc) {
      // Commit converged SCC outputs once and compute external change/wdirty!
      for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
         const core_bc_scc_out_t *so = &scc_outs[k];
         const uint32_t sl = interp_slot(sh, smap, so->slot);
         const uint32_t nw = core_bc_nwords(so->width);
         const bool pub = wdirty && ((sh->flags & CBC_SHAPE_WDIRTY_ALL)
                                     || (so->flags & CBC_SCC_OUT_WDIRTY));
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t na = scc_cur_a[k][w];
            uint64_t wd = scc_init_a[k][w] ^ na;
            any_chg |= wd;
            state_a[sl + w] = na;
            if (is_4s) {
               const uint64_t nb = scc_cur_b[k][w];
               const uint64_t xb = scc_init_b[k][w] ^ nb;
               any_b_chg |= xb & nb;
               any_chg |= xb;
               wd |= xb;
               state_b[sl + w] = nb;
               any_out_b |= nb;
               if (is_vhdl)
                  any_out_u |= (~na & nb);
            }
            if (pub)
               interp_wdirty_mark(wdirty_bmap, wdirty_list, sl + w, wd);
         }
      }
   }

   if (is_mw) {
      ret = (int64_t)mw_en_mask;
   }
   else if (!is_4s) {
      if (is_ff && ff_always_chg)
         ret = 2;
      else if (track_changed && n_chg_groups > 0) {
         uint64_t mask = 0;
         for (uint32_t g = 0; g < n_chg_groups; g++)
            if (chg_grp[g] != 0) mask |= UINT64_C(1) << (3u + g);
         if (mask != 0) mask |= 2u;
         ret = (int64_t)mask;
      }
      else if (track_changed)
         ret = (any_chg != 0) ? 2 : 0;
      else
         ret = 0;
   }
   else {
      if (track_changed && n_chg_groups > 0) {
         uint64_t mask = 0;
         for (uint32_t g = 0; g < n_chg_groups; g++)
            if (chg_grp[g] != 0) mask |= UINT64_C(1) << (3u + g);
         if (mask != 0) mask |= 2u;
         if (any_out_b != 0) mask |= 1u;
         if (any_b_chg != 0) mask |= 4u;
         ret = (int64_t)mask;
      }
      else {
         ret = (any_out_b != 0) ? 1 : 0;
         if (track_changed) {
            if (any_chg != 0) ret += 2;
            if (any_b_chg != 0) ret += 4;
         }
      }
   }
   if (is_vhdl) {
      uint64_t extra = 0;
      if (is_4s) {
         if (any_out_u != 0) extra |= (uint64_t)CBC_RET_OUT_U;
         if (any_vhdl_trap != 0) extra |= (uint64_t)CBC_RET_VHDL_TRAP;
      }
      if (any_ieee_warn != 0) extra |= (uint64_t)CBC_RET_IEEE_WARN;
      ret = (int64_t)((uint64_t)ret | extra);
   }

 done:
   if (regs != stk_regs) free(regs);
   if (wbuf != stk_words) free(wbuf);
   if (scc_w != stk_scc) free(scc_w);
   if (scc_ptrs_buf != stk_scc_ptr) free(scc_ptrs_buf);
   return ret;
}

////////////////////////////////////////////////////////////////////////////////
// Region -> core_bc Serializer (with Shape Dedup & Part B Rank 4 Wins)

typedef struct {
   uint32_t *keys;
   uint32_t *vals;
   uint64_t *rkeys;
   uint32_t *rvals;
   uint32_t  rcap;
   uint32_t  rn;
   A(uint32_t) smap_vals;
} bc_smap_t;

typedef struct {
   const core_region_t *r;
   const core_sched_t  *s;
   core_bc_buf_t       *out;

   bool                 use_smap;
   bool                 wave_dirty;
   const uint8_t       *slot_is_pub;
   bc_smap_t            sm;

   // Generation-stamped vertex/net -> virtual reg caches
   uint32_t            *vreg;
   uint32_t            *vgen;
   uint8_t             *v2s;
   uint32_t            *nreg;
   uint32_t            *ngen;
   uint8_t             *n2s;
   uint32_t             cur_gen;

   // SCC feedback slot -> scc_out index map
   int32_t             *scc_slot_to_out;
   uint32_t             scc_slot_cap;
   bool                 in_scc;
   bool                 has_guard;

   // Guarded slots for current partition
   const uint32_t      *guarded_slots;
   uint32_t             guarded_count;

   // Current shape being built
   core_bc_buf_t        tmp;
   uint32_t             n_regs;
   uint32_t             est_irs;
} bc_emit_t;

typedef struct {
   uint8_t  digest[32];
   uint8_t  kind;
   uint16_t flags;
   uint32_t shape_idx;
} bc_dedup_ent_t;

typedef struct {
   bc_dedup_ent_t *slots;
   uint32_t        cap;
   uint32_t        count;
} bc_dedup_t;

static uint32_t bc_smap_slot(bc_emit_t *be, uint32_t bk, uint32_t off)
{
   if (!be->use_smap)
      return off;
   bc_smap_t *sm = &be->sm;
   if (sm->rn * 2u >= sm->rcap) {
      const uint32_t ncap = MAX(256u, sm->rcap * 2u);
      uint64_t *nk = xcalloc_array(ncap, sizeof(uint64_t));
      uint32_t *nv = xcalloc_array(ncap, sizeof(uint32_t));
      for (uint32_t i = 0; i < sm->rcap; i++) {
         if (sm->rvals[i] == 0) continue;
         uint32_t h = (uint32_t)(sm->rkeys[i] * UINT64_C(0x9e3779b97f4a7c15) >> 40)
            & (ncap - 1u);
         while (nv[h] != 0) h = (h + 1u) & (ncap - 1u);
         nk[h] = sm->rkeys[i];
         nv[h] = sm->rvals[i];
      }
      free(sm->rkeys);
      free(sm->rvals);
      sm->rkeys = nk;
      sm->rvals = nv;
      sm->rcap = ncap;
   }
   const uint64_t key = ((uint64_t)bk << 32) | off;
   uint32_t h = (uint32_t)(key * UINT64_C(0x9e3779b97f4a7c15) >> 40) & (sm->rcap - 1u);
   while (sm->rvals[h] != 0) {
      if (sm->rkeys[h] == key)
         return sm->rvals[h] - 1u;
      h = (h + 1u) & (sm->rcap - 1u);
   }
   const uint32_t r = sm->rn++;
   sm->rkeys[h] = key;
   sm->rvals[h] = r + 1u;
   APUSH(sm->smap_vals, off);
   return r;
}

static void bc_smap_reset(bc_smap_t *sm)
{
   if (sm->rn > 0) {
      sm->rn = 0;
      memset(sm->rvals, 0, (size_t)sm->rcap * sizeof(uint32_t));
   }
   sm->smap_vals.count = 0;
}

static inline uint32_t bc_alloc_reg(bc_emit_t *be)
{
   return be->n_regs++;
}

static inline bool bc_net_is_pure_comb(const core_net_t *net)
{
   return !net->is_mem
      && (net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH
                        | CORE_NET_ASTAR_UNFIRED | CORE_NET_SVA_HIST)) == 0
      && net->driver_v >= 0;
}

static int32_t bc_resolve_comb_vert(const core_region_t *r, const core_sched_t *s,
                                    int32_t vid)
{
   for (unsigned d = 0; d < 64 && vid >= 0; d++) {
      const core_vert_t *v = &(r->verts.items[vid]);
      if (v->op != CORE_OP_NET_RD || v->a < 0) break;
      const int32_t nid = v->a;
      if (s->net_in_scc[nid]) break;
      const core_net_t *net = &(r->nets.items[nid]);
      if (!bc_net_is_pure_comb(net)) break;
      vid = net->driver_v;
   }
   return vid;
}

static bool bc_slot_is_guarded(const bc_emit_t *be, uint32_t slot)
{
   if (be->guarded_count == 0) return false;
   uint32_t lo = 0, hi = be->guarded_count;
   while (lo < hi) {
      const uint32_t mid = lo + ((hi - lo) >> 1);
      if (be->guarded_slots[mid] < slot) lo = mid + 1u;
      else if (be->guarded_slots[mid] > slot) hi = mid;
      else return true;
   }
   return false;
}

// Part B Rank 4 win #5: Conservative unsigned non-negative upper-bound proof
// for DYN_EXTRACT / DYN_INSERT index vertices (peels ZEXT, MUL, ADD, SHL, AND, CONST).
static bool bc_prove_idx_bounds(const core_region_t *r, const core_sched_t *s,
                                int32_t vid, unsigned depth,
                                bool *nonneg_out, uint64_t *max_out)
{
   *nonneg_out = false;
   *max_out = UINT64_MAX;
   if (depth > 8 || vid < 0) return false;
   vid = bc_resolve_comb_vert(r, s, vid);
   if (vid < 0) return false;
   const core_vert_t *v = &(r->verts.items[vid]);
   const uint32_t w = v->width > 0 ? v->width : 1u;

   if (v->op == CORE_OP_CONST) {
      for (uint32_t i = 1; i < v->const_nwords; i++)
         if (r->const_a.items[v->const_off + i] != 0) return false;
      const uint64_t ca = r->const_a.items[v->const_off];
      if (w <= 64u && (w == 64u ? (ca >> 63) : (ca >> (w - 1u))) != 0)
         return false;
      *nonneg_out = true;
      *max_out = ca;
      return true;
   }

   if (v->op == CORE_OP_ZEXT) {
      const core_vert_t *src = &(r->verts.items[v->a]);
      const uint32_t sw = src->width;
      if (sw < w && sw < 64u) {
         bool sn = false;
         uint64_t sm = UINT64_MAX;
         if (bc_prove_idx_bounds(r, s, v->a, depth + 1, &sn, &sm)) {
            *max_out = sm;
         }
         else {
            *max_out = core_bc_mask64(sw);
         }
         *nonneg_out = true;
         return true;
      }
      return false;
   }

   if (v->op == CORE_OP_AND) {
      bool ln = false, rn = false;
      uint64_t lm = UINT64_MAX, rm = UINT64_MAX;
      bc_prove_idx_bounds(r, s, v->a, depth + 1, &ln, &lm);
      bc_prove_idx_bounds(r, s, v->b, depth + 1, &rn, &rm);
      const uint64_t m = MIN(lm, rm);
      if ((ln || rn) && w <= 64u && m < (UINT64_C(1) << MIN(w - 1u, 63u))) {
         *nonneg_out = true;
         *max_out = m;
         return true;
      }
      return false;
   }

   if (v->op == CORE_OP_MUL) {
      bool ln = false, rn = false;
      uint64_t lm = 0, rm = 0;
      if (bc_prove_idx_bounds(r, s, v->a, depth + 1, &ln, &lm)
          && bc_prove_idx_bounds(r, s, v->b, depth + 1, &rn, &rm)
          && ln && rn) {
         if (rm == 0 || lm <= UINT64_MAX / rm) {
            const uint64_t prod = lm * rm;
            if (w >= 2u && w <= 64u && prod < (UINT64_C(1) << (w - 1u))) {
               *nonneg_out = true;
               *max_out = prod;
               return true;
            }
         }
      }
      return false;
   }

   if (v->op == CORE_OP_ADD) {
      bool ln = false, rn = false;
      uint64_t lm = 0, rm = 0;
      if (bc_prove_idx_bounds(r, s, v->a, depth + 1, &ln, &lm)
          && bc_prove_idx_bounds(r, s, v->b, depth + 1, &rn, &rm)
          && ln && rn && lm <= UINT64_MAX - rm) {
         const uint64_t sum = lm + rm;
         if (w >= 2u && w <= 64u && sum < (UINT64_C(1) << (w - 1u))) {
            *nonneg_out = true;
            *max_out = sum;
            return true;
         }
      }
      return false;
   }

   if (v->op == CORE_OP_SHL) {
      bool ln = false, rn = false;
      uint64_t lm = 0, rm = 0;
      if (bc_prove_idx_bounds(r, s, v->a, depth + 1, &ln, &lm)
          && bc_prove_idx_bounds(r, s, v->b, depth + 1, &rn, &rm)
          && ln && rn && rm < 63u && lm <= (UINT64_MAX >> rm)) {
         const uint64_t shv = lm << rm;
         if (w >= 2u && w <= 64u && shv < (UINT64_C(1) << (w - 1u))) {
            *nonneg_out = true;
            *max_out = shv;
            return true;
         }
      }
      return false;
   }

   if (v->op == CORE_OP_MUX_IF || v->op == CORE_OP_TERNARY) {
      bool tn = false, fn = false;
      uint64_t tm = 0, fm = 0;
      if (bc_prove_idx_bounds(r, s, v->b, depth + 1, &tn, &tm)
          && bc_prove_idx_bounds(r, s, v->c, depth + 1, &fn, &fm)
          && tn && fn) {
         *nonneg_out = true;
         *max_out = MAX(tm, fm);
         return true;
      }
      return false;
   }

   return false;
}

static bool bc_prove_mem_pow2_inbounds(const core_region_t *r, const core_sched_t *s,
                                       const core_net_t *mem, int32_t addr_vid)
{
   if (mem->mem_lo != 0 || mem->mem_depth == 0)
      return false;
   const int32_t rv = bc_resolve_comb_vert(r, s, addr_vid);
   if (rv < 0) return false;
   const core_vert_t *av = &(r->verts.items[rv]);
   if (av->is_signed || av->width == 0 || av->width >= 64u)
      return false;
   return (UINT64_C(1) << av->width) <= mem->mem_depth;
}

static uint32_t bc_emit_load_state(bc_emit_t *be, uint32_t slot, uint32_t width,
                                   bool is_2s)
{
   const uint32_t reg = bc_alloc_reg(be);
   core_bc_ins_t in = {
      .op    = CBC_LOAD_STATE,
      .dst   = reg,
      .width = width > 0 ? width : 1u,
      .flags = (uint8_t)((is_2s ? CBC_F_IS_2S : 0)
                         | (!is_2s && bc_slot_is_guarded(be, slot) ? CBC_F_GUARDED : 0)),
   };
   if (be->in_scc && slot < be->scc_slot_cap && be->scc_slot_to_out[slot] >= 0) {
      in.flags |= CBC_F_SCC_FB;
      in.c = (uint32_t)be->scc_slot_to_out[slot];
      in.a = 0;
   }
   else {
      in.a = bc_smap_slot(be, 0, slot);
   }
   bc_push_ins(&be->tmp, &in);
   be->est_irs += 2u * core_bc_nwords(in.width);
   return reg;
}

static uint32_t bc_emit_const(bc_emit_t *be, const core_vert_t *v, bool *is_2s_out)
{
   const uint32_t nw = core_bc_nwords(v->width);
   const uint32_t off_a = be->tmp.n_u64;
   bool any_b = false;
   for (uint32_t w = 0; w < nw; w++) {
      bc_push_u64(&be->tmp, be->r->const_a.items[v->const_off + w]);
      if (be->r->const_b.items[v->const_off + w] != 0) any_b = true;
   }
   uint32_t off_b = 0;
   if (any_b) {
      off_b = be->tmp.n_u64;
      for (uint32_t w = 0; w < nw; w++)
         bc_push_u64(&be->tmp, be->r->const_b.items[v->const_off + w]);
   }
   const uint32_t reg = bc_alloc_reg(be);
   core_bc_ins_t in = {
      .op    = CBC_CONST,
      .flags = any_b ? 0 : CBC_F_CONST_2S,
      .dst   = reg,
      .width = v->width > 0 ? v->width : 1u,
      .a     = off_a,
      .b     = off_b,
   };
   bc_push_ins(&be->tmp, &in);
   be->est_irs += nw;
   if (is_2s_out) *is_2s_out = !any_b;
   return reg;
}

static uint32_t bc_get_net(bc_emit_t *be, int32_t nid, bool *is_2s_out)
{
   if (be->ngen[nid] == be->cur_gen) {
      if (is_2s_out) *is_2s_out = be->n2s[nid] != 0;
      return be->nreg[nid];
   }
   const uint32_t slot = be->s->net_slot[nid];
   assert(slot != CORE_NO_SLOT);
   const core_net_t *net = &(be->r->nets.items[nid]);
   const uint32_t r = bc_emit_load_state(be, slot, net->width, net->is_two_state);
   be->nreg[nid] = r;
   be->n2s[nid]  = net->is_two_state ? 1u : 0u;
   be->ngen[nid] = be->cur_gen;
   if (is_2s_out) *is_2s_out = net->is_two_state;
   return r;
}

static uint32_t bc_get_vert(bc_emit_t *be, int32_t vid, bool *is_2s_out)
{
   bool coerce_2s = false;
   int32_t cur = vid;
   for (unsigned d = 0; d < 64 && cur >= 0; d++) {
      const core_vert_t *cv = &(be->r->verts.items[cur]);
      if (cv->op != CORE_OP_NET_RD || cv->a < 0) break;
      const int32_t nid = cv->a;
      if (be->s->net_in_scc[nid]) break;
      const core_net_t *net = &(be->r->nets.items[nid]);
      if (net->is_two_state) coerce_2s = true;
      if (!bc_net_is_pure_comb(net)) break;
      cur = net->driver_v;
   }
   const int32_t rv = cur;
   assert(rv >= 0);

   uint32_t reg;
   bool r2s = false;
   if (be->vgen[rv] == be->cur_gen) {
      reg = be->vreg[rv];
      r2s = be->v2s[rv] != 0;
   }
   else {
      const core_vert_t *v = &(be->r->verts.items[rv]);
      if (v->op == CORE_OP_CONST) {
         reg = bc_emit_const(be, v, &r2s);
         be->vreg[rv] = reg;
         be->v2s[rv]  = r2s ? 1u : 0u;
         be->vgen[rv] = be->cur_gen;
      }
      else if (v->op == CORE_OP_NET_RD && v->a >= 0) {
         reg = bc_get_net(be, v->a, &r2s);
         be->vreg[rv] = reg;
         be->v2s[rv]  = r2s ? 1u : 0u;
         be->vgen[rv] = be->cur_gen;
      }
      else {
         const uint32_t slot = be->s->vert_slot[rv];
         assert(slot != CORE_NO_SLOT);
         r2s = v->is_two_state != 0;
         reg = bc_emit_load_state(be, slot, v->width, r2s);
         be->vreg[rv] = reg;
         be->v2s[rv]  = r2s ? 1u : 0u;
         be->vgen[rv] = be->cur_gen;
      }
   }

   if (coerce_2s && !r2s) {
      const uint32_t dst = bc_alloc_reg(be);
      core_bc_ins_t in = {
         .op    = CBC_COERCE_2S,
         .flags = CBC_F_4S_ONLY | CBC_F_IS_2S,
         .dst   = dst,
         .width = be->r->verts.items[rv].width > 0 ? be->r->verts.items[rv].width : 1u,
         .a     = reg,
         .b     = be->r->verts.items[rv].width > 0 ? be->r->verts.items[rv].width : 1u,
      };
      bc_push_ins(&be->tmp, &in);
      be->est_irs += 2u * core_bc_nwords(in.width);
      reg = dst;
      r2s = true;
   }
   if (is_2s_out) *is_2s_out = r2s;
   return reg;
}

static uint32_t bc_emit_vert(bc_emit_t *be, int32_t vid, bool *is_2s_out)
{
   const core_vert_t *v = &(be->r->verts.items[vid]);
   const uint32_t width = v->width > 0 ? v->width : 1u;
   const uint32_t nw = core_bc_nwords(width);
   bool out_2s = v->is_two_state != 0;

   switch (v->op) {
   case CORE_OP_CONST:
      return bc_emit_const(be, v, is_2s_out);

   case CORE_OP_NET_RD:
      return bc_get_net(be, v->a, is_2s_out);

   case CORE_OP_MEM_RD:
      {
         const int32_t mem_nid = v->a;
         const core_net_t *mem = &(be->r->nets.items[mem_nid]);
         const uint32_t mem_idx = be->s->mem_idx_of_net[mem_nid];
         assert(mem_idx != CORE_NO_SLOT);
         const bool oob_zero = be->r->two_state_mode
            || (v->flags & CORE_VERT_OOB_ZERO) != 0;
         const bool inv = !mem->is_two_state;
         const bool guarded = !oob_zero && inv
            && (v->flags & CORE_VERT_GUARDED_MEM_RD) != 0 && v->c >= 0;
         const uint32_t addr_r = bc_get_vert(be, v->b, NULL);
         const uint32_t guard_r = guarded ? bc_get_vert(be, v->c, NULL) : CORE_BC_NO_REG;
         const bool pow2_ok = bc_prove_mem_pow2_inbounds(be->r, be->s, mem, v->b);
         const uint32_t meta = bc_push_u32(&be->tmp, mem->mem_depth);
         bc_push_u32(&be->tmp, guard_r);

         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_MEM_RD,
            .flags = (uint8_t)((oob_zero ? CBC_F_OOB_ZERO : 0)
                               | (inv ? CBC_F_MEM_INV : 0)
                               | (pow2_ok ? CBC_F_POW2_INBOUNDS : 0)
                               | (guarded ? CBC_F_GUARDED_MEM_RD : 0)
                               | ((guarded && (v->flags & CORE_VERT_GUARD_INV)) ? CBC_F_GUARD_INV : 0)),
            .dst   = dst,
            .width = mem->width > 0 ? mem->width : 1u,
            .a     = bc_smap_slot(be, 2, mem_idx),
            .b     = addr_r,
            .c     = meta,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 14u * core_bc_nwords(in.width);
         if (is_2s_out) *is_2s_out = !inv && oob_zero;
         return dst;
      }

   case CORE_OP_COERCE_2S:
   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
   case CORE_OP_NOT:
   case CORE_OP_LNOT:
   case CORE_OP_NEG:
   case CORE_OP_ABS:
   case CORE_OP_RED_AND:
   case CORE_OP_RED_OR:
   case CORE_OP_RED_XOR:
   case CORE_OP_RED_NAND:
   case CORE_OP_RED_NOR:
   case CORE_OP_RED_XNOR:
   case CORE_OP_ZEXT:
   case CORE_OP_SEXT:
      {
         bool a2s = false;
         const uint32_t ar = bc_get_vert(be, v->a, &a2s);
         core_bc_op_t bop = CBC_NOT;
         switch (v->op) {
         case CORE_OP_COERCE_2S: bop = CBC_COERCE_2S; out_2s = true; break;
         case CORE_OP_TRI0:      bop = CBC_TRI0;      out_2s = a2s; break;
         case CORE_OP_TRI1:      bop = CBC_TRI1;      out_2s = a2s; break;
         case CORE_OP_NOT:       bop = CBC_NOT;       out_2s = a2s; break;
         case CORE_OP_LNOT:      bop = CBC_LNOT;      out_2s = a2s; break;
         case CORE_OP_NEG:       bop = CBC_NEG;       out_2s = a2s; break;
         case CORE_OP_ABS:       bop = CBC_ABS;       out_2s = a2s; break;
         case CORE_OP_RED_AND:   bop = CBC_RED_AND;   out_2s = a2s; break;
         case CORE_OP_RED_OR:    bop = CBC_RED_OR;    out_2s = a2s; break;
         case CORE_OP_RED_XOR:   bop = CBC_RED_XOR;   out_2s = a2s; break;
         case CORE_OP_RED_NAND:  bop = CBC_RED_NAND;  out_2s = a2s; break;
         case CORE_OP_RED_NOR:   bop = CBC_RED_NOR;   out_2s = a2s; break;
         case CORE_OP_RED_XNOR:  bop = CBC_RED_XNOR;  out_2s = a2s; break;
         case CORE_OP_ZEXT:      bop = CBC_ZEXT;      out_2s = a2s; break;
         case CORE_OP_SEXT:      bop = CBC_SEXT;      out_2s = a2s; break;
         default: should_not_reach_here();
         }
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = bop,
            .flags = (uint8_t)((out_2s ? CBC_F_IS_2S : 0)
                               | (((v->op == CORE_OP_COERCE_2S
                                    || v->op == CORE_OP_NEG
                                    || v->op == CORE_OP_ABS)
                                   && (v->flags & CORE_VERT_IEEE_WARN))
                                  ? CBC_F_IEEE_WARN : 0)
                               | (((v->op == CORE_OP_NOT || v->op == CORE_OP_LNOT
                                    || v->op == CORE_OP_RED_AND || v->op == CORE_OP_RED_OR
                                    || v->op == CORE_OP_RED_XOR || v->op == CORE_OP_RED_NAND
                                    || v->op == CORE_OP_RED_NOR || v->op == CORE_OP_RED_XNOR)
                                   && (v->flags & CORE_VERT_SV_4S))
                                  ? CBC_F_SV_4S : 0)),
            .dst   = dst,
            .width = width,
            .a     = ar,
            .b     = be->r->verts.items[v->a].width,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 3u * nw;
         if (is_2s_out) *is_2s_out = out_2s;
         return dst;
      }

   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
      {
         bool l2s = false, r2s = false;
         const uint32_t lr = bc_get_vert(be, v->a, &l2s);
         const int32_t rrv = bc_resolve_comb_vert(be->r, be->s, v->b);
         const core_vert_t *rvn = &(be->r->verts.items[rrv]);
         const uint8_t dir = v->op == CORE_OP_SHL ? 0 : (v->op == CORE_OP_SHR ? 1 : 2);
         if (rvn->op == CORE_OP_CONST) {
            bool rhx = false, rhi = false;
            for (uint32_t i = 0; i < rvn->const_nwords; i++) {
               if (be->r->const_b.items[rvn->const_off + i] != 0) rhx = true;
               if (i > 0 && be->r->const_a.items[rvn->const_off + i] != 0) rhi = true;
            }
            if (!rhx) {
               const uint64_t sh = rhi ? (uint64_t)width : be->r->const_a.items[rvn->const_off];
               const uint32_t dst = bc_alloc_reg(be);
               core_bc_ins_t in = {
                  .op      = CBC_SHIFT_C,
                  .subkind = dir,
                  .flags   = l2s ? CBC_F_IS_2S : 0,
                  .dst     = dst,
                  .width   = width,
                  .a       = lr,
                  .b       = sh >= width ? width : (uint32_t)sh,
                  .c       = (rhi || sh >= width) ? 1u : 0u,
               };
               bc_push_ins(&be->tmp, &in);
               be->est_irs += 3u * nw;
               if (is_2s_out) *is_2s_out = l2s;
               return dst;
            }
         }
         const uint32_t rr = bc_get_vert(be, v->b, &r2s);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = dir == 0 ? CBC_SHL : (dir == 1 ? CBC_SHR : CBC_ASHR),
            .flags = (l2s && r2s) ? CBC_F_IS_2S : 0,
            .dst   = dst,
            .width = width,
            .a     = lr,
            .b     = rr,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 8u * nw;
         if (is_2s_out) *is_2s_out = (l2s && r2s);
         return dst;
      }

   case CORE_OP_GUARD:
      {
         bool c2s = false;
         const uint32_t cr = bc_get_vert(be, v->a, &c2s);
         core_bc_ins_t gin = {
            .op      = CBC_BAIL_IF,
            .subkind = v->subkind,
            .flags   = (uint8_t)((c2s ? CBC_F_IS_2S : 0)
                                 | ((v->flags & CORE_VERT_GUARD_ON_X) ? CBC_F_GUARD_ON_X : 0)),
            .dst     = CORE_BC_NO_REG,
            .width   = 1,
            .a       = cr,
         };
         bc_push_ins(&be->tmp, &gin);
         be->est_irs += 3u;
         if (v->b >= 0)
            return bc_get_vert(be, v->b, is_2s_out);
         const uint32_t dst = bc_alloc_reg(be);
         const uint32_t c_off = bc_push_u64(&be->tmp, 0);
         bc_push_u64(&be->tmp, 0);
         core_bc_ins_t cin = {
            .op    = CBC_CONST,
            .flags = CBC_F_IS_2S,
            .dst   = dst,
            .width = 1,
            .a     = c_off,
            .b     = 1,
         };
         bc_push_ins(&be->tmp, &cin);
         if (is_2s_out) *is_2s_out = true;
         return dst;
      }

   case CORE_OP_AND:
   case CORE_OP_OR:
   case CORE_OP_XOR:
   case CORE_OP_XNOR:
   case CORE_OP_ADD:
   case CORE_OP_SUB:
   case CORE_OP_MUL:
   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
   case CORE_OP_ROL:
   case CORE_OP_ROR:
   case CORE_OP_EQ:
   case CORE_OP_NEQ:
   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
   case CORE_OP_LAND:
   case CORE_OP_LOR:
      {
         bool l2s = false, r2s = false;
         const uint32_t lr = bc_get_vert(be, v->a, &l2s);
         const uint32_t rr = bc_get_vert(be, v->b, &r2s);
         core_bc_op_t bop = CBC_AND;
         uint8_t extra = 0;
         switch (v->op) {
         case CORE_OP_AND:  bop = CBC_AND;  break;
         case CORE_OP_OR:   bop = CBC_OR;   break;
         case CORE_OP_XOR:  bop = CBC_XOR;  break;
         case CORE_OP_XNOR: bop = CBC_XNOR; break;
         case CORE_OP_ADD:  bop = CBC_ADD;  break;
         case CORE_OP_SUB:  bop = CBC_SUB;  break;
         case CORE_OP_MUL:  bop = CBC_MUL;  break;
         case CORE_OP_DIV:  bop = CBC_DIV;  break;
         case CORE_OP_MOD:  bop = CBC_MOD;  break;
         case CORE_OP_VMOD: bop = CBC_VMOD; break;
         case CORE_OP_ROL:  bop = CBC_ROL;  break;
         case CORE_OP_ROR:  bop = CBC_ROR;  break;
         case CORE_OP_EQ:   bop = CBC_EQ;   break;
         case CORE_OP_NEQ:  bop = CBC_NEQ;  break;
         case CORE_OP_CEQ:  bop = CBC_CEQ;  break;
         case CORE_OP_CNEQ: bop = CBC_CNEQ; break;
         case CORE_OP_LT:   bop = CBC_LT;   break;
         case CORE_OP_LE:   bop = CBC_LE;   break;
         case CORE_OP_GT:   bop = CBC_GT;   break;
         case CORE_OP_GE:   bop = CBC_GE;   break;
         case CORE_OP_LAND: bop = CBC_LAND; break;
         case CORE_OP_LOR:  bop = CBC_LOR;  break;
         default: should_not_reach_here();
         }
         if (v->op == CORE_OP_CEQ || v->op == CORE_OP_CNEQ) {
            const int32_t lrv = bc_resolve_comb_vert(be->r, be->s, v->a);
            const int32_t rrv = bc_resolve_comb_vert(be->r, be->s, v->b);
            if (be->r->verts.items[lrv].op == CORE_OP_CONST && !l2s) extra |= 1u;
            if (be->r->verts.items[rrv].op == CORE_OP_CONST && !r2s) extra |= 2u;
            out_2s = true;
         }
         else if (v->op == CORE_OP_DIV || v->op == CORE_OP_MOD || v->op == CORE_OP_VMOD) {
            // Division/modulo by zero produces X in 4-state mode even when
            // both operands are 2-state. Only mark 2-state when proven safe
            // (matching core-opt.c:update_vert_flags).
            out_2s = false;
            if (l2s) {
               if (be->r->two_state_mode && r2s) {
                  out_2s = true;
               }
               else {
                  const int32_t rrv = bc_resolve_comb_vert(be->r, be->s, v->b);
                  const core_vert_t *rvn = &(be->r->verts.items[rrv]);
                  if (rvn->op == CORE_OP_CONST) {
                     bool rhx = false, rnz = false;
                     for (uint32_t i = 0; i < rvn->const_nwords; i++) {
                        if (be->r->const_b.items[rvn->const_off + i] != 0) rhx = true;
                        if (be->r->const_a.items[rvn->const_off + i] != 0) rnz = true;
                     }
                     if (!rhx && rnz)
                        out_2s = true;
                  }
               }
            }
         }
         else {
            out_2s = (l2s && r2s) || (v->is_two_state != 0);
         }
         const uint32_t dst = bc_alloc_reg(be);
         const bool ins_sgn = (v->op == CORE_OP_ROL || v->op == CORE_OP_ROR)
            ? (v->subkind != 0) : (v->is_signed != 0);
         core_bc_ins_t in = {
            .op    = bop,
            .extra = extra,
            .flags = (uint8_t)((ins_sgn ? CBC_F_SIGNED : 0)
                               | (out_2s ? CBC_F_IS_2S : 0)
                               | (l2s ? CBC_F_LHS_2S : 0)
                               | (r2s ? CBC_F_RHS_2S : 0)
                               | ((v->flags & CORE_VERT_IEEE_WARN)
                                  ? CBC_F_IEEE_WARN : 0)
                               | (((v->op == CORE_OP_AND || v->op == CORE_OP_OR
                                    || v->op == CORE_OP_XOR || v->op == CORE_OP_XNOR
                                    || v->op == CORE_OP_DIV || v->op == CORE_OP_MOD
                                    || v->op == CORE_OP_VMOD)
                                   && (v->flags & CORE_VERT_SV_4S))
                                  ? CBC_F_SV_4S : 0)),
            .dst   = dst,
            .width = width,
            .a     = lr,
            .b     = rr,
            .c     = be->r->verts.items[v->a].width,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += (v->op == CORE_OP_DIV || v->op == CORE_OP_MOD || v->op == CORE_OP_VMOD)
            ? (nw > 1 ? 40u * nw : 12u)
            : (v->op == CORE_OP_MUL ? 8u * nw * nw : 4u * nw);
         if (is_2s_out) *is_2s_out = out_2s;
         return dst;
      }

   case CORE_OP_MUX_IF:
   case CORE_OP_TERNARY:
      {
         bool c2s = false, t2s = false, f2s = false;
         const uint32_t cr = bc_get_vert(be, v->a, &c2s);
         const uint32_t tr = bc_get_vert(be, v->b, &t2s);
         const uint32_t fr = bc_get_vert(be, v->c, &f2s);
         out_2s = (t2s && f2s && (v->op == CORE_OP_MUX_IF || c2s))
            || (v->is_two_state != 0);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = v->op == CORE_OP_MUX_IF ? CBC_MUX_IF : CBC_TERNARY,
            .flags = out_2s ? CBC_F_IS_2S : 0,
            .dst   = dst,
            .width = width,
            .a     = cr,
            .b     = tr,
            .c     = fr,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 4u * nw;
         if (is_2s_out) *is_2s_out = out_2s;
         return dst;
      }

   case CORE_OP_CASE_MATCH:
      {
         const uint32_t sr = bc_get_vert(be, v->a, NULL);
         const int32_t prv = bc_resolve_comb_vert(be->r, be->s, v->b);
         const core_vert_t *pvn = &(be->r->verts.items[prv]);
         const uint32_t sel_w = be->r->verts.items[v->a].width;
         const uint32_t sel_nw = core_bc_nwords(sel_w);
         uint32_t pat_b = 0;
         uint8_t flags = CBC_F_IS_2S;
         if (pvn->op == CORE_OP_CONST) {
            flags |= CBC_F_PAT_CONST;
            pat_b = be->tmp.n_u64;
            for (uint32_t w = 0; w < sel_nw; w++)
               bc_push_u64(&be->tmp, be->r->const_a.items[pvn->const_off + w]);
            for (uint32_t w = 0; w < sel_nw; w++)
               bc_push_u64(&be->tmp, be->r->const_b.items[pvn->const_off + w]);
         }
         else {
            pat_b = bc_get_vert(be, v->b, NULL);
         }
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op      = CBC_CASE_MATCH,
            .subkind = v->subkind,
            .flags   = flags,
            .dst     = dst,
            .width   = 1,
            .a       = sr,
            .b       = pat_b,
            .c       = sel_w,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 4u * sel_nw;
         if (is_2s_out) *is_2s_out = true;
         return dst;
      }

   case CORE_OP_CASE_SEL:
      {
         const int32_t *args = be->r->arg_pool.items + v->arg_off;
         const uint32_t narms = (v->nargs > 0) ? (v->nargs - 1u) / 2u : 0u;
         const uint32_t def_r = bc_get_vert(be, args[0], NULL);
         uint32_t *tmp_a = xmalloc_array(1u + 2u * narms, sizeof(uint32_t));
         tmp_a[0] = def_r;
         for (uint32_t a = 0; a < narms; a++) {
            tmp_a[1u + 2u * a] = bc_get_vert(be, args[1u + 2u * a], NULL);
            tmp_a[2u + 2u * a] = bc_get_vert(be, args[2u + 2u * a], NULL);
         }
         const uint32_t u32_off = be->tmp.n_u32;
         for (uint32_t k = 0; k < 1u + 2u * narms; k++)
            bc_push_u32(&be->tmp, tmp_a[k]);
         free(tmp_a);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_CASE_SEL,
            .dst   = dst,
            .width = width,
            .a     = u32_off,
            .b     = narms,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 3u * narms * nw;
         if (is_2s_out) *is_2s_out = false;
         return dst;
      }

   case CORE_OP_CASE_ARM:
      {
         if (v->subkind == CORE_ARM_PREDS) {
            const int32_t *args = be->r->arg_pool.items + v->arg_off;
            uint32_t *tmp_a = xmalloc_array(MAX(1u, v->nargs), sizeof(uint32_t));
            for (uint32_t a = 0; a < v->nargs; a++)
               tmp_a[a] = bc_get_vert(be, args[a], NULL);
            const uint32_t u32_off = be->tmp.n_u32;
            for (uint32_t a = 0; a < v->nargs; a++)
               bc_push_u32(&be->tmp, tmp_a[a]);
            free(tmp_a);
            const uint32_t dst = bc_alloc_reg(be);
            core_bc_ins_t in = {
               .op    = CBC_CASE_ARM_PREDS,
               .flags = CBC_F_IS_2S,
               .dst   = dst,
               .width = 32,
               .a     = u32_off,
               .b     = v->nargs,
            };
            bc_push_ins(&be->tmp, &in);
            be->est_irs += 2u * v->nargs;
            if (is_2s_out) *is_2s_out = true;
            return dst;
         }

         const uint32_t sr = bc_get_vert(be, v->a, NULL);
         const uint32_t sel_w = be->r->verts.items[v->a].width;
         const uint32_t narms = v->nargs;
         const uint8_t ck = (uint8_t)v->ins_width;
         const uint64_t *pa = be->r->const_a.items + v->const_off;
         const uint64_t *pb = be->r->const_b.items + v->const_off;
         const uint64_t wm = core_bc_word_mask(sel_w, 0);

         bool any_pat_b = false;
         uint64_t *masks = xmalloc_array(MAX(1u, narms), sizeof(uint64_t));
         uint64_t *vals  = xmalloc_array(MAX(1u, narms), sizeof(uint64_t));
         for (uint32_t k = 0; k < narms; k++) {
            if (pb[k] != 0) any_pat_b = true;
            if (ck == CORE_CK_NORMAL) {
               if (pb[k] != 0) { masks[k] = 0; vals[k] = 1; }
               else            { masks[k] = wm; vals[k] = pa[k] & wm; }
            }
            else if (ck == CORE_CK_Z) {
               if ((pa[k] & pb[k]) != 0) { masks[k] = 0; vals[k] = 1; }
               else {
                  const uint64_t zm = ~pa[k] & pb[k];
                  masks[k] = wm & ~zm;
                  vals[k] = pa[k] & masks[k];
               }
            }
            else {
               masks[k] = wm & ~pb[k];
               vals[k] = pa[k] & masks[k];
            }
         }

         const uint32_t u64_off = be->tmp.n_u64;
         for (uint32_t k = 0; k < narms; k++) bc_push_u64(&be->tmp, masks[k]);
         for (uint32_t k = 0; k < narms; k++) bc_push_u64(&be->tmp, vals[k]);
         for (uint32_t k = 0; k < narms; k++) bc_push_u64(&be->tmp, pa[k]);
         for (uint32_t k = 0; k < narms; k++) bc_push_u64(&be->tmp, pb[k]);

         uint32_t rom_sz = 0;
         if (v->subkind == CORE_ARM_PAT_ROM && sel_w <= 10u) {
            rom_sz = 1u << sel_w;
            for (uint32_t s = 0; s < rom_sz; s++) {
               uint32_t hit = narms;
               for (uint32_t k = 0; k < narms; k++) {
                  if ((s & masks[k]) == vals[k]) { hit = k; break; }
               }
               bc_push_u64(&be->tmp, hit);
            }
         }
         free(masks);
         free(vals);

         const uint32_t meta = bc_push_u32(&be->tmp, sel_w);
         bc_push_u32(&be->tmp, narms);
         bc_push_u32(&be->tmp, rom_sz);

         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op      = CBC_CASE_ARM_PAT,
            .subkind = v->subkind,
            .extra   = ck,
            .flags   = any_pat_b ? CBC_F_ANY_PAT_B : 0,
            .dst     = dst,
            .width   = 32,
            .a       = sr,
            .b       = u64_off,
            .c       = meta,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += (rom_sz > 0) ? 10u : (8u * narms);
         if (is_2s_out) *is_2s_out = true;
         return dst;
      }

   case CORE_OP_CONST_LUT:
      {
         const uint32_t ir = bc_get_vert(be, v->a, NULL);
         const uint32_t nent = v->nargs;
         const uint32_t off_a = be->tmp.n_u64;
         for (uint32_t i = 0; i < nw * nent; i++)
            bc_push_u64(&be->tmp, be->r->const_a.items[v->const_off + i]);
         uint32_t off_b = 0;
         if (!v->is_two_state) {
            off_b = be->tmp.n_u64;
            for (uint32_t i = 0; i < nw * nent; i++)
               bc_push_u64(&be->tmp, be->r->const_b.items[v->const_off + i]);
         }
         const uint32_t meta = bc_push_u32(&be->tmp, nent);
         bc_push_u32(&be->tmp, off_a);
         bc_push_u32(&be->tmp, off_b);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_CONST_LUT,
            .flags = v->is_two_state ? CBC_F_IS_2S : 0,
            .dst   = dst,
            .width = width,
            .a     = ir,
            .b     = meta,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 3u * nw;
         if (is_2s_out) *is_2s_out = v->is_two_state != 0;
         return dst;
      }

   case CORE_OP_EXTRACT:
      {
         bool s2s = false;
         const uint32_t sr = bc_get_vert(be, v->a, &s2s);
         const uint32_t src_w = be->r->verts.items[v->a].width;
         const bool oob = !be->r->two_state_mode
            && (v->bit_lo > src_w || width > src_w - v->bit_lo);
         const bool e2s = s2s && !oob;
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_EXTRACT,
            .flags = e2s ? CBC_F_IS_2S : 0,
            .dst   = dst,
            .width = width,
            .a     = sr,
            .b     = v->bit_lo,
            .c     = src_w,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 3u * nw;
         if (is_2s_out) *is_2s_out = e2s;
         return dst;
      }

   case CORE_OP_DYN_EXTRACT:
      {
         const uint32_t sr = bc_get_vert(be, v->a, NULL);
         const uint32_t ir = bc_get_vert(be, v->b, NULL);
         const uint32_t sv_w = be->r->verts.items[v->a].width;
         const bool oob_zero = be->r->two_state_mode
            || (v->flags & CORE_VERT_OOB_ZERO) != 0;
         bool nonneg = false;
         uint64_t max_idx = UINT64_MAX;
         bc_prove_idx_bounds(be->r, be->s, v->b, 0, &nonneg, &max_idx);
         const bool full_ok = nonneg && max_idx <= UINT64_MAX - width
            && (max_idx + width) <= sv_w;
         const uint32_t meta = bc_push_u32(&be->tmp, sv_w);
         bc_push_u32(&be->tmp, be->r->verts.items[v->b].width);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_DYN_EXTRACT,
            .flags = (uint8_t)((oob_zero ? CBC_F_OOB_ZERO : 0)
                               | (nonneg ? CBC_F_IDX_NONNEG : 0)
                               | (full_ok ? CBC_F_IDX_FULL_OK : 0)),
            .dst   = dst,
            .width = width,
            .a     = sr,
            .b     = ir,
            .c     = meta,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += full_ok ? 6u * nw : 18u * nw;
         if (is_2s_out) *is_2s_out = false;
         return dst;
      }

   case CORE_OP_CONCAT:
      {
         const int32_t *args = be->r->arg_pool.items + v->arg_off;
         uint32_t *tmp_a = xmalloc_array(MAX(1u, v->nargs), sizeof(uint32_t));
         for (uint32_t k = 0; k < v->nargs; k++)
            tmp_a[k] = bc_get_vert(be, args[k], NULL);
         const uint32_t u32_off = be->tmp.n_u32;
         for (uint32_t k = 0; k < v->nargs; k++)
            bc_push_u32(&be->tmp, tmp_a[k]);
         free(tmp_a);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_CONCAT,
            .dst   = dst,
            .width = width,
            .a     = u32_off,
            .b     = v->nargs,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 3u * v->nargs;
         if (is_2s_out) *is_2s_out = false;
         return dst;
      }

   case CORE_OP_PART_INSERT:
      {
         const uint32_t br = bc_get_vert(be, v->a, NULL);
         const uint32_t vr = bc_get_vert(be, v->b, NULL);
         const uint32_t meta = bc_push_u32(&be->tmp, v->bit_lo);
         bc_push_u32(&be->tmp, v->ins_width);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_PART_INSERT,
            .dst   = dst,
            .width = width,
            .a     = br,
            .b     = vr,
            .c     = meta,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += 5u * nw;
         if (is_2s_out) *is_2s_out = false;
         return dst;
      }

   case CORE_OP_DYN_INSERT:
      {
         const int32_t *args = be->r->arg_pool.items + v->arg_off;
         const uint32_t br = bc_get_vert(be, args[0], NULL);
         const uint32_t ir = bc_get_vert(be, args[1], NULL);
         const uint32_t vr = bc_get_vert(be, args[2], NULL);
         bool nonneg = false;
         uint64_t max_idx = UINT64_MAX;
         bc_prove_idx_bounds(be->r, be->s, args[1], 0, &nonneg, &max_idx);
         const bool full_ok = nonneg && max_idx < width;
         const uint32_t meta = bc_push_u32(&be->tmp, vr);
         bc_push_u32(&be->tmp, v->ins_width);
         const uint32_t dst = bc_alloc_reg(be);
         core_bc_ins_t in = {
            .op    = CBC_DYN_INSERT,
            .flags = (uint8_t)((nonneg ? CBC_F_IDX_NONNEG : 0)
                               | (full_ok ? CBC_F_IDX_FULL_OK : 0)),
            .dst   = dst,
            .width = width,
            .a     = br,
            .b     = ir,
            .c     = meta,
         };
         bc_push_ins(&be->tmp, &in);
         be->est_irs += full_ok ? 12u * nw : 22u * nw;
         if (is_2s_out) *is_2s_out = false;
         return dst;
      }

   default:
      fatal_trace("svcore bc: unexpected op %s", core_op_name(v->op));
   }
}

static void bc_emit_store_state(bc_emit_t *be, uint32_t slot, uint32_t width,
                                uint32_t src_reg, bool coerce_2s, bool defer,
                                uint8_t chg_grp)
{
   const uint32_t nw = core_bc_nwords(width);
   bool any_pub = be->use_smap && be->wave_dirty;
   if (!any_pub && be->wave_dirty && be->slot_is_pub != NULL) {
      for (uint32_t w = 0; w < nw && slot + w < be->s->n_state_words; w++)
         if (be->slot_is_pub[slot + w]) { any_pub = true; break; }
   }
   core_bc_ins_t in = {
      .op      = CBC_STORE_STATE,
      .subkind = chg_grp,
      .flags   = (uint8_t)((coerce_2s ? CBC_F_COERCE_2S : 0)
                           | (defer ? CBC_F_STORE_DEFER : 0)
                           | (any_pub ? CBC_F_WDIRTY_PUB : 0)),
      .dst     = CORE_BC_NO_REG,
      .width   = width > 0 ? width : 1u,
      .a       = bc_smap_slot(be, 0, slot),
      .b       = src_reg,
   };
   bc_push_ins(&be->tmp, &in);
   be->est_irs += (chg_grp == CORE_BC_CHG_SINK && !any_pub) ? nw : 5u * nw;
}

static uint32_t bc_dedup_hash(uint8_t kind, uint16_t flags, const uint8_t d[32])
{
   uint64_t h;
   memcpy(&h, d, sizeof(h));
   h ^= ((uint64_t)kind << 56) ^ ((uint64_t)flags << 40);
   h *= UINT64_C(0x9e3779b97f4a7c15);
   return (uint32_t)(h ^ (h >> 32));
}

static void bc_compute_shape_digest(core_bc_unit_kind_t kind, uint16_t flags,
                                    uint8_t n_chg_groups, uint32_t n_regs,
                                    const core_bc_ins_t *ins, uint32_t n_ins,
                                    const uint32_t *u32p, uint32_t n_u32,
                                    const uint64_t *u64p, uint32_t n_u64,
                                    const core_bc_scc_out_t *scc_outs,
                                    uint32_t n_scc_outs, uint32_t n_smap,
                                    uint32_t mw_stride, uint8_t digest[32])
{
   const size_t hdr_bytes = 11u * sizeof(uint32_t);
   const size_t ins_bytes = (size_t)n_ins * sizeof(core_bc_ins_t);
   const size_t u32_bytes = (size_t)n_u32 * sizeof(uint32_t);
   const size_t u64_bytes = (size_t)n_u64 * sizeof(uint64_t);
   const size_t scc_bytes = (size_t)n_scc_outs * sizeof(core_bc_scc_out_t);
   const size_t tot = hdr_bytes + ins_bytes + u32_bytes + u64_bytes + scc_bytes;
   uint8_t *hbuf = xmalloc(tot);
   uint32_t hvals[11] = {
      (uint32_t)kind, (uint32_t)flags, (uint32_t)n_chg_groups,
      n_regs, n_ins, n_u32, n_u64,
      n_scc_outs, n_smap,
      mw_stride, SVCORE_DIRECT_ABI_VERSION
   };
   uint8_t *hp = hbuf;
   memcpy(hp, hvals, hdr_bytes); hp += hdr_bytes;
   if (ins_bytes) { memcpy(hp, ins, ins_bytes); hp += ins_bytes; }
   if (u32_bytes) { memcpy(hp, u32p, u32_bytes); hp += u32_bytes; }
   if (u64_bytes) { memcpy(hp, u64p, u64_bytes); hp += u64_bytes; }
   if (scc_bytes) { memcpy(hp, scc_outs, scc_bytes); hp += scc_bytes; }

   jit_cache_sha256(hbuf, tot, digest);
   free(hbuf);
}

static uint32_t bc_finish_shape(bc_emit_t *be, bc_dedup_t *dd,
                                core_bc_unit_kind_t kind, uint16_t flags,
                                uint8_t n_chg_groups, uint32_t mw_stride,
                                core_u32_list_t *smap_out,
                                uint32_t *shared_out, uint32_t *emitted_out)
{
   if (be->use_smap) flags |= CBC_SHAPE_SMAP;
   if (be->r->two_state_mode) flags |= CBC_SHAPE_TWO_STATE_REG;
   if ((be->r->flags & CORE_REG_VHDL) != 0) flags |= CBC_SHAPE_VHDL;
   for (uint32_t i = 0; i < be->tmp.n_ins; i++) {
      if (be->tmp.ins[i].op == CBC_BAIL_IF
          && be->tmp.ins[i].subkind != CBC_GUARD_IEEE_WARN) {
         flags |= CBC_SHAPE_HAS_TRAP | CBC_SHAPE_DEFER_STORES;
         break;
      }
   }
   if (be->wave_dirty) {
      flags |= CBC_SHAPE_HAS_WDIRTY;
      if (be->use_smap) flags |= CBC_SHAPE_WDIRTY_ALL;
   }

   // Hash canonical normalized shape + pools with SHA-256
   uint8_t digest[32];
   bc_compute_shape_digest(kind, flags, n_chg_groups, be->n_regs,
                           be->tmp.ins, be->tmp.n_ins,
                           be->tmp.u32_pool, be->tmp.n_u32,
                           be->tmp.u64_pool, be->tmp.n_u64,
                           be->tmp.scc_outs, be->tmp.n_scc_outs,
                           be->use_smap ? be->sm.smap_vals.count : 0u,
                           mw_stride, digest);

   // Copy smap out if shared
   if (be->use_smap && smap_out != NULL) {
      smap_out->count = 0;
      for (unsigned i = 0; i < be->sm.smap_vals.count; i++)
         APUSH(*smap_out, be->sm.smap_vals.items[i]);
   }
   bc_smap_reset(&be->sm);

   // Check intra-region dedup table
   uint32_t shape_idx = UINT32_MAX;
   if (dd != NULL && dd->cap > 0) {
      uint32_t h = bc_dedup_hash(kind, flags, digest) & (dd->cap - 1u);
      while (dd->slots[h].shape_idx != 0) {
         if (dd->slots[h].kind == kind && dd->slots[h].flags == flags
             && memcmp(dd->slots[h].digest, digest, 32) == 0) {
            shape_idx = dd->slots[h].shape_idx - 1u;
            break;
         }
         h = (h + 1u) & (dd->cap - 1u);
      }
   }

   if (shape_idx == UINT32_MAX) {
      const uint32_t ins_off = be->out->n_ins;
      const uint32_t u32_off = be->out->n_u32;
      const uint32_t u64_off = be->out->n_u64;
      const uint32_t scc_off = be->out->n_scc_outs;
      for (uint32_t i = 0; i < be->tmp.n_ins; i++) bc_push_ins(be->out, &be->tmp.ins[i]);
      for (uint32_t i = 0; i < be->tmp.n_u32; i++) bc_push_u32(be->out, be->tmp.u32_pool[i]);
      for (uint32_t i = 0; i < be->tmp.n_u64; i++) bc_push_u64(be->out, be->tmp.u64_pool[i]);
      for (uint32_t i = 0; i < be->tmp.n_scc_outs; i++) bc_push_scc_out(be->out, &be->tmp.scc_outs[i]);

      core_bc_shape_t sh = {
         .kind         = (uint8_t)kind,
         .flags        = flags,
         .n_chg_groups = n_chg_groups,
         .n_regs       = be->n_regs,
         .n_ins        = be->tmp.n_ins,
         .ins_off      = ins_off,
         .n_u32        = be->tmp.n_u32,
         .u32_off      = u32_off,
         .n_u64        = be->tmp.n_u64,
         .u64_off      = u64_off,
         .n_scc_outs   = be->tmp.n_scc_outs,
         .scc_out_off  = scc_off,
         .n_smap       = (flags & CBC_SHAPE_SMAP) ? (smap_out ? smap_out->count : 0u) : 0u,
         .est_irs      = be->est_irs,
         .mw_stride    = mw_stride,
      };
      memcpy(sh.digest, digest, 32);
      shape_idx = bc_push_shape(be->out, &sh);

      if (dd != NULL) {
         if ((dd->count + 1u) * 2u >= dd->cap) {
            const uint32_t ncap = MAX(256u, dd->cap * 2u);
            bc_dedup_ent_t *ns = xcalloc_array(ncap, sizeof(bc_dedup_ent_t));
            for (uint32_t i = 0; i < dd->cap; i++) {
               if (dd->slots[i].shape_idx == 0) continue;
               uint32_t h = bc_dedup_hash(dd->slots[i].kind, dd->slots[i].flags,
                                          dd->slots[i].digest) & (ncap - 1u);
               while (ns[h].shape_idx != 0) h = (h + 1u) & (ncap - 1u);
               ns[h] = dd->slots[i];
            }
            free(dd->slots);
            dd->slots = ns;
            dd->cap = ncap;
         }
         uint32_t h = bc_dedup_hash(kind, flags, digest) & (dd->cap - 1u);
         while (dd->slots[h].shape_idx != 0) h = (h + 1u) & (dd->cap - 1u);
         memcpy(dd->slots[h].digest, digest, 32);
         dd->slots[h].kind = (uint8_t)kind;
         dd->slots[h].flags = flags;
         dd->slots[h].shape_idx = shape_idx + 1u;
         dd->count++;
      }
      if (emitted_out) (*emitted_out)++;
   }
   else {
      if (shared_out) (*shared_out)++;
   }

   be->tmp.n_ins = 0;
   be->tmp.n_u32 = 0;
   be->tmp.n_u64 = 0;
   be->tmp.n_scc_outs = 0;
   be->n_regs = 0;
   be->est_irs = 0;
   be->cur_gen++;
   be->guarded_slots = NULL;
   be->guarded_count = 0;
   be->in_scc = false;
   return shape_idx;
}

static void bc_reset_unit(bc_emit_t *be)
{
   be->tmp.n_ins = 0;
   be->tmp.n_u32 = 0;
   be->tmp.n_u64 = 0;
   be->tmp.n_scc_outs = 0;
   be->n_regs = 0;
   be->est_irs = 0;
   be->cur_gen++;
   be->in_scc = false;
   bc_smap_reset(&be->sm);
}

static void bc_build_comb(bc_emit_t *be, bc_dedup_t *dd, core_comb_part_t *cp,
                          uint32_t *shared_out, uint32_t *emitted_out)
{
   bc_reset_unit(be);
   const core_region_t *r = be->r;
   const core_sched_t *s = be->s;

   if (!cp->is_scc) {
      uint8_t sflags = 0;
      uint8_t n_chg_groups = (uint8_t)cp->n_chg_groups;
      if (n_chg_groups == 0 && s->step_gating_ok)
         sflags |= CBC_SHAPE_STEP_GATED;
      const bool defer_x = cp->guarded_slots.count > 0;
      const bool defer = defer_x || be->has_guard;
      if (defer) {
         sflags |= CBC_SHAPE_DEFER_STORES;
         if (defer_x) {
            be->guarded_slots = cp->guarded_slots.items;
            be->guarded_count = cp->guarded_slots.count;
         }
      }

      // Part B Rank 4 win #2: Detect aliased vert_slot[drv] == net_slot[nid]
      // where out_net is 2-state; coerce on the single vertex store and skip
      // the duplicate out_net store.
      uint8_t *vert_coerce = xcalloc_array(MAX(1u, cp->verts.count), 1);
      for (unsigned i = 0; i < cp->out_nets.count; i++) {
         const int32_t nid = cp->out_nets.items[i];
         const core_net_t *net = &(r->nets.items[nid]);
         if (!net->is_two_state) continue;
         const uint32_t nslot = s->net_slot[nid];
         const int32_t drv = bc_resolve_comb_vert(r, s, net->driver_v);
         if (drv >= 0 && s->vert_part[drv] == (int32_t)cp->id
             && s->vert_slot[drv] == nslot
             && r->verts.items[drv].op != CORE_OP_NET_RD) {
            for (unsigned j = 0; j < cp->verts.count; j++) {
               if (cp->verts.items[j] == drv) { vert_coerce[j] = 1; break; }
            }
         }
      }

      typedef struct { uint32_t slot, width, reg; bool coerce_2s; uint8_t grp; } pend_st_t;
      A(pend_st_t) pstores = AINIT;

      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         bool r2s = false;
         const uint32_t reg = bc_emit_vert(be, vid, &r2s);
         be->vreg[vid] = reg;
         be->v2s[vid]  = r2s ? 1u : 0u;
         be->vgen[vid] = be->cur_gen;

         const uint32_t vslot = s->vert_slot[vid];
         if (vslot != CORE_NO_SLOT && r->verts.items[vid].op != CORE_OP_NET_RD) {
            const uint8_t grp = (n_chg_groups > 0)
               ? (s->slot_chg_grp[vslot] < n_chg_groups ? s->slot_chg_grp[vslot] : CORE_BC_CHG_SINK)
               : CORE_BC_CHG_SCALAR;
            const bool c2s = vert_coerce[i] != 0 && !r2s;
            if (defer)
               APUSH(pstores, ((pend_st_t){ vslot, r->verts.items[vid].width, reg, c2s, grp }));
            else
               bc_emit_store_state(be, vslot, r->verts.items[vid].width, reg, c2s, false, grp);
         }
      }
      free(vert_coerce);

      for (unsigned i = 0; i < cp->out_nets.count; i++) {
         const int32_t nid = cp->out_nets.items[i];
         const core_net_t *net = &(r->nets.items[nid]);
         const uint32_t nslot = s->net_slot[nid];
         const int32_t drv = bc_resolve_comb_vert(r, s, net->driver_v);
         if (drv >= 0 && s->vert_part[drv] == (int32_t)cp->id
             && s->vert_slot[drv] == nslot
             && r->verts.items[drv].op != CORE_OP_NET_RD)
            continue;
         bool r2s = false;
         const uint32_t reg = bc_get_vert(be, net->driver_v, &r2s);
         const uint8_t grp = (n_chg_groups > 0)
            ? (s->slot_chg_grp[nslot] < n_chg_groups ? s->slot_chg_grp[nslot] : CORE_BC_CHG_SINK)
            : CORE_BC_CHG_SCALAR;
         const bool c2s = net->is_two_state && !r2s;
         if (defer)
            APUSH(pstores, ((pend_st_t){ nslot, net->width, reg, c2s, grp }));
         else
            bc_emit_store_state(be, nslot, net->width, reg, c2s, false, grp);
      }

      if (defer) {
         const uint32_t u32_off = be->tmp.n_u32;
         for (unsigned i = 0; i < pstores.count; i++)
            bc_push_u32(&be->tmp, pstores.items[i].reg);
         core_bc_ins_t bail = {
            .op  = CBC_BAIL_ANY_X,
            .dst = CORE_BC_NO_REG,
            .a   = u32_off,
            .b   = pstores.count,
         };
         bc_push_ins(&be->tmp, &bail);
         for (unsigned i = 0; i < pstores.count; i++) {
            const pend_st_t *ps = &pstores.items[i];
            bc_emit_store_state(be, ps->slot, ps->width, ps->reg, ps->coerce_2s, true, ps->grp);
         }
         ACLEAR(pstores);
      }

      cp->bc_shape_idx = bc_finish_shape(be, dd, CBC_UNIT_COMB, sflags,
                                         n_chg_groups, 0, &cp->smap_2s,
                                         shared_out, emitted_out);
      cp->mir_nodes_2s = be->out->shapes[cp->bc_shape_idx].est_irs;
      cp->mir_nodes_4s = cp->mir_nodes_2s;
      return;
   }

   // Part B Rank 4 win #3: SCC fixpoint loop (snapshot pre-call outputs,
   // SSA-only loop body & convergence check, single store + chg/wdirty in b_done).
   be->in_scc = true;
   const uint32_t nslots = s->n_state_words;
   if (be->scc_slot_cap < nslots) {
      be->scc_slot_to_out = xrealloc_array(be->scc_slot_to_out, MAX(1u, nslots), sizeof(int32_t));
      be->scc_slot_cap = nslots;
   }
   for (uint32_t k = 0; k < nslots; k++) be->scc_slot_to_out[k] = -1;

   // Pre-register every slot written by this SCC so feedback loads pick up SSA phis
   typedef struct { uint32_t slot, width; int32_t vid, nid; bool coerce_2s, is_2s; } scc_rec_t;
   A(scc_rec_t) recs = AINIT;
   for (unsigned i = 0; i < cp->verts.count; i++) {
      const int32_t vid = cp->verts.items[i];
      const uint32_t vslot = s->vert_slot[vid];
      if (vslot == CORE_NO_SLOT || r->verts.items[vid].op == CORE_OP_NET_RD) continue;
      const uint32_t k = recs.count;
      APUSH(recs, ((scc_rec_t){ vslot, r->verts.items[vid].width, vid, -1,
                                false, r->verts.items[vid].is_two_state != 0 }));
      const uint32_t nw = core_bc_nwords(r->verts.items[vid].width);
      for (uint32_t w = 0; w < nw && vslot + w < nslots; w++)
         be->scc_slot_to_out[vslot + w] = (int32_t)k;
   }
   for (unsigned i = 0; i < cp->out_nets.count; i++) {
      const int32_t nid = cp->out_nets.items[i];
      const core_net_t *net = &(r->nets.items[nid]);
      const uint32_t nslot = s->net_slot[nid];
      const int32_t drv = bc_resolve_comb_vert(r, s, net->driver_v);
      if (drv >= 0 && s->vert_part[drv] == (int32_t)cp->id
          && s->vert_slot[drv] == nslot
          && r->verts.items[drv].op != CORE_OP_NET_RD) {
         if (net->is_two_state && nslot < nslots && be->scc_slot_to_out[nslot] >= 0)
            recs.items[be->scc_slot_to_out[nslot]].coerce_2s = true;
         continue;
      }
      const uint32_t k = recs.count;
      APUSH(recs, ((scc_rec_t){ nslot, net->width, -1, nid,
                                net->is_two_state, net->is_two_state }));
      const uint32_t nw = core_bc_nwords(net->width);
      for (uint32_t w = 0; w < nw && nslot + w < nslots; w++)
         be->scc_slot_to_out[nslot + w] = (int32_t)k;
   }

   for (unsigned i = 0; i < cp->verts.count; i++) {
      const int32_t vid = cp->verts.items[i];
      bool r2s = false;
      const uint32_t reg = bc_emit_vert(be, vid, &r2s);
      be->vreg[vid] = reg;
      be->v2s[vid]  = r2s ? 1u : 0u;
      be->vgen[vid] = be->cur_gen;
   }

   for (unsigned k = 0; k < recs.count; k++) {
      const scc_rec_t *rc = &recs.items[k];
      uint32_t reg;
      bool r2s = false;
      if (rc->vid >= 0) {
         reg = be->vreg[rc->vid];
         r2s = be->v2s[rc->vid] != 0;
      }
      else {
         reg = bc_get_vert(be, r->nets.items[rc->nid].driver_v, &r2s);
      }
      bool is_conv = false;
      const uint32_t nw = core_bc_nwords(rc->width);
      for (unsigned c = 0; c < cp->scc_slots.count && !is_conv; c++) {
         const uint32_t cs = (uint32_t)cp->scc_slots.items[c];
         if (cs >= rc->slot && cs < rc->slot + nw) is_conv = true;
      }
      bool pub = be->use_smap && be->wave_dirty;
      if (!pub && be->wave_dirty && be->slot_is_pub != NULL) {
         for (uint32_t w = 0; w < nw && rc->slot + w < nslots; w++)
            if (be->slot_is_pub[rc->slot + w]) { pub = true; break; }
      }
      core_bc_scc_out_t so = {
         .slot  = bc_smap_slot(be, 0, rc->slot),
         .reg   = reg,
         .width = rc->width > 0 ? rc->width : 1u,
         .flags = (uint8_t)((is_conv ? CBC_SCC_OUT_CONV : 0)
                            | ((rc->coerce_2s && !r2s) ? CBC_SCC_OUT_COERCE_2S : 0)
                            | (pub ? CBC_SCC_OUT_WDIRTY : 0)
                            | (rc->is_2s ? CBC_SCC_OUT_IS_2S : 0)),
      };
      bc_push_scc_out(&be->tmp, &so);
   }
   ACLEAR(recs);

   cp->bc_shape_idx = bc_finish_shape(be, dd, CBC_UNIT_SCC, 0,
                                      0, 0, &cp->smap_2s,
                                      shared_out, emitted_out);
   cp->mir_nodes_2s = be->out->shapes[cp->bc_shape_idx].est_irs;
   cp->mir_nodes_4s = cp->mir_nodes_2s;
}

static void bc_build_latch(bc_emit_t *be, bc_dedup_t *dd, core_latch_step_t *ls,
                           uint32_t *shared_out, uint32_t *emitted_out)
{
   bc_reset_unit(be);
   const core_region_t *r = be->r;
   const core_sched_t *s = be->s;

   A(core_bc_ins_t) defer_ins = AINIT;
   for (unsigned i = 0; i < ls->latch_ids.count; i++) {
      const core_latch_t *lt = &(r->latches.items[ls->latch_ids.items[i]]);
      const core_net_t *net = &(r->nets.items[lt->net_id]);
      const uint32_t slot = s->net_slot[lt->net_id];
      const uint32_t nw = core_bc_nwords(net->width);
      const uint32_t en_r = bc_get_vert(be, lt->en_v, NULL);
      bool d2s = false;
      const uint32_t d_r = bc_get_vert(be, lt->d_v, &d2s);
      bool pub = be->use_smap && be->wave_dirty;
      if (!pub && be->wave_dirty && be->slot_is_pub != NULL) {
         for (uint32_t w = 0; w < nw && slot + w < s->n_state_words; w++)
            if (be->slot_is_pub[slot + w]) { pub = true; break; }
      }
      core_bc_ins_t in = {
         .op    = CBC_LATCH_UPD,
         .flags = (uint8_t)(((net->is_two_state && !d2s) ? CBC_F_COERCE_2S : 0)
                            | (pub ? CBC_F_WDIRTY_PUB : 0)),
         .dst   = CORE_BC_NO_REG,
         .width = net->width > 0 ? net->width : 1u,
         .a     = bc_smap_slot(be, 0, slot),
         .b     = en_r,
         .c     = d_r,
      };
      if (be->has_guard)
         APUSH(defer_ins, in);
      else
         bc_push_ins(&be->tmp, &in);
      be->est_irs += 6u * nw;
   }
   for (unsigned i = 0; i < defer_ins.count; i++)
      bc_push_ins(&be->tmp, &defer_ins.items[i]);
   ACLEAR(defer_ins);

   ls->bc_shape_idx = bc_finish_shape(be, dd, CBC_UNIT_LATCH, 0,
                                      0, 0, &ls->smap_2s,
                                      shared_out, emitted_out);
   ls->mir_nodes_2s = be->out->shapes[ls->bc_shape_idx].est_irs;
   ls->mir_nodes_4s = ls->mir_nodes_2s;
}

static void bc_build_ff(bc_emit_t *be, bc_dedup_t *dd, core_ff_bank_t *bk,
                        uint32_t *shared_out, uint32_t *emitted_out)
{
   bc_reset_unit(be);
   const core_region_t *r = be->r;
   const core_sched_t *s = be->s;

   bool track_ff_chg = true;
   for (unsigned i = 0; i < bk->ff_ids.count; i++) {
      if (r->ffs.items[bk->ff_ids.items[i]].en_v < 0) {
         track_ff_chg = false;
         break;
      }
   }

   A(core_bc_ins_t) defer_st = AINIT;
   uint32_t next_pos = bk->next_off;
   for (unsigned i = 0; i < bk->ff_ids.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[bk->ff_ids.items[i]]);
      const core_net_t *net = &(r->nets.items[ff->net_id]);
      const uint32_t slot = s->net_slot[ff->net_id];
      const uint32_t nw = core_bc_nwords(net->width);
      bool d2s = false;
      const uint32_t dv = bc_get_vert(be, ff->d_v, &d2s);
      uint32_t cur_r = dv;
      uint32_t old_q_r = CORE_BC_NO_REG;

      const bool has_en  = (ff->en_v >= 0);
      const bool has_rst = (ff->rst_net >= 0 && ff->rst_val_v >= 0 && !ff->rst_in_d);

      if (has_en || has_rst) {
         uint32_t en_r = CORE_BC_NO_REG, rv_r = CORE_BC_NO_REG, ra_r = CORE_BC_NO_REG;
         if (has_en) {
            en_r = bc_get_vert(be, ff->en_v, NULL);
            old_q_r = bc_emit_load_state(be, slot, net->width, net->is_two_state);
         }
         if (has_rst) {
            const uint32_t rnet_r = bc_get_net(be, ff->rst_net, NULL);
            ra_r = bc_alloc_reg(be);
            core_bc_ins_t rst_in = {
               .op      = CBC_RST_ACTIVE,
               .subkind = (uint8_t)ff->rst_edge,
               .flags   = CBC_F_IS_2S,
               .dst     = ra_r,
               .width   = 1,
               .a       = rnet_r,
               .b       = ff->rst_bit,
            };
            bc_push_ins(&be->tmp, &rst_in);
            rv_r = bc_get_vert(be, ff->rst_val_v, NULL);
         }
         const uint32_t meta = bc_push_u32(&be->tmp, dv);
         bc_push_u32(&be->tmp, en_r);
         bc_push_u32(&be->tmp, old_q_r);
         bc_push_u32(&be->tmp, ra_r);
         bc_push_u32(&be->tmp, rv_r);
         cur_r = bc_alloc_reg(be);
         core_bc_ins_t er = {
            .op    = CBC_FF_EN_RST,
            .flags = (uint8_t)((has_en ? 1u : 0u) | (has_rst ? 2u : 0u)),
            .dst   = cur_r,
            .width = net->width > 0 ? net->width : 1u,
            .a     = meta,
         };
         bc_push_ins(&be->tmp, &er);
         be->est_irs += 4u * nw;
      }

      core_bc_ins_t st = {
         .op    = CBC_STORE_NEXT,
         .flags = net->is_two_state ? CBC_F_COERCE_2S : 0,
         .dst   = CORE_BC_NO_REG,
         .width = net->width > 0 ? net->width : 1u,
         .a     = bc_smap_slot(be, 1, next_pos),
         .b     = cur_r,
         .c     = track_ff_chg ? old_q_r : CORE_BC_NO_REG,
      };
      if (be->has_guard)
         APUSH(defer_st, st);
      else
         bc_push_ins(&be->tmp, &st);
      be->est_irs += 3u * nw;
      next_pos += nw;
   }
   for (unsigned i = 0; i < defer_st.count; i++)
      bc_push_ins(&be->tmp, &defer_st.items[i]);
   ACLEAR(defer_st);
   assert(next_pos == bk->next_off + bk->nwords);

   const uint8_t sflags = track_ff_chg ? 0 : CBC_SHAPE_FF_ALWAYS_CHG;
   bk->bc_shape_idx = bc_finish_shape(be, dd, CBC_UNIT_FF, sflags,
                                      0, 0, &bk->smap_2s,
                                      shared_out, emitted_out);
   bk->mir_nodes_2s = be->out->shapes[bk->bc_shape_idx].est_irs;
   bk->mir_nodes_4s = bk->mir_nodes_2s;
}

static void bc_build_mw(bc_emit_t *be, bc_dedup_t *dd, core_memwr_bank_t *mb,
                        uint32_t *shared_out, uint32_t *emitted_out)
{
   bc_reset_unit(be);
   const core_region_t *r = be->r;
   const core_sched_t *s = be->s;

   A(core_bc_ins_t) defer_mw = AINIT;
   const uint32_t nmw = mb->memwr_ids.count;
   const uint32_t stride = nmw > 0 ? ((nmw + CBC_MW_MAX_CHUNKS - 1u) / CBC_MW_MAX_CHUNKS) : 1u;
   for (unsigned i = 0; i < nmw; i++) {
      const int32_t mi = mb->memwr_ids.items[i];
      const core_memwr_t *mw = &(r->memwrs.items[mi]);
      const core_net_t *mem = &(r->nets.items[mw->mem_id]);
      const uint32_t off = s->memwr_next_off[mi];
      const uint32_t en_r = mw->en_v >= 0 ? bc_get_vert(be, mw->en_v, NULL) : CORE_BC_NO_REG;
      const uint32_t addr_r = bc_get_vert(be, mw->addr_v, NULL);
      bool d2s = false;
      const uint32_t data_r = bc_get_vert(be, mw->data_v, &d2s);
      const bool pow2_ok = bc_prove_mem_pow2_inbounds(r, s, mem, mw->addr_v);
      const uint32_t chunk_bit = 1u + (i / stride);

      const uint32_t meta = bc_push_u32(&be->tmp, bc_smap_slot(be, 1, off));
      bc_push_u32(&be->tmp, en_r);
      bc_push_u32(&be->tmp, addr_r);
      bc_push_u32(&be->tmp, data_r);
      bc_push_u32(&be->tmp, mem->mem_depth);
      bc_push_u32(&be->tmp, chunk_bit);

      core_bc_ins_t in = {
         .op    = CBC_MEM_WR,
         .flags = (uint8_t)(((mem->is_two_state && !d2s) ? CBC_F_COERCE_2S : 0)
                            | (pow2_ok ? CBC_F_POW2_INBOUNDS : 0)),
         .dst   = CORE_BC_NO_REG,
         .width = mw->bit_width > 0 ? mw->bit_width : 1u,
         .a     = meta,
      };
      if (be->has_guard)
         APUSH(defer_mw, in);
      else
         bc_push_ins(&be->tmp, &in);
      be->est_irs += 10u * core_bc_nwords(in.width);
   }
   for (unsigned i = 0; i < defer_mw.count; i++)
      bc_push_ins(&be->tmp, &defer_mw.items[i]);
   ACLEAR(defer_mw);

   mb->bc_shape_idx = bc_finish_shape(be, dd, CBC_UNIT_MW, 0,
                                      0, stride, &mb->smap_2s,
                                      shared_out, emitted_out);
   mb->mir_nodes_2s = be->out->shapes[mb->bc_shape_idx].est_irs;
   mb->mir_nodes_4s = mb->mir_nodes_2s;
}

static void bc_build_arst(bc_emit_t *be, bc_dedup_t *dd, core_arst_bank_t *ab,
                          uint32_t *shared_out, uint32_t *emitted_out)
{
   bc_reset_unit(be);
   const core_region_t *r = be->r;
   const core_sched_t *s = be->s;

   typedef struct { uint32_t slot, width, reg; bool coerce_2s; } arst_st_t;
   A(arst_st_t) defer_ar = AINIT;
   for (unsigned i = 0; i < ab->ff_ids.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[ab->ff_ids.items[i]]);
      const core_net_t *net = &(r->nets.items[ff->net_id]);
      const uint32_t slot = s->net_slot[ff->net_id];
      const int32_t val_v = ab->is_xedge ? ff->xedge_d_v : ff->rst_val_v;
      bool r2s = false;
      const uint32_t rv = bc_get_vert(be, val_v, &r2s);
      if (be->has_guard)
         APUSH(defer_ar, ((arst_st_t){ slot, net->width, rv, net->is_two_state && !r2s }));
      else
         bc_emit_store_state(be, slot, net->width, rv,
                             net->is_two_state && !r2s, false, CORE_BC_CHG_SINK);
   }
   for (unsigned i = 0; i < defer_ar.count; i++)
      bc_emit_store_state(be, defer_ar.items[i].slot, defer_ar.items[i].width,
                          defer_ar.items[i].reg, defer_ar.items[i].coerce_2s,
                          false, CORE_BC_CHG_SINK);
   ACLEAR(defer_ar);

   ab->bc_shape_idx = bc_finish_shape(be, dd, CBC_UNIT_ARST, 0,
                                      0, 0, &ab->smap_4s,
                                      shared_out, emitted_out);
   ab->mir_nodes_4s = be->out->shapes[ab->bc_shape_idx].est_irs;
}

void svcore_bc_build_region(core_region_t *r, bool share_en,
                            uint32_t *shared_out, uint32_t *emitted_out)
{
   core_sched_t *s = r->sched;
   if (s == NULL || s->failed) return;

   const char *wdenv = getenv("NVC_SVCORE_WAVE_DIRTY");
   const bool wdirty_env = (wdenv == NULL || *wdenv == '\0' || atoi(wdenv) != 0);
   const bool wdirty = wdirty_env
      && (access_has_wave_specs() || access_has_implied_full())
      && (r->mat_nets.count > 0);
   s->wave_dirty = wdirty;

   uint8_t *slot_is_pub = NULL;
   if (wdirty) {
      slot_is_pub = xcalloc_array(MAX(1u, s->n_state_words), 1);
      for (unsigned i = 0; i < r->outputs.count; i++) {
         const int32_t nid = core_net_find(r, r->outputs.items[i]);
         const uint32_t sl = s->net_slot[nid];
         if (sl == CORE_NO_SLOT) continue;
         const uint32_t nw = core_nwords(r->nets.items[nid].width);
         for (uint32_t w = 0; w < nw && sl + w < s->n_state_words; w++)
            slot_is_pub[sl + w] = 1;
      }
      for (unsigned i = 0; i < r->mat_nets.count; i++) {
         const core_mat_t *m = &(r->mat_nets.items[i]);
         if (m->is_mem) continue;
         const uint32_t cnt = m->is_scalarised ? m->nelems : 1u;
         for (uint32_t e = 0; e < cnt; e++) {
            const int32_t enid = core_net_find(r, m->raw_nid + (int32_t)e);
            const uint32_t sl = s->net_slot[enid];
            if (sl == CORE_NO_SLOT) continue;
            const uint32_t nw = core_nwords(r->nets.items[enid].width);
            for (uint32_t w = 0; w < nw && sl + w < s->n_state_words; w++)
               slot_is_pub[sl + w] = 1;
         }
      }
   }

   bool has_guard = false;
   for (unsigned i = 0; i < r->verts.count; i++) {
      if (r->verts.items[i].op == CORE_OP_GUARD) { has_guard = true; break; }
   }

   core_bc_buf_t *out = xcalloc(sizeof(core_bc_buf_t));
   bc_dedup_t dd = { 0 };
   bc_emit_t be = {
      .r           = r,
      .s           = s,
      .out         = out,
      .use_smap    = share_en,
      .wave_dirty  = wdirty,
      .has_guard   = has_guard,
      .slot_is_pub = slot_is_pub,
      .vreg        = xcalloc_array(MAX(1u, r->verts.count), sizeof(uint32_t)),
      .vgen        = xcalloc_array(MAX(1u, r->verts.count), sizeof(uint32_t)),
      .v2s         = xcalloc_array(MAX(1u, r->verts.count), 1),
      .nreg        = xcalloc_array(MAX(1u, r->nets.count), sizeof(uint32_t)),
      .ngen        = xcalloc_array(MAX(1u, r->nets.count), sizeof(uint32_t)),
      .n2s         = xcalloc_array(MAX(1u, r->nets.count), 1),
   };

   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bc_build_comb(&be, share_en ? &dd : NULL, &(s->comb_parts.items[p]), shared_out, emitted_out);
   for (unsigned l = 0; l < s->latch_steps.count; l++)
      bc_build_latch(&be, share_en ? &dd : NULL, &(s->latch_steps.items[l]), shared_out, emitted_out);
   for (unsigned b = 0; b < s->ff_banks.count; b++)
      bc_build_ff(&be, share_en ? &dd : NULL, &(s->ff_banks.items[b]), shared_out, emitted_out);
   for (unsigned m = 0; m < s->mw_banks.count; m++)
      bc_build_mw(&be, share_en ? &dd : NULL, &(s->mw_banks.items[m]), shared_out, emitted_out);
   for (unsigned a = 0; a < s->arst_banks.count; a++)
      bc_build_arst(&be, share_en ? &dd : NULL, &(s->arst_banks.items[a]), shared_out, emitted_out);

   core_bc_buf_free(&be.tmp);
   ACLEAR(be.sm.smap_vals);
   free(be.sm.rkeys);
   free(be.sm.rvals);
   free(be.vreg);
   free(be.vgen);
   free(be.v2s);
   free(be.nreg);
   free(be.ngen);
   free(be.n2s);
   free(be.scc_slot_to_out);
   free(dd.slots);
   free(slot_is_pub);

   r->bc_buf = out;
}

typedef struct {
   uint8_t  digest[32];
   uint8_t  kind;
   uint16_t flags;
   uint32_t freq;
} bc_freq_ent_t;

typedef struct {
   bc_freq_ent_t *slots;
   uint32_t       cap;
   uint32_t       count;
} bc_freq_t;

static void bc_freq_inc(bc_freq_t *ft, const core_bc_shape_t *sh)
{
   if ((ft->count + 1u) * 2u >= ft->cap) {
      const uint32_t ncap = MAX(256u, ft->cap * 2u);
      bc_freq_ent_t *ns = xcalloc_array(ncap, sizeof(bc_freq_ent_t));
      for (uint32_t k = 0; k < ft->cap; k++) {
         if (ft->slots[k].freq == 0) continue;
         uint32_t h = bc_dedup_hash(ft->slots[k].kind, ft->slots[k].flags,
                                    ft->slots[k].digest) & (ncap - 1u);
         while (ns[h].freq != 0) h = (h + 1u) & (ncap - 1u);
         ns[h] = ft->slots[k];
      }
      free(ft->slots);
      ft->slots = ns;
      ft->cap = ncap;
   }
   uint32_t h = bc_dedup_hash(sh->kind, sh->flags, sh->digest) & (ft->cap - 1u);
   while (ft->slots[h].freq != 0) {
      if (ft->slots[h].kind == sh->kind && ft->slots[h].flags == sh->flags
          && memcmp(ft->slots[h].digest, sh->digest, 32) == 0) {
         ft->slots[h].freq++;
         return;
      }
      h = (h + 1u) & (ft->cap - 1u);
   }
   memcpy(ft->slots[h].digest, sh->digest, 32);
   ft->slots[h].kind = sh->kind;
   ft->slots[h].flags = sh->flags;
   ft->slots[h].freq = 1u;
   ft->count++;
}

static uint32_t bc_freq_get(const bc_freq_t *ft, const core_bc_shape_t *sh)
{
   if (ft->cap == 0) return 0;
   uint32_t h = bc_dedup_hash(sh->kind, sh->flags, sh->digest) & (ft->cap - 1u);
   while (ft->slots[h].freq != 0) {
      if (ft->slots[h].kind == sh->kind && ft->slots[h].flags == sh->flags
          && memcmp(ft->slots[h].digest, sh->digest, 32) == 0)
         return ft->slots[h].freq;
      h = (h + 1u) & (ft->cap - 1u);
   }
   return 0;
}

static void bc_specialize_one_shape(core_bc_buf_t *b, uint32_t si,
                                    core_u32_list_t *smap_list)
{
   core_bc_shape_t *sh = &b->shapes[si];
   if (!(sh->flags & CBC_SHAPE_SMAP))
      return;
   const uint32_t *smap = smap_list->items;
   const uint32_t n_smap = smap_list->count;
   (void)n_smap;
   assert(n_smap == sh->n_smap);

   core_bc_ins_t *ins = b->ins + sh->ins_off;
   uint32_t *u32p = b->u32_pool + sh->u32_off;
   const uint64_t *u64p = b->u64_pool + sh->u64_off;
   core_bc_scc_out_t *scc_outs = b->scc_outs + sh->scc_out_off;

   for (uint32_t i = 0; i < sh->n_ins; i++) {
      core_bc_ins_t *in = &ins[i];
      switch (in->op) {
      case CBC_LOAD_STATE:
         if (!(in->flags & CBC_F_SCC_FB)) {
            assert(in->a < n_smap);
            in->a = smap[in->a];
         }
         break;
      case CBC_MEM_RD:
      case CBC_STORE_STATE:
      case CBC_LATCH_UPD:
      case CBC_STORE_NEXT:
         assert(in->a < n_smap);
         in->a = smap[in->a];
         break;
      case CBC_MEM_WR:
         assert(in->a < sh->n_u32);
         assert(u32p[in->a] < n_smap);
         u32p[in->a] = smap[u32p[in->a]];
         break;
      default:
         break;
      }
   }
   for (uint32_t k = 0; k < sh->n_scc_outs; k++) {
      assert(scc_outs[k].slot < n_smap);
      scc_outs[k].slot = smap[scc_outs[k].slot];
   }

   sh->flags &= (uint16_t)~CBC_SHAPE_SMAP;
   sh->n_smap = 0;
   bc_compute_shape_digest((core_bc_unit_kind_t)sh->kind, sh->flags,
                           sh->n_chg_groups, sh->n_regs,
                           ins, sh->n_ins, u32p, sh->n_u32,
                           u64p, sh->n_u64, scc_outs, sh->n_scc_outs,
                           0u, sh->mw_stride, sh->digest);
   smap_list->count = 0;
}

void svcore_bc_specialize_singletons(core_design_t *d)
{
   if (d == NULL) return;
   bc_freq_t ft = { 0 };

   // Pass 1: count design-wide frequency per emitted unit (not per deduped shape).
   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      core_sched_t *s = r->sched;
      if (r->opaques.count > 0 || s == NULL || s->failed || r->bc_buf == NULL)
         continue;
      const core_bc_buf_t *b = r->bc_buf;
      for (unsigned p = 0; p < s->comb_parts.count; p++)
         bc_freq_inc(&ft, &b->shapes[s->comb_parts.items[p].bc_shape_idx]);
      for (unsigned l = 0; l < s->latch_steps.count; l++)
         bc_freq_inc(&ft, &b->shapes[s->latch_steps.items[l].bc_shape_idx]);
      for (unsigned k = 0; k < s->ff_banks.count; k++)
         bc_freq_inc(&ft, &b->shapes[s->ff_banks.items[k].bc_shape_idx]);
      for (unsigned m = 0; m < s->mw_banks.count; m++)
         bc_freq_inc(&ft, &b->shapes[s->mw_banks.items[m].bc_shape_idx]);
      for (unsigned a = 0; a < s->arst_banks.count; a++)
         bc_freq_inc(&ft, &b->shapes[s->arst_banks.items[a].bc_shape_idx]);
   }

   // Pass 2: specialize count == 1 shapes to direct constant slot offsets.
   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      core_sched_t *s = r->sched;
      if (r->opaques.count > 0 || s == NULL || s->failed || r->bc_buf == NULL)
         continue;
      core_bc_buf_t *b = r->bc_buf;
      for (unsigned p = 0; p < s->comb_parts.count; p++) {
         core_comb_part_t *cp = &s->comb_parts.items[p];
         if (bc_freq_get(&ft, &b->shapes[cp->bc_shape_idx]) == 1u)
            bc_specialize_one_shape(b, cp->bc_shape_idx, &cp->smap_2s);
      }
      for (unsigned l = 0; l < s->latch_steps.count; l++) {
         core_latch_step_t *ls = &s->latch_steps.items[l];
         if (bc_freq_get(&ft, &b->shapes[ls->bc_shape_idx]) == 1u)
            bc_specialize_one_shape(b, ls->bc_shape_idx, &ls->smap_2s);
      }
      for (unsigned k = 0; k < s->ff_banks.count; k++) {
         core_ff_bank_t *bk = &s->ff_banks.items[k];
         if (bc_freq_get(&ft, &b->shapes[bk->bc_shape_idx]) == 1u)
            bc_specialize_one_shape(b, bk->bc_shape_idx, &bk->smap_2s);
      }
      for (unsigned m = 0; m < s->mw_banks.count; m++) {
         core_memwr_bank_t *mb = &s->mw_banks.items[m];
         if (bc_freq_get(&ft, &b->shapes[mb->bc_shape_idx]) == 1u)
            bc_specialize_one_shape(b, mb->bc_shape_idx, &mb->smap_2s);
      }
      for (unsigned a = 0; a < s->arst_banks.count; a++) {
         core_arst_bank_t *ab = &s->arst_banks.items[a];
         if (bc_freq_get(&ft, &b->shapes[ab->bc_shape_idx]) == 1u)
            bc_specialize_one_shape(b, ab->bc_shape_idx, &ab->smap_4s);
      }
   }

   free(ft.slots);
}

void svcore_bc_free_region(core_region_t *r)
{
   if (r == NULL || r->bc_buf == NULL)
      return;
   core_bc_buf_free(r->bc_buf);
   free(r->bc_buf);
   r->bc_buf = NULL;
}

////////////////////////////////////////////////////////////////////////////////
// Standalone Deferred Precompile Queue (zero .elab.mir dependency!)

typedef struct {
   core_bc_buf_t buf;
   uint32_t     *shape_idxs;
   uint8_t      *is_4s;
   uint32_t      count;
   uint32_t      cap;
   int           mode;
} bc_precompile_q_t;

static bc_precompile_q_t g_bc_pq;

void svcore_bc_clear_pending_precompile(void)
{
   core_bc_buf_free(&g_bc_pq.buf);
   free(g_bc_pq.shape_idxs);
   free(g_bc_pq.is_4s);
   memset(&g_bc_pq, 0, sizeof(g_bc_pq));
}

bool svcore_bc_has_pending_precompile(void)
{
   return g_bc_pq.count > 0 && g_bc_pq.mode != 0;
}

static void bc_pq_add_item(uint32_t shape_idx, uint8_t is_4s)
{
   if (g_bc_pq.count == g_bc_pq.cap) {
      g_bc_pq.cap = g_bc_pq.cap ? g_bc_pq.cap * 2u : 64u;
      g_bc_pq.shape_idxs = xrealloc_array(g_bc_pq.shape_idxs, g_bc_pq.cap, sizeof(uint32_t));
      g_bc_pq.is_4s      = xrealloc_array(g_bc_pq.is_4s, g_bc_pq.cap, sizeof(uint8_t));
   }
   g_bc_pq.shape_idxs[g_bc_pq.count] = shape_idx;
   g_bc_pq.is_4s[g_bc_pq.count] = is_4s;
   g_bc_pq.count++;
}

static uint32_t bc_buf_append_shape(core_bc_buf_t *dst, const core_bc_buf_t *src,
                                    uint32_t src_idx)
{
   const core_bc_shape_t *sh = &src->shapes[src_idx];
   const uint32_t ins_off = dst->n_ins;
   const uint32_t u32_off = dst->n_u32;
   const uint32_t u64_off = dst->n_u64;
   const uint32_t scc_off = dst->n_scc_outs;
   for (uint32_t i = 0; i < sh->n_ins; i++) bc_push_ins(dst, &src->ins[sh->ins_off + i]);
   for (uint32_t i = 0; i < sh->n_u32; i++) bc_push_u32(dst, src->u32_pool[sh->u32_off + i]);
   for (uint32_t i = 0; i < sh->n_u64; i++) bc_push_u64(dst, src->u64_pool[sh->u64_off + i]);
   for (uint32_t i = 0; i < sh->n_scc_outs; i++) bc_push_scc_out(dst, &src->scc_outs[sh->scc_out_off + i]);
   core_bc_shape_t nsh = *sh;
   nsh.ins_off = ins_off;
   nsh.u32_off = u32_off;
   nsh.u64_off = u64_off;
   nsh.scc_out_off = scc_off;
   return bc_push_shape(dst, &nsh);
}

static void bc_collect_precompile_into_pq(core_design_t *d, int mode)
{
   svcore_bc_clear_pending_precompile();
   if (d == NULL || mode == 0 || !opt_get_int(OPT_JIT_CACHE))
      return;

   bc_dedup_t dd = { 0 };
   for (unsigned i = 0; i < d->regions.count; i++) {
      const core_region_t *r = d->regions.items[i];
      const core_sched_t *s = r->sched;
      if (r->opaques.count > 0 || s == NULL || s->failed || r->bc_buf == NULL)
         continue;
      const core_bc_buf_t *rb = r->bc_buf;
      const bool pre_4s = !r->two_state_mode;
      uint32_t *remap = xmalloc_array(MAX(1u, rb->n_shapes), sizeof(uint32_t));
      for (uint32_t si = 0; si < rb->n_shapes; si++) {
         const core_bc_shape_t *sh = &rb->shapes[si];
         uint32_t found = UINT32_MAX;
         if (dd.cap > 0) {
            uint32_t h = bc_dedup_hash(sh->kind, sh->flags, sh->digest) & (dd.cap - 1u);
            while (dd.slots[h].shape_idx != 0) {
               if (dd.slots[h].kind == sh->kind && dd.slots[h].flags == sh->flags
                   && memcmp(dd.slots[h].digest, sh->digest, 32) == 0) {
                  found = dd.slots[h].shape_idx - 1u;
                  break;
               }
               h = (h + 1u) & (dd.cap - 1u);
            }
         }
         if (found == UINT32_MAX) {
            found = bc_buf_append_shape(&g_bc_pq.buf, rb, si);
            if ((dd.count + 1u) * 2u >= dd.cap) {
               const uint32_t ncap = MAX(256u, dd.cap * 2u);
               bc_dedup_ent_t *ns = xcalloc_array(ncap, sizeof(bc_dedup_ent_t));
               for (uint32_t k = 0; k < dd.cap; k++) {
                  if (dd.slots[k].shape_idx == 0) continue;
                  uint32_t h = bc_dedup_hash(dd.slots[k].kind, dd.slots[k].flags,
                                             dd.slots[k].digest) & (ncap - 1u);
                  while (ns[h].shape_idx != 0) h = (h + 1u) & (ncap - 1u);
                  ns[h] = dd.slots[k];
               }
               free(dd.slots);
               dd.slots = ns;
               dd.cap = ncap;
            }
            uint32_t h = bc_dedup_hash(sh->kind, sh->flags, sh->digest) & (dd.cap - 1u);
            while (dd.slots[h].shape_idx != 0) h = (h + 1u) & (dd.cap - 1u);
            memcpy(dd.slots[h].digest, sh->digest, 32);
            dd.slots[h].kind = sh->kind;
            dd.slots[h].flags = sh->flags;
            dd.slots[h].shape_idx = found + 1u;
            dd.count++;
            if (sh->kind == CBC_UNIT_ARST)
               bc_pq_add_item(found, 1);
            else {
               bc_pq_add_item(found, 0);
               if (pre_4s) bc_pq_add_item(found, 1);
            }
         }
         remap[si] = found;
      }
      free(remap);
   }
   free(dd.slots);
   g_bc_pq.mode = mode;
}

void svcore_bc_init_precompile(core_design_t *d, int mode)
{
   bc_collect_precompile_into_pq(d, mode);
}

static unsigned bc_precompile_queue_now(uint64_t *elapsed_us_out)
{
   unsigned queued = 0;
#ifdef ENABLE_LLVM
   if (g_bc_pq.count == 0 || g_bc_pq.mode == 0 || !opt_get_int(OPT_JIT_CACHE)) {
      svcore_bc_clear_pending_precompile();
      return 0;
   }
   const uint64_t t0 = get_timestamp_us();
   unsigned nworkers = MIN(8u, MAX(1u, thread_max_workers()));
   const char *env = getenv("NVC_JIT_WORKERS");
   if (env != NULL && *env != '\0') {
      const int req = atoi(env);
      if (req <= 0) {
         svcore_bc_clear_pending_precompile();
         return 0;
      }
      nworkers = (unsigned)req;
   }

   // Build a lightweight jit_cache_t matching runtime config
   jit_t *jit = jit_new(NULL, NULL);
   jit_register_llvm_plugin(jit);
   extern jit_cache_t *jit_get_jit_cache(jit_t *j);
   jit_cache_t *cache = jit_get_jit_cache(jit);
   unsigned hits = 0;
   queued = svcore_llvm_precompile_buf(
      cache, &g_bc_pq.buf, g_bc_pq.shape_idxs, g_bc_pq.is_4s,
      g_bc_pq.count, nworkers, g_bc_pq.mode == 1, &hits);
   jit_free(jit);

   const uint64_t elapsed_us = get_timestamp_us() - t0;
   if (elapsed_us_out != NULL) *elapsed_us_out = elapsed_us;

   const char *senv = getenv("NVC_SV_CORE_STATS");
   if ((senv && atoi(senv) > 0) || opt_get_int(OPT_ELAB_STATS) || opt_get_int(OPT_VERBOSE)) {
      printf("SVCORE-BC-PRECOMPILE: %u units, %u queued, %u cache hits, "
             "%u threads, %.1fms\n",
             g_bc_pq.count, queued, hits, nworkers,
             (double)elapsed_us / 1000.0);
      fflush(stdout);
   }
#else
   (void)elapsed_us_out;
#endif
   svcore_bc_clear_pending_precompile();
   return queued;
}

void svcore_bc_run_precompile(void)
{
   (void)bc_precompile_queue_now(NULL);
}

void svcore_bc_precompile_design(core_design_t *d, int mode)
{
   bc_collect_precompile_into_pq(d, mode);
   uint64_t us = 0;
   const unsigned queued = bc_precompile_queue_now(&us);
   if (d != NULL) {
      d->precompile_units = queued;
      d->precompile_us = us;
   }
}

void svcore_bc_census_design(core_design_t *d, bool share_en)
{
   if (d == NULL) return;
   bc_dedup_t dd_norm = { 0 };
   uint32_t total = 0, distinct = 0, shared = 0;
   for (unsigned i = 0; i < d->regions.count; i++) {
      const core_region_t *r = d->regions.items[i];
      if (r->opaques.count > 0 || r->sched == NULL || r->sched->failed || r->bc_buf == NULL)
         continue;
      const core_bc_buf_t *b = r->bc_buf;
      const core_sched_t *s = r->sched;
      const unsigned n_u = s->comb_parts.count + s->latch_steps.count
         + s->ff_banks.count + s->mw_banks.count + s->arst_banks.count;
      total += n_u;
      for (uint32_t si = 0; si < b->n_shapes; si++) {
         const core_bc_shape_t *sh = &b->shapes[si];
         bool hit = false;
         if (dd_norm.cap > 0) {
            uint32_t h = bc_dedup_hash(sh->kind, sh->flags, sh->digest) & (dd_norm.cap - 1u);
            while (dd_norm.slots[h].shape_idx != 0) {
               if (dd_norm.slots[h].kind == sh->kind && dd_norm.slots[h].flags == sh->flags
                   && memcmp(dd_norm.slots[h].digest, sh->digest, 32) == 0) {
                  hit = true; break;
               }
               h = (h + 1u) & (dd_norm.cap - 1u);
            }
         }
         if (!hit) {
            distinct++;
            if ((dd_norm.count + 1u) * 2u >= dd_norm.cap) {
               const uint32_t ncap = MAX(256u, dd_norm.cap * 2u);
               bc_dedup_ent_t *ns = xcalloc_array(ncap, sizeof(bc_dedup_ent_t));
               for (uint32_t k = 0; k < dd_norm.cap; k++) {
                  if (dd_norm.slots[k].shape_idx == 0) continue;
                  uint32_t h = bc_dedup_hash(dd_norm.slots[k].kind, dd_norm.slots[k].flags,
                                             dd_norm.slots[k].digest) & (ncap - 1u);
                  while (ns[h].shape_idx != 0) h = (h + 1u) & (ncap - 1u);
                  ns[h] = dd_norm.slots[k];
               }
               free(dd_norm.slots);
               dd_norm.slots = ns;
               dd_norm.cap = ncap;
            }
            uint32_t h = bc_dedup_hash(sh->kind, sh->flags, sh->digest) & (dd_norm.cap - 1u);
            while (dd_norm.slots[h].shape_idx != 0) h = (h + 1u) & (dd_norm.cap - 1u);
            memcpy(dd_norm.slots[h].digest, sh->digest, 32);
            dd_norm.slots[h].kind = sh->kind;
            dd_norm.slots[h].flags = sh->flags;
            dd_norm.slots[h].shape_idx = distinct;
            dd_norm.count++;
         }
         else {
            shared++;
         }
      }
   }
   free(dd_norm.slots);
   if (share_en) {
      d->emitted_units = distinct;
      d->shared_units += shared;
   }
   else {
      d->shared_units = 0;
      d->emitted_units = total;
   }
   const char *cenv = getenv("NVC_SV_CORE_CENSUS");
   if (cenv != NULL && *cenv != '\0' && atoi(cenv) > 0) {
      d->census_units = total;
      d->census_exact = total;
      d->census_shape = distinct;
   }
}
