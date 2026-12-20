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

#include "test_util.h"
#include "ident.h"
#include "jit/jit-priv.h"
#include "object.h"
#include "option.h"
#include "rt/model.h"
#include "rt/sparse.h"
#include "rt/structs.h"
#include "thread.h"
#include "vlog/vlog-node.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

START_TEST(test_defaults_and_kinds)
{
   // 1. VEC4 32-bit default 'x': abits=0xffffffff, bbits=0xffffffff
   sv_sparse_t *v4 = x_sv_sparse_new(4096, 16, SV_SPARSE_VEC4, 32, NULL, NULL);
   ck_assert_ptr_nonnull(v4);
   ck_assert_int_eq(rt_sparse_count(v4), 4096);
   ck_assert_uint_eq(rt_sparse_cell_bytes(v4), 16);
   ck_assert_int_eq(rt_sparse_kind(v4), SV_SPARSE_VEC4);
   ck_assert_uint_eq(rt_sparse_width(v4), 32);

   const uint64_t *dc4 = rt_sparse_default_cell(v4);
   ck_assert_uint_eq(dc4[0], UINT64_C(0xffffffff));
   ck_assert_uint_eq(dc4[1], UINT64_C(0xffffffff));

   const uint64_t *r4 = x_sv_sparse_ref(v4, 17, 0);
   ck_assert_ptr_eq(r4, dc4);
   ck_assert(!rt_sparse_page_present(v4, 17));
   rt_sparse_destroy(v4);

   // 2. VEC4 narrow (7-bit) and full (64-bit) masking
   sv_sparse_t *v4_7 = x_sv_sparse_new(64, 16, SV_SPARSE_VEC4, 7, NULL, NULL);
   const uint64_t *dc7 = rt_sparse_default_cell(v4_7);
   ck_assert_uint_eq(dc7[0], UINT64_C(0x7f));
   ck_assert_uint_eq(dc7[1], UINT64_C(0x7f));
   rt_sparse_destroy(v4_7);

   sv_sparse_t *v4_64 = x_sv_sparse_new(64, 16, SV_SPARSE_VEC4, 64, NULL, NULL);
   const uint64_t *dc64 = rt_sparse_default_cell(v4_64);
   ck_assert_uint_eq(dc64[0], ~UINT64_C(0));
   ck_assert_uint_eq(dc64[1], ~UINT64_C(0));
   rt_sparse_destroy(v4_64);

   // 3. VEC2 64-bit default 0
   sv_sparse_t *v2 = x_sv_sparse_new(4096, 8, SV_SPARSE_VEC2, 64, NULL, NULL);
   const uint64_t *dc2 = rt_sparse_default_cell(v2);
   ck_assert_uint_eq(*dc2, 0);
   const uint64_t *r2 = x_sv_sparse_ref(v2, 0, 0);
   ck_assert_uint_eq(*r2, 0);
   ck_assert(!rt_sparse_page_present(v2, 0));
   rt_sparse_destroy(v2);

   // 4. REAL default 0.0
   sv_sparse_t *vr = x_sv_sparse_new(4096, sizeof(double), SV_SPARSE_REAL, 64,
                                     NULL, NULL);
   const double *dcr = rt_sparse_default_cell(vr);
   ck_assert_double_eq(*dcr, 0.0);
   double *wr = x_sv_sparse_ref(vr, 5, 1);
   ck_assert_double_eq(*wr, 0.0);
   *wr = 3.25;
   ck_assert_double_eq(*(const double *)x_sv_sparse_ref(vr, 5, 0), 3.25);
   ck_assert_double_eq(*(const double *)x_sv_sparse_ref(vr, 6, 0), 0.0);
   rt_sparse_destroy(vr);

   // 5. WIDE4 (100-bit) default 'x': cell is [abits*, bbits*] pointing to
   //    page-owned 2-word planes
   sv_sparse_t *vw4 = x_sv_sparse_new(2048, 16, SV_SPARSE_WIDE4, 100, NULL, NULL);
   ck_assert_uint_eq(rt_sparse_nwords(vw4), 2);
   uint64_t *const *dcw = rt_sparse_default_cell(vw4);
   const uint64_t top_mask = (UINT64_C(1) << 36) - 1;
   ck_assert_uint_eq(dcw[0][0], ~UINT64_C(0));
   ck_assert_uint_eq(dcw[0][1], top_mask);
   ck_assert_uint_eq(dcw[1][0], ~UINT64_C(0));
   ck_assert_uint_eq(dcw[1][1], top_mask);
   uint64_t *const *ww = x_sv_sparse_ref(vw4, 1024, 1);
   ck_assert_ptr_ne(ww[0], dcw[0]);
   ck_assert_ptr_ne(ww[1], dcw[1]);
   ck_assert_mem_eq(ww[0], dcw[0], 16);
   ck_assert_mem_eq(ww[1], dcw[1], 16);
   ww[0][0] = UINT64_C(0x1122334455667788);
   ww[1][0] = 0;
   uint64_t *const *rw = x_sv_sparse_ref(vw4, 1024, 0);
   ck_assert_uint_eq(rw[0][0], UINT64_C(0x1122334455667788));
   ck_assert_uint_eq(rw[1][0], 0);
   uint64_t *const *rws = x_sv_sparse_ref(vw4, 1025, 0);
   ck_assert_mem_eq(rws[0], dcw[0], 16);
   ck_assert_mem_eq(rws[1], dcw[1], 16);

   // Test x_sv_sparse_store_wide and custom non-zero wide default
   const uint64_t src_a[2] = { UINT64_C(0x0123456789abcdef), UINT64_C(0x0f) };
   const uint64_t src_b[2] = { 0, UINT64_C(0x01) };
   const uint64_t *src_ptrs[2] = { src_a, src_b };
   x_sv_sparse_store_wide(x_sv_sparse_ref(vw4, 1026, 1), src_ptrs, 2, 1);
   uint64_t *const *r26 = x_sv_sparse_ref(vw4, 1026, 0);
   ck_assert_uint_eq(r26[0][0], src_a[0]);
   ck_assert_uint_eq(r26[0][1], src_a[1]);
   ck_assert_uint_eq(r26[1][0], src_b[0]);
   ck_assert_uint_eq(r26[1][1], src_b[1]);
   // Self-overlapping store is safe
   x_sv_sparse_store_wide((void *)r26, (const void *)r26, 2, 1);
   ck_assert_uint_eq(r26[0][0], src_a[0]);
   rt_sparse_destroy(vw4);

   sv_sparse_t *vw4_def = x_sv_sparse_new(2048, 16, SV_SPARSE_WIDE4, 100,
                                          src_ptrs, NULL);
   uint64_t *const *rdef = x_sv_sparse_ref(vw4_def, 10, 0);
   ck_assert(!rt_sparse_page_present(vw4_def, 10));
   ck_assert_uint_eq(rdef[0][0], src_a[0]);
   ck_assert_uint_eq(rdef[0][1], src_a[1]);
   ck_assert_uint_eq(rdef[1][0], src_b[0]);
   ck_assert_uint_eq(rdef[1][1], src_b[1]);
   // Write sibling and verify default propagates on newly allocated page
   uint64_t *const *wdef = x_sv_sparse_ref(vw4_def, 11, 1);
   ck_assert_ptr_ne(wdef[0], rdef[0]);
   wdef[0][0] = UINT64_C(0xdead);
   uint64_t *const *rdef_sib = x_sv_sparse_ref(vw4_def, 12, 0);
   ck_assert_uint_eq(rdef_sib[0][0], src_a[0]);
   ck_assert_uint_eq(rdef_sib[1][1], src_b[1]);
   rt_sparse_destroy(vw4_def);

   // 6. Custom non-zero default_cell
   const uint64_t custom_v2 = UINT64_C(0xdeadbeefcafebabe);
   sv_sparse_t *vc = x_sv_sparse_new(4096, 8, SV_SPARSE_VEC2, 64,
                                     &custom_v2, NULL);
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(vc, 100, 0), custom_v2);
   ck_assert(!rt_sparse_page_present(vc, 100));

   uint64_t *wc = x_sv_sparse_ref(vc, 100, 1);
   ck_assert_uint_eq(*wc, custom_v2);
   *wc = UINT64_C(0x123456789abcdef0);
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(vc, 100, 0),
                     UINT64_C(0x123456789abcdef0));
   // Sibling on the same newly allocated page still has custom default
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(vc, 101, 0), custom_v2);
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(vc, 0, 0), custom_v2);
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(vc, 1023, 0), custom_v2);
   // Next page is still untouched
   ck_assert(!rt_sparse_page_present(vc, 1024));
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(vc, 1024, 0), custom_v2);
   rt_sparse_destroy(vc);
}
END_TEST

