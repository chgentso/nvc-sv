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
#include "array.h"
#include "ident.h"
#include "option.h"
#include "svcore/core-ir.h"
#include "vlog/vlog-node.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CORE_OPT_MAX_ITERS     4
#define CORE_OPT_MAX_PIN_CHAIN 128

static bool core_stats_enabled(void)
{
   const char *env = getenv("NVC_SV_CORE_STATS");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      return true;
   env = getenv("NVC_SV_CORE_DUMP");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      return true;
   return opt_get_int(OPT_ELAB_STATS) || opt_get_int(OPT_RT_STATS)
      || opt_get_int(OPT_VERBOSE);
}

static bool core_noopt_enabled(void)
{
   const char *env = getenv("NVC_SV_CORE_NOOPT");
   return env != NULL && *env != '\0' && atoi(env) > 0;
}

static inline uint64_t width_mask64(uint32_t w)
{
   return w >= 64 ? UINT64_MAX : (w == 0 ? 0 : ((UINT64_C(1) << w) - 1));
}

static inline uint64_t word_mask(uint32_t width, uint32_t widx)
{
   const uint32_t nw = core_nwords(width);
   if (widx + 1u < nw)
      return UINT64_MAX;
   const uint32_t rem = width & 63u;
   return rem == 0 ? UINT64_MAX : width_mask64(rem);
}

static inline bool net_is_state_boundary(const core_net_t *net)
{
   return net->is_mem
      || (net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH
                        | CORE_NET_ASTAR_UNFIRED | CORE_NET_SVA_HIST)) != 0;
}

static inline bool net_is_pure_comb(const core_net_t *net)
{
   return !net_is_state_boundary(net) && net->driver_v >= 0;
}

// A net that nothing drives or writes keeps its constant initial value for
// the whole run (e.g. reg [63:0] INIT_REG = INIT; in a cell model): the
// constant init vertex, or -1.  A materialised net is only read from
// outside the region; writable cut points carry CORE_NET_WRITABLE.
static int32_t net_const_init_v(const core_region_t *r, const core_net_t *net)
{
   if (net->driver_v >= 0 || net->init_v < 0 || net->is_mem
       || net->alias_to >= 0 || net->slice_wrs.count > 0
       || (net->flags & ~(uint32_t)(CORE_NET_CONST
                                    | CORE_NET_MATERIALISED
                                    | CORE_NET_SV_SIG)) != 0)
      return -1;
   const core_vert_t *iv = &(r->verts.items[net->init_v]);
   if (iv->op != CORE_OP_CONST || iv->width != net->width)
      return -1;
   return net->init_v;
}

////////////////////////////////////////////////////////////////////////////////
// 4-State Constant Inspection & Multi-Word Arithmetic Helpers

static inline const uint64_t *const_a_ptr(const core_region_t *r,
                                          const core_vert_t *v)
{
   return r->const_a.items + v->const_off;
}

static inline const uint64_t *const_b_ptr(const core_region_t *r,
                                          const core_vert_t *v)
{
   return r->const_b.items + v->const_off;
}

static bool const_has_xz(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (cb[i] != 0)
         return true;
   }
   return false;
}

static bool const_has_u(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      const uint64_t wm = word_mask(v->width, i);
      if ((~ca[i] & cb[i] & wm) != 0)
         return true;
   }
   return false;
}

static bool const_has_z(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if ((~ca[i] & cb[i]) != 0)
         return true;
   }
   return false;
}

static bool const_is_def1(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if ((ca[i] & ~cb[i]) != 0)
         return true;
   }
   return false;
}

static bool const_is_def0(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if ((ca[i] | cb[i]) != 0)
         return false;
   }
   return true;
}

static bool const_is_all1(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (cb[i] != 0 || ca[i] != word_mask(v->width, i))
         return false;
   }
   return true;
}

static bool const_is_all_xz(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (cb[i] != word_mask(v->width, i))
         return false;
   }
   return true;
}

static bool const_is_all_z(const core_region_t *r, const core_vert_t *v)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (ca[i] != 0 || cb[i] != word_mask(v->width, i))
         return false;
   }
   return true;
}

static bool const_is_u64(const core_region_t *r, const core_vert_t *v,
                         uint64_t *out)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (cb[i] != 0)
         return false;
      if (i > 0 && ca[i] != 0)
         return false;
   }
   *out = ca[0];
   return true;
}

static bool const_is_i64(const core_region_t *r, const core_vert_t *v,
                         int64_t *out)
{
   assert(v->op == CORE_OP_CONST);
   const uint64_t *ca = const_a_ptr(r, v);
   const uint64_t *cb = const_b_ptr(r, v);
   for (uint32_t i = 0; i < v->const_nwords; i++) {
      if (cb[i] != 0)
         return false;
   }
   if (v->const_nwords == 1) {
      uint64_t val = ca[0];
      if (v->width < 64u && (val & (UINT64_C(1) << (v->width - 1u))))
         val |= ~width_mask64(v->width);
      *out = (int64_t)val;
      return true;
   }
   const bool neg = (ca[0] & (UINT64_C(1) << 63)) != 0;
   for (uint32_t i = 1; i < v->const_nwords; i++) {
      const uint64_t exp = neg ? word_mask(v->width, i) : 0u;
      if (ca[i] != exp)
         return false;
   }
   *out = (int64_t)ca[0];
   return true;
}

static void mw_add(const uint64_t *a, const uint64_t *b, uint32_t width,
                   uint32_t nw, uint64_t *out)
{
   uint64_t carry = 0;
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t s1 = a[i] + b[i];
      const uint64_t c1 = (s1 < a[i]) ? 1u : 0u;
      const uint64_t s2 = s1 + carry;
      const uint64_t c2 = (s2 < s1) ? 1u : 0u;
      carry = c1 | c2;
      out[i] = s2 & word_mask(width, i);
   }
}

static void mw_sub(const uint64_t *a, const uint64_t *b, uint32_t width,
                   uint32_t nw, uint64_t *out)
{
   uint64_t borrow = 0;
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t b1 = (a[i] < b[i]) ? 1u : 0u;
      const uint64_t d1 = a[i] - b[i];
      const uint64_t b2 = (d1 < borrow) ? 1u : 0u;
      const uint64_t d2 = d1 - borrow;
      borrow = b1 | b2;
      out[i] = d2 & word_mask(width, i);
   }
}

static void mw_mul(const uint64_t *a, const uint64_t *b, uint32_t width,
                   uint32_t nw, uint64_t *out)
{
   if (nw == 1) {
      out[0] = (a[0] * b[0]) & word_mask(width, 0);
      return;
   }
   const uint32_t nl = nw * 2u;
   uint64_t *al = xcalloc_array(nl, sizeof(uint64_t));
   uint64_t *bl = xcalloc_array(nl, sizeof(uint64_t));
   uint64_t *acc = xcalloc_array(nl, sizeof(uint64_t));
   for (uint32_t i = 0; i < nw; i++) {
      al[2 * i]     = a[i] & UINT32_MAX;
      al[2 * i + 1] = a[i] >> 32;
      bl[2 * i]     = b[i] & UINT32_MAX;
      bl[2 * i + 1] = b[i] >> 32;
   }
   for (uint32_t i = 0; i < nl; i++) {
      uint64_t carry = 0;
      for (uint32_t j = 0; i + j < nl; j++) {
         const uint64_t sum = acc[i + j] + al[i] * bl[j] + carry;
         acc[i + j] = sum & UINT32_MAX;
         carry = sum >> 32;
      }
   }
   for (uint32_t i = 0; i < nw; i++)
      out[i] = (acc[2 * i] | (acc[2 * i + 1] << 32)) & word_mask(width, i);
   free(al);
   free(bl);
   free(acc);
}

static int mw_cmp_unsigned(const uint64_t *a, const uint64_t *b, uint32_t nw)
{
   for (int i = (int)nw - 1; i >= 0; i--) {
      if (a[i] < b[i]) return -1;
      if (a[i] > b[i]) return 1;
   }
   return 0;
}

static int mw_cmp_signed(const uint64_t *a, const uint64_t *b, uint32_t width,
                         uint32_t nw)
{
   const uint64_t sbit = UINT64_C(1) << ((width - 1u) & 63u);
   const uint64_t at = a[nw - 1] ^ sbit;
   const uint64_t bt = b[nw - 1] ^ sbit;
   if (at < bt) return -1;
   if (at > bt) return 1;
   for (int i = (int)nw - 2; i >= 0; i--) {
      if (a[i] < b[i]) return -1;
      if (a[i] > b[i]) return 1;
   }
   return 0;
}

static void mw_divmod_ex(const uint64_t *a, const uint64_t *b, uint32_t width,
                         uint32_t nw, bool is_signed, bool is_div, bool is_vmod,
                         uint64_t *out)
{
   if (nw == 1) {
      if (is_signed) {
         const uint32_t sh = 64u - width;
         const int64_t sa = (int64_t)(a[0] << sh) >> sh;
         const int64_t sb = (int64_t)(b[0] << sh) >> sh;
         uint64_t r;
         if (width == 64 && sa == INT64_MIN && sb == -1)
            r = is_div ? (uint64_t)INT64_MIN : 0;
         else if (is_div)
            r = (uint64_t)(sa / sb);
         else {
            const int64_t rem = sa % sb;
            if (is_vmod && rem != 0 && ((sa < 0) != (sb < 0)))
               r = (uint64_t)(rem + sb);
            else
               r = (uint64_t)rem;
         }
         out[0] = r & word_mask(width, 0);
      }
      else {
         const uint64_t r = is_div ? (a[0] / b[0]) : (a[0] % b[0]);
         out[0] = r & word_mask(width, 0);
      }
      return;
   }

   uint64_t *num = xcalloc_array(nw, sizeof(uint64_t));
   uint64_t *den = xcalloc_array(nw, sizeof(uint64_t));
   uint64_t *q   = xcalloc_array(nw, sizeof(uint64_t));
   uint64_t *rem = xcalloc_array(nw, sizeof(uint64_t));
   uint64_t *zeros = xcalloc_array(nw, sizeof(uint64_t));

   bool neg_l = false, neg_r = false;
   if (is_signed) {
      const uint32_t mb = (width - 1u) & 63u;
      neg_l = ((a[nw - 1] >> mb) & 1u) != 0;
      neg_r = ((b[nw - 1] >> mb) & 1u) != 0;
      if (neg_l) mw_sub(zeros, a, width, nw, num);
      else       memcpy(num, a, nw * sizeof(uint64_t));
      if (neg_r) mw_sub(zeros, b, width, nw, den);
      else       memcpy(den, b, nw * sizeof(uint64_t));
   }
   else {
      memcpy(num, a, nw * sizeof(uint64_t));
      memcpy(den, b, nw * sizeof(uint64_t));
   }

   for (int bit = (int)width - 1; bit >= 0; bit--) {
      uint64_t carry = (num[(uint32_t)bit / 64u] >> ((uint32_t)bit & 63u)) & 1u;
      for (uint32_t i = 0; i < nw; i++) {
         const uint64_t nxt = rem[i] >> 63;
         rem[i] = ((rem[i] << 1) | carry) & word_mask(width, i);
         carry = nxt;
      }
      if (mw_cmp_unsigned(rem, den, nw) >= 0) {
         mw_sub(rem, den, width, nw, rem);
         q[(uint32_t)bit / 64u] |= UINT64_C(1) << ((uint32_t)bit & 63u);
      }
   }

   uint64_t *raw = is_div ? q : rem;
   bool rem_nz = false;
   if (!is_div) {
      for (uint32_t i = 0; i < nw; i++)
         if (rem[i] != 0) { rem_nz = true; break; }
   }
   if (is_signed && (is_div ? (neg_l ^ neg_r) : neg_l))
      mw_sub(zeros, raw, width, nw, out);
   else
      memcpy(out, raw, nw * sizeof(uint64_t));
   if (is_signed && is_vmod && rem_nz && (neg_l != neg_r))
      mw_add(out, b, width, nw, out);

   free(num);
   free(den);
   free(q);
   free(rem);
   free(zeros);
}

static uint32_t mw_rot_amount(const uint64_t *b, uint32_t bwidth, bool b_signed,
                              uint32_t width, bool is_left)
{
   if (width <= 1u)
      return 0;
   const uint32_t bnw = core_nwords(bwidth);
   bool neg = false;
   uint64_t stk[8];
   uint64_t *mag = bnw <= 8 ? stk : xcalloc_array(bnw, sizeof(uint64_t));
   if (b_signed) {
      const uint32_t mb = (bwidth - 1u) & 63u;
      neg = ((b[bnw - 1] >> mb) & 1u) != 0;
   }
   if (neg) {
      uint64_t zstk[8] = { 0 };
      uint64_t *zeros = bnw <= 8 ? zstk : xcalloc_array(bnw, sizeof(uint64_t));
      mw_sub(zeros, b, bwidth, bnw, mag);
      if (zeros != zstk) free(zeros);
   }
   else {
      memcpy(mag, b, bnw * sizeof(uint64_t));
   }
   uint64_t m = 0;
   if ((width & (width - 1u)) == 0) {
      m = mag[0] & (uint64_t)(width - 1u);
   }
   else {
      const uint64_t w64 = width;
      for (int bi = (int)bwidth - 1; bi >= 0; bi--) {
         m = (m << 1) | ((mag[(uint32_t)bi / 64u] >> ((uint32_t)bi & 63u)) & 1u);
         if (m >= w64)
            m -= w64;
      }
   }
   if (mag != stk) free(mag);
   const bool eff_left = is_left ^ neg;
   if (m == 0) return 0;
   return eff_left ? (uint32_t)m : (uint32_t)(width - m);
}

static void mw_shift_plane(const uint64_t *src, uint32_t width, uint32_t nw,
                           uint64_t sh, core_op_t op, uint64_t fill_word,
                           uint64_t *dst)
{
   if (sh >= width) {
      const uint64_t pad = (op == CORE_OP_ASHR) ? fill_word : 0;
      for (uint32_t i = 0; i < nw; i++)
         dst[i] = pad & word_mask(width, i);
      return;
   }

   const uint32_t wsh = (uint32_t)(sh / 64u);
   const uint32_t bsh = (uint32_t)(sh & 63u);

   if (op == CORE_OP_SHL) {
      for (uint32_t i = 0; i < nw; i++) {
         if (i < wsh) {
            dst[i] = 0;
            continue;
         }
         const uint32_t si = i - wsh;
         uint64_t v = bsh == 0 ? src[si] : (src[si] << bsh);
         if (bsh != 0 && si > 0)
            v |= (src[si - 1] >> (64u - bsh));
         dst[i] = v & word_mask(width, i);
      }
   }
   else {
      uint64_t top_ext = src[nw - 1];
      if (op == CORE_OP_ASHR && (width & 63u) != 0)
         top_ext |= fill_word & ~width_mask64(width & 63u);
      const uint64_t pad = (op == CORE_OP_ASHR) ? fill_word : 0;
      for (uint32_t i = 0; i < nw; i++) {
         const uint32_t si = i + wsh;
         if (si >= nw) {
            dst[i] = pad & word_mask(width, i);
            continue;
         }
         const uint64_t cur = (si == nw - 1) ? top_ext : src[si];
         uint64_t v = bsh == 0 ? cur : (cur >> bsh);
         if (bsh != 0) {
            const uint64_t nxt = (si + 1 < nw)
               ? ((si + 1 == nw - 1) ? top_ext : src[si + 1]) : pad;
            v |= (nxt << (64u - bsh));
         }
         dst[i] = v & word_mask(width, i);
      }
   }
}

////////////////////////////////////////////////////////////////////////////////
// Optimizer Context & Vertex Builders

typedef A(int32_t) i32_list_t;

typedef struct {
   core_region_t *r;
   int32_t       *repl;
   uint32_t       repl_cap;
   uint8_t       *net_in_scc;
   uint8_t       *vert_in_scc;
   uint32_t       vert_in_scc_cap;
   bool           changed;
} opt_ctx_t;

static void opt_ensure_cap(opt_ctx_t *oc, uint32_t needed)
{
   if (needed <= oc->repl_cap)
      return;
   uint32_t ncap = oc->repl_cap ? oc->repl_cap : 64u;
   while (ncap < needed)
      ncap *= 2u;
   oc->repl = xrealloc_array(oc->repl, ncap, sizeof(int32_t));
   oc->vert_in_scc = xrealloc_array(oc->vert_in_scc, ncap, sizeof(uint8_t));
   for (uint32_t i = oc->repl_cap; i < ncap; i++) {
      oc->repl[i] = (int32_t)i;
      oc->vert_in_scc[i] = 0;
   }
   oc->repl_cap = ncap;
   oc->vert_in_scc_cap = ncap;
}

static inline int32_t opt_resolve(opt_ctx_t *oc, int32_t vid)
{
   if (vid < 0)
      return -1;
   int32_t cur = vid;
   unsigned guard = 0;
   while (cur >= 0 && oc->repl[cur] != cur && guard++ < 1024)
      cur = oc->repl[cur];
   int32_t x = vid;
   while (x >= 0 && oc->repl[x] != cur && oc->repl[x] != x) {
      int32_t nxt = oc->repl[x];
      oc->repl[x] = cur;
      x = nxt;
   }
   return cur;
}

static inline void opt_redirect(opt_ctx_t *oc, int32_t from, int32_t to)
{
   to = opt_resolve(oc, to);
   if (to < 0 || to == from)
      return;
   assert(oc->r->verts.items[from].width == oc->r->verts.items[to].width);
   oc->repl[from] = to;
   oc->changed = true;
}

static int32_t opt_alloc_vert(opt_ctx_t *oc, core_op_t op, uint32_t width,
                              bool is_signed, bool is_two_state, bool no_z)
{
   core_region_t *r = oc->r;
   const int32_t id = (int32_t)r->verts.count;
   core_vert_t v = {
      .id           = id,
      .op           = op,
      .width        = width > 0 ? width : 1u,
      .is_signed    = is_signed ? 1u : 0u,
      .is_two_state = is_two_state ? 1u : 0u,
      .flags        = no_z ? CORE_VERT_NO_Z : 0u,
      .a            = -1,
      .b            = -1,
      .c            = -1,
      .aux_id       = -1,
   };
   APUSH(r->verts, v);
   opt_ensure_cap(oc, r->verts.count);
   oc->repl[id] = id;
   oc->vert_in_scc[id] = 0;
   return id;
}

static int32_t opt_make_const(opt_ctx_t *oc, uint32_t width, bool is_signed,
                              const uint64_t *a, const uint64_t *b)
{
   core_region_t *r = oc->r;
   const uint32_t nw = core_nwords(width);
   bool two_s = true;
   bool no_z = true;
   const uint32_t off = r->const_a.count;
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t wm = word_mask(width, i);
      const uint64_t va = a[i] & wm;
      const uint64_t vb = b != NULL ? (b[i] & wm) : 0;
      if (vb != 0) two_s = false;
      if ((~va & vb) != 0) no_z = false;
      APUSH(r->const_a, va);
      APUSH(r->const_b, vb);
   }
   const int32_t id = opt_alloc_vert(oc, CORE_OP_CONST, width, is_signed,
                                     two_s, no_z);
   core_vert_t *v = &(r->verts.items[id]);
   v->const_off = off;
   v->const_nwords = nw;
   return id;
}

static int32_t opt_make_const_u64(opt_ctx_t *oc, uint32_t width,
                                  uint64_t a0, uint64_t b0)
{
   const uint32_t nw = core_nwords(width);
   uint64_t buf_a[4] = {0}, buf_b[4] = {0};
   uint64_t *pa = buf_a, *pb = buf_b;
   if (nw > 4) {
      pa = xcalloc_array(nw, sizeof(uint64_t));
      pb = xcalloc_array(nw, sizeof(uint64_t));
   }
   pa[0] = a0;
   pb[0] = b0;
   const int32_t id = opt_make_const(oc, width, false, pa, pb);
   if (nw > 4) { free(pa); free(pb); }
   return id;
}

static int32_t opt_make_const_fill(opt_ctx_t *oc, uint32_t width,
                                   uint64_t a_fill, uint64_t b_fill)
{
   const uint32_t nw = core_nwords(width);
   uint64_t buf_a[4] = {}, buf_b[4] = {};
   uint64_t *pa = buf_a, *pb = buf_b;
   if (nw > 4) {
      pa = xmalloc_array(nw, sizeof(uint64_t));
      pb = xmalloc_array(nw, sizeof(uint64_t));
   }
   for (uint32_t i = 0; i < nw; i++) {
      const uint64_t wm = word_mask(width, i);
      pa[i] = a_fill & wm;
      pb[i] = b_fill & wm;
   }
   const int32_t id = opt_make_const(oc, width, false, pa, pb);
   if (nw > 4) { free(pa); free(pb); }
   return id;
}

static int32_t opt_make_extract(opt_ctx_t *oc, int32_t src, uint32_t lo,
                                uint32_t w)
{
   src = opt_resolve(oc, src);
   const core_vert_t *sv = &(oc->r->verts.items[src]);
   if (lo == 0 && w == sv->width)
      return src;
   const bool k2s = (lo + w <= sv->width) && (sv->is_two_state != 0);
   const bool nz = (sv->flags & CORE_VERT_NO_Z) != 0;
   const int32_t id = opt_alloc_vert(oc, CORE_OP_EXTRACT, w, false, k2s, nz);
   core_vert_t *v = &(oc->r->verts.items[id]);
   v->a = src;
   v->bit_lo = lo;
   return id;
}

static int32_t opt_make_zext(opt_ctx_t *oc, int32_t src, uint32_t w)
{
   src = opt_resolve(oc, src);
   const core_vert_t *sv = &(oc->r->verts.items[src]);
   if (w == sv->width)
      return src;
   const bool k2s = (sv->is_two_state != 0);
   const bool nz = (sv->flags & CORE_VERT_NO_Z) != 0;
   const int32_t id = opt_alloc_vert(oc, CORE_OP_ZEXT, w, false, k2s, nz);
   oc->r->verts.items[id].a = src;
   return id;
}

static int32_t opt_make_not(opt_ctx_t *oc, int32_t src)
{
   src = opt_resolve(oc, src);
   const core_vert_t *sv = &(oc->r->verts.items[src]);
   const int32_t id = opt_alloc_vert(oc, CORE_OP_NOT, sv->width, false,
                                     sv->is_two_state != 0, true);
   oc->r->verts.items[id].a = src;
   return id;
}

static int32_t opt_make_red_or(opt_ctx_t *oc, int32_t src)
{
   src = opt_resolve(oc, src);
   const core_vert_t *sv = &(oc->r->verts.items[src]);
   if (sv->width == 1 && (sv->flags & CORE_VERT_NO_Z))
      return src;
   const int32_t id = opt_alloc_vert(oc, CORE_OP_RED_OR, 1, false,
                                     sv->is_two_state != 0, true);
   oc->r->verts.items[id].a = src;
   return id;
}

static int32_t opt_make_mux_if(opt_ctx_t *oc, int32_t c, int32_t t, int32_t f)
{
   c = opt_resolve(oc, c);
   t = opt_resolve(oc, t);
   f = opt_resolve(oc, f);
   if (t == f)
      return t;
   const core_vert_t *tv = &(oc->r->verts.items[t]);
   const core_vert_t *fv = &(oc->r->verts.items[f]);
   const bool k2s = (tv->is_two_state && fv->is_two_state);
   const bool nz = ((tv->flags & CORE_VERT_NO_Z) && (fv->flags & CORE_VERT_NO_Z));
   const int32_t id = opt_alloc_vert(oc, CORE_OP_MUX_IF, tv->width, false,
                                     k2s, nz);
   core_vert_t *v = &(oc->r->verts.items[id]);
   v->a = c;
   v->b = t;
   v->c = f;
   return id;
}

static int32_t opt_make_concat(opt_ctx_t *oc, const int32_t *args,
                               uint32_t nargs, uint32_t width)
{
   if (nargs == 1)
      return opt_resolve(oc, args[0]);
   core_region_t *r = oc->r;
   bool k2s = true, nz = true;
   const uint32_t off = r->arg_pool.count;
   for (uint32_t i = 0; i < nargs; i++) {
      const int32_t a = opt_resolve(oc, args[i]);
      const core_vert_t *av = &(r->verts.items[a]);
      if (!av->is_two_state) k2s = false;
      if (!(av->flags & CORE_VERT_NO_Z)) nz = false;
      APUSH(r->arg_pool, a);
   }
   const int32_t id = opt_alloc_vert(oc, CORE_OP_CONCAT, width, false, k2s, nz);
   core_vert_t *v = &(r->verts.items[id]);
   v->arg_off = off;
   v->nargs = nargs;
   return id;
}

////////////////////////////////////////////////////////////////////////////////
// Step 0: Canonicalize Nets & Resolve Clock / Async-Reset Signal Bits

static void opt_resolve_signal_bit(core_region_t *r, int32_t *net_id,
                                   uint32_t *bit)
{
   int32_t nid = core_net_find(r, *net_id);
   uint32_t b = *bit;
   for (unsigned depth = 0; depth < 64; depth++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if (!net_is_pure_comb(net))
         break;
      int32_t dv = net->driver_v;
      uint32_t cur_b = b;
      bool advanced = false;
      for (unsigned inner = 0; inner < 16 && dv >= 0; inner++) {
         const core_vert_t *v = &(r->verts.items[dv]);
         if (v->op == CORE_OP_NET_RD && v->a >= 0) {
            const int32_t src_nid = core_net_find(r, v->a);
            if (src_nid == nid || cur_b >= r->nets.items[src_nid].width)
               break;
            nid = src_nid;
            b = cur_b;
            advanced = true;
            break;
         }
         else if (v->op == CORE_OP_EXTRACT && v->a >= 0 && cur_b < v->width) {
            cur_b += v->bit_lo;
            dv = v->a;
         }
         else if (v->op == CORE_OP_ZEXT && v->a >= 0
                  && cur_b < r->verts.items[v->a].width) {
            dv = v->a;
         }
         else if (v->op == CORE_OP_CONCAT) {
            uint32_t pos = 0;
            int32_t hit = -1;
            uint32_t hit_b = 0;
            for (int k = (int)v->nargs - 1; k >= 0; k--) {
               const int32_t elem = r->arg_pool.items[v->arg_off + (uint32_t)k];
               const uint32_t ew = r->verts.items[elem].width;
               if (cur_b >= pos && cur_b < pos + ew) {
                  hit = elem;
                  hit_b = cur_b - pos;
                  break;
               }
               pos += ew;
            }
            if (hit < 0)
               break;
            dv = hit;
            cur_b = hit_b;
         }
         else if (v->op == CORE_OP_PART_INSERT) {
            if (cur_b >= v->bit_lo && cur_b < v->bit_lo + v->ins_width
                && v->b >= 0) {
               cur_b -= v->bit_lo;
               dv = v->b;
            }
            else if (v->a >= 0) {
               dv = v->a;
            }
            else
               break;
         }
         else
            break;
      }
      if (!advanced)
         break;
   }
   *net_id = nid;
   *bit = b;
}

// Bit b of a constant operand when it is 0 or 1, else -1
static int opt_const_bit(const core_region_t *r, int32_t vid, uint32_t b)
{
   if (vid < 0)
      return -1;
   const core_vert_t *v = &(r->verts.items[vid]);
   if (v->op != CORE_OP_CONST || b >= v->width)
      return -1;
   const uint32_t w = b / 64, k = b % 64;
   if ((r->const_b.items[v->const_off + w] >> k) & 1)
      return -1;
   return (int)((r->const_a.items[v->const_off + w] >> k) & 1);
}

// The clock of an edge-triggered process through a zero-delay inverter or
// XOR with a constant (the polarity select CLK ^ NEG_CLK of a cell model):
// posedge (c ^ 0) is posedge c and posedge (c ^ 1) or posedge ~c is negedge
// c, x and z included (IEEE 1800-2017 9.4.2), so the process belongs to the
// clock domain of c instead of a derived one per cell
static void opt_resolve_clock(core_region_t *r, int32_t *net_id,
                              uint32_t *bit, core_edge_t *edge, uint8_t *t0)
{
   opt_resolve_signal_bit(r, net_id, bit);
   if (*edge != CORE_EDGE_POS && *edge != CORE_EDGE_NEG)
      return;

   for (unsigned depth = 0; depth < 16; depth++) {
      const core_net_t *net = &(r->nets.items[*net_id]);
      if (!net_is_pure_comb(net))
         return;
      // The domain of the original net has the time-zero edge of a
      // derived comb clock (x to its first value); keep that rule
      if (!(*t0 & CORE_CLK_T0_COMB)
          && ((net->flags & (CORE_NET_FF | CORE_NET_LATCH)) != 0
              || net->init_v >= 0))
         return;
      int32_t vid = net->driver_v;
      uint32_t b = *bit;
      bool flip = false, through = false;
      int32_t nid = -1;
      for (unsigned steps = 0; steps < 16 && vid >= 0 && nid < 0; steps++) {
         const core_vert_t *v = &(r->verts.items[vid]);
         if (b >= v->width)
            return;
         switch (v->op) {
         case CORE_OP_NET_RD:
            if (v->a < 0)
               return;
            nid = v->a;
            break;
         case CORE_OP_EXTRACT:
            b += v->bit_lo;
            vid = v->a;
            break;
         case CORE_OP_ZEXT:
         case CORE_OP_SEXT:
            if (v->a < 0 || b >= r->verts.items[v->a].width)
               return;
            vid = v->a;
            break;
         case CORE_OP_NOT:
            flip = !flip;
            through = true;
            vid = v->a;
            break;
         case CORE_OP_XOR:
            {
               int c;
               if ((c = opt_const_bit(r, v->b, b)) >= 0)
                  vid = v->a;
               else if ((c = opt_const_bit(r, v->a, b)) >= 0)
                  vid = v->b;
               else
                  return;
               flip = flip ^ (c == 1);
               through = true;
            }
            break;
         default:
            return;
         }
      }
      if (nid < 0 || !through)
         return;

      nid = core_net_find(r, nid);
      if (nid == *net_id || b >= r->nets.items[nid].width)
         return;
      if (!(*t0 & CORE_CLK_T0_COMB))
         *t0 = CORE_CLK_T0_COMB | (net->is_two_state ? CORE_CLK_T0_2S : 0);
      *net_id = nid;
      *bit = b;
      if (flip) {
         *edge = (*edge == CORE_EDGE_POS) ? CORE_EDGE_NEG : CORE_EDGE_POS;
         *t0 ^= CORE_CLK_T0_INV;
      }
      opt_resolve_signal_bit(r, net_id, bit);
   }
}

// A net that nothing drives, writes or initialises (an unconnected clock
// pin of a cell) never changes: no edge of it ever triggers a process
static bool opt_net_never_changes(const core_region_t *r, int32_t nid)
{
   const core_net_t *net = &(r->nets.items[nid]);
   return net->driver_v < 0 && net->init_v < 0 && !net->is_mem
      && net->alias_to < 0 && net->slice_wrs.count == 0
      && (net->flags & ~(uint32_t)(CORE_NET_MATERIALISED | CORE_NET_CLOCK
                                   | CORE_NET_ASYNC_RST | CORE_NET_SV_SIG)) == 0;
}

static void opt_canonicalize_nets(core_region_t *r)
{
   for (unsigned i = 0; i < r->nets.count; i++)
      r->nets.items[i].flags &= ~(CORE_NET_CLOCK | CORE_NET_ASYNC_RST);

   for (unsigned i = 0; i < r->inputs.count; i++)
      r->inputs.items[i] = core_net_find(r, r->inputs.items[i]);
   for (unsigned i = 0; i < r->outputs.count; i++)
      r->outputs.items[i] = core_net_find(r, r->outputs.items[i]);
   for (unsigned i = 0; i < r->memories.count; i++)
      r->memories.items[i] = core_net_find(r, r->memories.items[i]);

   // The processes clocked by nets that never change share one clock
   // domain instead of one each
   int32_t never_net = -1;
   for (unsigned i = 0; i < r->ffs.count; i++) {
      core_ff_t *ff = &(r->ffs.items[i]);
      ff->net_id = core_net_find(r, ff->net_id);
      opt_resolve_clock(r, &ff->clk_net, &ff->clk_bit, &ff->clk_edge,
                        &ff->clk_t0);
      if (opt_net_never_changes(r, ff->clk_net)) {
         // Only the time-zero edge of a derived clock (which depends on
         // the edge and the inversion in two-state) can trigger these
         if (never_net < 0)
            never_net = ff->clk_net;
         ff->clk_net = never_net;
         ff->clk_bit = 0;
         if (ff->clk_t0 == 0)
            ff->clk_edge = CORE_EDGE_POS;
      }
      r->nets.items[ff->clk_net].flags |= CORE_NET_CLOCK;
      if (ff->rst_net >= 0) {
         opt_resolve_signal_bit(r, &ff->rst_net, &ff->rst_bit);
         r->nets.items[ff->rst_net].flags |= CORE_NET_ASYNC_RST;
      }
      if (ff->xedge_rst_net >= 0) {
         opt_resolve_signal_bit(r, &ff->xedge_rst_net, &ff->xedge_rst_bit);
         r->nets.items[ff->xedge_rst_net].flags |= CORE_NET_ASYNC_RST;
      }
   }
   for (unsigned i = 0; i < r->latches.count; i++)
      r->latches.items[i].net_id = core_net_find(r, r->latches.items[i].net_id);
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      core_memwr_t *mw = &(r->memwrs.items[i]);
      mw->mem_id = core_net_find(r, mw->mem_id);
      opt_resolve_clock(r, &mw->clk_net, &mw->clk_bit, &mw->clk_edge,
                        &mw->clk_t0);
      r->nets.items[mw->clk_net].flags |= CORE_NET_CLOCK;
      if (mw->rst_net >= 0) {
         opt_resolve_signal_bit(r, &mw->rst_net, &mw->rst_bit);
         r->nets.items[mw->rst_net].flags |= CORE_NET_ASYNC_RST;
      }
      if (mw->xedge_rst_net >= 0) {
         opt_resolve_signal_bit(r, &mw->xedge_rst_net, &mw->xedge_rst_bit);
         r->nets.items[mw->xedge_rst_net].flags |= CORE_NET_ASYNC_RST;
      }
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      core_viol_t *vl = &(r->viols.items[i]);
      if (vl->clk_net >= 0) {
         opt_resolve_signal_bit(r, &vl->clk_net, &vl->clk_bit);
         r->nets.items[vl->clk_net].flags |= CORE_NET_CLOCK;
      }
      if (vl->rst_net >= 0) {
         opt_resolve_signal_bit(r, &vl->rst_net, &vl->rst_bit);
         r->nets.items[vl->rst_net].flags |= CORE_NET_ASYNC_RST;
      }
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      core_sva_t *sv = &(r->svas.items[i]);
      if (sv->clk_net >= 0) {
         opt_resolve_signal_bit(r, &sv->clk_net, &sv->clk_bit);
         r->nets.items[sv->clk_net].flags |= CORE_NET_CLOCK;
      }
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->out_nid >= 0)
         sh->out_nid = core_net_find(r, sh->out_nid);
   }
   for (unsigned i = 0; i < r->verts.count; i++) {
      core_vert_t *v = &(r->verts.items[i]);
      if ((v->op == CORE_OP_NET_RD || v->op == CORE_OP_MEM_RD) && v->a >= 0)
         v->a = core_net_find(r, v->a);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Graph Dependencies, Tarjan SCC & Topological Order

static void opt_collect_deps(const core_region_t *r,
                             const int32_t *latch_of_net,
                             const uint8_t *latch_self_read,
                             int32_t vid, i32_list_t *out)
{
   const core_vert_t *v = &(r->verts.items[vid]);
   switch (v->op) {
   case CORE_OP_CONST:
   case CORE_OP_OPAQUE:
   case CORE_OP_FF:
   case CORE_OP_MEM_WR:
      break;
   case CORE_OP_COUNT:
      should_not_reach_here();

   case CORE_OP_NET_RD:
      if (v->a >= 0) {
         const core_net_t *net = &(r->nets.items[v->a]);
         if (net->flags & CORE_NET_LATCH) {
            if (latch_of_net != NULL && latch_self_read != NULL) {
               const int32_t lv = latch_of_net[v->a];
               if (lv >= 0 && !latch_self_read[v->a])
                  APUSH(*out, lv);
            }
         }
         else if (net_is_pure_comb(net)) {
            APUSH(*out, net->driver_v);
         }
      }
      break;

   case CORE_OP_MEM_RD:
      if (v->b >= 0) APUSH(*out, v->b);
      if (v->c >= 0) APUSH(*out, v->c);
      break;

   case CORE_OP_NOT:
   case CORE_OP_LNOT:
   case CORE_OP_NEG:
   case CORE_OP_ABS:
   case CORE_OP_COERCE_2S:
   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
   case CORE_OP_RED_AND:
   case CORE_OP_RED_OR:
   case CORE_OP_RED_XOR:
   case CORE_OP_RED_NAND:
   case CORE_OP_RED_NOR:
   case CORE_OP_RED_XNOR:
   case CORE_OP_ZEXT:
   case CORE_OP_SEXT:
   case CORE_OP_EXTRACT:
   case CORE_OP_CONST_LUT:
      if (v->a >= 0) APUSH(*out, v->a);
      break;

   case CORE_OP_CASE_ARM:
      if (v->subkind == CORE_ARM_PREDS) {
         for (uint32_t k = 0; k < v->nargs; k++) {
            const int32_t arg = r->arg_pool.items[v->arg_off + k];
            if (arg >= 0)
               APUSH(*out, arg);
         }
      }
      else if (v->a >= 0) {
         APUSH(*out, v->a);
      }
      break;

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
   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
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
   case CORE_OP_CASE_MATCH:
   case CORE_OP_DYN_EXTRACT:
   case CORE_OP_PART_INSERT:
   case CORE_OP_LATCH:
   case CORE_OP_GUARD:
      if (v->a >= 0) APUSH(*out, v->a);
      if (v->b >= 0) APUSH(*out, v->b);
      break;

   case CORE_OP_MUX_IF:
   case CORE_OP_TERNARY:
      if (v->a >= 0) APUSH(*out, v->a);
      if (v->b >= 0) APUSH(*out, v->b);
      if (v->c >= 0) APUSH(*out, v->c);
      break;

   case CORE_OP_CONCAT:
   case CORE_OP_CASE_SEL:
   case CORE_OP_DYN_INSERT:
      for (uint32_t k = 0; k < v->nargs; k++) {
         const int32_t arg = r->arg_pool.items[v->arg_off + k];
         if (arg >= 0)
            APUSH(*out, arg);
      }
      break;
   }
}

static void opt_bypass_slice_extracts(core_region_t *r)
{
   for (unsigned i = 0; i < r->verts.count; i++) {
      core_vert_t *v = &(r->verts.items[i]);
      if (v->op != CORE_OP_EXTRACT || v->a < 0)
         continue;

      int32_t src = v->a;
      uint32_t lo = v->bit_lo;
      const uint32_t w = v->width;
      bool changed = false;

      for (unsigned depth = 0; depth < 16; depth++) {
         const core_vert_t *sv = &(r->verts.items[src]);
         int32_t drv = src;
         if (sv->op == CORE_OP_NET_RD && sv->a >= 0) {
            const core_net_t *net = &(r->nets.items[sv->a]);
            if (!net_is_pure_comb(net))
               break;
            drv = net->driver_v;
            if (drv < 0 || drv == (int32_t)i)
               break;
         }

         const core_vert_t *dv = &(r->verts.items[drv]);
         if (dv->op == CORE_OP_CONCAT && lo + w <= dv->width) {
            uint32_t pos = 0;
            int32_t hit = -1;
            uint32_t hit_lo = 0;
            for (int k = (int)dv->nargs - 1; k >= 0; k--) {
               const int32_t elem = r->arg_pool.items[dv->arg_off + (uint32_t)k];
               const uint32_t ew = r->verts.items[elem].width;
               if (lo >= pos && lo + w <= pos + ew) {
                  hit = elem;
                  hit_lo = lo - pos;
                  break;
               }
               pos += ew;
            }
            if (hit >= 0 && hit != (int32_t)i) {
               src = hit;
               lo = hit_lo;
               changed = true;
               continue;
            }
            break;
         }
         else if (dv->op == CORE_OP_PART_INSERT && lo + w <= dv->width) {
            const uint32_t ins_lo = dv->bit_lo;
            const uint32_t ins_hi = ins_lo + dv->ins_width;
            if (lo >= ins_lo && lo + w <= ins_hi
                && dv->b >= 0 && dv->b != (int32_t)i) {
               src = dv->b;
               lo = lo - ins_lo;
               changed = true;
               continue;
            }
            else if ((lo + w <= ins_lo || lo >= ins_hi)
                     && dv->a >= 0 && dv->a != (int32_t)i) {
               src = dv->a;
               changed = true;
               continue;
            }
            break;
         }
         else if (dv->op == CORE_OP_EXTRACT && lo + w <= dv->width
                  && dv->a >= 0 && dv->a != (int32_t)i) {
            src = dv->a;
            lo = dv->bit_lo + lo;
            changed = true;
            continue;
         }
         else if (dv->op == CORE_OP_NET_RD && drv != src && drv != (int32_t)i) {
            src = drv;
            changed = true;
            continue;
         }
         break;
      }

      if (changed) {
         v->a = src;
         v->bit_lo = lo;
         r->opt.n_slice_simps++;
      }
   }
}

typedef struct {
   int32_t  v;
   uint32_t edge_i;
} opt_tarjan_frame_t;

// Compute reachability, Tarjan SCCs, and topological order (deps before users).
static void opt_compute_topo_and_sccs(opt_ctx_t *oc, i32_list_t *topo_out)
{
   core_region_t *r = oc->r;
   const uint32_t nnets = r->nets.count;
   const uint32_t nverts = r->verts.count;

   memset(oc->net_in_scc, 0, MAX(1u, nnets));
   memset(oc->vert_in_scc, 0, MAX(1u, nverts));
   topo_out->count = 0;

   int32_t *latch_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   for (uint32_t i = 0; i < nnets; i++)
      latch_of_net[i] = -1;
   for (unsigned i = 0; i < r->latches.count; i++)
      latch_of_net[r->latches.items[i].net_id] = r->latches.items[i].vert_id;

   uint8_t *latch_self_read LOCAL = xcalloc_array(MAX(1u, nnets), sizeof(uint8_t));
   if (r->latches.count > 0) {
      uint32_t *seen LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint32_t));
      uint32_t stamp = 0;
      i32_list_t stack = AINIT;
      i32_list_t deps = AINIT;
      for (unsigned li = 0; li < r->latches.count; li++) {
         const core_latch_t *lt = &(r->latches.items[li]);
         const int32_t target_nid = lt->net_id;
         stamp++;
         stack.count = 0;
         if (lt->en_v >= 0) APUSH(stack, lt->en_v);
         if (lt->d_v >= 0)  APUSH(stack, lt->d_v);
         while (stack.count > 0) {
            const int32_t u = APOP(stack);
            if (u < 0 || seen[u] == stamp) continue;
            seen[u] = stamp;
            const core_vert_t *uv = &(r->verts.items[u]);
            if (uv->op == CORE_OP_NET_RD && uv->a == target_nid) {
               latch_self_read[target_nid] = 1;
               break;
            }
            if (uv->op == CORE_OP_LATCH) continue;
            deps.count = 0;
            opt_collect_deps(r, latch_of_net, latch_self_read, u, &deps);
            for (unsigned k = 0; k < deps.count; k++) {
               if (deps.items[k] >= 0 && seen[deps.items[k]] != stamp)
                  APUSH(stack, deps.items[k]);
            }
         }
      }
      ACLEAR(stack);
      ACLEAR(deps);
   }

   // Reachability from all roots
   uint8_t *live LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
   i32_list_t work = AINIT;
   for (uint32_t i = 0; i < nnets; i++) {
      const core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0)
         continue;
      if ((net->flags & (CORE_NET_OUTPUT | CORE_NET_MATERIALISED
                         | CORE_NET_CLOCK | CORE_NET_ASYNC_RST
                         | CORE_NET_GUARD_ROOT)) != 0
          && net_is_pure_comb(net))
         APUSH(work, net->driver_v);
      if (net->init_v >= 0)
         APUSH(work, net->init_v);
   }
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      if (ff->vert_id >= 0)   APUSH(work, ff->vert_id);
      if (ff->d_v >= 0)       APUSH(work, ff->d_v);
      if (ff->en_v >= 0)      APUSH(work, ff->en_v);
      if (ff->rst_val_v >= 0) APUSH(work, ff->rst_val_v);
      if (ff->xedge_d_v >= 0) APUSH(work, ff->xedge_d_v);
   }
   for (unsigned i = 0; i < r->latches.count; i++) {
      const core_latch_t *lt = &(r->latches.items[i]);
      if (lt->vert_id >= 0) APUSH(work, lt->vert_id);
      if (lt->en_v >= 0)    APUSH(work, lt->en_v);
      if (lt->d_v >= 0)     APUSH(work, lt->d_v);
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->vert_id >= 0) APUSH(work, mw->vert_id);
      if (mw->en_v >= 0)    APUSH(work, mw->en_v);
      if (mw->addr_v >= 0)  APUSH(work, mw->addr_v);
      if (mw->data_v >= 0)  APUSH(work, mw->data_v);
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      const core_viol_t *vl = &(r->viols.items[i]);
      if (vl->cond_v >= 0)     APUSH(work, vl->cond_v);
      if (vl->rst_cond_v >= 0) APUSH(work, vl->rst_cond_v);
      if (vl->sel_v >= 0)      APUSH(work, vl->sel_v);
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      const core_sva_t *sv = &(r->svas.items[i]);
      if (sv->leaf_mask_v >= 0) APUSH(work, sv->leaf_mask_v);
      if (sv->dis_v >= 0)       APUSH(work, sv->dis_v);
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      const core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->arg_v >= 0)  APUSH(work, sh->arg_v);
      if (sh->gate_v >= 0) APUSH(work, sh->gate_v);
   }
   for (unsigned i = 0; i < r->opaques.count; i++) {
      if (r->opaques.items[i].vert_id >= 0)
         APUSH(work, r->opaques.items[i].vert_id);
   }

   i32_list_t deps = AINIT;
   uint32_t n_live = 0;
   uint8_t *as_pushed LOCAL = r->astars.count > 0
      ? xcalloc_array(r->astars.count, sizeof(uint8_t)) : NULL;
   do {
      while (work.count > 0) {
         const int32_t u = APOP(work);
         if (u < 0 || live[u])
            continue;
         live[u] = 1;
         n_live++;
         deps.count = 0;
         opt_collect_deps(r, latch_of_net, latch_self_read, u, &deps);
         for (unsigned k = 0; k < deps.count; k++) {
            const int32_t d = deps.items[k];
            if (d >= 0 && !live[d])
               APUSH(work, d);
         }
      }
      for (unsigned ai = 0; ai < r->astars.count; ai++) {
         if (as_pushed[ai])
            continue;
         const core_astar_t *as = &(r->astars.items[ai]);
         if (as->unfired_nid < 0)
            continue;
         const int32_t rdv = r->nets.items[as->unfired_nid].rd_vert;
         if (rdv >= 0 && live[rdv]) {
            as_pushed[ai] = 1;
            for (unsigned j = 0; j < as->sens_nets.count; j++) {
               const int32_t snid = core_net_find(r, as->sens_nets.items[j]);
               const core_net_t *sn = &(r->nets.items[snid]);
               if (net_is_pure_comb(sn) && sn->driver_v >= 0 && !live[sn->driver_v])
                  APUSH(work, sn->driver_v);
            }
         }
      }
   } while (work.count > 0);
   ACLEAR(work);

   // Build CSR adjacency over live vertices
   uint32_t *adj_off LOCAL = xcalloc_array(nverts + 1u, sizeof(uint32_t));
   i32_list_t adj_dst = AINIT;
   ARESERVE(adj_dst, n_live * 2u + 16u);
   for (uint32_t u = 0; u < nverts; u++) {
      adj_off[u] = adj_dst.count;
      if (!live[u])
         continue;
      deps.count = 0;
      opt_collect_deps(r, latch_of_net, latch_self_read, (int32_t)u, &deps);
      for (unsigned k = 0; k < deps.count; k++) {
         const int32_t d = deps.items[k];
         if (d >= 0 && live[d])
            APUSH(adj_dst, d);
      }
   }
   adj_off[nverts] = adj_dst.count;
   ACLEAR(deps);

   // Iterative Tarjan
   int32_t *disc LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   int32_t *low LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   uint8_t *on_stack LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
   for (uint32_t i = 0; i < nverts; i++)
      disc[i] = -1;

   i32_list_t tstack = AINIT;
   A(opt_tarjan_frame_t) callstack = AINIT;
   ARESERVE(*topo_out, n_live + 16u);

   int32_t timer = 0;
   for (uint32_t root = 0; root < nverts; root++) {
      if (!live[root] || disc[root] >= 0)
         continue;

      disc[root] = low[root] = timer++;
      APUSH(tstack, (int32_t)root);
      on_stack[root] = 1;
      opt_tarjan_frame_t f0 = { .v = (int32_t)root, .edge_i = adj_off[root] };
      APUSH(callstack, f0);

      while (callstack.count > 0) {
         opt_tarjan_frame_t *fr = &(callstack.items[callstack.count - 1]);
         const int32_t v = fr->v;
         const uint32_t end = adj_off[v + 1];
         if (fr->edge_i < end) {
            const int32_t w = adj_dst.items[fr->edge_i++];
            if (disc[w] < 0) {
               disc[w] = low[w] = timer++;
               APUSH(tstack, w);
               on_stack[w] = 1;
               opt_tarjan_frame_t fn = { .v = w, .edge_i = adj_off[w] };
               APUSH(callstack, fn);
            }
            else if (on_stack[w] && disc[w] < low[v]) {
               low[v] = disc[w];
            }
         }
         else {
            callstack.count--;
            if (callstack.count > 0) {
               const int32_t pv = callstack.items[callstack.count - 1].v;
               if (low[v] < low[pv])
                  low[pv] = low[v];
            }
            if (low[v] == disc[v]) {
               const uint32_t start = topo_out->count;
               while (true) {
                  const int32_t w = APOP(tstack);
                  on_stack[w] = 0;
                  APUSH(*topo_out, w);
                  if (w == v)
                     break;
               }
               const uint32_t sz = topo_out->count - start;
               bool nontriv = (sz > 1);
               if (!nontriv && sz == 1) {
                  for (uint32_t ei = adj_off[v]; ei < adj_off[v + 1]; ei++) {
                     if (adj_dst.items[ei] == v) {
                        nontriv = true;
                        break;
                     }
                  }
               }
               if (nontriv) {
                  for (uint32_t k = start; k < topo_out->count; k++) {
                     const int32_t sv = topo_out->items[k];
                     oc->vert_in_scc[sv] = 1;
                     if (r->verts.items[sv].op == CORE_OP_NET_RD
                         && r->verts.items[sv].a >= 0)
                        oc->net_in_scc[r->verts.items[sv].a] = 1;
                  }
               }
            }
         }
      }
   }

   ACLEAR(tstack);
   ACLEAR(callstack);
   ACLEAR(adj_dst);
}

////////////////////////////////////////////////////////////////////////////////
// 4-State Constant Folding (100% Exact IEEE 1800, Matching core-emit.c)