START_TEST(test_page_boundaries_and_siblings)
{
   const int64_t count = 4096;
   sv_sparse_t *s = x_sv_sparse_new(count, 16, SV_SPARSE_VEC4, 32, NULL, NULL);

   const int64_t edges[] = { 0, 1023, 1024, 1025, 2047, count - 1 };

   // Untouched reads at all page boundaries do not allocate
   for (size_t i = 0; i < ARRAY_LEN(edges); i++) {
      const uint64_t *p = x_sv_sparse_ref(s, edges[i], 0);
      ck_assert_uint_eq(p[0], UINT64_C(0xffffffff));
      ck_assert_uint_eq(p[1], UINT64_C(0xffffffff));
      ck_assert(!rt_sparse_page_present(s, edges[i]));
   }

   // First write at index 1024 allocates ONLY page 1
   uint64_t *w1024 = x_sv_sparse_ref(s, 1024, 1);
   w1024[0] = UINT64_C(0xa5a5a5a5);
   w1024[1] = 0;

   ck_assert(!rt_sparse_page_present(s, 0));
   ck_assert(!rt_sparse_page_present(s, 1023));
   ck_assert(rt_sparse_page_present(s, 1024));
   ck_assert(rt_sparse_page_present(s, 1025));
   ck_assert(rt_sparse_page_present(s, 2047));
   ck_assert(!rt_sparse_page_present(s, 2048));
   ck_assert(!rt_sparse_page_present(s, count - 1));

   // Sibling in page 1 reads as default 'x'
   const uint64_t *r1025 = x_sv_sparse_ref(s, 1025, 0);
   ck_assert_uint_eq(r1025[0], UINT64_C(0xffffffff));
   ck_assert_uint_eq(r1025[1], UINT64_C(0xffffffff));
   const uint64_t *r2047 = x_sv_sparse_ref(s, 2047, 0);
   ck_assert_uint_eq(r2047[0], UINT64_C(0xffffffff));
   ck_assert_uint_eq(r2047[1], UINT64_C(0xffffffff));

   // Write all boundary indices and read back
   for (size_t i = 0; i < ARRAY_LEN(edges); i++) {
      uint64_t *w = x_sv_sparse_ref(s, edges[i], 1);
      w[0] = (uint64_t)(edges[i] + 100);
      w[1] = (uint64_t)(i & 1);
   }

   // Page 2 (2048..3071) was never touched
   ck_assert(!rt_sparse_page_present(s, 2048));
   ck_assert(!rt_sparse_page_present(s, 3071));
   // Pages 0, 1, 3 are present
   ck_assert(rt_sparse_page_present(s, 0));
   ck_assert(rt_sparse_page_present(s, 1024));
   ck_assert(rt_sparse_page_present(s, count - 1));

   for (size_t i = 0; i < ARRAY_LEN(edges); i++) {
      const uint64_t *r = x_sv_sparse_ref(s, edges[i], 0);
      ck_assert_uint_eq(r[0], (uint64_t)(edges[i] + 100));
      ck_assert_uint_eq(r[1], (uint64_t)(i & 1));
   }

   rt_sparse_destroy(s);
}
END_TEST