static int32_t fold_unary_const(opt_ctx_t *oc, const core_vert_t *v,
                                const core_vert_t *av)
{
   core_region_t *r = oc->r;
   if ((v->flags & CORE_VERT_IEEE_WARN) != 0) {
      const uint64_t *cb = const_b_ptr(r, av);
      for (uint32_t i = 0; i < av->const_nwords; i++)
         if (cb[i] != 0)
            return -1;
   }
   const uint32_t width = v->width;
   const uint32_t nw = core_nwords(width);
   const uint32_t anw = av->const_nwords;
   const uint64_t *aa = const_a_ptr(r, av);
   const uint64_t *ab = const_b_ptr(r, av);

   uint64_t buf_a[4] = {0}, buf_b[4] = {0};
   uint64_t *ra = buf_a, *rb = buf_b;
   if (nw > 4) {
      ra = xcalloc_array(nw, sizeof(uint64_t));
      rb = xcalloc_array(nw, sizeof(uint64_t));
   }

   switch (v->op) {
   case CORE_OP_COERCE_2S:
      for (uint32_t i = 0; i < nw; i++) {
         const uint64_t wm = word_mask(width, i);
         ra[i] = (aa[i] & ~ab[i]) & wm;
         rb[i] = 0u;
      }
      break;

   case CORE_OP_TRI0:
      for (uint32_t i = 0; i < nw; i++) {
         const uint64_t wm = word_mask(width, i);
         ra[i] = aa[i] & wm;
         rb[i] = (aa[i] & ab[i]) & wm;
      }
      break;

   case CORE_OP_TRI1:
      for (uint32_t i = 0; i < nw; i++) {
         const uint64_t wm = word_mask(width, i);
         ra[i] = (aa[i] | ab[i]) & wm;
         rb[i] = (aa[i] & ab[i]) & wm;
      }
      break;

   case CORE_OP_NOT:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            rb[i] = ab[i] & wm;
            ra[i] = (vhdl_op ? (aa[i] ^ ~ab[i]) : (~aa[i] | ab[i])) & wm;
         }
      }
      break;

   case CORE_OP_LNOT:
   case CORE_OP_RED_NOR:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         const bool any_d1 = const_is_def1(r, av);
         const bool any_u = const_has_xz(r, av);
         const bool has_u = vhdl_op && const_has_u(r, av);
         rb[0] = (!any_d1 && any_u) ? 1u : 0u;
         ra[0] = (rb[0] && vhdl_op) ? (has_u ? 0u : 1u) : (any_d1 ? 0u : 1u);
      }
      break;

   case CORE_OP_RED_OR:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         const bool any_d1 = const_is_def1(r, av);
         const bool any_u = const_has_xz(r, av);
         const bool has_u = vhdl_op && const_has_u(r, av);
         rb[0] = (!any_d1 && any_u) ? 1u : 0u;
         ra[0] = (rb[0] && vhdl_op) ? (has_u ? 0u : 1u) : ((any_d1 || any_u) ? 1u : 0u);
      }
      break;

   case CORE_OP_RED_AND:
   case CORE_OP_RED_NAND:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         bool any_d0 = false;
         for (uint32_t i = 0; i < anw; i++) {
            const uint64_t wm = word_mask(av->width, i);
            if ((~aa[i] & ~ab[i] & wm) != 0) {
               any_d0 = true;
               break;
            }
         }
         const bool any_u = const_has_xz(r, av);
         const bool has_u = vhdl_op && const_has_u(r, av);
         rb[0] = (!any_d0 && any_u) ? 1u : 0u;
         if (rb[0] && vhdl_op)
            ra[0] = has_u ? 0u : 1u;
         else if (v->op == CORE_OP_RED_AND)
            ra[0] = (!any_d0) ? 1u : 0u;
         else
            ra[0] = (any_d0 || any_u) ? 1u : 0u;
      }
      break;

   case CORE_OP_RED_XOR:
   case CORE_OP_RED_XNOR:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         if (const_has_xz(r, av)) {
            ra[0] = (vhdl_op && const_has_u(r, av)) ? 0u : 1u;
            rb[0] = 1u;
         }
         else {
            uint64_t p = 0;
            for (uint32_t i = 0; i < anw; i++)
               p ^= aa[i];
            p = (uint64_t)(__builtin_parityll(p) & 1);
            if (v->op == CORE_OP_RED_XNOR)
               p ^= 1u;
            ra[0] = p;
            rb[0] = 0u;
         }
      }
      break;

   case CORE_OP_NEG:
      if (const_has_xz(r, av)) {
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            ra[i] = wm;
            rb[i] = wm;
         }
      }
      else {
         uint64_t zbuf[4] = {0};
         uint64_t *zeros = nw <= 4 ? zbuf : xcalloc_array(nw, sizeof(uint64_t));
         mw_sub(zeros, aa, width, nw, ra);
         if (nw > 4) free(zeros);
      }
      break;

   case CORE_OP_ABS:
      if (const_has_xz(r, av)) {
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            ra[i] = wm;
            rb[i] = wm;
         }
      }
      else {
         const uint32_t mb = (width - 1u) & 63u;
         const bool neg = ((aa[nw - 1u] >> mb) & 1u) != 0;
         if (neg) {
            uint64_t zbuf[4] = {0};
            uint64_t *zeros = nw <= 4 ? zbuf : xcalloc_array(nw, sizeof(uint64_t));
            mw_sub(zeros, aa, width, nw, ra);
            if (nw > 4) free(zeros);
         }
         else {
            for (uint32_t i = 0; i < nw; i++)
               ra[i] = aa[i] & word_mask(width, i);
         }
      }
      break;

   case CORE_OP_ZEXT:
      {
         const uint32_t copy = MIN(anw, nw);
         for (uint32_t i = 0; i < copy; i++) {
            const uint64_t wm = word_mask(width, i);
            ra[i] = aa[i] & wm;
            rb[i] = ab[i] & wm;
         }
      }
      break;

   case CORE_OP_SEXT:
      {
         const uint32_t sw = av->width;
         const uint32_t msb_w = (sw - 1u) / 64u;
         const uint32_t msb_b = (sw - 1u) & 63u;
         const uint64_t fa = ((aa[msb_w] >> msb_b) & 1u) ? UINT64_MAX : 0;
         const uint64_t fb = ((ab[msb_w] >> msb_b) & 1u) ? UINT64_MAX : 0;
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            if (i < msb_w) {
               ra[i] = aa[i] & wm;
               rb[i] = ab[i] & wm;
            }
            else if (i == msb_w) {
               const uint32_t rem = sw & 63u;
               if (rem != 0) {
                  const uint64_t hi_m = ~width_mask64(rem);
                  ra[i] = (aa[i] | (fa & hi_m)) & wm;
                  rb[i] = (ab[i] | (fb & hi_m)) & wm;
               }
               else {
                  ra[i] = aa[i] & wm;
                  rb[i] = ab[i] & wm;
               }
            }
            else {
               ra[i] = fa & wm;
               rb[i] = fb & wm;
            }
         }
      }
      break;

   default:
      if (nw > 4) { free(ra); free(rb); }
      return -1;
   }

   const int32_t cid = opt_make_const(oc, width, v->is_signed != 0, ra, rb);
   if (nw > 4) { free(ra); free(rb); }
   return cid;
}

static int32_t fold_binary_const(opt_ctx_t *oc, const core_vert_t *v,
                                 const core_vert_t *lv, const core_vert_t *rv)
{
   core_region_t *r = oc->r;
   if ((v->flags & CORE_VERT_IEEE_WARN) != 0) {
      const uint64_t *clb = const_b_ptr(r, lv);
      const uint64_t *crb = const_b_ptr(r, rv);
      for (uint32_t i = 0; i < lv->const_nwords; i++)
         if (clb[i] != 0)
            return -1;
      for (uint32_t i = 0; i < rv->const_nwords; i++)
         if (crb[i] != 0)
            return -1;
   }
   const uint32_t width = v->width;
   const uint32_t nw = core_nwords(width);
   const uint64_t *la = const_a_ptr(r, lv);
   const uint64_t *lb = const_b_ptr(r, lv);
   const uint64_t *ra = const_a_ptr(r, rv);
   const uint64_t *rb = const_b_ptr(r, rv);

   uint64_t buf_a[4] = {0}, buf_b[4] = {0};
   uint64_t *oa = buf_a, *ob = buf_b;
   if (nw > 4) {
      oa = xcalloc_array(nw, sizeof(uint64_t));
      ob = xcalloc_array(nw, sizeof(uint64_t));
   }

   switch (v->op) {
   case CORE_OP_AND:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            const uint64_t b = (lb[i] & (ra[i] | rb[i])) | (rb[i] & (la[i] | lb[i]));
            ob[i] = b & wm;
            oa[i] = (vhdl_op ? (la[i] & ra[i]) : ((la[i] & ra[i]) | b)) & wm;
         }
      }
      break;

   case CORE_OP_OR:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            const uint64_t d1_l = la[i] & ~lb[i];
            const uint64_t d1_r = ra[i] & ~rb[i];
            const uint64_t b = (lb[i] & ~d1_r) | (rb[i] & ~d1_l);
            ob[i] = b & wm;
            if (vhdl_op) {
               const uint64_t has_u = (~la[i] & lb[i]) | (~ra[i] & rb[i]);
               oa[i] = (d1_l | d1_r | (b & ~has_u)) & wm;
            }
            else
               oa[i] = (d1_l | d1_r | b) & wm;
         }
      }
      break;

   case CORE_OP_XOR:
   case CORE_OP_XNOR:
      {
         const bool vhdl_op = ((r->flags & CORE_REG_VHDL) != 0)
            && ((v->flags & CORE_VERT_SV_4S) == 0);
         for (uint32_t i = 0; i < nw; i++) {
            const uint64_t wm = word_mask(width, i);
            uint64_t x = la[i] ^ ra[i];
            if (v->op == CORE_OP_XNOR) x = ~x;
            const uint64_t b = lb[i] | rb[i];
            ob[i] = b & wm;
            if (vhdl_op) {
               const uint64_t has_u = (~la[i] & lb[i]) | (~ra[i] & rb[i]);
               oa[i] = ((x & ~b) | (b & ~has_u)) & wm;
            }
            else
               oa[i] = (x | b) & wm;
         }
      }
      break;

   case CORE_OP_ADD:
   case CORE_OP_SUB:
   case CORE_OP_MUL:
      if (const_has_xz(r, lv) || const_has_xz(r, rv)) {
         for (uint32_t i = 0; i < nw; i++)
            oa[i] = ob[i] = word_mask(width, i);
      }
      else if (v->op == CORE_OP_ADD)
         mw_add(la, ra, width, nw, oa);
      else if (v->op == CORE_OP_SUB)
         mw_sub(la, ra, width, nw, oa);
      else
         mw_mul(la, ra, width, nw, oa);
      break;

   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
      {
         bool r_zero = true;
         for (uint32_t i = 0; i < nw; i++) {
            if (ra[i] != 0) { r_zero = false; break; }
         }
         if (r_zero || const_has_xz(r, lv) || const_has_xz(r, rv)) {
            if (!r->two_state_mode) {
               for (uint32_t i = 0; i < nw; i++)
                  oa[i] = ob[i] = word_mask(width, i);
            }
         }
         else {
            mw_divmod_ex(la, ra, width, nw, v->is_signed != 0,
                         v->op == CORE_OP_DIV, v->op == CORE_OP_VMOD, oa);
         }
      }
      break;

   case CORE_OP_ROL:
   case CORE_OP_ROR:
      if (const_has_xz(r, rv)) {
         for (uint32_t i = 0; i < nw; i++)
            oa[i] = ob[i] = word_mask(width, i);
      }
      else if (width <= 1u) {
         for (uint32_t i = 0; i < nw; i++) {
            oa[i] = la[i] & word_mask(width, i);
            ob[i] = lb[i] & word_mask(width, i);
         }
      }
      else {
         const uint32_t k = mw_rot_amount(ra, rv->width, v->subkind != 0,
                                          width, v->op == CORE_OP_ROL);
         if (k == 0) {
            for (uint32_t i = 0; i < nw; i++) {
               oa[i] = la[i] & word_mask(width, i);
               ob[i] = lb[i] & word_mask(width, i);
            }
         }
         else {
            uint64_t lbuf[4], hbuf[4];
            uint64_t *lo = nw <= 4 ? lbuf : xcalloc_array(nw, sizeof(uint64_t));
            uint64_t *hi = nw <= 4 ? hbuf : xcalloc_array(nw, sizeof(uint64_t));
            mw_shift_plane(la, width, nw, k, CORE_OP_SHL, 0, lo);
            mw_shift_plane(la, width, nw, width - k, CORE_OP_SHR, 0, hi);
            for (uint32_t i = 0; i < nw; i++)
               oa[i] = (lo[i] | hi[i]) & word_mask(width, i);
            mw_shift_plane(lb, width, nw, k, CORE_OP_SHL, 0, lo);
            mw_shift_plane(lb, width, nw, width - k, CORE_OP_SHR, 0, hi);
            for (uint32_t i = 0; i < nw; i++)
               ob[i] = (lo[i] | hi[i]) & word_mask(width, i);
            if (nw > 4) { free(lo); free(hi); }
         }
      }
      break;

   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
      if (const_has_xz(r, rv)) {
         for (uint32_t i = 0; i < nw; i++)
            oa[i] = ob[i] = word_mask(width, i);
      }
      else {
         bool hi_nz = false;
         for (uint32_t i = 1; i < rv->const_nwords; i++) {
            if (ra[i] != 0) { hi_nz = true; break; }
         }
         const uint64_t sh = hi_nz ? (uint64_t)width : ra[0];
         const uint32_t msb_b = (width - 1u) & 63u;
         const uint64_t fill_a = (v->op == CORE_OP_ASHR && ((la[nw - 1] >> msb_b) & 1u))
            ? UINT64_MAX : 0;
         const uint64_t fill_b = (v->op == CORE_OP_ASHR && ((lb[nw - 1] >> msb_b) & 1u))
            ? UINT64_MAX : 0;
         mw_shift_plane(la, width, nw, sh, v->op, fill_a, oa);
         mw_shift_plane(lb, width, nw, sh, v->op, fill_b, ob);
      }
      break;

   case CORE_OP_EQ:
   case CORE_OP_NEQ:
      {
         bool has_diff = false, has_unk = false;
         for (uint32_t i = 0; i < lv->const_nwords; i++) {
            const uint64_t uw = lb[i] | rb[i];
            if (uw != 0) has_unk = true;
            if (((la[i] ^ ra[i]) & ~uw) != 0) { has_diff = true; break; }
         }
         if (has_diff) {
            oa[0] = (v->op == CORE_OP_NEQ) ? 1u : 0u;
            ob[0] = 0u;
         }
         else if (has_unk) {
            oa[0] = 1u;
            ob[0] = 1u;
         }
         else {
            oa[0] = (v->op == CORE_OP_EQ) ? 1u : 0u;
            ob[0] = 0u;
         }
      }
      break;

   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
      {
         bool eq = true;
         for (uint32_t i = 0; i < lv->const_nwords; i++) {
            if (la[i] != ra[i] || lb[i] != rb[i]) { eq = false; break; }
         }
         oa[0] = (v->op == CORE_OP_CEQ ? eq : !eq) ? 1u : 0u;
         ob[0] = 0u;
      }
      break;

   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
      if (const_has_xz(r, lv) || const_has_xz(r, rv)) {
         oa[0] = 1u;
         ob[0] = 1u;
      }
      else {
         const int c = v->is_signed
            ? mw_cmp_signed(la, ra, lv->width, lv->const_nwords)
            : mw_cmp_unsigned(la, ra, lv->const_nwords);
         bool res = false;
         switch (v->op) {
         case CORE_OP_LT: res = (c < 0); break;
         case CORE_OP_LE: res = (c <= 0); break;
         case CORE_OP_GT: res = (c > 0); break;
         case CORE_OP_GE: res = (c >= 0); break;
         default: should_not_reach_here();
         }
         oa[0] = res ? 1u : 0u;
         ob[0] = 0u;
      }
      break;

   case CORE_OP_LAND:
   case CORE_OP_LOR:
      {
         const bool d1_l = const_is_def1(r, lv);
         const bool d1_r = const_is_def1(r, rv);
         const bool d0_l = const_is_def0(r, lv);
         const bool d0_r = const_is_def0(r, rv);
         const bool is_t = (v->op == CORE_OP_LAND) ? (d1_l && d1_r) : (d1_l || d1_r);
         const bool is_f = (v->op == CORE_OP_LAND) ? (d0_l || d0_r) : (d0_l && d0_r);
         oa[0] = (!is_f) ? 1u : 0u;
         ob[0] = (!is_t && !is_f) ? 1u : 0u;
      }
      break;

   case CORE_OP_CASE_MATCH:
      {
         const vlog_case_kind_t ck = (vlog_case_kind_t)v->subkind;
         uint64_t diff = 0;
         for (uint32_t i = 0; i < lv->const_nwords; i++) {
            const uint64_t wm = word_mask(lv->width, i);
            if (ck == V_CASE_NORMAL) {
               diff |= (la[i] ^ ra[i]) | (lb[i] ^ rb[i]);
            }
            else if (ck == V_CASE_Z) {
               const uint64_t zs = ~la[i] & lb[i];
               const uint64_t zp = ~ra[i] & rb[i];
               const uint64_t cmp = ~(zs | zp) & wm;
               diff |= ((la[i] ^ ra[i]) | (lb[i] ^ rb[i])) & cmp;
            }
            else {
               const uint64_t cmp = ~(lb[i] | rb[i]) & wm;
               diff |= (la[i] ^ ra[i]) & cmp;
            }
         }
         oa[0] = (diff == 0) ? 1u : 0u;
         ob[0] = 0u;
      }
      break;

   default:
      if (nw > 4) { free(oa); free(ob); }
      return -1;
   }

   const int32_t cid = opt_make_const(oc, width, v->is_signed != 0, oa, ob);
   if (nw > 4) { free(oa); free(ob); }
   return cid;
}

static int32_t fold_extract_const(opt_ctx_t *oc, const core_vert_t *sv,
                                  uint32_t lo, uint32_t width)
{
   core_region_t *r = oc->r;
   const uint32_t nw = core_nwords(width);
   const uint64_t *sa = const_a_ptr(r, sv);
   const uint64_t *sb = const_b_ptr(r, sv);

   uint64_t buf_a[4] = {0}, buf_b[4] = {0};
   uint64_t *oa = buf_a, *ob = buf_b;
   if (nw > 4) {
      oa = xcalloc_array(nw, sizeof(uint64_t));
      ob = xcalloc_array(nw, sizeof(uint64_t));
   }

   for (uint32_t w = 0; w < nw; w++) {
      const uint32_t sbit = lo + w * 64u;
      const uint32_t sw = sbit / 64u;
      const uint32_t bo = sbit & 63u;
      const uint64_t wm = word_mask(width, w);

      uint64_t va = 0, vb = 0;
      if (sw < sv->const_nwords) {
         va = (bo == 0) ? sa[sw] : (sa[sw] >> bo);
         vb = (bo == 0) ? sb[sw] : (sb[sw] >> bo);
         if (bo != 0 && sw + 1u < sv->const_nwords) {
            va |= (sa[sw + 1u] << (64u - bo));
            vb |= (sb[sw + 1u] << (64u - bo));
         }
      }
      if (!r->two_state_mode && sbit + 64u > sv->width) {
         uint64_t oob_m = wm;
         if (sbit < sv->width)
            oob_m = wm & ~width_mask64(sv->width - sbit);
         va |= oob_m;
         vb |= oob_m;
      }
      oa[w] = va & wm;
      ob[w] = vb & wm;
   }

   const int32_t cid = opt_make_const(oc, width, false, oa, ob);
   if (nw > 4) { free(oa); free(ob); }
   return cid;
}

static int32_t fold_part_insert_const(opt_ctx_t *oc, const core_vert_t *bv,
                                      const core_vert_t *vv, uint32_t lo,
                                      uint32_t ins_w)
{
   core_region_t *r = oc->r;
   const uint32_t width = bv->width;
   const uint32_t nw = core_nwords(width);
   const uint64_t *ba = const_a_ptr(r, bv);
   const uint64_t *bb = const_b_ptr(r, bv);
   const uint64_t *va = const_a_ptr(r, vv);
   const uint64_t *vb = const_b_ptr(r, vv);

   uint64_t buf_a[4] = {0}, buf_b[4] = {0};
   uint64_t *oa = buf_a, *ob = buf_b;
   if (nw > 4) {
      oa = xcalloc_array(nw, sizeof(uint64_t));
      ob = xcalloc_array(nw, sizeof(uint64_t));
   }

   for (uint32_t w = 0; w < nw; w++) {
      const uint32_t w_lo = w * 64u;
      const uint32_t w_hi = w_lo + 64u;
      if (lo + ins_w <= w_lo || lo >= w_hi) {
         oa[w] = ba[w];
         ob[w] = bb[w];
         continue;
      }
      const uint32_t ov_lo = MAX(lo, w_lo);
      const uint32_t ov_hi = MIN(lo + ins_w, w_hi);
      const uint32_t ov_bits = ov_hi - ov_lo;
      const uint32_t dst_sh = ov_lo - w_lo;
      const uint64_t clr_m = ~(width_mask64(ov_bits) << dst_sh);

      const uint32_t src_b = ov_lo - lo;
      const uint32_t sw = src_b / 64u;
      const uint32_t sb = src_b & 63u;
      uint64_t ia = (sb == 0) ? va[sw] : (va[sw] >> sb);
      uint64_t ib = (sb == 0) ? vb[sw] : (vb[sw] >> sb);
      if (sb != 0 && sw + 1u < vv->const_nwords && (64u - sb) < ov_bits) {
         ia |= (va[sw + 1u] << (64u - sb));
         ib |= (vb[sw + 1u] << (64u - sb));
      }
      ia = (ia & width_mask64(ov_bits)) << dst_sh;
      ib = (ib & width_mask64(ov_bits)) << dst_sh;
      const uint64_t wm = word_mask(width, w);
      oa[w] = ((ba[w] & clr_m) | ia) & wm;
      ob[w] = ((bb[w] & clr_m) | ib) & wm;
   }

   const int32_t cid = opt_make_const(oc, width, false, oa, ob);
   if (nw > 4) { free(oa); free(ob); }
   return cid;
}

static int32_t fold_concat_consts(opt_ctx_t *oc, const int32_t *args,
                                  uint32_t nargs, uint32_t width)
{
   core_region_t *r = oc->r;
   const uint32_t nw = core_nwords(width);
   uint64_t buf_a[4] = {0}, buf_b[4] = {0};
   uint64_t *oa = buf_a, *ob = buf_b;
   if (nw > 4) {
      oa = xcalloc_array(nw, sizeof(uint64_t));
      ob = xcalloc_array(nw, sizeof(uint64_t));
   }

   uint32_t bit_pos = 0;
   for (int k = (int)nargs - 1; k >= 0; k--) {
      const core_vert_t *ev = &(r->verts.items[args[k]]);
      assert(ev->op == CORE_OP_CONST);
      const uint64_t *ea = const_a_ptr(r, ev);
      const uint64_t *eb = const_b_ptr(r, ev);
      const uint32_t dw = bit_pos / 64u;
      const uint32_t db = bit_pos & 63u;
      for (uint32_t j = 0; j < ev->const_nwords && dw + j < nw; j++) {
         oa[dw + j] |= (db == 0) ? ea[j] : (ea[j] << db);
         ob[dw + j] |= (db == 0) ? eb[j] : (eb[j] << db);
         if (db != 0 && dw + j + 1u < nw && j * 64u + (64u - db) < ev->width) {
            oa[dw + j + 1u] |= (ea[j] >> (64u - db));
            ob[dw + j + 1u] |= (eb[j] >> (64u - db));
         }
      }
      bit_pos += ev->width;
   }
   oa[nw - 1] &= word_mask(width, nw - 1);
   ob[nw - 1] &= word_mask(width, nw - 1);

   const int32_t cid = opt_make_const(oc, width, false, oa, ob);
   if (nw > 4) { free(oa); free(ob); }
   return cid;
}

////////////////////////////////////////////////////////////////////////////////
// PART_INSERT Chain Word Assembly

typedef struct {
   uint32_t lo;
   uint32_t hi;
   int32_t  val;
   uint32_t val_lo;
} slice_seg_t;

static int cmp_slice_seg(const void *a, const void *b)
{
   const slice_seg_t *sa = a, *sb = b;
   if (sa->lo < sb->lo) return -1;
   if (sa->lo > sb->lo) return 1;
   return 0;
}