START_TEST(test_invalid_indices)
{
   const int64_t count = 2048;
   sv_sparse_t *s = x_sv_sparse_new(count, 16, SV_SPARSE_VEC4, 32, NULL, NULL);

   const int64_t bad[] = {
      -1, -1024, INT64_MIN, count, count + 1, count + 1024, INT64_MAX
   };

   for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
      ck_assert(!rt_sparse_page_present(s, bad[i]));

      const uint64_t *r = x_sv_sparse_ref(s, bad[i], 0);
      ck_assert_ptr_eq(r, rt_sparse_default_cell(s));
      ck_assert_uint_eq(r[0], UINT64_C(0xffffffff));
      ck_assert_uint_eq(r[1], UINT64_C(0xffffffff));

      // Write goes to sink, does not allocate, does not corrupt default_cell
      uint64_t *w = x_sv_sparse_ref(s, bad[i], 1);
      ck_assert_ptr_ne(w, rt_sparse_default_cell(s));
      w[0] = UINT64_C(0x11111111);
      w[1] = UINT64_C(0x22222222);

      // Re-check default cell and valid untouched element
      const uint64_t *dc = rt_sparse_default_cell(s);
      ck_assert_uint_eq(dc[0], UINT64_C(0xffffffff));
      ck_assert_uint_eq(dc[1], UINT64_C(0xffffffff));
      ck_assert(!rt_sparse_page_present(s, 0));
      ck_assert(!rt_sparse_page_present(s, count - 1));
   }

   rt_sparse_destroy(s);

   // Wide cell (512-bit) uses per-array sink_cell with valid sink_words
   sv_sparse_t *big = x_sv_sparse_new(1024, 16, SV_SPARSE_WIDE4, 512,
                                      NULL, NULL);
   uint64_t *const *bw = x_sv_sparse_ref(big, -1, 1);
   uint64_t *const *bd = rt_sparse_default_cell(big);
   ck_assert_ptr_ne(bw, bd);
   ck_assert_ptr_ne(bw[0], bd[0]);
   ck_assert_ptr_ne(bw[1], bd[1]);
   memset(bw[0], 0x55, 64);
   memset(bw[1], 0xaa, 64);
   uint64_t *const *br = x_sv_sparse_ref(big, 1024, 0);
   for (int i = 0; i < 8; i++) {
      ck_assert_uint_eq(br[0][i], ~UINT64_C(0));
      ck_assert_uint_eq(br[1][i], ~UINT64_C(0));
   }
   ck_assert(!rt_sparse_page_present(big, 0));
   rt_sparse_destroy(big);
}
END_TEST

typedef struct {
   sv_sparse_t *s;
   int64_t      count;
   uint32_t     cell_bytes;
   uint32_t     kind;
   uint32_t     width;
   object_t    *where;
} create_ctx_t;

static void create_in_model_cb(void *arg)
{
   create_ctx_t *ctx = arg;
   ctx->s = x_sv_sparse_new(ctx->count, ctx->cell_bytes, ctx->kind,
                            ctx->width, NULL, ctx->where);
}

START_TEST(test_flat_large_nvdla)
{
   // NVDLA 4 Gbit shape: logic [31:0] memory [2**27]
   rt_model_t *m = model_new(get_jit(), NULL);

   create_ctx_t ctx = {
      .count      = INT64_C(1) << 27,
      .cell_bytes = 16,
      .kind       = SV_SPARSE_VEC4,
      .width      = 32,
      .where      = NULL,
   };
   call_with_model(m, create_in_model_cb, &ctx);
   sv_sparse_t *s = ctx.s;
   ck_assert_ptr_nonnull(s);

   uint64_t n_arr = 99, n_pages = 99, n_bytes = 99;
   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 1);
   ck_assert_uint_eq(n_pages, 0);
   ck_assert_uint_eq(n_bytes, 0);

   // Scattered untouched reads allocate nothing
   const int64_t idxs[3] = { 0, 50000000, (INT64_C(1) << 27) - 1 };
   for (int i = 0; i < 3; i++) {
      const uint64_t *r = x_sv_sparse_ref(s, idxs[i], 0);
      ck_assert_uint_eq(r[0], UINT64_C(0xffffffff));
      ck_assert_uint_eq(r[1], UINT64_C(0xffffffff));
   }
   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_pages, 0);
   ck_assert_uint_eq(n_bytes, 0);

   // Write 3 scattered pages
   for (int i = 0; i < 3; i++) {
      uint64_t *w = x_sv_sparse_ref(s, idxs[i], 1);
      w[0] = UINT64_C(0x1000) + (uint64_t)i;
      w[1] = 0;
   }

   for (int i = 0; i < 3; i++) {
      ck_assert(rt_sparse_page_present(s, idxs[i]));
      const uint64_t *r = x_sv_sparse_ref(s, idxs[i], 0);
      ck_assert_uint_eq(r[0], UINT64_C(0x1000) + (uint64_t)i);
      ck_assert_uint_eq(r[1], 0);
   }
   ck_assert(!rt_sparse_page_present(s, 1024));
   ck_assert(!rt_sparse_page_present(s, 50000000 + 1024));

   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 1);
   ck_assert_uint_eq(n_pages, 3);
   // 3 pages * 1024 * 16B + flat_dir (2^17 * 8B = 1 MiB) < 2 MiB
   const uint64_t expected_bytes =
      3u * SV_SPARSE_PAGE_SIZE * 16u + (UINT64_C(1) << 17) * sizeof(void *);
   ck_assert_uint_eq(n_bytes, expected_bytes);
   ck_assert_uint_lt(n_bytes, UINT64_C(2) * 1024 * 1024);

   model_free(m);
}
END_TEST