// Assemble a chain of PART_INSERTs (length >= 2) into a single sorted CONCAT
// of non-overlapping slices, dropping root_base if [0, width) is fully covered.
static int32_t try_assemble_part_insert_chain(opt_ctx_t *oc, int32_t vid)
{
   core_region_t *r = oc->r;
   const uint32_t total_w = r->verts.items[vid].width;

   typedef struct {
      uint32_t lo;
      uint32_t hi;
      int32_t  val;
   } pin_wr_t;

   pin_wr_t chain[CORE_OPT_MAX_PIN_CHAIN];
   uint32_t nchain = 0;
   int32_t cur = vid;

   while (nchain < CORE_OPT_MAX_PIN_CHAIN && cur >= 0) {
      const core_vert_t *cv = &(r->verts.items[cur]);
      if (cv->op != CORE_OP_PART_INSERT)
         break;
      const uint32_t ilo = cv->bit_lo;
      const uint32_t ihi = MIN(total_w, ilo + cv->ins_width);
      if (ihi > ilo) {
         chain[nchain++] = (pin_wr_t){
            .lo  = ilo,
            .hi  = ihi,
            .val = opt_resolve(oc, cv->b),
         };
      }
      int32_t nxt = opt_resolve(oc, cv->a);
      if (nxt == cur)
         break;
      cur = nxt;
   }

   if (nchain < 2)
      return -1;

   // Build non-overlapping intervals: chain[0] is newest (highest priority).
   A(slice_seg_t) segs = AINIT;
   A(slice_seg_t) next_segs = AINIT;

   for (uint32_t i = 0; i < nchain; i++) {
      // Subtract already-covered intervals in `segs` from [chain[i].lo, chain[i].hi)
      A(slice_seg_t) rem = AINIT;
      slice_seg_t init = {
         .lo = chain[i].lo, .hi = chain[i].hi,
         .val = chain[i].val, .val_lo = 0,
      };
      APUSH(rem, init);

      for (unsigned s = 0; s < segs.count && rem.count > 0; s++) {
         const uint32_t clo = segs.items[s].lo;
         const uint32_t chi = segs.items[s].hi;
         next_segs.count = 0;
         for (unsigned k = 0; k < rem.count; k++) {
            const slice_seg_t seg = rem.items[k];
            if (seg.hi <= clo || seg.lo >= chi) {
               APUSH(next_segs, seg);
            }
            else {
               if (seg.lo < clo) {
                  slice_seg_t left = {
                     .lo = seg.lo, .hi = clo,
                     .val = seg.val, .val_lo = seg.val_lo,
                  };
                  APUSH(next_segs, left);
               }
               if (seg.hi > chi) {
                  slice_seg_t right = {
                     .lo = chi, .hi = seg.hi,
                     .val = seg.val, .val_lo = seg.val_lo + (chi - seg.lo),
                  };
                  APUSH(next_segs, right);
               }
            }
         }
         rem.count = 0;
         for (unsigned k = 0; k < next_segs.count; k++)
            APUSH(rem, next_segs.items[k]);
      }

      for (unsigned k = 0; k < rem.count; k++)
         APUSH(segs, rem.items[k]);
      ACLEAR(rem);
   }
   ACLEAR(next_segs);

   if (segs.count == 0) {
      ACLEAR(segs);
      return cur;
   }

   qsort(segs.items, segs.count, sizeof(slice_seg_t), cmp_slice_seg);

   // Build complete covering [0, total_w) filling gaps from root_base `cur`
   A(int32_t) lsb_to_msb = AINIT;
   uint32_t pos = 0;
   for (unsigned s = 0; s < segs.count; s++) {
      const slice_seg_t sg = segs.items[s];
      if (sg.lo > pos) {
         APUSH(lsb_to_msb, opt_make_extract(oc, cur, pos, sg.lo - pos));
         pos = sg.lo;
      }
      if (sg.hi > pos) {
         const uint32_t skip = pos - sg.lo;
         const uint32_t sw = sg.hi - pos;
         APUSH(lsb_to_msb, opt_make_extract(oc, sg.val, sg.val_lo + skip, sw));
         pos = sg.hi;
      }
   }
   if (pos < total_w)
      APUSH(lsb_to_msb, opt_make_extract(oc, cur, pos, total_w - pos));

   ACLEAR(segs);

   // Reverse to MSB-first for CORE_OP_CONCAT
   A(int32_t) msb_to_lsb = AINIT;
   ARESERVE(msb_to_lsb, lsb_to_msb.count);
   for (int k = (int)lsb_to_msb.count - 1; k >= 0; k--)
      APUSH(msb_to_lsb, lsb_to_msb.items[k]);

   const int32_t res = opt_make_concat(oc, msb_to_lsb.items, msb_to_lsb.count,
                                       total_w);
   ACLEAR(lsb_to_msb);
   ACLEAR(msb_to_lsb);
   r->opt.n_word_asm++;
   return res;
}

////////////////////////////////////////////////////////////////////////////////
// Local Flag Propagation (`is_two_state` / `CORE_VERT_NO_Z`)

static void update_vert_flags(core_region_t *r, int32_t vid)
{
   core_vert_t *v = &(r->verts.items[vid]);
   bool k2s = false;
   bool nz = false;

   switch (v->op) {
   case CORE_OP_CONST:
      k2s = !const_has_xz(r, v);
      nz  = !const_has_z(r, v);
      break;

   case CORE_OP_NET_RD:
      if (v->a >= 0) {
         const core_net_t *net = &(r->nets.items[v->a]);
         if (net->is_two_state) {
            k2s = true;
            nz = true;
         }
         else if (net_is_pure_comb(net) && net->driver_v >= 0
                  && net->driver_v != vid) {
            const core_vert_t *dv = &(r->verts.items[net->driver_v]);
            k2s = dv->is_two_state != 0;
            nz  = (dv->flags & CORE_VERT_NO_Z) != 0;
         }
      }
      break;

   case CORE_OP_MEM_RD:
      if (v->a >= 0 && r->nets.items[v->a].is_two_state) {
         nz = true;
         if (r->two_state_mode || (v->flags & CORE_VERT_OOB_ZERO))
            k2s = true;
      }
      break;

   case CORE_OP_COERCE_2S:
      k2s = true;
      nz = true;
      break;

   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
      nz = true;
      if (v->a >= 0)
         k2s = (r->verts.items[v->a].is_two_state != 0);
      break;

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
      nz = true;
      if (v->a >= 0)
         k2s = r->verts.items[v->a].is_two_state != 0;
      break;

   case CORE_OP_ZEXT:
   case CORE_OP_SEXT:
      if (v->a >= 0) {
         k2s = r->verts.items[v->a].is_two_state != 0;
         nz  = (r->verts.items[v->a].flags & CORE_VERT_NO_Z) != 0;
      }
      break;

   case CORE_OP_AND:
   case CORE_OP_OR:
   case CORE_OP_XOR:
   case CORE_OP_XNOR:
   case CORE_OP_ADD:
   case CORE_OP_SUB:
   case CORE_OP_MUL:
   case CORE_OP_EQ:
   case CORE_OP_NEQ:
   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
   case CORE_OP_LAND:
   case CORE_OP_LOR:
      nz = true;
      if (v->a >= 0 && v->b >= 0)
         k2s = (r->verts.items[v->a].is_two_state
                && r->verts.items[v->b].is_two_state);
      break;

   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
      nz = true;
      if (v->a >= 0 && v->b >= 0) {
         const core_vert_t *rv = &(r->verts.items[v->b]);
         if (r->two_state_mode && r->verts.items[v->a].is_two_state
             && rv->is_two_state)
            k2s = true;
         else if (r->verts.items[v->a].is_two_state && rv->op == CORE_OP_CONST
                  && !const_has_xz(r, rv) && !const_is_def0(r, rv))
            k2s = true;
      }
      break;

   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
   case CORE_OP_ROL:
   case CORE_OP_ROR:
      if (v->a >= 0 && v->b >= 0) {
         k2s = (r->verts.items[v->a].is_two_state
                && r->verts.items[v->b].is_two_state);
         nz  = (r->verts.items[v->a].flags & CORE_VERT_NO_Z) != 0;
      }
      break;

   case CORE_OP_GUARD:
      if (v->b >= 0) {
         k2s = (r->verts.items[v->b].is_two_state != 0);
         nz  = (r->verts.items[v->b].flags & CORE_VERT_NO_Z) != 0;
      }
      else {
         k2s = true;
         nz  = true;
      }
      break;

   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
   case CORE_OP_CASE_MATCH:
   case CORE_OP_CASE_ARM:
      k2s = true;
      nz = true;
      break;

   case CORE_OP_CONST_LUT:
      k2s = true;
      nz = true;
      for (uint32_t i = 0; i < v->const_nwords; i++) {
         const uint64_t ca = r->const_a.items[v->const_off + i];
         const uint64_t cb = r->const_b.items[v->const_off + i];
         if (cb != 0) k2s = false;
         if ((~ca & cb) != 0) nz = false;
      }
      break;

   case CORE_OP_MUX_IF:
      if (v->b >= 0 && v->c >= 0) {
         k2s = (r->verts.items[v->b].is_two_state
                && r->verts.items[v->c].is_two_state);
         nz  = ((r->verts.items[v->b].flags & CORE_VERT_NO_Z)
                && (r->verts.items[v->c].flags & CORE_VERT_NO_Z));
      }
      break;

   case CORE_OP_TERNARY:
      if (v->a >= 0 && v->b >= 0 && v->c >= 0) {
         const bool t2 = r->verts.items[v->b].is_two_state != 0;
         const bool f2 = r->verts.items[v->c].is_two_state != 0;
         const bool c2 = r->verts.items[v->a].is_two_state != 0;
         k2s = t2 && f2 && (c2 || v->b == v->c);
         nz  = ((r->verts.items[v->b].flags & CORE_VERT_NO_Z)
                && (r->verts.items[v->c].flags & CORE_VERT_NO_Z));
      }
      break;

   case CORE_OP_CASE_SEL:
      if (v->nargs > 0) {
         k2s = true;
         nz = true;
         const int32_t def = r->arg_pool.items[v->arg_off];
         if (def < 0 || !r->verts.items[def].is_two_state) k2s = false;
         if (def < 0 || !(r->verts.items[def].flags & CORE_VERT_NO_Z)) nz = false;
         const uint32_t narms = (v->nargs - 1u) / 2u;
         for (uint32_t a = 0; a < narms && (k2s || nz); a++) {
            const int32_t av = r->arg_pool.items[v->arg_off + 2u + 2u * a];
            if (av < 0 || !r->verts.items[av].is_two_state) k2s = false;
            if (av < 0 || !(r->verts.items[av].flags & CORE_VERT_NO_Z)) nz = false;
         }
      }
      break;

   case CORE_OP_EXTRACT:
      if (v->a >= 0) {
         const core_vert_t *sv = &(r->verts.items[v->a]);
         k2s = (r->two_state_mode || v->bit_lo + v->width <= sv->width)
            && (sv->is_two_state != 0);
         nz  = (sv->flags & CORE_VERT_NO_Z) != 0;
      }
      break;

   case CORE_OP_DYN_EXTRACT:
      if (v->a >= 0) {
         nz = (r->verts.items[v->a].flags & CORE_VERT_NO_Z) != 0;
         if ((r->two_state_mode || (v->flags & CORE_VERT_OOB_ZERO))
             && r->verts.items[v->a].is_two_state
             && (v->b < 0 || r->verts.items[v->b].is_two_state))
            k2s = true;
      }
      break;

   case CORE_OP_CONCAT:
      k2s = true;
      nz = true;
      for (uint32_t k = 0; k < v->nargs; k++) {
         const int32_t arg = r->arg_pool.items[v->arg_off + k];
         if (arg < 0 || !r->verts.items[arg].is_two_state) k2s = false;
         if (arg < 0 || !(r->verts.items[arg].flags & CORE_VERT_NO_Z)) nz = false;
      }
      break;

   case CORE_OP_PART_INSERT:
      if (v->a >= 0 && v->b >= 0) {
         k2s = (r->verts.items[v->a].is_two_state
                && r->verts.items[v->b].is_two_state);
         nz  = ((r->verts.items[v->a].flags & CORE_VERT_NO_Z)
                && (r->verts.items[v->b].flags & CORE_VERT_NO_Z));
      }
      break;

   case CORE_OP_DYN_INSERT:
      if (v->nargs >= 3) {
         const int32_t b = r->arg_pool.items[v->arg_off + 0];
         const int32_t val = r->arg_pool.items[v->arg_off + 2];
         if (b >= 0 && val >= 0) {
            k2s = (r->verts.items[b].is_two_state
                   && r->verts.items[val].is_two_state);
            nz  = ((r->verts.items[b].flags & CORE_VERT_NO_Z)
                   && (r->verts.items[val].flags & CORE_VERT_NO_Z));
         }
      }
      break;

   default:
      break;
   }

   v->is_two_state = k2s ? 1u : 0u;
   if (nz) v->flags |= CORE_VERT_NO_Z;
   else    v->flags &= ~CORE_VERT_NO_Z;
}

////////////////////////////////////////////////////////////////////////////////
// Single-Vertex 4-State-Exact Simplification Pass