START_TEST(test_hash_dir_huge)
{
   // Exceeds SV_SPARSE_FLAT_MAX_COUNT (2^30) -> uses ihash_t directory
   const int64_t count = (INT64_C(1) << 31) + 5000;
   rt_model_t *m = model_new(get_jit(), NULL);

   create_ctx_t ctx = {
      .count      = count,
      .cell_bytes = 8,
      .kind       = SV_SPARSE_VEC2,
      .width      = 64,
      .where      = NULL,
   };
   call_with_model(m, create_in_model_cb, &ctx);
   sv_sparse_t *s = ctx.s;
   ck_assert_ptr_nonnull(s);

   const int64_t idxs[3] = { 0, INT64_C(1) << 31, count - 1 };

   // Untouched reads return 0 without allocating
   for (int i = 0; i < 3; i++) {
      ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(s, idxs[i], 0), 0);
      ck_assert(!rt_sparse_page_present(s, idxs[i]));
   }

   uint64_t n_arr = 0, n_pages = 0, n_bytes = 0;
   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 1);
   ck_assert_uint_eq(n_pages, 0);
   ck_assert_uint_eq(n_bytes, 0);

   // Write at 0, 2^31, and count - 1
   for (int i = 0; i < 3; i++) {
      uint64_t *w = x_sv_sparse_ref(s, idxs[i], 1);
      *w = UINT64_C(0xabc00000) + (uint64_t)i;
   }

   for (int i = 0; i < 3; i++) {
      ck_assert(rt_sparse_page_present(s, idxs[i]));
      ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(s, idxs[i], 0),
                        UINT64_C(0xabc00000) + (uint64_t)i);
   }
   ck_assert(!rt_sparse_page_present(s, 1024));
   ck_assert(!rt_sparse_page_present(s, (INT64_C(1) << 31) - 1));
   // Out-of-range check
   ck_assert(!rt_sparse_page_present(s, count));
   ck_assert_uint_eq(*(const uint64_t *)x_sv_sparse_ref(s, count, 0), 0);

   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 1);
   ck_assert_uint_eq(n_pages, 3);
   ck_assert_uint_eq(n_bytes, 3u * SV_SPARSE_PAGE_SIZE * 8u);

   model_free(m);
}
END_TEST

typedef struct {
   vlog_node_t  decl1;
   vlog_node_t  decl2;
   sv_sparse_t *s1;
   sv_sparse_t *s2;
   sv_sparse_t *found1;
   sv_sparse_t *found2;
   sv_sparse_t *found_miss;
} model_int_ctx_t;

static void model_int_cb(void *arg)
{
   model_int_ctx_t *ctx = arg;

   ctx->s1 = x_sv_sparse_new(2048, 16, SV_SPARSE_VEC4, 32, NULL,
                             vlog_to_object(ctx->decl1));
   ctx->s2 = x_sv_sparse_new(4096, 8, SV_SPARSE_VEC2, 64, NULL,
                             vlog_to_object(ctx->decl2));

   rt_scope_t *scope = get_active_scope(get_model());
   ctx->found1 = rt_sparse_find(scope, ctx->decl1);
   ctx->found2 = rt_sparse_find(scope, ctx->decl2);

   vlog_node_t other = vlog_new(V_VAR_DECL);
   ctx->found_miss = rt_sparse_find(scope, other);

   // Touch 1 page in s1 and 2 pages in s2
   uint64_t *p1 = x_sv_sparse_ref(ctx->s1, 0, 1);
   p1[0] = 42;
   p1[1] = 0;

   uint64_t *p2a = x_sv_sparse_ref(ctx->s2, 0, 1);
   *p2a = 100;
   uint64_t *p2b = x_sv_sparse_ref(ctx->s2, 2048, 1);
   *p2b = 200;
}

START_TEST(test_model_integration_and_intrinsics)
{
   // Verify unconditional intrinsic binding
   jit_entry_fn_t fn_new = jit_bind_intrinsic(ident_new("__sv_sparse_new"));
   jit_entry_fn_t fn_ref = jit_bind_intrinsic(ident_new("__sv_sparse_ref"));
   jit_entry_fn_t fn_sw  = jit_bind_intrinsic(ident_new("__sv_sparse_store_wide"));
   jit_entry_fn_t fn_nw  = jit_bind_intrinsic(ident_new("__sv_sparse_nba_wide"));
   ck_assert_ptr_nonnull(fn_new);
   ck_assert_ptr_nonnull(fn_ref);
   ck_assert_ptr_nonnull(fn_sw);
   ck_assert_ptr_nonnull(fn_nw);

   rt_model_t *m = model_new(get_jit(), NULL);

   // Model with no sparse arrays reports all zeros
   uint64_t n_arr = 1, n_pages = 1, n_bytes = 1;
   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 0);
   ck_assert_uint_eq(n_pages, 0);
   ck_assert_uint_eq(n_bytes, 0);

   make_new_arena();

   model_int_ctx_t ctx = {
      .decl1 = vlog_new(V_VAR_DECL),
      .decl2 = vlog_new(V_VAR_DECL),
   };
   call_with_model(m, model_int_cb, &ctx);

   ck_assert_ptr_nonnull(ctx.s1);
   ck_assert_ptr_nonnull(ctx.s2);
   ck_assert_ptr_eq(ctx.found1, ctx.s1);
   ck_assert_ptr_eq(ctx.found2, ctx.s2);
   ck_assert_ptr_null(ctx.found_miss);

   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 2);
   ck_assert_uint_eq(n_pages, 3);
   const uint64_t exp_bytes =
      1u * SV_SPARSE_PAGE_SIZE * 16u + 2u * sizeof(void *)
      + 2u * SV_SPARSE_PAGE_SIZE * 8u + 4u * sizeof(void *);
   ck_assert_uint_eq(n_bytes, exp_bytes);

   // Exercise intrinsic wrappers directly
   jit_scalar_t args[6];
   args[0].integer = 2048;
   args[1].integer = 16;
   args[2].integer = SV_SPARSE_VEC4;
   args[3].integer = 32;
   args[4].pointer = NULL;
   args[5].pointer = NULL;
   fn_new(NULL, NULL, args, NULL);
   sv_sparse_t *via_intrin = args[0].pointer;
   ck_assert_ptr_nonnull(via_intrin);

   args[0].pointer = via_intrin;
   args[1].integer = 1025;
   args[2].integer = 1;
   fn_ref(NULL, NULL, args, NULL);
   uint64_t *cell = args[0].pointer;
   cell[0] = UINT64_C(0xc0ffee);
   cell[1] = 0;

   args[0].pointer = via_intrin;
   args[1].integer = 1025;
   args[2].integer = 0;
   fn_ref(NULL, NULL, args, NULL);
   const uint64_t *rcell = args[0].pointer;
   ck_assert_uint_eq(rcell[0], UINT64_C(0xc0ffee));
   ck_assert_uint_eq(rcell[1], 0);

   rt_sparse_destroy(via_intrin);
   model_free(m);
   discard_global_arena();
}
END_TEST