static void simplify_vert(opt_ctx_t *oc, int32_t vid)
{
   core_region_t *r = oc->r;
   core_vert_t *v = &(r->verts.items[vid]);

   // 1. Resolve operand pointers through forwarding table
   switch (v->op) {
   case CORE_OP_CONST:
   case CORE_OP_OPAQUE:
   case CORE_OP_FF:
   case CORE_OP_MEM_WR:
      return;

   case CORE_OP_NET_RD:
      if (v->a >= 0 && !oc->net_in_scc[v->a]) {
         const core_net_t *net = &(r->nets.items[v->a]);
         if (net_is_pure_comb(net) && net->driver_v >= 0) {
            const int32_t drv = opt_resolve(oc, net->driver_v);
            if (drv >= 0 && drv != vid
                && r->verts.items[drv].width == v->width
                && (!net->is_two_state || r->verts.items[drv].is_two_state)) {
               opt_redirect(oc, vid, drv);
               r->opt.n_wire_subs++;
               return;
            }
         }
      }
      if (v->a >= 0) {
         const int32_t iv = net_const_init_v(r, &(r->nets.items[v->a]));
         if (iv >= 0 && iv != vid && r->verts.items[iv].width == v->width) {
            opt_redirect(oc, vid, iv);
            r->opt.n_wire_subs++;
            return;
         }
      }
      update_vert_flags(r, vid);
      return;

   case CORE_OP_MEM_RD:
      if (v->b >= 0) v->b = opt_resolve(oc, v->b);
      if (v->c >= 0) v->c = opt_resolve(oc, v->c);
      update_vert_flags(r, vid);
      return;

   case CORE_OP_LATCH:
      if (v->a >= 0) v->a = opt_resolve(oc, v->a);
      if (v->b >= 0) v->b = opt_resolve(oc, v->b);
      return;

   case CORE_OP_CONCAT:
   case CORE_OP_CASE_SEL:
   case CORE_OP_DYN_INSERT:
      for (uint32_t k = 0; k < v->nargs; k++) {
         int32_t *ap = &(r->arg_pool.items[v->arg_off + k]);
         if (*ap >= 0) *ap = opt_resolve(oc, *ap);
      }
      break;

   case CORE_OP_CASE_ARM:
      if (v->subkind == CORE_ARM_PREDS) {
         for (uint32_t k = 0; k < v->nargs; k++) {
            int32_t *ap = &(r->arg_pool.items[v->arg_off + k]);
            if (*ap >= 0) *ap = opt_resolve(oc, *ap);
         }
      }
      else if (v->a >= 0) {
         v->a = opt_resolve(oc, v->a);
      }
      update_vert_flags(r, vid);
      return;

   case CORE_OP_CONST_LUT:
      if (v->a >= 0) v->a = opt_resolve(oc, v->a);
      update_vert_flags(r, vid);
      if (v->a >= 0 && r->verts.items[v->a].op == CORE_OP_CONST) {
         uint64_t idx = 0;
         if (const_is_u64(r, &(r->verts.items[v->a]), &idx) && idx < v->nargs) {
            const uint32_t nw = core_nwords(v->width);
            uint64_t buf_a[4] = {0}, buf_b[4] = {0};
            uint64_t *oa = nw <= 4 ? buf_a : xcalloc_array(nw, sizeof(uint64_t));
            uint64_t *ob = nw <= 4 ? buf_b : xcalloc_array(nw, sizeof(uint64_t));
            for (uint32_t w = 0; w < nw; w++) {
               oa[w] = r->const_a.items[v->const_off + w * v->nargs + (uint32_t)idx];
               ob[w] = r->const_b.items[v->const_off + w * v->nargs + (uint32_t)idx];
            }
            const int32_t cid = opt_make_const(oc, v->width, false, oa, ob);
            if (nw > 4) { free(oa); free(ob); }
            opt_redirect(oc, vid, cid);
            r->opt.n_const_folds++;
         }
      }
      return;

   default:
      if (v->a >= 0) v->a = opt_resolve(oc, v->a);
      if (v->b >= 0) v->b = opt_resolve(oc, v->b);
      if (v->c >= 0) v->c = opt_resolve(oc, v->c);
      break;
   }

   // Refresh pointer and update flags before algebraic checks
   v = &(r->verts.items[vid]);
   update_vert_flags(r, vid);

   const core_op_t op = v->op;
   const uint32_t width = v->width;

   switch (op) {
   // ---- Unary ops ----
   case CORE_OP_NOT:
   case CORE_OP_LNOT:
   case CORE_OP_NEG:
   case CORE_OP_ABS:
   case CORE_OP_COERCE_2S:
   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
   case CORE_OP_RED_AND:
   case CORE_OP_RED_OR:
   case CORE_OP_RED_XOR:
   case CORE_OP_RED_NAND:
   case CORE_OP_RED_NOR:
   case CORE_OP_RED_XNOR:
   case CORE_OP_ZEXT:
   case CORE_OP_SEXT:
      {
         const int32_t a = v->a;
         const core_vert_t *av = &(r->verts.items[a]);
         if (av->op == CORE_OP_CONST) {
            const int32_t cid = fold_unary_const(oc, v, av);
            if (cid >= 0) {
               opt_redirect(oc, vid, cid);
               r->opt.n_const_folds++;
               return;
            }
         }
         if ((op == CORE_OP_ZEXT || op == CORE_OP_SEXT) && width == av->width) {
            opt_redirect(oc, vid, a);
            r->opt.n_alg_simps++;
            return;
         }
         if (op == CORE_OP_ZEXT && av->op == CORE_OP_ZEXT
             && av->width >= r->verts.items[av->a].width) {
            v->a = av->a;
            oc->changed = true;
            r->opt.n_alg_simps++;
            update_vert_flags(r, vid);
            return;
         }
         if (op == CORE_OP_ZEXT && width < av->width) {
            const int32_t ext = opt_make_extract(oc, a, 0, width);
            opt_redirect(oc, vid, ext);
            r->opt.n_slice_simps++;
            return;
         }
         if ((op == CORE_OP_TRI0 || op == CORE_OP_TRI1)
             && (av->is_two_state || (av->flags & CORE_VERT_NO_Z))) {
            opt_redirect(oc, vid, a);
            r->opt.n_alg_simps++;
            return;
         }
         if (op == CORE_OP_COERCE_2S && av->is_two_state) {
            opt_redirect(oc, vid, a);
            r->opt.n_alg_simps++;
            return;
         }
         if (op == CORE_OP_NOT && av->op == CORE_OP_NOT) {
            const int32_t inner = av->a;
            if (r->verts.items[inner].flags & CORE_VERT_NO_Z) {
               opt_redirect(oc, vid, inner);
               r->opt.n_alg_simps++;
               return;
            }
         }
         if (op == CORE_OP_LNOT && av->op == CORE_OP_LNOT) {
            const int32_t inner = av->a;
            if (r->verts.items[inner].width == 1
                && (r->verts.items[inner].flags & CORE_VERT_NO_Z)) {
               opt_redirect(oc, vid, inner);
               r->opt.n_alg_simps++;
               return;
            }
         }
         if (av->width == 1) {
            if ((op == CORE_OP_RED_OR || op == CORE_OP_RED_AND
                 || op == CORE_OP_RED_XOR)
                && (av->flags & CORE_VERT_NO_Z)) {
               opt_redirect(oc, vid, a);
               r->opt.n_alg_simps++;
               return;
            }
            if (op == CORE_OP_LNOT || op == CORE_OP_RED_NOR
                || op == CORE_OP_RED_NAND || op == CORE_OP_RED_XNOR) {
               // For 1-bit input, !a, ~|a, ~&a, ~^a are all 4-state identical to ~a!
               v->op = CORE_OP_NOT;
               oc->changed = true;
               r->opt.n_alg_simps++;
               update_vert_flags(r, vid);
               return;
            }
         }
      }
      return;

   // ---- Binary ops ----
   case CORE_OP_GUARD:
      {
         const core_vert_t *av = &(r->verts.items[v->a]);
         if (av->op == CORE_OP_CONST && const_is_def0(r, av) && v->b >= 0) {
            opt_redirect(oc, vid, v->b);
            r->opt.n_alg_simps++;
            return;
         }
      }
      return;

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
   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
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
   case CORE_OP_CASE_MATCH:
      {
         int32_t a = v->a, b = v->b;
         const core_vert_t *av = &(r->verts.items[a]);
         const core_vert_t *bv = &(r->verts.items[b]);

         if (av->op == CORE_OP_CONST && bv->op == CORE_OP_CONST) {
            const int32_t cid = fold_binary_const(oc, v, av, bv);
            if (cid >= 0) {
               opt_redirect(oc, vid, cid);
               r->opt.n_const_folds++;
               return;
            }
         }

         const bool a_c = (av->op == CORE_OP_CONST);
         const bool b_c = (bv->op == CORE_OP_CONST);
         const bool a_nz = (av->flags & CORE_VERT_NO_Z) != 0;
         const bool b_nz = (bv->flags & CORE_VERT_NO_Z) != 0;
         const bool a_2s = av->is_two_state != 0;
         const bool b_2s = bv->is_two_state != 0;

         switch (op) {
         case CORE_OP_AND:
            if ((a_c && const_is_def0(r, av)) || (b_c && const_is_def0(r, bv))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if (a_c && const_is_all1(r, av) && b_nz) {
               opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_all1(r, bv) && a_nz) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (a == b && a_nz) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (((av->op == CORE_OP_NOT && av->a == b && b_2s)
                 || (bv->op == CORE_OP_NOT && bv->a == a && a_2s))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_OR:
            if ((a_c && const_is_all1(r, av)) || (b_c && const_is_all1(r, bv))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if (a_c && const_is_def0(r, av) && b_nz) {
               opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_def0(r, bv) && a_nz) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (a == b && a_nz) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (((av->op == CORE_OP_NOT && av->a == b && b_2s)
                 || (bv->op == CORE_OP_NOT && bv->a == a && a_2s))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, 0));
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_XOR:
            if ((a_c && const_is_all_xz(r, av)) || (b_c && const_is_all_xz(r, bv))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
               r->opt.n_alg_simps++;
               return;
            }
            if (a_c && const_is_def0(r, av) && b_nz) {
               opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_def0(r, bv) && a_nz) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (a_c && const_is_all1(r, av)) {
               opt_redirect(oc, vid, opt_make_not(oc, b)); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_all1(r, bv)) {
               opt_redirect(oc, vid, opt_make_not(oc, a)); r->opt.n_alg_simps++; return;
            }
            if (a == b && a_2s) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_XNOR:
            if ((a_c && const_is_all_xz(r, av)) || (b_c && const_is_all_xz(r, bv))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
               r->opt.n_alg_simps++;
               return;
            }
            if (a_c && const_is_all1(r, av) && b_nz) {
               opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_all1(r, bv) && a_nz) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (a_c && const_is_def0(r, av)) {
               opt_redirect(oc, vid, opt_make_not(oc, b)); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_def0(r, bv)) {
               opt_redirect(oc, vid, opt_make_not(oc, a)); r->opt.n_alg_simps++; return;
            }
            if (a == b && a_2s) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, 0));
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_ADD:
            if (!(v->flags & CORE_VERT_IEEE_WARN)
                && ((a_c && const_has_xz(r, av)) || (b_c && const_has_xz(r, bv)))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
               r->opt.n_const_folds++;
               return;
            }
            if (a_c && const_is_def0(r, av) && b_2s) {
               opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return;
            }
            if (b_c && const_is_def0(r, bv) && a_2s) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            break;

         case CORE_OP_SUB:
            if (!(v->flags & CORE_VERT_IEEE_WARN)
                && ((a_c && const_has_xz(r, av)) || (b_c && const_has_xz(r, bv)))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
               r->opt.n_const_folds++;
               return;
            }
            if (b_c && const_is_def0(r, bv) && a_2s) {
               opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
            }
            if (a == b && a_2s) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_MUL:
            if (!(v->flags & CORE_VERT_IEEE_WARN)
                && ((a_c && const_has_xz(r, av)) || (b_c && const_has_xz(r, bv)))) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
               r->opt.n_const_folds++;
               return;
            }
            if (a_c && const_is_def0(r, av) && b_2s) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if (b_c && const_is_def0(r, bv) && a_2s) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            {
               uint64_t uv;
               if (a_c && const_is_u64(r, av, &uv) && uv == 1 && b_2s) {
                  opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return;
               }
               if (b_c && const_is_u64(r, bv, &uv) && uv == 1 && a_2s) {
                  opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return;
               }
            }
            break;

         case CORE_OP_DIV:
         case CORE_OP_MOD:
         case CORE_OP_VMOD:
            if (!(v->flags & CORE_VERT_IEEE_WARN)
                && !(r->flags & CORE_REG_VHDL)
                && ((a_c && const_has_xz(r, av)) || (b_c && const_has_xz(r, bv))
                    || (b_c && const_is_def0(r, bv)))) {
               const uint64_t f = r->two_state_mode ? 0u : UINT64_MAX;
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, f, f));
               r->opt.n_const_folds++;
               return;
            }
            break;

         case CORE_OP_ROL:
         case CORE_OP_ROR:
            if (b_c) {
               if (const_has_xz(r, bv)) {
                  opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
                  r->opt.n_const_folds++;
                  return;
               }
               if (width <= 1u) {
                  opt_redirect(oc, vid, a);
                  r->opt.n_alg_simps++;
                  return;
               }
               const uint32_t k = mw_rot_amount(const_a_ptr(r, bv), bv->width,
                                                v->subkind != 0, width,
                                                op == CORE_OP_ROL);
               if (k == 0) {
                  opt_redirect(oc, vid, a);
                  r->opt.n_alg_simps++;
                  return;
               }
            }
            break;

         case CORE_OP_SHL:
         case CORE_OP_SHR:
         case CORE_OP_ASHR:
            if (b_c) {
               if (const_has_xz(r, bv)) {
                  opt_redirect(oc, vid, opt_make_const_fill(oc, width, UINT64_MAX, UINT64_MAX));
                  r->opt.n_const_folds++;
                  return;
               }
               uint64_t sh = 0;
               const bool small = const_is_u64(r, bv, &sh);
               if (small && sh == 0) {
                  opt_redirect(oc, vid, a);
                  r->opt.n_alg_simps++;
                  return;
               }
               if ((!small || sh >= width) && op != CORE_OP_ASHR) {
                  opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
                  r->opt.n_alg_simps++;
                  return;
               }
            }
            break;

         case CORE_OP_EQ:
         case CORE_OP_NEQ:
         case CORE_OP_LT:
         case CORE_OP_LE:
         case CORE_OP_GT:
         case CORE_OP_GE:
            if ((op != CORE_OP_EQ && op != CORE_OP_NEQ)
                && !(v->flags & CORE_VERT_IEEE_WARN)
                && ((a_c && const_has_xz(r, av)) || (b_c && const_has_xz(r, bv)))) {
               opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 1, 1));
               r->opt.n_const_folds++;
               return;
            }
            if (a == b && a_2s) {
               const uint64_t res = (op == CORE_OP_EQ || op == CORE_OP_LE || op == CORE_OP_GE) ? 1u : 0u;
               opt_redirect(oc, vid, opt_make_const_u64(oc, 1, res, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if ((op == CORE_OP_EQ || op == CORE_OP_NEQ) && av->width == 1
                && !(v->flags & CORE_VERT_IEEE_WARN)) {
               if (b_c) {
                  const bool is1 = const_is_all1(r, bv);
                  const bool is0 = const_is_def0(r, bv);
                  if ((op == CORE_OP_EQ && is1) || (op == CORE_OP_NEQ && is0)) {
                     if (a_nz) { opt_redirect(oc, vid, a); r->opt.n_alg_simps++; return; }
                  }
                  else if ((op == CORE_OP_EQ && is0) || (op == CORE_OP_NEQ && is1)) {
                     opt_redirect(oc, vid, opt_make_not(oc, a)); r->opt.n_alg_simps++; return;
                  }
               }
               else if (a_c) {
                  const bool is1 = const_is_all1(r, av);
                  const bool is0 = const_is_def0(r, av);
                  if ((op == CORE_OP_EQ && is1) || (op == CORE_OP_NEQ && is0)) {
                     if (b_nz) { opt_redirect(oc, vid, b); r->opt.n_alg_simps++; return; }
                  }
                  else if ((op == CORE_OP_EQ && is0) || (op == CORE_OP_NEQ && is1)) {
                     opt_redirect(oc, vid, opt_make_not(oc, b)); r->opt.n_alg_simps++; return;
                  }
               }
            }
            break;

         case CORE_OP_CEQ:
         case CORE_OP_CNEQ:
            if (a == b) {
               opt_redirect(oc, vid, opt_make_const_u64(oc, 1, op == CORE_OP_CEQ ? 1u : 0u, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if ((a_c && const_has_xz(r, av) && b_2s)
                || (b_c && const_has_xz(r, bv) && a_2s)) {
               opt_redirect(oc, vid, opt_make_const_u64(oc, 1, op == CORE_OP_CEQ ? 0u : 1u, 0));
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_LAND:
            if ((a_c && const_is_def0(r, av)) || (b_c && const_is_def0(r, bv))) {
               opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 0, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if (a_c && const_is_def1(r, av)) {
               opt_redirect(oc, vid, opt_make_red_or(oc, b));
               r->opt.n_alg_simps++;
               return;
            }
            if (b_c && const_is_def1(r, bv)) {
               opt_redirect(oc, vid, opt_make_red_or(oc, a));
               r->opt.n_alg_simps++;
               return;
            }
            if (a == b) {
               opt_redirect(oc, vid, opt_make_red_or(oc, a));
               r->opt.n_alg_simps++;
               return;
            }
            if (av->width == 1 && bv->width == 1) {
               // 1-bit && is 100% 4-state identical to 1-bit & across all 16 pairs!
               v->op = CORE_OP_AND;
               oc->changed = true;
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_LOR:
            if ((a_c && const_is_def1(r, av)) || (b_c && const_is_def1(r, bv))) {
               opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 1, 0));
               r->opt.n_alg_simps++;
               return;
            }
            if (a_c && const_is_def0(r, av)) {
               opt_redirect(oc, vid, opt_make_red_or(oc, b));
               r->opt.n_alg_simps++;
               return;
            }
            if (b_c && const_is_def0(r, bv)) {
               opt_redirect(oc, vid, opt_make_red_or(oc, a));
               r->opt.n_alg_simps++;
               return;
            }
            if (a == b) {
               opt_redirect(oc, vid, opt_make_red_or(oc, a));
               r->opt.n_alg_simps++;
               return;
            }
            if (av->width == 1 && bv->width == 1) {
               // 1-bit || is 100% 4-state identical to 1-bit | across all 16 pairs!
               v->op = CORE_OP_OR;
               oc->changed = true;
               r->opt.n_alg_simps++;
               return;
            }
            break;

         case CORE_OP_CASE_MATCH:
            if (b_c) {
               const vlog_case_kind_t ck = (vlog_case_kind_t)v->subkind;
               if (ck == V_CASE_Z && const_is_all_z(r, bv)) {
                  opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 1, 0));
                  r->opt.n_alg_simps++;
                  return;
               }
               if (ck == V_CASE_X && const_is_all_xz(r, bv)) {
                  opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 1, 0));
                  r->opt.n_alg_simps++;
                  return;
               }
               if (a_2s) {
                  if (ck == V_CASE_NORMAL && const_has_xz(r, bv)) {
                     opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 0, 0));
                     r->opt.n_alg_simps++;
                     return;
                  }
                  if (ck == V_CASE_Z) {
                     const uint64_t *pa = const_a_ptr(r, bv);
                     const uint64_t *pb = const_b_ptr(r, bv);
                     bool has_x = false;
                     for (uint32_t w = 0; w < bv->const_nwords; w++) {
                        if ((pa[w] & pb[w]) != 0) { has_x = true; break; }
                     }
                     if (has_x) {
                        opt_redirect(oc, vid, opt_make_const_u64(oc, 1, 0, 0));
                        r->opt.n_alg_simps++;
                        return;
                     }
                  }
               }
            }
            break;

         default:
            break;
         }
      }
      return;

   // ---- Control / Select ----
   case CORE_OP_MUX_IF:
      {
         const int32_t c = v->a, t = v->b, f = v->c;
         if (t == f) {
            opt_redirect(oc, vid, t);
            r->opt.n_alg_simps++;
            return;
         }
         const core_vert_t *cv = &(r->verts.items[c]);
         if (cv->op == CORE_OP_CONST) {
            opt_redirect(oc, vid, const_is_def1(r, cv) ? t : f);
            r->opt.n_const_folds++;
            return;
         }
         // MUX_IF(c, 1'b1, 1'b0) -> c if c is 1-bit known_2s
         if (width == 1 && cv->width == 1 && cv->is_two_state) {
            const core_vert_t *tv = &(r->verts.items[t]);
            const core_vert_t *fv = &(r->verts.items[f]);
            if (tv->op == CORE_OP_CONST && fv->op == CORE_OP_CONST) {
               if (const_is_all1(r, tv) && const_is_def0(r, fv)) {
                  opt_redirect(oc, vid, c);
                  r->opt.n_alg_simps++;
                  return;
               }
               if (const_is_def0(r, tv) && const_is_all1(r, fv)) {
                  opt_redirect(oc, vid, opt_make_not(oc, c));
                  r->opt.n_alg_simps++;
                  return;
               }
            }
         }
         // Nested same-condition MUX_IF simplification
         const core_vert_t *tv = &(r->verts.items[t]);
         if (tv->op == CORE_OP_MUX_IF && tv->a == c) {
            v->b = tv->b;
            oc->changed = true;
            r->opt.n_alg_simps++;
            update_vert_flags(r, vid);
            return;
         }
         const core_vert_t *fv = &(r->verts.items[f]);
         if (fv->op == CORE_OP_MUX_IF && fv->a == c) {
            v->c = fv->c;
            oc->changed = true;
            r->opt.n_alg_simps++;
            update_vert_flags(r, vid);
            return;
         }
      }
      return;

   case CORE_OP_TERNARY:
      {
         const int32_t c = v->a, t = v->b, f = v->c;
         const core_vert_t *cv = &(r->verts.items[c]);
         const core_vert_t *tv = &(r->verts.items[t]);
         const core_vert_t *fv = &(r->verts.items[f]);

         if (t == f && ((tv->flags & CORE_VERT_NO_Z) || cv->is_two_state)) {
            opt_redirect(oc, vid, t);
            r->opt.n_alg_simps++;
            return;
         }
         if (cv->op == CORE_OP_CONST) {
            if (const_is_def1(r, cv)) {
               opt_redirect(oc, vid, t);
               r->opt.n_const_folds++;
               return;
            }
            if (const_is_def0(r, cv)) {
               opt_redirect(oc, vid, f);
               r->opt.n_const_folds++;
               return;
            }
            if (tv->op == CORE_OP_CONST && fv->op == CORE_OP_CONST) {
               const uint32_t nw = core_nwords(width);
               uint64_t buf_a[4] = {0}, buf_b[4] = {0};
               uint64_t *oa = nw <= 4 ? buf_a : xcalloc_array(nw, sizeof(uint64_t));
               uint64_t *ob = nw <= 4 ? buf_b : xcalloc_array(nw, sizeof(uint64_t));
               const uint64_t *ta = const_a_ptr(r, tv), *tb = const_b_ptr(r, tv);
               const uint64_t *fa = const_a_ptr(r, fv), *fb = const_b_ptr(r, fv);
               for (uint32_t i = 0; i < nw; i++) {
                  const uint64_t wm = word_mask(width, i);
                  const uint64_t mb = (tb[i] | fb[i] | (ta[i] ^ fa[i])) & wm;
                  ob[i] = mb;
                  oa[i] = (ta[i] | mb) & wm;
               }
               const int32_t cid = opt_make_const(oc, width, false, oa, ob);
               if (nw > 4) { free(oa); free(ob); }
               opt_redirect(oc, vid, cid);
               r->opt.n_const_folds++;
               return;
            }
         }
         // When condition is statically 2-state, TERNARY == MUX_IF (much cheaper in 4s!)
         if (cv->is_two_state) {
            v->op = CORE_OP_MUX_IF;
            oc->changed = true;
            r->opt.n_alg_simps++;
            update_vert_flags(r, vid);
            return;
         }
      }
      return;

   case CORE_OP_CASE_SEL:
      {
         const uint32_t orig_narms = (v->nargs > 0) ? (v->nargs - 1u) / 2u : 0u;
         int32_t def_v = r->arg_pool.items[v->arg_off];

         A(int32_t) kept_p = AINIT;
         A(int32_t) kept_v = AINIT;
         bool modified = false;

         for (uint32_t i = 0; i < orig_narms; i++) {
            const int32_t pi = r->arg_pool.items[v->arg_off + 1u + 2u * i];
            const int32_t vi = r->arg_pool.items[v->arg_off + 2u + 2u * i];
            const core_vert_t *pv = &(r->verts.items[pi]);

            if (pv->op == CORE_OP_CONST) {
               if (const_is_def1(r, pv)) {
                  // Unconditional match: becomes new default, discard remaining arms!
                  def_v = vi;
                  modified = true;
                  break;
               }
               // Constant false (0/X/Z): dead arm
               modified = true;
               continue;
            }

            // Duplicate earlier predicate -> dead arm
            bool dup = false;
            for (unsigned j = 0; j < kept_p.count; j++) {
               if (kept_p.items[j] == pi) { dup = true; break; }
            }
            if (dup) {
               modified = true;
               continue;
            }

            APUSH(kept_p, pi);
            APUSH(kept_v, vi);
         }

         // Trim trailing arms identical to def_v
         while (kept_v.count > 0 && kept_v.items[kept_v.count - 1] == def_v) {
            kept_p.count--;
            kept_v.count--;
            modified = true;
         }

         if (kept_p.count == 0) {
            ACLEAR(kept_p);
            ACLEAR(kept_v);
            opt_redirect(oc, vid, def_v);
            r->opt.n_alg_simps++;
            return;
         }
         if (kept_p.count == 1) {
            const int32_t m = opt_make_mux_if(oc, kept_p.items[0],
                                              kept_v.items[0], def_v);
            ACLEAR(kept_p);
            ACLEAR(kept_v);
            opt_redirect(oc, vid, m);
            r->opt.n_alg_simps++;
            return;
         }
         if (modified) {
            // Write compacted arm list in-place (always <= original nargs!)
            r->arg_pool.items[v->arg_off] = def_v;
            for (unsigned i = 0; i < kept_p.count; i++) {
               r->arg_pool.items[v->arg_off + 1u + 2u * i] = kept_p.items[i];
               r->arg_pool.items[v->arg_off + 2u + 2u * i] = kept_v.items[i];
            }
            v->nargs = 1u + 2u * kept_p.count;
            oc->changed = true;
            r->opt.n_alg_simps++;
            update_vert_flags(r, vid);
         }
         ACLEAR(kept_p);
         ACLEAR(kept_v);
      }
      return;

   // ---- Bit manipulation ----
   case CORE_OP_EXTRACT:
      {
         const int32_t a = v->a;
         const uint32_t lo = v->bit_lo;
         const core_vert_t *av = &(r->verts.items[a]);

         if (lo == 0 && width == av->width) {
            opt_redirect(oc, vid, a);
            r->opt.n_slice_simps++;
            return;
         }
         if (lo >= av->width) {
            const uint64_t f = r->two_state_mode ? 0u : UINT64_MAX;
            opt_redirect(oc, vid, opt_make_const_fill(oc, width, f, f));
            r->opt.n_const_folds++;
            return;
         }
         if (av->op == CORE_OP_CONST) {
            opt_redirect(oc, vid, fold_extract_const(oc, av, lo, width));
            r->opt.n_const_folds++;
            return;
         }
         if (av->op == CORE_OP_EXTRACT && lo + width <= av->width) {
            v->a = av->a;
            v->bit_lo = av->bit_lo + lo;
            oc->changed = true;
            r->opt.n_slice_simps++;
            update_vert_flags(r, vid);
            return;
         }
         if (av->op == CORE_OP_ZEXT && lo + width <= av->width) {
            const int32_t inner = av->a;
            const uint32_t ew = MIN(av->width, r->verts.items[inner].width);
            if (lo >= ew) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, 0, 0));
               r->opt.n_const_folds++;
               return;
            }
            if (lo + width <= ew) {
               v->a = inner;
               oc->changed = true;
               r->opt.n_slice_simps++;
               update_vert_flags(r, vid);
               return;
            }
            // Spans [lo, ew) of inner + zeros above
            const int32_t lo_ext = opt_make_extract(oc, inner, lo, ew - lo);
            const int32_t z = opt_make_zext(oc, lo_ext, width);
            opt_redirect(oc, vid, z);
            r->opt.n_slice_simps++;
            return;
         }
         if (av->op == CORE_OP_SEXT && lo + width <= av->width) {
            const int32_t inner = av->a;
            const uint32_t ew = MIN(av->width, r->verts.items[inner].width);
            if (lo + width <= ew) {
               v->a = inner;
               oc->changed = true;
               r->opt.n_slice_simps++;
               update_vert_flags(r, vid);
               return;
            }
         }
         if (av->op == CORE_OP_CONCAT && lo + width <= av->width) {
            // Check single-child hit or strict subset of children
            uint32_t pos = 0;
            A(int32_t) lsb_slices = AINIT;
            const uint32_t ca_off = av->arg_off;
            const uint32_t ca_n = av->nargs;
            for (int k = (int)ca_n - 1; k >= 0; k--) {
               const int32_t elem = r->arg_pool.items[ca_off + (uint32_t)k];
               const uint32_t ew = r->verts.items[elem].width;
               const uint32_t ehi = pos + ew;
               if (ehi > lo && pos < lo + width) {
                  const uint32_t ov_lo = MAX(lo, pos);
                  const uint32_t ov_hi = MIN(lo + width, ehi);
                  APUSH(lsb_slices, opt_make_extract(oc, elem, ov_lo - pos,
                                                     ov_hi - ov_lo));
               }
               pos = ehi;
            }
            if (lsb_slices.count == 1) {
               const int32_t single = lsb_slices.items[0];
               ACLEAR(lsb_slices);
               opt_redirect(oc, vid, single);
               r->opt.n_slice_simps++;
               return;
            }
            if (lsb_slices.count > 1 && lsb_slices.count < ca_n) {
               A(int32_t) msb_slices = AINIT;
               ARESERVE(msb_slices, lsb_slices.count);
               for (int k = (int)lsb_slices.count - 1; k >= 0; k--)
                  APUSH(msb_slices, lsb_slices.items[k]);
               const int32_t nc = opt_make_concat(oc, msb_slices.items,
                                                  msb_slices.count, width);
               ACLEAR(msb_slices);
               ACLEAR(lsb_slices);
               opt_redirect(oc, vid, nc);
               r->opt.n_slice_simps++;
               return;
            }
            ACLEAR(lsb_slices);
            return;
         }
         if (av->op == CORE_OP_PART_INSERT && lo + width <= av->width) {
            const uint32_t ilo = av->bit_lo;
            const uint32_t ihi = ilo + av->ins_width;
            if (lo >= ilo && lo + width <= ihi) {
               v->a = av->b;
               v->bit_lo = lo - ilo;
               oc->changed = true;
               r->opt.n_slice_simps++;
               update_vert_flags(r, vid);
               return;
            }
            if (lo + width <= ilo || lo >= ihi) {
               v->a = av->a;
               oc->changed = true;
               r->opt.n_slice_simps++;
               update_vert_flags(r, vid);
               return;
            }
         }
      }
      return;

   case CORE_OP_DYN_EXTRACT:
      {
         const int32_t src = v->a;
         const int32_t iv = v->b;
         const bool oob_zero = r->two_state_mode
            || (v->flags & CORE_VERT_OOB_ZERO) != 0;
         const uint64_t f = oob_zero ? 0u : UINT64_MAX;
         const core_vert_t *idx_v = &(r->verts.items[iv]);
         if (idx_v->op == CORE_OP_CONST) {
            if (const_has_xz(r, idx_v)) {
               opt_redirect(oc, vid, opt_make_const_fill(oc, width, f, f));
               r->opt.n_const_folds++;
               return;
            }
            int64_t sidx = 0;
            const uint32_t sw = r->verts.items[src].width;
            if (const_is_i64(r, idx_v, &sidx)
                && sidx < (int64_t)sw && sidx + (int64_t)width > 0) {
               int32_t repl;
               if (sidx >= 0) {
                  if ((uint64_t)sidx + width <= sw) {
                     repl = opt_make_extract(oc, src, (uint32_t)sidx, width);
                  }
                  else {
                     const uint32_t vw = sw - (uint32_t)sidx;
                     const int32_t lp = opt_make_extract(oc, src, (uint32_t)sidx, vw);
                     const int32_t hp = opt_make_const_fill(oc, width - vw, f, f);
                     const int32_t parts[2] = { hp, lp };
                     repl = opt_make_concat(oc, parts, 2, width);
                  }
               }
               else {
                  const uint32_t lpw = (uint32_t)(-sidx);
                  const uint32_t rem = width - lpw;
                  const int32_t lp = opt_make_const_fill(oc, lpw, f, f);
                  if (rem <= sw) {
                     const int32_t hp = opt_make_extract(oc, src, 0, rem);
                     const int32_t parts[2] = { hp, lp };
                     repl = opt_make_concat(oc, parts, 2, width);
                  }
                  else {
                     const int32_t mid = opt_make_extract(oc, src, 0, sw);
                     const int32_t hp = opt_make_const_fill(oc, rem - sw, f, f);
                     const int32_t parts[3] = { hp, mid, lp };
                     repl = opt_make_concat(oc, parts, 3, width);
                  }
               }
               opt_redirect(oc, vid, repl);
               r->opt.n_slice_simps++;
               return;
            }
            // Out of bounds constant index
            if ((r->flags & CORE_REG_VHDL) != 0 && !(v->flags & CORE_VERT_OOB_ZERO))
               return;
            opt_redirect(oc, vid, opt_make_const_fill(oc, width, f, f));
            r->opt.n_const_folds++;
            return;
         }
      }
      return;

   case CORE_OP_CONCAT:
      {
         if (v->nargs == 1) {
            opt_redirect(oc, vid, r->arg_pool.items[v->arg_off]);
            r->opt.n_slice_simps++;
            return;
         }

         // Flatten nested CONCATs into a flat MSB-first list
         A(int32_t) flat = AINIT;
         bool did_change = false;
         const uint32_t orig_off = v->arg_off;
         const uint32_t orig_n = v->nargs;
         for (uint32_t k = 0; k < orig_n; k++) {
            const int32_t arg = r->arg_pool.items[orig_off + k];
            const core_vert_t *av = &(r->verts.items[arg]);
            if (av->op == CORE_OP_CONCAT) {
               for (uint32_t j = 0; j < av->nargs; j++)
                  APUSH(flat, opt_resolve(oc, r->arg_pool.items[av->arg_off + j]));
               did_change = true;
            }
            else {
               APUSH(flat, arg);
            }
         }

         // Merge adjacent CONST chunks and adjacent contiguous EXTRACTs
         A(int32_t) merged = AINIT;
         for (unsigned i = 0; i < flat.count; ) {
            // Run of consecutive CONSTs
            if (r->verts.items[flat.items[i]].op == CORE_OP_CONST) {
               unsigned j = i + 1;
               uint32_t run_w = r->verts.items[flat.items[i]].width;
               while (j < flat.count
                      && r->verts.items[flat.items[j]].op == CORE_OP_CONST) {
                  run_w += r->verts.items[flat.items[j]].width;
                  j++;
               }
               if (j - i > 1) {
                  const int32_t mc = fold_concat_consts(oc, flat.items + i,
                                                        j - i, run_w);
                  APUSH(merged, mc);
                  did_change = true;
               }
               else {
                  APUSH(merged, flat.items[i]);
               }
               i = j;
               continue;
            }

            // Run of contiguous EXTRACTs from the same source (MSB-first!)
            const core_vert_t *cur_v = &(r->verts.items[flat.items[i]]);
            if (cur_v->op == CORE_OP_EXTRACT) {
               const int32_t base = cur_v->a;
               const uint32_t base_w = r->verts.items[base].width;
               uint32_t top_hi = cur_v->bit_lo + cur_v->width;
               uint32_t bot_lo = cur_v->bit_lo;
               unsigned j = i + 1;
               if (top_hi <= base_w) {
                  while (j < flat.count) {
                     const core_vert_t *nv = &(r->verts.items[flat.items[j]]);
                     if (nv->op == CORE_OP_EXTRACT && nv->a == base
                         && nv->bit_lo + nv->width == bot_lo) {
                        bot_lo = nv->bit_lo;
                        j++;
                     }
                     else if (flat.items[j] == base && base_w == bot_lo) {
                        bot_lo = 0;
                        j++;
                     }
                     else
                        break;
                  }
               }
               if (j - i > 1) {
                  APUSH(merged, opt_make_extract(oc, base, bot_lo,
                                                 top_hi - bot_lo));
                  did_change = true;
                  i = j;
                  continue;
               }
            }

            APUSH(merged, flat.items[i]);
            i++;
         }
         ACLEAR(flat);

         if (merged.count == 1) {
            const int32_t single = merged.items[0];
            ACLEAR(merged);
            opt_redirect(oc, vid, single);
            if (r->verts.items[single].op == CORE_OP_CONST)
               r->opt.n_const_folds++;
            else
               r->opt.n_slice_simps++;
            return;
         }

         // CONCAT(CONST 0, x) -> ZEXT(x, width)
         if (merged.count == 2) {
            const core_vert_t *hi_v = &(r->verts.items[merged.items[0]]);
            if (hi_v->op == CORE_OP_CONST && const_is_def0(r, hi_v)) {
               const int32_t z = opt_make_zext(oc, merged.items[1], width);
               ACLEAR(merged);
               opt_redirect(oc, vid, z);
               r->opt.n_slice_simps++;
               return;
            }
         }

         if (did_change) {
            const int32_t nc = opt_make_concat(oc, merged.items, merged.count,
                                               width);
            ACLEAR(merged);
            opt_redirect(oc, vid, nc);
            r->opt.n_slice_simps++;
            return;
         }
         ACLEAR(merged);
      }
      return;

   case CORE_OP_PART_INSERT:
      {
         const int32_t base = v->a;
         const int32_t val = v->b;
         const uint32_t lo = v->bit_lo;
         const uint32_t ins_w = v->ins_width;

         if (lo == 0 && ins_w == width) {
            const int32_t rep = opt_make_extract(oc, val, 0, width);
            opt_redirect(oc, vid, rep);
            r->opt.n_slice_simps++;
            return;
         }
         const core_vert_t *bv = &(r->verts.items[base]);
         const core_vert_t *vv = &(r->verts.items[val]);
         if (bv->op == CORE_OP_CONST && vv->op == CORE_OP_CONST) {
            const int32_t cid = fold_part_insert_const(oc, bv, vv, lo, ins_w);
            opt_redirect(oc, vid, cid);
            r->opt.n_const_folds++;
            return;
         }
         if (bv->op == CORE_OP_PART_INSERT) {
            const int32_t assembled = try_assemble_part_insert_chain(oc, vid);
            if (assembled >= 0 && assembled != vid) {
               opt_redirect(oc, vid, assembled);
               return;
            }
         }
      }
      return;

   case CORE_OP_DYN_INSERT:
      {
         const int32_t base = r->arg_pool.items[v->arg_off + 0];
         const int32_t iv   = r->arg_pool.items[v->arg_off + 1];
         const int32_t val  = r->arg_pool.items[v->arg_off + 2];
         const core_vert_t *idx_v = &(r->verts.items[iv]);
         if (idx_v->op == CORE_OP_CONST) {
            uint64_t idx_val = 0;
            if (const_has_xz(r, idx_v)
                || !const_is_u64(r, idx_v, &idx_val)
                || idx_val >= width) {
               if ((r->flags & CORE_REG_VHDL) != 0 && !const_has_xz(r, idx_v))
                  return;
               // OOB or X index -> no-op, returns base!
               opt_redirect(oc, vid, base);
               r->opt.n_const_folds++;
               return;
            }
            const uint32_t lo = (uint32_t)idx_val;
            const uint32_t iw = MIN(v->ins_width, width - lo);
            const int32_t pid = opt_alloc_vert(
               oc, CORE_OP_PART_INSERT, width, false,
               r->verts.items[base].is_two_state && r->verts.items[val].is_two_state,
               (r->verts.items[base].flags & CORE_VERT_NO_Z)
                  && (r->verts.items[val].flags & CORE_VERT_NO_Z));
            core_vert_t *pv = &(r->verts.items[pid]);
            pv->a = base;
            pv->b = val;
            pv->bit_lo = lo;
            pv->ins_width = iw;
            opt_redirect(oc, vid, pid);
            r->opt.n_slice_simps++;
            return;
         }
      }
      return;

   default:
      return;
   }
}