#define MT_THREADS      4
#define MT_SHARED_PAGES 32
#define MT_PRIV_PAGES   8

typedef struct {
   sv_sparse_t *s;
   barrier_t   *barrier;
   int64_t      base_page;
   int          tid;
} mt_worker_t;

static void *mt_sparse_worker(void *arg)
{
   mt_worker_t *w = arg;
   barrier_wait(w->barrier);

   // 1. Race to install the same MT_SHARED_PAGES pages simultaneously;
   //    each thread writes its own non-overlapping element slots.
   for (int p = 0; p < MT_SHARED_PAGES; p++) {
      const int64_t idx = ((w->base_page + p) << SV_SPARSE_PAGE_SHIFT) + w->tid;
      uint64_t *cell = x_sv_sparse_ref(w->s, idx, 1);
      cell[0] = ((uint64_t)p << 16) | (uint64_t)(w->tid + 1);
      cell[1] = 0;

      // Also exercise MRU hit on a second slot in the same page
      uint64_t *cell2 = x_sv_sparse_ref(w->s, idx + MT_THREADS, 1);
      cell2[0] = ((uint64_t)p << 16) | (uint64_t)(w->tid + 101);
      cell2[1] = 0;

      // Concurrent OOR read & write on every iteration
      const uint64_t *oor_r = x_sv_sparse_ref(w->s, -1, 0);
      ck_assert_uint_eq(oor_r[0], UINT64_C(0xffffffff));
      uint64_t *oor_w = x_sv_sparse_ref(w->s, -1, 1);
      oor_w[0] = (uint64_t)w->tid;
      oor_w[1] = (uint64_t)p;
   }

   // 2. Write distinct per-thread pages
   for (int p = 0; p < MT_PRIV_PAGES; p++) {
      const int64_t page_no = w->base_page + MT_SHARED_PAGES
         + w->tid * MT_PRIV_PAGES + p;
      const int64_t idx = (page_no << SV_SPARSE_PAGE_SHIFT) + 7;
      uint64_t *cell = x_sv_sparse_ref(w->s, idx, 1);
      cell[0] = UINT64_C(0x55000000) | ((uint64_t)w->tid << 8) | (uint64_t)p;
      cell[1] = 0;
   }

   return NULL;
}