////////////////////////////////////////////////////////////////////////////////
// Apply Replacements Across All Roots & Vertices

static void opt_apply_replacements(opt_ctx_t *oc)
{
   core_region_t *r = oc->r;

   // Rewrite all vertex operands (covers SCC vertices and newly created vertices)
   for (uint32_t i = 0; i < r->verts.count; i++) {
      core_vert_t *v = &(r->verts.items[i]);
      switch (v->op) {
      case CORE_OP_CONST:
      case CORE_OP_NET_RD:
      case CORE_OP_OPAQUE:
         break;
      case CORE_OP_MEM_RD:
         if (v->b >= 0) v->b = opt_resolve(oc, v->b);
         if (v->c >= 0) v->c = opt_resolve(oc, v->c);
         break;
      case CORE_OP_CONCAT:
      case CORE_OP_CASE_SEL:
      case CORE_OP_DYN_INSERT:
         for (uint32_t k = 0; k < v->nargs; k++) {
            int32_t *ap = &(r->arg_pool.items[v->arg_off + k]);
            if (*ap >= 0) *ap = opt_resolve(oc, *ap);
         }
         break;
      case CORE_OP_CASE_ARM:
         if (v->subkind == CORE_ARM_PREDS) {
            for (uint32_t k = 0; k < v->nargs; k++) {
               int32_t *ap = &(r->arg_pool.items[v->arg_off + k]);
               if (*ap >= 0) *ap = opt_resolve(oc, *ap);
            }
         }
         else if (v->a >= 0) {
            v->a = opt_resolve(oc, v->a);
         }
         break;
      case CORE_OP_CONST_LUT:
         if (v->a >= 0) v->a = opt_resolve(oc, v->a);
         break;
      default:
         if (v->a >= 0) v->a = opt_resolve(oc, v->a);
         if (v->b >= 0) v->b = opt_resolve(oc, v->b);
         if (v->c >= 0) v->c = opt_resolve(oc, v->c);
         break;
      }
   }

   for (unsigned i = 0; i < r->nets.count; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->driver_v >= 0)
         net->driver_v = opt_resolve(oc, net->driver_v);
      if (net->init_v >= 0)
         net->init_v = opt_resolve(oc, net->init_v);
      if (net->rd_vert >= 0)
         net->rd_vert = opt_resolve(oc, net->rd_vert);
   }

   for (unsigned i = 0; i < r->ffs.count; i++) {
      core_ff_t *ff = &(r->ffs.items[i]);
      if (ff->d_v >= 0)       ff->d_v = opt_resolve(oc, ff->d_v);
      if (ff->en_v >= 0)      ff->en_v = opt_resolve(oc, ff->en_v);
      if (ff->rst_val_v >= 0) ff->rst_val_v = opt_resolve(oc, ff->rst_val_v);
      if (ff->xedge_d_v >= 0) ff->xedge_d_v = opt_resolve(oc, ff->xedge_d_v);

      // Simplify constant-1 FF enable to unconditional
      if (ff->en_v >= 0 && r->verts.items[ff->en_v].op == CORE_OP_CONST
          && const_is_def1(r, &(r->verts.items[ff->en_v]))) {
         ff->en_v = -1;
         oc->changed = true;
         r->opt.n_alg_simps++;
      }

      if (ff->vert_id >= 0) {
         core_vert_t *fv = &(r->verts.items[ff->vert_id]);
         fv->a = ff->d_v;
         fv->b = ff->en_v;
         fv->c = ff->rst_val_v;
      }
   }

   for (unsigned i = 0; i < r->latches.count; i++) {
      core_latch_t *lt = &(r->latches.items[i]);
      if (lt->en_v >= 0) lt->en_v = opt_resolve(oc, lt->en_v);
      if (lt->d_v >= 0)  lt->d_v = opt_resolve(oc, lt->d_v);
      if (lt->vert_id >= 0) {
         core_vert_t *lv = &(r->verts.items[lt->vert_id]);
         lv->a = lt->en_v;
         lv->b = lt->d_v;
      }
   }

   // Statically eliminate always-@* time-0 guards whenever any sensitivity net
   // has folded to a constant differing from its initial value (X/Z/0/init_v).
   for (unsigned ai = 0; ai < r->astars.count; ai++) {
      core_astar_t *as = &(r->astars.items[ai]);
      if (as->unfired_nid < 0)
         continue;
      bool fires = false;
      for (unsigned j = 0; j < as->sens_nets.count; j++) {
         const int32_t snid = core_net_find(r, as->sens_nets.items[j]);
         const core_net_t *sn = &(r->nets.items[snid]);
         if (!net_is_pure_comb(sn) || sn->driver_v < 0)
            continue;
         const int32_t drv = opt_resolve(oc, sn->driver_v);
         if (drv < 0 || r->verts.items[drv].op != CORE_OP_CONST)
            continue;
         const core_vert_t *dv = &(r->verts.items[drv]);
         const uint64_t *ca = const_a_ptr(r, dv);
         const uint64_t *cb = const_b_ptr(r, dv);
         const uint32_t nw = core_nwords(sn->width);
         const core_vert_t *iv = (sn->init_v >= 0
                                  && r->verts.items[sn->init_v].op == CORE_OP_CONST)
            ? &(r->verts.items[sn->init_v]) : NULL;
         const uint64_t *ia = iv != NULL ? const_a_ptr(r, iv) : NULL;
         const uint64_t *ib = iv != NULL ? const_b_ptr(r, iv) : NULL;
         const bool is_wire = (sn->decl != NULL && vlog_kind(sn->decl) == V_NET_DECL);
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t wm = word_mask(sn->width, w);
            const uint64_t da = (w < dv->const_nwords ? ca[w] : 0) & wm;
            const uint64_t db = (w < dv->const_nwords ? cb[w] : 0) & wm;
            uint64_t ea, eb;
            if (r->two_state_mode || sn->is_two_state) {
               ea = 0;
               eb = 0;
            }
            else if (iv != NULL) {
               ea = (w < iv->const_nwords ? ia[w] : 0) & wm;
               eb = (w < iv->const_nwords ? ib[w] : 0) & wm;
            }
            else if (is_wire) {
               ea = 0;
               eb = wm;
            }
            else {
               ea = wm;
               eb = wm;
            }
            if (da != ea || db != eb) {
               fires = true;
               break;
            }
         }
         if (fires)
            break;
      }
      if (fires) {
         const int32_t z0 = opt_make_const_u64(oc, 1, 0, 0);
         core_net_t *unet = &(r->nets.items[as->unfired_nid]);
         unet->flags &= ~CORE_NET_ASTAR_UNFIRED;
         unet->driver_v = z0;
         as->unfired_nid = -1;
         oc->changed = true;
         r->opt.n_alg_simps++;
      }
   }

   for (unsigned i = 0; i < r->memwrs.count; i++) {
      core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->en_v >= 0)   mw->en_v = opt_resolve(oc, mw->en_v);
      if (mw->addr_v >= 0) mw->addr_v = opt_resolve(oc, mw->addr_v);
      if (mw->data_v >= 0) mw->data_v = opt_resolve(oc, mw->data_v);
      if (mw->en_v >= 0 && r->verts.items[mw->en_v].op == CORE_OP_CONST
          && const_is_def1(r, &(r->verts.items[mw->en_v]))) {
         mw->en_v = -1;
         oc->changed = true;
         r->opt.n_alg_simps++;
      }
      if (mw->vert_id >= 0) {
         core_vert_t *mv = &(r->verts.items[mw->vert_id]);
         mv->a = mw->en_v;
         mv->b = mw->addr_v;
         mv->c = mw->data_v;
      }
   }

   unsigned v_keep = 0;
   for (unsigned i = 0; i < r->viols.count; i++) {
      core_viol_t vl = r->viols.items[i];
      if (vl.cond_v >= 0)     vl.cond_v = opt_resolve(oc, vl.cond_v);
      if (vl.rst_cond_v >= 0) vl.rst_cond_v = opt_resolve(oc, vl.rst_cond_v);
      if (vl.sel_v >= 0)      vl.sel_v = opt_resolve(oc, vl.sel_v);
      const bool cond_zero = (vl.cond_v < 0)
         || (r->verts.items[vl.cond_v].op == CORE_OP_CONST
             && !const_is_def1(r, &(r->verts.items[vl.cond_v])));
      const bool rst_zero = (vl.rst_cond_v < 0)
         || (r->verts.items[vl.rst_cond_v].op == CORE_OP_CONST
             && !const_is_def1(r, &(r->verts.items[vl.rst_cond_v])));
      if (cond_zero && rst_zero) {
         oc->changed = true;
         r->opt.n_alg_simps++;
         continue;
      }
      r->viols.items[v_keep++] = vl;
   }
   r->viols.count = v_keep;

   for (unsigned i = 0; i < r->svas.count; i++) {
      core_sva_t *sv = &(r->svas.items[i]);
      if (sv->leaf_mask_v >= 0) sv->leaf_mask_v = opt_resolve(oc, sv->leaf_mask_v);
      if (sv->dis_v >= 0)       sv->dis_v = opt_resolve(oc, sv->dis_v);
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->arg_v >= 0)  sh->arg_v = opt_resolve(oc, sh->arg_v);
      if (sh->gate_v >= 0) sh->gate_v = opt_resolve(oc, sh->gate_v);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Dead Vertex Elimination (DCE) & Pool Compaction

static void opt_dce_mark_ff(core_region_t *r, uint32_t fi,
                            uint8_t *ff_live, i32_list_t *work,
                            i32_list_t *net_work)
{
   if (ff_live[fi])
      return;
   ff_live[fi] = 1;
   const core_ff_t *ff = &(r->ffs.items[fi]);
   if (ff->vert_id >= 0)   APUSH(*work, ff->vert_id);
   if (ff->d_v >= 0)       APUSH(*work, ff->d_v);
   if (ff->en_v >= 0)      APUSH(*work, ff->en_v);
   if (ff->rst_val_v >= 0) APUSH(*work, ff->rst_val_v);
   if (ff->xedge_d_v >= 0) APUSH(*work, ff->xedge_d_v);
   if (ff->clk_net >= 0)       APUSH(*net_work, core_net_find(r, ff->clk_net));
   if (ff->rst_net >= 0)       APUSH(*net_work, core_net_find(r, ff->rst_net));
   if (ff->xedge_rst_net >= 0) APUSH(*net_work, core_net_find(r, ff->xedge_rst_net));
}

static void opt_dce_mark_latch(core_region_t *r, uint32_t li,
                               uint8_t *latch_live, i32_list_t *work)
{
   if (latch_live[li])
      return;
   latch_live[li] = 1;
   const core_latch_t *lt = &(r->latches.items[li]);
   if (lt->vert_id >= 0) APUSH(*work, lt->vert_id);
   if (lt->en_v >= 0)    APUSH(*work, lt->en_v);
   if (lt->d_v >= 0)     APUSH(*work, lt->d_v);
}

static void opt_dce_and_compact(core_region_t *r)
{
   const uint32_t nverts   = r->verts.count;
   const uint32_t nnets    = r->nets.count;
   const uint32_t nffs     = r->ffs.count;
   const uint32_t nlatches = r->latches.count;

   uint8_t *live LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
   uint8_t *ff_live LOCAL = xcalloc_array(MAX(1u, nffs), sizeof(uint8_t));
   uint8_t *latch_live LOCAL = xcalloc_array(MAX(1u, nlatches), sizeof(uint8_t));
   uint8_t *net_read LOCAL = xcalloc_array(MAX(1u, nnets), sizeof(uint8_t));

   int32_t *ff_head LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *ff_next LOCAL = xmalloc_array(MAX(1u, nffs), sizeof(int32_t));
   int32_t *lt_head LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *lt_next LOCAL = xmalloc_array(MAX(1u, nlatches), sizeof(int32_t));
   memset(ff_head, 0xff, MAX(1u, nnets) * sizeof(int32_t));
   memset(lt_head, 0xff, MAX(1u, nnets) * sizeof(int32_t));

   for (uint32_t i = 0; i < nffs; i++) {
      const int32_t tnid = core_net_find(r, r->ffs.items[i].net_id);
      ff_next[i] = ff_head[tnid];
      ff_head[tnid] = (int32_t)i;
   }
   for (uint32_t i = 0; i < nlatches; i++) {
      const int32_t tnid = core_net_find(r, r->latches.items[i].net_id);
      lt_next[i] = lt_head[tnid];
      lt_head[tnid] = (int32_t)i;
   }

   i32_list_t work = AINIT;
   i32_list_t net_work = AINIT;

   const uint32_t root_net_flags = CORE_NET_OUTPUT | CORE_NET_MATERIALISED
      | CORE_NET_WRITABLE | CORE_NET_CLOCK | CORE_NET_ASYNC_RST
      | CORE_NET_GUARD_ROOT;

   for (uint32_t i = 0; i < nnets; i++) {
      const core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0)
         continue;
      if ((net->flags & root_net_flags) != 0 && net_is_pure_comb(net))
         APUSH(work, net->driver_v);
      if (net->init_v >= 0)
         APUSH(work, net->init_v);
   }
   const bool keep_all_seq = (r->opaques.count > 0);
   for (uint32_t i = 0; i < nffs; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      const int32_t tnid = core_net_find(r, ff->net_id);
      if (keep_all_seq || (r->nets.items[tnid].flags & root_net_flags) != 0)
         opt_dce_mark_ff(r, i, ff_live, &work, &net_work);
   }
   for (uint32_t i = 0; i < nlatches; i++) {
      const core_latch_t *lt = &(r->latches.items[i]);
      const int32_t tnid = core_net_find(r, lt->net_id);
      if (keep_all_seq || (r->nets.items[tnid].flags & root_net_flags) != 0)
         opt_dce_mark_latch(r, i, latch_live, &work);
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->vert_id >= 0) APUSH(work, mw->vert_id);
      if (mw->en_v >= 0)    APUSH(work, mw->en_v);
      if (mw->addr_v >= 0)  APUSH(work, mw->addr_v);
      if (mw->data_v >= 0)  APUSH(work, mw->data_v);
      if (mw->clk_net >= 0)       APUSH(net_work, core_net_find(r, mw->clk_net));
      if (mw->rst_net >= 0)       APUSH(net_work, core_net_find(r, mw->rst_net));
      if (mw->xedge_rst_net >= 0) APUSH(net_work, core_net_find(r, mw->xedge_rst_net));
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      const core_viol_t *vl = &(r->viols.items[i]);
      if (vl->cond_v >= 0)     APUSH(work, vl->cond_v);
      if (vl->rst_cond_v >= 0) APUSH(work, vl->rst_cond_v);
      if (vl->sel_v >= 0)      APUSH(work, vl->sel_v);
      if (vl->clk_net >= 0)    APUSH(net_work, core_net_find(r, vl->clk_net));
      if (vl->rst_net >= 0)    APUSH(net_work, core_net_find(r, vl->rst_net));
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      const core_sva_t *sv = &(r->svas.items[i]);
      if (sv->leaf_mask_v >= 0) APUSH(work, sv->leaf_mask_v);
      if (sv->dis_v >= 0)       APUSH(work, sv->dis_v);
      if (sv->clk_net >= 0)     APUSH(net_work, core_net_find(r, sv->clk_net));
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      const core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->arg_v >= 0)  APUSH(work, sh->arg_v);
      if (sh->gate_v >= 0) APUSH(work, sh->gate_v);
   }
   for (unsigned i = 0; i < r->opaques.count; i++) {
      if (r->opaques.items[i].vert_id >= 0)
         APUSH(work, r->opaques.items[i].vert_id);
   }

   i32_list_t deps = AINIT;
   uint8_t *as_pushed LOCAL = r->astars.count > 0
      ? xcalloc_array(r->astars.count, sizeof(uint8_t)) : NULL;
   do {
      while (work.count > 0 || net_work.count > 0) {
         while (net_work.count > 0) {
            const int32_t rnid = APOP(net_work);
            if (rnid < 0 || net_read[rnid])
               continue;
            net_read[rnid] = 1;
            const core_net_t *rnet = &(r->nets.items[rnid]);
            if (net_is_pure_comb(rnet) && rnet->driver_v >= 0 && !live[rnet->driver_v])
               APUSH(work, rnet->driver_v);
            for (int32_t fi = ff_head[rnid]; fi >= 0; fi = ff_next[fi])
               opt_dce_mark_ff(r, (uint32_t)fi, ff_live, &work, &net_work);
            for (int32_t li = lt_head[rnid]; li >= 0; li = lt_next[li])
               opt_dce_mark_latch(r, (uint32_t)li, latch_live, &work);
         }
         while (work.count > 0) {
            const int32_t u = APOP(work);
            if (u < 0 || live[u])
               continue;
            live[u] = 1;
            const core_vert_t *uv = &(r->verts.items[u]);
            if (uv->op == CORE_OP_NET_RD && uv->a >= 0) {
               const int32_t rnid = core_net_find(r, uv->a);
               if (!net_read[rnid])
                  APUSH(net_work, rnid);
            }
            else if (uv->op == CORE_OP_FF && uv->aux_id >= 0) {
               opt_dce_mark_ff(r, (uint32_t)uv->aux_id, ff_live, &work, &net_work);
            }
            else if (uv->op == CORE_OP_LATCH && uv->aux_id >= 0) {
               opt_dce_mark_latch(r, (uint32_t)uv->aux_id, latch_live, &work);
            }
            deps.count = 0;
            opt_collect_deps(r, NULL, NULL, u, &deps);
            for (unsigned k = 0; k < deps.count; k++) {
               const int32_t d = deps.items[k];
               if (d >= 0 && !live[d])
                  APUSH(work, d);
            }
         }
      }
      for (unsigned ai = 0; ai < r->astars.count; ai++) {
         if (as_pushed[ai])
            continue;
         const core_astar_t *as = &(r->astars.items[ai]);
         if (as->unfired_nid < 0)
            continue;
         const int32_t rdv = r->nets.items[as->unfired_nid].rd_vert;
         if (rdv >= 0 && live[rdv]) {
            as_pushed[ai] = 1;
            for (unsigned j = 0; j < as->sens_nets.count; j++) {
               const int32_t snid = core_net_find(r, as->sens_nets.items[j]);
               if (!net_read[snid])
                  APUSH(net_work, snid);
            }
         }
      }
   } while (work.count > 0 || net_work.count > 0);
   ACLEAR(work);
   ACLEAR(net_work);
   ACLEAR(deps);

   int32_t *remap LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   uint32_t new_n = 0;
   for (uint32_t i = 0; i < nverts; i++)
      remap[i] = live[i] ? (int32_t)(new_n++) : -1;

   int32_t *ff_remap LOCAL = xmalloc_array(MAX(1u, nffs), sizeof(int32_t));
   uint32_t new_nffs = 0;
   for (uint32_t i = 0; i < nffs; i++)
      ff_remap[i] = ff_live[i] ? (int32_t)(new_nffs++) : -1;

   int32_t *lt_remap LOCAL = xmalloc_array(MAX(1u, nlatches), sizeof(int32_t));
   uint32_t new_nlatches = 0;
   for (uint32_t i = 0; i < nlatches; i++)
      lt_remap[i] = latch_live[i] ? (int32_t)(new_nlatches++) : -1;

   A(int32_t)     new_args  = AINIT;
   A(uint64_t)    new_ca    = AINIT;
   A(uint64_t)    new_cb    = AINIT;

   r->n_const_verts = 0;
   r->n_net_rd_verts = 0;
   r->n_mem_rd_verts = 0;
   r->n_expr_verts = 0;

   // Compact r->verts strictly in-place (remap[i] <= i is guaranteed)
   for (uint32_t i = 0; i < nverts; i++) {
      if (!live[i])
         continue;
      core_vert_t v = r->verts.items[i];
      v.id = remap[i];

      switch (v.op) {
      case CORE_OP_CONST:
         {
            const uint32_t off = new_ca.count;
            for (uint32_t w = 0; w < v.const_nwords; w++) {
               APUSH(new_ca, r->const_a.items[v.const_off + w]);
               APUSH(new_cb, r->const_b.items[v.const_off + w]);
            }
            v.const_off = off;
            r->n_const_verts++;
         }
         break;

      case CORE_OP_NET_RD:
         r->n_net_rd_verts++;
         break;

      case CORE_OP_MEM_RD:
         if (v.b >= 0) v.b = remap[v.b];
         if (v.c >= 0) v.c = remap[v.c];
         r->n_mem_rd_verts++;
         break;

      case CORE_OP_CONCAT:
      case CORE_OP_CASE_SEL:
      case CORE_OP_DYN_INSERT:
         {
            const uint32_t off = new_args.count;
            for (uint32_t k = 0; k < v.nargs; k++) {
               const int32_t arg = r->arg_pool.items[v.arg_off + k];
               APUSH(new_args, arg >= 0 ? remap[arg] : -1);
            }
            v.arg_off = off;
            r->n_expr_verts++;
         }
         break;

      case CORE_OP_CASE_ARM:
         if (v.subkind == CORE_ARM_PREDS) {
            const uint32_t off = new_args.count;
            for (uint32_t k = 0; k < v.nargs; k++) {
               const int32_t arg = r->arg_pool.items[v.arg_off + k];
               APUSH(new_args, arg >= 0 ? remap[arg] : -1);
            }
            v.arg_off = off;
         }
         else {
            if (v.a >= 0) v.a = remap[v.a];
            const uint32_t off = new_ca.count;
            for (uint32_t w = 0; w < v.const_nwords; w++) {
               APUSH(new_ca, r->const_a.items[v.const_off + w]);
               APUSH(new_cb, r->const_b.items[v.const_off + w]);
            }
            v.const_off = off;
         }
         r->n_expr_verts++;
         break;

      case CORE_OP_CONST_LUT:
         if (v.a >= 0) v.a = remap[v.a];
         {
            const uint32_t off = new_ca.count;
            for (uint32_t w = 0; w < v.const_nwords; w++) {
               APUSH(new_ca, r->const_a.items[v.const_off + w]);
               APUSH(new_cb, r->const_b.items[v.const_off + w]);
            }
            v.const_off = off;
         }
         r->n_expr_verts++;
         break;

      case CORE_OP_FF:
         if (v.a >= 0) v.a = remap[v.a];
         if (v.b >= 0) v.b = remap[v.b];
         if (v.c >= 0) v.c = remap[v.c];
         if (v.aux_id >= 0) v.aux_id = ff_remap[v.aux_id];
         break;

      case CORE_OP_LATCH:
         if (v.a >= 0) v.a = remap[v.a];
         if (v.b >= 0) v.b = remap[v.b];
         if (v.c >= 0) v.c = remap[v.c];
         if (v.aux_id >= 0) v.aux_id = lt_remap[v.aux_id];
         break;

      case CORE_OP_MEM_WR:
      case CORE_OP_OPAQUE:
         if (v.a >= 0) v.a = remap[v.a];
         if (v.b >= 0) v.b = remap[v.b];
         if (v.c >= 0) v.c = remap[v.c];
         break;

      default:
         if (v.a >= 0) v.a = remap[v.a];
         if (v.b >= 0) v.b = remap[v.b];
         if (v.c >= 0) v.c = remap[v.c];
         r->n_expr_verts++;
         break;
      }

      r->verts.items[v.id] = v;
   }
   r->verts.count = new_n;
   if (new_n == 0) {
      ACLEAR(r->verts);
   }
   else if (new_n * 4u < r->verts.limit * 3u && r->verts.limit > 1024u) {
      r->verts.items = xrealloc_array(r->verts.items, new_n, sizeof(core_vert_t));
      r->verts.limit = new_n;
   }

   // Compact FFs and latches in-place
   if (new_nffs < nffs) {
      uint32_t dst = 0;
      for (uint32_t i = 0; i < nffs; i++) {
         if (!ff_live[i])
            continue;
         core_ff_t ff = r->ffs.items[i];
         if (ff.vert_id >= 0)   ff.vert_id = remap[ff.vert_id];
         if (ff.d_v >= 0)       ff.d_v = remap[ff.d_v];
         if (ff.en_v >= 0)      ff.en_v = remap[ff.en_v];
         if (ff.rst_val_v >= 0) ff.rst_val_v = remap[ff.rst_val_v];
         if (ff.xedge_d_v >= 0) ff.xedge_d_v = remap[ff.xedge_d_v];
         r->ffs.items[dst++] = ff;
      }
      r->ffs.count = dst;
   }
   else {
      for (uint32_t i = 0; i < nffs; i++) {
         core_ff_t *ff = &(r->ffs.items[i]);
         if (ff->vert_id >= 0)   ff->vert_id = remap[ff->vert_id];
         if (ff->d_v >= 0)       ff->d_v = remap[ff->d_v];
         if (ff->en_v >= 0)      ff->en_v = remap[ff->en_v];
         if (ff->rst_val_v >= 0) ff->rst_val_v = remap[ff->rst_val_v];
         if (ff->xedge_d_v >= 0) ff->xedge_d_v = remap[ff->xedge_d_v];
      }
   }

   if (new_nlatches < nlatches) {
      uint32_t dst = 0;
      for (uint32_t i = 0; i < nlatches; i++) {
         if (!latch_live[i])
            continue;
         core_latch_t lt = r->latches.items[i];
         if (lt.vert_id >= 0) lt.vert_id = remap[lt.vert_id];
         if (lt.en_v >= 0)    lt.en_v = remap[lt.en_v];
         if (lt.d_v >= 0)     lt.d_v = remap[lt.d_v];
         r->latches.items[dst++] = lt;
      }
      r->latches.count = dst;
   }
   else {
      for (uint32_t i = 0; i < nlatches; i++) {
         core_latch_t *lt = &(r->latches.items[i]);
         if (lt->vert_id >= 0) lt->vert_id = remap[lt->vert_id];
         if (lt->en_v >= 0)    lt->en_v = remap[lt->en_v];
         if (lt->d_v >= 0)     lt->d_v = remap[lt->d_v];
      }
   }

   // Remap all nets, memwrs, viols, svas, opaques
   for (uint32_t i = 0; i < nnets; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->driver_v >= 0)
         net->driver_v = remap[net->driver_v];
      if (net->init_v >= 0)
         net->init_v = remap[net->init_v];
      if (net->rd_vert >= 0)
         net->rd_vert = remap[net->rd_vert];
      if (net->driver_v >= 0 && r->verts.items[net->driver_v].op == CORE_OP_CONST)
         net->flags |= CORE_NET_CONST;
      if ((net->flags & CORE_NET_FF) && new_nffs < nffs) {
         bool any_live = false;
         for (int32_t fi = ff_head[i]; fi >= 0; fi = ff_next[fi]) {
            if (ff_live[fi]) { any_live = true; break; }
         }
         if (!any_live)
            net->flags &= ~CORE_NET_FF;
      }
      if ((net->flags & CORE_NET_LATCH) && new_nlatches < nlatches) {
         bool any_live = false;
         for (int32_t li = lt_head[i]; li >= 0; li = lt_next[li]) {
            if (latch_live[li]) { any_live = true; break; }
         }
         if (!any_live)
            net->flags &= ~CORE_NET_LATCH;
      }
   }

   for (unsigned i = 0; i < r->memwrs.count; i++) {
      core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->vert_id >= 0) mw->vert_id = remap[mw->vert_id];
      if (mw->en_v >= 0)    mw->en_v = remap[mw->en_v];
      if (mw->addr_v >= 0)  mw->addr_v = remap[mw->addr_v];
      if (mw->data_v >= 0)  mw->data_v = remap[mw->data_v];
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      core_viol_t *vl = &(r->viols.items[i]);
      if (vl->cond_v >= 0)     vl->cond_v = remap[vl->cond_v];
      if (vl->rst_cond_v >= 0) vl->rst_cond_v = remap[vl->rst_cond_v];
      if (vl->sel_v >= 0)      vl->sel_v = remap[vl->sel_v];
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      core_sva_t *sv = &(r->svas.items[i]);
      if (sv->leaf_mask_v >= 0) sv->leaf_mask_v = remap[sv->leaf_mask_v];
      if (sv->dis_v >= 0)       sv->dis_v = remap[sv->dis_v];
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->arg_v >= 0)  sh->arg_v = remap[sh->arg_v];
      if (sh->gate_v >= 0) sh->gate_v = remap[sh->gate_v];
   }
   for (unsigned i = 0; i < r->opaques.count; i++) {
      if (r->opaques.items[i].vert_id >= 0)
         r->opaques.items[i].vert_id = remap[r->opaques.items[i].vert_id];
   }

   ACLEAR(r->arg_pool);
   ACLEAR(r->const_a);
   ACLEAR(r->const_b);
   r->arg_pool.items = new_args.items;
   r->arg_pool.count = new_args.count;
   r->arg_pool.limit = new_args.limit;
   r->const_a.items = new_ca.items;
   r->const_a.count = new_ca.count;
   r->const_a.limit = new_ca.limit;
   r->const_b.items = new_cb.items;
   r->const_b.count = new_cb.count;
   r->const_b.limit = new_cb.limit;
}