static void run_mt_cas_test(int64_t count, int64_t base_page)
{
   rt_model_t *m = model_new(get_jit(), NULL);

   create_ctx_t ctx = {
      .count      = count,
      .cell_bytes = 16,
      .kind       = SV_SPARSE_VEC4,
      .width      = 32,
      .where      = NULL,
   };
   call_with_model(m, create_in_model_cb, &ctx);
   sv_sparse_t *s = ctx.s;
   ck_assert_ptr_nonnull(s);

   barrier_t *bar = barrier_new(MT_THREADS);
   nvc_thread_t *threads[MT_THREADS];
   mt_worker_t workers[MT_THREADS];

   for (int t = 0; t < MT_THREADS; t++) {
      workers[t] = (mt_worker_t){
         .s         = s,
         .barrier   = bar,
         .base_page = base_page,
         .tid       = t,
      };
      threads[t] = thread_create(mt_sparse_worker, &workers[t],
                                 "sparse-mt-%d", t);
   }

   for (int t = 0; t < MT_THREADS; t++)
      thread_join(threads[t]);
   barrier_free(bar);

   // Verify every shared page and untouched sibling
   for (int p = 0; p < MT_SHARED_PAGES; p++) {
      const int64_t page_base = (base_page + p) << SV_SPARSE_PAGE_SHIFT;
      ck_assert(rt_sparse_page_present(s, page_base));
      for (int t = 0; t < MT_THREADS; t++) {
         const uint64_t *r1 = x_sv_sparse_ref(s, page_base + t, 0);
         ck_assert_uint_eq(r1[0], ((uint64_t)p << 16) | (uint64_t)(t + 1));
         ck_assert_uint_eq(r1[1], 0);

         const uint64_t *r2 = x_sv_sparse_ref(s, page_base + t + MT_THREADS, 0);
         ck_assert_uint_eq(r2[0], ((uint64_t)p << 16) | (uint64_t)(t + 101));
         ck_assert_uint_eq(r2[1], 0);
      }
      // Untouched element in same page still holds default 'x'
      const uint64_t *ru = x_sv_sparse_ref(s, page_base + 500, 0);
      ck_assert_uint_eq(ru[0], UINT64_C(0xffffffff));
      ck_assert_uint_eq(ru[1], UINT64_C(0xffffffff));
   }

   // Verify every private page
   for (int t = 0; t < MT_THREADS; t++) {
      for (int p = 0; p < MT_PRIV_PAGES; p++) {
         const int64_t page_no = base_page + MT_SHARED_PAGES
            + t * MT_PRIV_PAGES + p;
         const int64_t idx = (page_no << SV_SPARSE_PAGE_SHIFT) + 7;
         ck_assert(rt_sparse_page_present(s, idx));
         const uint64_t *r = x_sv_sparse_ref(s, idx, 0);
         ck_assert_uint_eq(r[0], UINT64_C(0x55000000) | ((uint64_t)t << 8)
                                 | (uint64_t)p);
         ck_assert_uint_eq(r[1], 0);
      }
   }

   uint64_t n_arr = 0, n_pages = 0, n_bytes = 0;
   rt_sparse_stats(m, &n_arr, &n_pages, &n_bytes);
   ck_assert_uint_eq(n_arr, 1);
   ck_assert_uint_eq(n_pages, MT_SHARED_PAGES + MT_THREADS * MT_PRIV_PAGES);

   model_free(m);
}

START_TEST(test_mt_concurrent_flat)
{
   run_mt_cas_test(INT64_C(1) << 20, 0);
}
END_TEST

START_TEST(test_mt_concurrent_hash)
{
   const int64_t base_page = INT64_C(1) << 21;  // element 2^31
   run_mt_cas_test((base_page + 256) << SV_SPARSE_PAGE_SHIFT, base_page);
}
END_TEST

Suite *get_sparse_tests(void)
{
   Suite *s = suite_create("sparse");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_defaults_and_kinds);
   tcase_add_test(tc, test_page_boundaries_and_siblings);
   tcase_add_test(tc, test_invalid_indices);
   tcase_add_test(tc, test_flat_large_nvdla);
   tcase_add_test(tc, test_hash_dir_huge);
   tcase_add_test(tc, test_model_integration_and_intrinsics);
   tcase_add_test(tc, test_mt_concurrent_flat);
   tcase_add_test(tc, test_mt_concurrent_hash);
   suite_add_tcase(s, tc);

   return s;
}