////////////////////////////////////////////////////////////////////////////////
// Global Hash-Consing CSE

static inline uint64_t hash_mix64(uint64_t h, uint64_t x)
{
   h ^= x + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
   return h;
}

static bool op_is_commutative(core_op_t op)
{
   switch (op) {
   case CORE_OP_AND:
   case CORE_OP_OR:
   case CORE_OP_XOR:
   case CORE_OP_XNOR:
   case CORE_OP_ADD:
   case CORE_OP_MUL:
   case CORE_OP_EQ:
   case CORE_OP_NEQ:
   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
   case CORE_OP_LAND:
   case CORE_OP_LOR:
      return true;
   default:
      return false;
   }
}

static bool op_is_cse_eligible(core_op_t op)
{
   switch (op) {
   case CORE_OP_FF:
   case CORE_OP_LATCH:
   case CORE_OP_MEM_WR:
   case CORE_OP_OPAQUE:
      return false;
   default:
      return true;
   }
}

static void canonicalize_vert_for_cse(core_vert_t *v)
{
   if (op_is_commutative(v->op)) {
      if (v->a > v->b) {
         const int32_t tmp = v->a;
         v->a = v->b;
         v->b = tmp;
      }
   }
   else if (v->op == CORE_OP_GT) {
      v->op = CORE_OP_LT;
      const int32_t tmp = v->a;
      v->a = v->b;
      v->b = tmp;
   }
   else if (v->op == CORE_OP_GE) {
      v->op = CORE_OP_LE;
      const int32_t tmp = v->a;
      v->a = v->b;
      v->b = tmp;
   }
}

static uint64_t cse_hash_vert(const core_region_t *r, const core_vert_t *v)
{
   uint64_t h = hash_mix64((uint64_t)v->op, (uint64_t)v->width);
   switch (v->op) {
   case CORE_OP_CONST:
      h = hash_mix64(h, v->const_nwords);
      for (uint32_t i = 0; i < v->const_nwords; i++) {
         h = hash_mix64(h, r->const_a.items[v->const_off + i]);
         h = hash_mix64(h, r->const_b.items[v->const_off + i]);
      }
      return h;

   case CORE_OP_NET_RD:
      return hash_mix64(h, (uint64_t)(uint32_t)v->a);

   case CORE_OP_MEM_RD:
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      h = hash_mix64(h, (uint64_t)(uint32_t)v->b);
      h = hash_mix64(h, (uint64_t)(uint32_t)v->c);
      return hash_mix64(h, (uint64_t)(v->flags & (CORE_VERT_GUARDED_MEM_RD | CORE_VERT_GUARD_INV)));

   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
      h = hash_mix64(h, v->is_signed);
      h = hash_mix64(h, (uint64_t)(v->flags & (CORE_VERT_IEEE_WARN | CORE_VERT_SV_4S)));
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      return hash_mix64(h, (uint64_t)(uint32_t)v->b);

   case CORE_OP_ROL:
   case CORE_OP_ROR:
      h = hash_mix64(h, v->subkind);
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      return hash_mix64(h, (uint64_t)(uint32_t)v->b);

   case CORE_OP_GUARD:
      h = hash_mix64(h, (uint64_t)v->subkind
                        | ((uint64_t)(v->flags & CORE_VERT_GUARD_ON_X) << 8));
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      return hash_mix64(h, (uint64_t)(uint32_t)v->b);

   case CORE_OP_CASE_MATCH:
      h = hash_mix64(h, v->subkind);
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      return hash_mix64(h, (uint64_t)(uint32_t)v->b);

   case CORE_OP_EXTRACT:
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      return hash_mix64(h, v->bit_lo);

   case CORE_OP_PART_INSERT:
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      h = hash_mix64(h, (uint64_t)(uint32_t)v->b);
      h = hash_mix64(h, v->bit_lo);
      return hash_mix64(h, v->ins_width);

   case CORE_OP_CONCAT:
   case CORE_OP_CASE_SEL:
   case CORE_OP_DYN_INSERT:
      h = hash_mix64(h, v->ins_width);
      h = hash_mix64(h, v->nargs);
      for (uint32_t k = 0; k < v->nargs; k++)
         h = hash_mix64(h, (uint64_t)(uint32_t)r->arg_pool.items[v->arg_off + k]);
      return h;

   case CORE_OP_CASE_ARM:
      h = hash_mix64(h, v->subkind);
      h = hash_mix64(h, v->nargs);
      if (v->subkind == CORE_ARM_PREDS) {
         for (uint32_t k = 0; k < v->nargs; k++)
            h = hash_mix64(h, (uint64_t)(uint32_t)r->arg_pool.items[v->arg_off + k]);
      }
      else {
         h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
         h = hash_mix64(h, v->ins_width);
         for (uint32_t i = 0; i < v->const_nwords; i++) {
            h = hash_mix64(h, r->const_a.items[v->const_off + i]);
            h = hash_mix64(h, r->const_b.items[v->const_off + i]);
         }
      }
      return h;

   case CORE_OP_CONST_LUT:
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      h = hash_mix64(h, v->nargs);
      for (uint32_t i = 0; i < v->const_nwords; i++) {
         h = hash_mix64(h, r->const_a.items[v->const_off + i]);
         h = hash_mix64(h, r->const_b.items[v->const_off + i]);
      }
      return h;

   default:
      h = hash_mix64(h, (uint64_t)(v->flags & (CORE_VERT_IEEE_WARN | CORE_VERT_SV_4S)));
      h = hash_mix64(h, (uint64_t)(uint32_t)v->a);
      h = hash_mix64(h, (uint64_t)(uint32_t)v->b);
      return hash_mix64(h, (uint64_t)(uint32_t)v->c);
   }
}

static bool cse_verts_equal(const core_region_t *r, const core_vert_t *x,
                            const core_vert_t *y)
{
   if (x->op != y->op || x->width != y->width
       || (x->flags & (CORE_VERT_IEEE_WARN | CORE_VERT_SV_4S))
          != (y->flags & (CORE_VERT_IEEE_WARN | CORE_VERT_SV_4S)))
      return false;

   switch (x->op) {
   case CORE_OP_CONST:
      if (x->const_nwords != y->const_nwords)
         return false;
      for (uint32_t i = 0; i < x->const_nwords; i++) {
         if (r->const_a.items[x->const_off + i] != r->const_a.items[y->const_off + i]
             || r->const_b.items[x->const_off + i] != r->const_b.items[y->const_off + i])
            return false;
      }
      return true;

   case CORE_OP_NET_RD:
      return x->a == y->a;

   case CORE_OP_MEM_RD:
      return x->a == y->a && x->b == y->b && x->c == y->c
         && (x->flags & (CORE_VERT_GUARDED_MEM_RD | CORE_VERT_GUARD_INV))
            == (y->flags & (CORE_VERT_GUARDED_MEM_RD | CORE_VERT_GUARD_INV));

   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
      return x->is_signed == y->is_signed && x->a == y->a && x->b == y->b;

   case CORE_OP_ROL:
   case CORE_OP_ROR:
      return x->subkind == y->subkind && x->a == y->a && x->b == y->b;

   case CORE_OP_GUARD:
      return x->subkind == y->subkind
         && (x->flags & CORE_VERT_GUARD_ON_X) == (y->flags & CORE_VERT_GUARD_ON_X)
         && x->a == y->a && x->b == y->b;

   case CORE_OP_CASE_MATCH:
      return x->subkind == y->subkind && x->a == y->a && x->b == y->b;

   case CORE_OP_EXTRACT:
      return x->a == y->a && x->bit_lo == y->bit_lo;

   case CORE_OP_PART_INSERT:
      return x->a == y->a && x->b == y->b
         && x->bit_lo == y->bit_lo && x->ins_width == y->ins_width;

   case CORE_OP_CONCAT:
   case CORE_OP_CASE_SEL:
   case CORE_OP_DYN_INSERT:
      if (x->nargs != y->nargs || x->ins_width != y->ins_width)
         return false;
      for (uint32_t k = 0; k < x->nargs; k++) {
         if (r->arg_pool.items[x->arg_off + k] != r->arg_pool.items[y->arg_off + k])
            return false;
      }
      return true;

   case CORE_OP_CASE_ARM:
      if (x->subkind != y->subkind || x->nargs != y->nargs)
         return false;
      if (x->subkind == CORE_ARM_PREDS) {
         for (uint32_t k = 0; k < x->nargs; k++) {
            if (r->arg_pool.items[x->arg_off + k] != r->arg_pool.items[y->arg_off + k])
               return false;
         }
         return true;
      }
      if (x->a != y->a || x->ins_width != y->ins_width
          || x->const_nwords != y->const_nwords)
         return false;
      for (uint32_t i = 0; i < x->const_nwords; i++) {
         if (r->const_a.items[x->const_off + i] != r->const_a.items[y->const_off + i]
             || r->const_b.items[x->const_off + i] != r->const_b.items[y->const_off + i])
            return false;
      }
      return true;

   case CORE_OP_CONST_LUT:
      if (x->a != y->a || x->nargs != y->nargs
          || x->const_nwords != y->const_nwords)
         return false;
      for (uint32_t i = 0; i < x->const_nwords; i++) {
         if (r->const_a.items[x->const_off + i] != r->const_a.items[y->const_off + i]
             || r->const_b.items[x->const_off + i] != r->const_b.items[y->const_off + i])
            return false;
      }
      return true;

   default:
      return x->a == y->a && x->b == y->b && x->c == y->c;
   }
}

typedef struct {
   int32_t  *slots;
   uint64_t *hashes;
   uint32_t  mask;
   uint32_t  used;
} cse_table_t;

static void cse_table_init(cse_table_t *ct, uint32_t hint)
{
   uint32_t sz = 64u;
   while (sz < hint * 2u + 16u)
      sz <<= 1u;
   ct->slots = xmalloc_array(sz, sizeof(int32_t));
   ct->hashes = xmalloc_array(sz, sizeof(uint64_t));
   for (uint32_t i = 0; i < sz; i++)
      ct->slots[i] = -1;
   ct->mask = sz - 1u;
   ct->used = 0;
}

static void cse_table_grow(cse_table_t *ct)
{
   const uint32_t old_sz = ct->mask + 1u;
   const uint32_t new_sz = old_sz << 1u;
   const uint32_t new_mask = new_sz - 1u;
   int32_t *ns = xmalloc_array(new_sz, sizeof(int32_t));
   uint64_t *nh = xmalloc_array(new_sz, sizeof(uint64_t));
   for (uint32_t i = 0; i < new_sz; i++)
      ns[i] = -1;
   for (uint32_t i = 0; i < old_sz; i++) {
      if (ct->slots[i] < 0)
         continue;
      uint32_t pos = (uint32_t)ct->hashes[i] & new_mask;
      while (ns[pos] >= 0)
         pos = (pos + 1u) & new_mask;
      ns[pos] = ct->slots[i];
      nh[pos] = ct->hashes[i];
   }
   free(ct->slots);
   free(ct->hashes);
   ct->slots = ns;
   ct->hashes = nh;
   ct->mask = new_mask;
}

static void cse_table_free(cse_table_t *ct)
{
   free(ct->slots);
   free(ct->hashes);
}

static int32_t cse_intern(cse_table_t *ct, const core_region_t *r, int32_t vid)
{
   if (ct->used * 10u >= (ct->mask + 1u) * 7u)
      cse_table_grow(ct);

   const core_vert_t *v = &(r->verts.items[vid]);
   const uint64_t h = cse_hash_vert(r, v);
   uint32_t pos = (uint32_t)h & ct->mask;
   while (ct->slots[pos] >= 0) {
      if (ct->hashes[pos] == h) {
         const int32_t ex = ct->slots[pos];
         if (ex == vid || cse_verts_equal(r, v, &(r->verts.items[ex])))
            return ex;
      }
      pos = (pos + 1u) & ct->mask;
   }
   ct->slots[pos] = vid;
   ct->hashes[pos] = h;
   ct->used++;
   return vid;
}

////////////////////////////////////////////////////////////////////////////////
// case / casez Shared arm_id & Constant LUT / Direct ROM Lowering

typedef struct {
   int32_t  vid;
   int32_t  first_pred;
   uint32_t narms;
} case_item_t;

static int cmp_case_item(const void *a, const void *b)
{
   const case_item_t *ca = a, *cb = b;
   if (ca->first_pred != cb->first_pred)
      return ca->first_pred < cb->first_pred ? -1 : 1;
   if (ca->narms != cb->narms)
      return ca->narms > cb->narms ? -1 : 1;   // Longest predicate list first!
   return ca->vid < cb->vid ? -1 : (ca->vid > cb->vid ? 1 : 0);
}

typedef struct {
   int32_t  leader_vid;
   uint32_t max_arms;
   i32_list_t members;
} case_group_t;

static bool case_preds_is_prefix(const core_region_t *r, int32_t sub_vid,
                                 int32_t sup_vid)
{
   const core_vert_t *sv = &(r->verts.items[sub_vid]);
   const core_vert_t *pv = &(r->verts.items[sup_vid]);
   const uint32_t sn = (sv->nargs - 1u) / 2u;
   const uint32_t pn = (pv->nargs - 1u) / 2u;
   if (sn > pn)
      return false;
   for (uint32_t i = 0; i < sn; i++) {
      if (r->arg_pool.items[sv->arg_off + 1u + 2u * i]
          != r->arg_pool.items[pv->arg_off + 1u + 2u * i])
         return false;
   }
   return true;
}

static bool case_sel_is_lut_eligible(const core_region_t *r, int32_t vid,
                                     uint32_t group_max_arms,
                                     uint32_t *non_const_out)
{
   const core_vert_t *v = &(r->verts.items[vid]);
   const int32_t def_v = r->arg_pool.items[v->arg_off];
   if (def_v < 0 || r->verts.items[def_v].op != CORE_OP_CONST)
      return false;
   const uint32_t narms = (v->nargs - 1u) / 2u;
   uint32_t nc = 0;
   for (uint32_t i = 0; i < narms; i++) {
      const int32_t av = r->arg_pool.items[v->arg_off + 2u + 2u * i];
      if (av < 0 || r->verts.items[av].op != CORE_OP_CONST) {
         nc++;
         if (nc > 4)
            return false;
      }
   }
   *non_const_out = nc;
   return nc == 0 || (group_max_arms >= 6 && narms > nc);
}

static void opt_lower_cases(opt_ctx_t *oc, const i32_list_t *topo)
{
   core_region_t *r = oc->r;
   A(case_item_t) items = AINIT;

   for (uint32_t k = 0; k < topo->count; k++) {
      const int32_t vid = topo->items[k];
      if (oc->vert_in_scc[vid])
         continue;
      const core_vert_t *v = &(r->verts.items[vid]);
      if (v->op != CORE_OP_CASE_SEL || v->nargs < 5)
         continue;   // < 2 arms already simplified
      const uint32_t narms = (v->nargs - 1u) / 2u;
      case_item_t it = {
         .vid        = vid,
         .first_pred = r->arg_pool.items[v->arg_off + 1u],
         .narms      = narms,
      };
      APUSH(items, it);
   }

   if (items.count == 0) {
      ACLEAR(items);
      return;
   }

   qsort(items.items, items.count, sizeof(case_item_t), cmp_case_item);

   // Build prefix-sharing groups per first_pred bucket
   A(case_group_t) groups = AINIT;
   for (unsigned i = 0; i < items.count; ) {
      const int32_t fp = items.items[i].first_pred;
      const unsigned g_start = groups.count;
      unsigned j = i;
      while (j < items.count && items.items[j].first_pred == fp) {
         const int32_t vid = items.items[j].vid;
         bool placed = false;
         for (unsigned g = g_start; g < groups.count; g++) {
            if (case_preds_is_prefix(r, vid, groups.items[g].leader_vid)) {
               APUSH(groups.items[g].members, vid);
               placed = true;
               break;
            }
         }
         if (!placed) {
            case_group_t ng = {
               .leader_vid = vid,
               .max_arms   = items.items[j].narms,
               .members    = AINIT,
            };
            APUSH(ng.members, vid);
            APUSH(groups, ng);
         }
         j++;
      }
      i = j;
   }
   ACLEAR(items);

   // Lower eligible groups to shared CASE_ARM + CONST_LUT
   for (unsigned g = 0; g < groups.count; g++) {
      const case_group_t *gr = &(groups.items[g]);
      const uint32_t M = gr->max_arms;
      const int32_t lvid = gr->leader_vid;

      // Count LUT-eligible members
      uint32_t n_elig = 0;
      for (unsigned m = 0; m < gr->members.count; m++) {
         uint32_t nc = 0;
         if (case_sel_is_lut_eligible(r, gr->members.items[m], M, &nc))
            n_elig++;
      }
      if (n_elig == 0)
         continue;

      // Check whether all M leader predicates are CASE_MATCH(same_sel<=64, CONST)
      bool all_pat = true;
      int32_t sel_v = -1;
      uint8_t ck = 0;
      uint32_t sel_w = 0;
      const uint32_t l_off = r->verts.items[lvid].arg_off;
      for (uint32_t i = 0; i < M; i++) {
         const int32_t pv_id = r->arg_pool.items[l_off + 1u + 2u * i];
         const core_vert_t *pv = &(r->verts.items[pv_id]);
         if (pv->op != CORE_OP_CASE_MATCH || pv->a < 0 || pv->b < 0
             || r->verts.items[pv->b].op != CORE_OP_CONST) {
            all_pat = false;
            break;
         }
         if (i == 0) {
            sel_v = pv->a;
            ck = pv->subkind;
            sel_w = r->verts.items[sel_v].width;
            if (sel_w == 0 || sel_w > 64) {
               all_pat = false;
               break;
            }
         }
         else if (pv->a != sel_v || pv->subkind != ck) {
            all_pat = false;
            break;
         }
      }

      const bool use_rom = (all_pat && sel_w <= 10 && M >= 4 && n_elig >= 1);
      const bool use_loop = (!use_rom && all_pat && M >= 6 && n_elig >= 1);
      const bool use_preds = (!use_rom && !use_loop && n_elig >= 2 && M >= 3);
      if (!use_rom && !use_loop && !use_preds)
         continue;

      // Emit shared CORE_OP_CASE_ARM vertex
      int32_t arm_v = -1;
      if (use_rom || use_loop) {
         const uint32_t coff = r->const_a.count;
         for (uint32_t i = 0; i < M; i++) {
            const int32_t pv_id = r->arg_pool.items[l_off + 1u + 2u * i];
            const int32_t pat_id = r->verts.items[pv_id].b;
            const uint32_t poff = r->verts.items[pat_id].const_off;
            APUSH(r->const_a, r->const_a.items[poff]);
            APUSH(r->const_b, r->const_b.items[poff]);
         }
         arm_v = opt_alloc_vert(oc, CORE_OP_CASE_ARM, 32, false, true, true);
         core_vert_t *av = &(r->verts.items[arm_v]);
         av->subkind = use_rom ? CORE_ARM_PAT_ROM : CORE_ARM_PAT_LOOP;
         av->a = sel_v;
         av->nargs = M;
         av->ins_width = ck;
         av->const_off = coff;
         av->const_nwords = M;
         if (use_rom) r->opt.n_case_roms++;
         else         r->opt.n_case_arm_groups++;
      }
      else {
         const uint32_t aoff = r->arg_pool.count;
         for (uint32_t i = 0; i < M; i++) {
            const int32_t pid = r->arg_pool.items[l_off + 1u + 2u * i];
            APUSH(r->arg_pool, pid);
         }
         arm_v = opt_alloc_vert(oc, CORE_OP_CASE_ARM, 32, false, true, true);
         core_vert_t *av = &(r->verts.items[arm_v]);
         av->subkind = CORE_ARM_PREDS;
         av->arg_off = aoff;
         av->nargs = M;
         r->opt.n_case_arm_groups++;
      }

      // Lower every LUT-eligible member CASE_SEL in this group
      const uint32_t nent = M + 1u;
      for (unsigned m = 0; m < gr->members.count; m++) {
         const int32_t mvid = gr->members.items[m];
         uint32_t n_nc = 0;
         if (!case_sel_is_lut_eligible(r, mvid, M, &n_nc))
            continue;

         const uint32_t width = r->verts.items[mvid].width;
         const uint32_t nw = core_nwords(width);
         const uint32_t m_off = r->verts.items[mvid].arg_off;
         const uint32_t m_arms = (r->verts.items[mvid].nargs - 1u) / 2u;
         const int32_t def_id = r->arg_pool.items[m_off];
         const uint32_t def_coff = r->verts.items[def_id].const_off;

         uint64_t *ta = xmalloc_array((size_t)nw * nent, sizeof(uint64_t));
         uint64_t *tb = xmalloc_array((size_t)nw * nent, sizeof(uint64_t));
         for (uint32_t w = 0; w < nw; w++) {
            const uint64_t da = r->const_a.items[def_coff + w];
            const uint64_t db = r->const_b.items[def_coff + w];
            for (uint32_t e = 0; e < nent; e++) {
               ta[w * nent + e] = da;
               tb[w * nent + e] = db;
            }
         }

         uint32_t ov_idx[4];
         int32_t  ov_val[4];
         uint32_t n_ov = 0;

         for (uint32_t i = 0; i < m_arms; i++) {
            const int32_t aval = r->arg_pool.items[m_off + 2u + 2u * i];
            const core_vert_t *avp = &(r->verts.items[aval]);
            if (avp->op == CORE_OP_CONST) {
               const uint32_t acoff = avp->const_off;
               for (uint32_t w = 0; w < nw; w++) {
                  ta[w * nent + i] = r->const_a.items[acoff + w];
                  tb[w * nent + i] = r->const_b.items[acoff + w];
               }
            }
            else {
               assert(n_ov < 4);
               ov_idx[n_ov] = i;
               ov_val[n_ov] = aval;
               n_ov++;
            }
         }

         bool lut_2s = true, lut_nz = true;
         const uint32_t lut_coff = r->const_a.count;
         const uint32_t tot_w = nw * nent;
         for (uint32_t i = 0; i < tot_w; i++) {
            if (tb[i] != 0) lut_2s = false;
            if ((~ta[i] & tb[i]) != 0) lut_nz = false;
            APUSH(r->const_a, ta[i]);
            APUSH(r->const_b, tb[i]);
         }
         free(ta);
         free(tb);

         int32_t res_v = opt_alloc_vert(oc, CORE_OP_CONST_LUT, width, false,
                                        lut_2s, lut_nz);
         core_vert_t *lv = &(r->verts.items[res_v]);
         lv->a = arm_v;
         lv->nargs = nent;
         lv->const_off = lut_coff;
         lv->const_nwords = tot_w;

         // Overlay any 1..4 non-constant arms via MUX_IF(arm_v == idx, expr, lut)
         for (uint32_t k = 0; k < n_ov; k++) {
            const int32_t ic = opt_make_const_u64(oc, 32, ov_idx[k], 0);
            const int32_t eq = opt_alloc_vert(oc, CORE_OP_EQ, 1, false, true, true);
            r->verts.items[eq].a = arm_v;
            r->verts.items[eq].b = ic;
            res_v = opt_make_mux_if(oc, eq, ov_val[k], res_v);
         }

         opt_redirect(oc, mvid, res_v);
         r->opt.n_case_luts++;
      }
   }

   for (unsigned g = 0; g < groups.count; g++)
      ACLEAR(groups.items[g].members);
   ACLEAR(groups);
}

////////////////////////////////////////////////////////////////////////////////
// Public Entry Points

static void opt_run_fixpoint(opt_ctx_t *oc, i32_list_t *topo, unsigned max_iters)
{
   core_region_t *r = oc->r;
   for (unsigned iter = 0; iter < max_iters; iter++) {
      r->opt.n_iters++;
      oc->changed = false;

      opt_ensure_cap(oc, r->verts.count);
      for (uint32_t i = 0; i < r->verts.count; i++)
         oc->repl[i] = (int32_t)i;

      opt_compute_topo_and_sccs(oc, topo);

      cse_table_t ct;
      cse_table_init(&ct, topo->count);

      for (uint32_t k = 0; k < topo->count; k++) {
         const int32_t vid = topo->items[k];
         simplify_vert(oc, vid);

         const int32_t cv = opt_resolve(oc, vid);
         if (cv >= 0 && !oc->vert_in_scc[cv]
             && op_is_cse_eligible(r->verts.items[cv].op)) {
            canonicalize_vert_for_cse(&(r->verts.items[cv]));
            const int32_t ex = cse_intern(&ct, r, cv);
            if (ex != cv) {
               opt_redirect(oc, cv, ex);
               if (vid != cv)
                  opt_redirect(oc, vid, ex);
               r->opt.n_cse_hits++;
            }
         }
      }

      cse_table_free(&ct);
      opt_apply_replacements(oc);
      opt_dce_and_compact(r);

      if (!oc->changed)
         break;
   }
}

static inline void mem_guard_record(int32_t *g_vert, uint8_t *g_inv,
                                    uint32_t nverts, int32_t vid,
                                    int32_t gv, uint8_t inv)
{
   if (vid < 0 || (uint32_t)vid >= nverts)
      return;
   if (g_vert[vid] == -2)
      return;
   if (gv < 0) {
      g_vert[vid] = -2;
      return;
   }
   if (g_vert[vid] == -1) {
      g_vert[vid] = gv;
      g_inv[vid] = inv;
   }
   else if (g_vert[vid] != gv || g_inv[vid] != inv) {
      g_vert[vid] = -2;
   }
}

static void opt_guard_mem_reads(core_region_t *r, const i32_list_t *topo)
{
   if (r->two_state_mode || r->n_mem_rd_verts == 0 || topo->count == 0)
      return;

   const uint32_t nverts = r->verts.count;
   int32_t *topo_pos LOCAL = xmalloc_array(nverts, sizeof(int32_t));
   int32_t *g_vert LOCAL = xmalloc_array(nverts, sizeof(int32_t));
   uint8_t *g_inv LOCAL = xcalloc_array(nverts, sizeof(uint8_t));
   for (uint32_t i = 0; i < nverts; i++) {
      topo_pos[i] = -1;
      g_vert[i] = -1;
   }
   for (uint32_t k = 0; k < topo->count; k++)
      topo_pos[topo->items[k]] = (int32_t)k;

   // Mark unguarded roots
   for (unsigned i = 0; i < r->nets.count; i++) {
      const core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0 || net->is_mem || net->driver_v < 0)
         continue;
      const bool ext_obs = (net->flags & (CORE_NET_OUTPUT | CORE_NET_MATERIALISED
                                          | CORE_NET_CLOCK | CORE_NET_ASYNC_RST
                                          | CORE_NET_ASTAR_UNFIRED
                                          | CORE_NET_SVA_HIST
                                          | CORE_NET_GUARD_ROOT)) != 0;
      if (ext_obs || !net_is_pure_comb(net))
         mem_guard_record(g_vert, g_inv, nverts, net->driver_v, -1, 0);
   }
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      if (ff->en_v >= 0 && r->verts.items[ff->en_v].width == 1) {
         mem_guard_record(g_vert, g_inv, nverts, ff->d_v, ff->en_v, 0);
         mem_guard_record(g_vert, g_inv, nverts, ff->en_v, -1, 0);
      }
      else {
         mem_guard_record(g_vert, g_inv, nverts, ff->d_v, -1, 0);
      }
      mem_guard_record(g_vert, g_inv, nverts, ff->rst_val_v, -1, 0);
   }
   for (unsigned i = 0; i < r->latches.count; i++) {
      const core_latch_t *lt = &(r->latches.items[i]);
      if (lt->en_v >= 0 && r->verts.items[lt->en_v].width == 1) {
         mem_guard_record(g_vert, g_inv, nverts, lt->d_v, lt->en_v, 0);
         mem_guard_record(g_vert, g_inv, nverts, lt->en_v, -1, 0);
      }
      else {
         mem_guard_record(g_vert, g_inv, nverts, lt->d_v, -1, 0);
      }
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->en_v >= 0 && r->verts.items[mw->en_v].width == 1) {
         mem_guard_record(g_vert, g_inv, nverts, mw->addr_v, mw->en_v, 0);
         mem_guard_record(g_vert, g_inv, nverts, mw->data_v, mw->en_v, 0);
         mem_guard_record(g_vert, g_inv, nverts, mw->en_v, -1, 0);
      }
      else {
         mem_guard_record(g_vert, g_inv, nverts, mw->addr_v, -1, 0);
         mem_guard_record(g_vert, g_inv, nverts, mw->data_v, -1, 0);
      }
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      mem_guard_record(g_vert, g_inv, nverts, r->viols.items[i].cond_v, -1, 0);
      mem_guard_record(g_vert, g_inv, nverts, r->viols.items[i].rst_cond_v, -1, 0);
      mem_guard_record(g_vert, g_inv, nverts, r->viols.items[i].sel_v, -1, 0);
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      mem_guard_record(g_vert, g_inv, nverts, r->svas.items[i].leaf_mask_v, -1, 0);
      mem_guard_record(g_vert, g_inv, nverts, r->svas.items[i].dis_v, -1, 0);
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      mem_guard_record(g_vert, g_inv, nverts, r->sva_hists.items[i].arg_v, -1, 0);
      mem_guard_record(g_vert, g_inv, nverts, r->sva_hists.items[i].gate_v, -1, 0);
   }

   // Reverse topological propagation
   for (int k = (int)topo->count - 1; k >= 0; k--) {
      const int32_t vid = topo->items[k];
      const core_vert_t *v = &(r->verts.items[vid]);
      switch (v->op) {
      case CORE_OP_CONST:
      case CORE_OP_OPAQUE:
      case CORE_OP_FF:
      case CORE_OP_LATCH:
      case CORE_OP_MEM_WR:
         break;
      case CORE_OP_NET_RD:
         if (v->a >= 0) {
            const core_net_t *net = &(r->nets.items[v->a]);
            if (net_is_pure_comb(net) && net->driver_v >= 0)
               mem_guard_record(g_vert, g_inv, nverts, net->driver_v,
                                g_vert[vid] >= 0 ? g_vert[vid] : -1,
                                g_inv[vid]);
         }
         break;
      case CORE_OP_EXTRACT:
      case CORE_OP_ZEXT:
      case CORE_OP_SEXT:
         mem_guard_record(g_vert, g_inv, nverts, v->a,
                          g_vert[vid] >= 0 ? g_vert[vid] : -1, g_inv[vid]);
         break;
      case CORE_OP_MUX_IF:
      case CORE_OP_TERNARY:
         mem_guard_record(g_vert, g_inv, nverts, v->a, -1, 0);
         if (v->a >= 0 && r->verts.items[v->a].width == 1) {
            mem_guard_record(g_vert, g_inv, nverts, v->b, v->a, 0);
            mem_guard_record(g_vert, g_inv, nverts, v->c, v->a, 1);
         }
         else {
            mem_guard_record(g_vert, g_inv, nverts, v->b, -1, 0);
            mem_guard_record(g_vert, g_inv, nverts, v->c, -1, 0);
         }
         break;
      case CORE_OP_AND:
         if (v->a >= 0 && v->b >= 0
             && r->verts.items[v->a].op == CORE_OP_SEXT
             && r->verts.items[v->a].a >= 0
             && r->verts.items[r->verts.items[v->a].a].width == 1) {
            mem_guard_record(g_vert, g_inv, nverts, v->b,
                             r->verts.items[v->a].a, 0);
            mem_guard_record(g_vert, g_inv, nverts, v->a, -1, 0);
         }
         else if (v->a >= 0 && v->b >= 0
                  && r->verts.items[v->b].op == CORE_OP_SEXT
                  && r->verts.items[v->b].a >= 0
                  && r->verts.items[r->verts.items[v->b].a].width == 1) {
            mem_guard_record(g_vert, g_inv, nverts, v->a,
                             r->verts.items[v->b].a, 0);
            mem_guard_record(g_vert, g_inv, nverts, v->b, -1, 0);
         }
         else {
            mem_guard_record(g_vert, g_inv, nverts, v->a, -1, 0);
            mem_guard_record(g_vert, g_inv, nverts, v->b, -1, 0);
         }
         break;
      case CORE_OP_MEM_RD:
         mem_guard_record(g_vert, g_inv, nverts, v->b, -1, 0);
         break;
      case CORE_OP_CONCAT:
      case CORE_OP_CASE_SEL:
      case CORE_OP_DYN_INSERT:
         for (uint32_t j = 0; j < v->nargs; j++)
            mem_guard_record(g_vert, g_inv, nverts,
                             r->arg_pool.items[v->arg_off + j], -1, 0);
         break;
      case CORE_OP_CASE_ARM:
         if (v->subkind == CORE_ARM_PREDS) {
            for (uint32_t j = 0; j < v->nargs; j++)
               mem_guard_record(g_vert, g_inv, nverts,
                                r->arg_pool.items[v->arg_off + j], -1, 0);
         }
         else {
            mem_guard_record(g_vert, g_inv, nverts, v->a, -1, 0);
         }
         break;
      case CORE_OP_CONST_LUT:
         mem_guard_record(g_vert, g_inv, nverts, v->a, -1, 0);
         break;
      default:
         mem_guard_record(g_vert, g_inv, nverts, v->a, -1, 0);
         mem_guard_record(g_vert, g_inv, nverts, v->b, -1, 0);
         mem_guard_record(g_vert, g_inv, nverts, v->c, -1, 0);
         break;
      }
   }

   for (uint32_t i = 0; i < nverts; i++) {
      core_vert_t *mv = &(r->verts.items[i]);
      if (mv->op != CORE_OP_MEM_RD || mv->a < 0 || mv->c >= 0)
         continue;
      if (r->nets.items[mv->a].is_two_state
          || (mv->flags & CORE_VERT_OOB_ZERO) != 0)
         continue;
      const int32_t gv = g_vert[i];
      if (gv >= 0 && topo_pos[gv] >= 0 && topo_pos[i] >= 0
          && topo_pos[gv] < topo_pos[i]
          && r->verts.items[gv].width == 1) {
         mv->c = gv;
         mv->flags |= CORE_VERT_GUARDED_MEM_RD;
         if (g_inv[i])
            mv->flags |= CORE_VERT_GUARD_INV;
      }
   }
}

static int32_t icg_resolve_net(const core_region_t *r, int32_t vid,
                               bool *saw_2s)
{
   for (int depth = 0; depth < 8 && vid >= 0; depth++) {
      const core_vert_t *v = &(r->verts.items[vid]);
      if (v->op != CORE_OP_NET_RD || v->a < 0)
         return -1;
      const core_net_t *net = &(r->nets.items[v->a]);
      if (net->width != 1)
         return -1;
      if (!net_is_pure_comb(net) || net->driver_v < 0)
         return v->a;
      const core_vert_t *dv = &(r->verts.items[net->driver_v]);
      if (dv->op == CORE_OP_NET_RD && dv->a >= 0) {
         if (saw_2s != NULL && net->is_two_state)
            *saw_2s = true;
         vid = net->driver_v;
         continue;
      }
      return v->a;
   }
   return -1;
}

static bool icg_is_active_low_clk(const core_region_t *r, int32_t en_v,
                                  int32_t root_clk)
{
   if (en_v < 0)
      return false;
   const core_vert_t *v = &(r->verts.items[en_v]);
   if (v->op == CORE_OP_NET_RD && v->a >= 0) {
      const core_net_t *net = &(r->nets.items[v->a]);
      if (net_is_pure_comb(net) && net->driver_v >= 0)
         v = &(r->verts.items[net->driver_v]);
   }
   if (v->op == CORE_OP_NOT || v->op == CORE_OP_LNOT)
      return icg_resolve_net(r, v->a, NULL) == root_clk;
   if (v->op == CORE_OP_EQ && v->a >= 0 && v->b >= 0) {
      const core_vert_t *va = &(r->verts.items[v->a]);
      const core_vert_t *vb = &(r->verts.items[v->b]);
      if (va->op == CORE_OP_CONST && va->is_two_state
          && r->const_a.items[va->const_off] == 0
          && icg_resolve_net(r, v->b, NULL) == root_clk)
         return true;
      if (vb->op == CORE_OP_CONST && vb->is_two_state
          && r->const_a.items[vb->const_off] == 0
          && icg_resolve_net(r, v->a, NULL) == root_clk)
         return true;
   }
   return false;
}

static void opt_fold_icg_clocks(opt_ctx_t *oc)
{
   core_region_t *r = oc->r;
   const uint32_t nnets = r->nets.count;
   if (nnets == 0 || (r->ffs.count == 0 && r->memwrs.count == 0))
      return;

   int32_t *latch_of_net LOCAL = xmalloc_array(nnets, sizeof(int32_t));
   int32_t *fold_root LOCAL = xmalloc_array(nnets, sizeof(int32_t));
   int32_t *fold_en LOCAL = xmalloc_array(nnets, sizeof(int32_t));
   for (uint32_t i = 0; i < nnets; i++) {
      latch_of_net[i] = -1;
      fold_root[i] = -1;
      fold_en[i] = -1;
   }
   for (unsigned i = 0; i < r->latches.count; i++) {
      const int32_t nid = r->latches.items[i].net_id;
      if (nid >= 0 && (uint32_t)nid < nnets)
         latch_of_net[nid] = (int32_t)i;
   }

   bool any_fold = false;
   for (uint32_t nid = 0; nid < nnets; nid++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if (net->width != 1 || net->alias_to >= 0 || net->is_mem
          || !net_is_pure_comb(net) || net->driver_v < 0)
         continue;
      const core_vert_t *dv = &(r->verts.items[net->driver_v]);
      // Case A: direct pass-through clock buffer (gclk = root_clk).
      // In 4-state mode, do not fold across a 2-state net driven by a 4-state
      // root clock since X/Z -> 0 coercion suppresses 0 -> X/Z edges.
      if (dv->op == CORE_OP_NET_RD && dv->a >= 0) {
         bool saw_2s = net->is_two_state;
         const int32_t rc = icg_resolve_net(r, net->driver_v, &saw_2s);
         if (rc >= 0 && (uint32_t)rc != nid && r->nets.items[rc].width == 1
             && (r->two_state_mode || !saw_2s
                 || r->nets.items[rc].is_two_state)) {
            fold_root[nid] = rc;
            fold_en[nid] = -1;
            any_fold = true;
         }
         continue;
      }
      // Case B: standard ICG (gclk = root_clk & latch_q), sound in 2-state
      // or when latch_q is statically known 2-state.
      if (dv->op == CORE_OP_AND && dv->a >= 0 && dv->b >= 0) {
         const int32_t na = icg_resolve_net(r, dv->a, NULL);
         const int32_t nb = icg_resolve_net(r, dv->b, NULL);
         int32_t rc = -1, en = -1;
         if (na >= 0 && nb >= 0 && na != nb) {
            if (latch_of_net[nb] >= 0
                && icg_is_active_low_clk(r, r->latches.items[latch_of_net[nb]].en_v, na)) {
               rc = na; en = nb;
            }
            else if (latch_of_net[na] >= 0
                     && icg_is_active_low_clk(r, r->latches.items[latch_of_net[na]].en_v, nb)) {
               rc = nb; en = na;
            }
         }
         if (rc >= 0 && (uint32_t)rc != nid && en >= 0
             && (r->two_state_mode || r->nets.items[en].is_two_state)) {
            fold_root[nid] = rc;
            fold_en[nid] = en;
            any_fold = true;
         }
      }
   }

   if (!any_fold)
      return;

   for (unsigned i = 0; i < r->ffs.count; i++) {
      core_ff_t *ff = &(r->ffs.items[i]);
      if (ff->clk_net < 0 || ff->clk_bit != 0 || ff->clk_edge != CORE_EDGE_POS
          || ff->clk_t0 != 0)
         continue;
      const int32_t rc = fold_root[ff->clk_net];
      if (rc < 0)
         continue;
      const int32_t en = fold_en[ff->clk_net];
      ff->clk_net = rc;
      r->nets.items[rc].flags |= CORE_NET_CLOCK;
      if (en >= 0) {
         const bool en_2s = r->nets.items[en].is_two_state != 0;
         const int32_t en_rd = opt_alloc_vert(oc, CORE_OP_NET_RD, 1, false, en_2s, true);
         r->verts.items[en_rd].a = en;
         if (ff->en_v < 0) {
            ff->en_v = en_rd;
         }
         else {
            const bool both_2s = en_2s && (r->verts.items[ff->en_v].is_two_state != 0);
            const int32_t av = opt_alloc_vert(oc, CORE_OP_AND, 1, false, both_2s, true);
            r->verts.items[av].a = en_rd;
            r->verts.items[av].b = ff->en_v;
            ff->en_v = av;
         }
      }
   }

   for (unsigned i = 0; i < r->memwrs.count; i++) {
      core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->clk_net < 0 || mw->clk_bit != 0 || mw->clk_edge != CORE_EDGE_POS
          || mw->clk_t0 != 0)
         continue;
      const int32_t rc = fold_root[mw->clk_net];
      if (rc < 0)
         continue;
      const int32_t en = fold_en[mw->clk_net];
      mw->clk_net = rc;
      r->nets.items[rc].flags |= CORE_NET_CLOCK;
      if (en >= 0) {
         const bool en_2s = r->nets.items[en].is_two_state != 0;
         const int32_t en_rd = opt_alloc_vert(oc, CORE_OP_NET_RD, 1, false, en_2s, true);
         r->verts.items[en_rd].a = en;
         if (mw->en_v < 0) {
            mw->en_v = en_rd;
         }
         else {
            const bool both_2s = en_2s && (r->verts.items[mw->en_v].is_two_state != 0);
            const int32_t av = opt_alloc_vert(oc, CORE_OP_AND, 1, false, both_2s, true);
            r->verts.items[av].a = en_rd;
            r->verts.items[av].b = mw->en_v;
            mw->en_v = av;
         }
      }
   }
}

void svcore_opt_region(core_region_t *r)
{
   assert(r != NULL);
   if (r->opaques.count > 0 || r->verts.count == 0)
      return;

   const uint64_t t0 = get_timestamp_us();
   memset(&r->opt, 0, sizeof(r->opt));
   r->opt.pre_verts = r->verts.count;
   r->opt.pre_expr_verts = r->n_expr_verts;

   // Resolve net aliases and canonical clock/reset nets before wire substitution
   opt_canonicalize_nets(r);

   // Clear already-assembled slice_wrs so DCE'd internal nets do not trip scheduler check
   for (unsigned i = 0; i < r->nets.count; i++) {
      core_net_t *net = &(r->nets.items[i]);
      if (net->slice_wrs.count > 0 && net->driver_v >= 0)
         ACLEAR(net->slice_wrs);
   }

   // Break static bit-slice false cycles before first Tarjan SCC pass
   opt_bypass_slice_extracts(r);

   opt_ctx_t oc = {
      .r          = r,
      .net_in_scc = xcalloc_array(MAX(1u, r->nets.count), sizeof(uint8_t)),
   };
   i32_list_t topo = AINIT;

   // Stage 1: Fixpoint simplification + global hash-consing CSE + DCE
   opt_run_fixpoint(&oc, &topo, CORE_OPT_MAX_ITERS);

   // Stage 2: Shared case/casez arm_id + Constant LUT / Direct ROM lowering
   oc.changed = false;
   opt_ensure_cap(&oc, r->verts.count);
   for (uint32_t i = 0; i < r->verts.count; i++)
      oc.repl[i] = (int32_t)i;
   opt_compute_topo_and_sccs(&oc, &topo);
   opt_lower_cases(&oc, &topo);
   if (oc.changed) {
      opt_apply_replacements(&oc);
      opt_dce_and_compact(r);
      opt_run_fixpoint(&oc, &topo, 2);
   }

   // Stage 2b: Fold pass-through clock buffers and standard ICG gated clocks
   opt_fold_icg_clocks(&oc);

   // Stage 3: Final static known_2s & no_z dataflow inference in topological order
   opt_ensure_cap(&oc, r->verts.count);
   opt_compute_topo_and_sccs(&oc, &topo);
   uint32_t n_k2s = 0;
   for (uint32_t k = 0; k < topo.count; k++) {
      const int32_t vid = topo.items[k];
      update_vert_flags(r, vid);
      if (r->verts.items[vid].is_two_state)
         n_k2s++;
   }

   // Stage 4: Attach enable guards to 4-state MEM_RD vertices
   opt_guard_mem_reads(r, &topo);

   ACLEAR(topo);
   free(oc.repl);
   free(oc.vert_in_scc);
   free(oc.net_in_scc);

   r->opt.post_verts = r->verts.count;
   r->opt.post_expr_verts = r->n_expr_verts;
   r->opt.n_known_2s = n_k2s;
   r->opt.opt_us = get_timestamp_us() - t0;
}

void svcore_opt_design(core_design_t *d)
{
   if (d == NULL || core_noopt_enabled())
      return;

   const uint64_t t0 = get_timestamp_us();
   uint64_t pre_v = 0, pre_e = 0, post_v = 0, post_e = 0;
   uint64_t tot_wsub = 0, tot_cfold = 0, tot_alg = 0, tot_slice = 0;
   uint64_t tot_wasm = 0, tot_cse = 0, tot_carm = 0, tot_clut = 0, tot_crom = 0;
   uint64_t tot_k2s = 0, tot_ffs = 0;

   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      if (r->opaques.count > 0)
         continue;
      svcore_opt_region(r);

      pre_v     += r->opt.pre_verts;
      pre_e     += r->opt.pre_expr_verts;
      post_v    += r->opt.post_verts;
      post_e    += r->opt.post_expr_verts;
      tot_wsub  += r->opt.n_wire_subs;
      tot_cfold += r->opt.n_const_folds;
      tot_alg   += r->opt.n_alg_simps;
      tot_slice += r->opt.n_slice_simps;
      tot_wasm  += r->opt.n_word_asm;
      tot_cse   += r->opt.n_cse_hits;
      tot_carm  += r->opt.n_case_arm_groups;
      tot_clut  += r->opt.n_case_luts;
      tot_crom  += r->opt.n_case_roms;
      tot_k2s   += r->opt.n_known_2s;
      tot_ffs   += r->ffs.count;
   }

   d->opt_us = get_timestamp_us() - t0;

   if (core_stats_enabled()) {
      printf("SVCORE-OPT: %u regions optimised in %.1fms: "
             "verts=%"PRIu64"->%"PRIu64" expr=%"PRIu64"->%"PRIu64" "
             "ffs=%"PRIu64" known_2s=%"PRIu64" "
             "(wsub=%"PRIu64" cfold=%"PRIu64" alg=%"PRIu64" slice=%"PRIu64" "
             "wasm=%"PRIu64" cse=%"PRIu64" case_arm=%"PRIu64" lut=%"PRIu64" rom=%"PRIu64")\n",
             d->regions.count, (double)d->opt_us / 1000.0,
             pre_v, post_v, pre_e, post_e, tot_ffs, tot_k2s,
             tot_wsub, tot_cfold, tot_alg, tot_slice,
             tot_wasm, tot_cse, tot_carm, tot_clut, tot_crom);
      for (unsigned i = 0; i < d->regions.count; i++) {
         const core_region_t *r = d->regions.items[i];
         if (r->opaques.count > 0 || r->opt.pre_expr_verts < 500)
            continue;
         printf("  opt-region[%u] %s: verts=%u->%u expr=%u->%u ffs=%u "
                "k2s=%u iters=%u (%.1fms)\n",
                i, istr(r->root_name),
                r->opt.pre_verts, r->opt.post_verts,
                r->opt.pre_expr_verts, r->opt.post_expr_verts,
                r->ffs.count, r->opt.n_known_2s, r->opt.n_iters,
                (double)r->opt.opt_us / 1000.0);
         const char *odump = getenv("NVC_SV_CORE_OPT_DUMP");
         if (odump != NULL && *odump != '\0' && atoi(odump) > 0) {
            uint32_t op_cnt[64] = {0};
            uint32_t cs_arms = 0, cs_const_arms = 0;
            for (uint32_t v = 0; v < r->verts.count; v++) {
               const core_vert_t *vp = &(r->verts.items[v]);
               if ((unsigned)vp->op < 64) op_cnt[vp->op]++;
               if (vp->op == CORE_OP_CASE_SEL && vp->nargs > 0) {
                  const uint32_t na = (vp->nargs - 1u) / 2u;
                  cs_arms += na;
                  bool all_c = (r->verts.items[r->arg_pool.items[vp->arg_off]].op == CORE_OP_CONST);
                  for (uint32_t a = 0; a < na && all_c; a++) {
                     if (r->verts.items[r->arg_pool.items[vp->arg_off + 2u + 2u * a]].op != CORE_OP_CONST)
                        all_c = false;
                  }
                  if (all_c) cs_const_arms++;
               }
            }
            printf("    op-hist:");
            for (unsigned op = 0; op < 64; op++) {
               if (op_cnt[op] >= 100)
                  printf(" %s=%u", core_op_name((core_op_t)op), op_cnt[op]);
            }
            printf("\n    case_sel: count=%u tot_arms=%u all_const_arms=%u\n",
                   op_cnt[CORE_OP_CASE_SEL], cs_arms, cs_const_arms);
         }
      }
      fflush(stdout);
   }
}
