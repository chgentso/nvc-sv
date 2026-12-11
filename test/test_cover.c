//
//  Copyright (C) 2025-2026  Nick Gasson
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
#include "cov/cov-api.h"
#include "cov/cov-priv.h"
#include "cov/cov-structs.h"
#include "diag.h"
#include "ident.h"
#include "jit/jit.h"
#include "lib.h"
#include "lower.h"
#include "option.h"
#include "phase.h"
#include "rt/model.h"
#include "scan.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static cover_data_t *run_cover(tree_t top)
{
   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 1);
   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *j = jit_new(ur, mc);

   rt_model_t *m = model_new(j, db);

   object_t *tops[1] = { tree_to_object(top) };
   tree_t e = elab(tops, 1, j, ur, mc, db, NULL, m);
   ck_assert_ptr_nonnull(e);
   ck_assert_int_eq(error_count(), 0);

   model_reset(m);
   model_run(m, UINT64_MAX);

   model_free(m);
   jit_free(j);
   unit_registry_free(ur);
   mir_context_free(mc);

   // TODO: shouldn't need to do this to sync counters
   fbuf_t *tmp = fbuf_open("/dev/null", FBUF_OUT, FBUF_CS_NONE);
   cover_write(db, tmp, COV_DUMP_RUNTIME);
   fbuf_close(tmp, NULL);

   return db;
}

static cover_data_t *run_cover_vlog(vlog_node_t *tops, int ntops,
                                    cover_mask_t mask)
{
   cover_data_t *db = cover_data_init(mask, 0, 1);
   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *j = jit_new(ur, mc);

   rt_model_t *m = model_new(j, db);

   object_t *objs[4];
   ck_assert(ntops <= ARRAY_LEN(objs));
   for (int i = 0; i < ntops; i++)
      objs[i] = vlog_to_object(tops[i]);

   tree_t e = elab(objs, ntops, j, ur, mc, db, NULL, m);
   ck_assert_ptr_nonnull(e);
   ck_assert_int_eq(error_count(), 0);

   model_reset(m);
   model_run(m, 22 * UINT64_C(1000000));   // 22ns

   model_free(m);
   jit_free(j);
   unit_registry_free(ur);
   mir_context_free(mc);

   fbuf_t *tmp = fbuf_open("/dev/null", FBUF_OUT, FBUF_CS_NONE);
   cover_write(db, tmp, COV_DUMP_RUNTIME);
   fbuf_close(tmp, NULL);

   return db;
}

static cover_obj_t ck_cover_find(const cover_data_t *db, const char *qual)
{
   cover_obj_t obj = cover_find(db, ident_new(qual));
   ck_assert_msg(!cover_is_null(obj), "%s is null", qual);
   return obj;
}

START_TEST(test_perfile1)
{
   input_from_file(TESTDIR "/cover/perfile1.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH, T_ENTITY, T_ARCH);

   cover_data_t *db = run_cover(top);

   cover_rpt_t *rpt = cover_report_new(db, INT_MAX);

   cover_obj_t u1_inst = ck_cover_find(db, "WORK.TOP.U1");

   const rpt_hier_t *u1_h = rpt_get_hier(rpt, u1_inst);
   ck_assert_int_eq(u1_h->flat_stats.total[COV_ITEM_STMT], 3);
   ck_assert_int_eq(u1_h->flat_stats.hit[COV_ITEM_STMT], 2);

   cover_obj_t u1_root = cover_get_obj(db, u1_inst, COV_ATTR_ROOT);

   const rpt_file_t *f = rpt_get_file(rpt, u1_root);
   ck_assert_ptr_nonnull(f);

   ck_assert_int_eq(f->stats.total[COV_ITEM_STMT], 3);
   ck_assert_int_eq(f->stats.hit[COV_ITEM_STMT], 3);

   const table_array_t *hits = &(f->detail.hits[COV_ITEM_STMT]);
   ck_assert_int_eq(hits->count, 3);

   int total_count = 0;
   for (int i = 0; i < hits->count; i++) {
      ck_assert_int_eq(hits->items[i]->count, 1);
      total_count += hits->items[i]->items[0].data;
   }
   ck_assert_int_eq(total_count, 4);

   cover_report_free(rpt);
   cover_data_free(db);

   fail_if_errors();
}
END_TEST

START_TEST(test_toggle1)
{
   input_from_file(TESTDIR "/cover/toggle1.vhd");

   elab_set_generic("G_VAL", "2");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH);

   cover_data_t *db = run_cover(top);

   cover_obj_t u1_inst = ck_cover_find(db, "WORK.TOGGLE1");

   cover_obj_t u1_root = cover_get_obj(db, u1_inst, COV_ATTR_ROOT);

   cover_obj_t vect = cover_at(db, u1_root, COV_REL_CHILDREN, 0);
   ck_assert_ident_eq(cover_get_ident(db, vect, COV_ATTR_NAME), "VECT");
   ck_assert_int_eq(cover_count(db, vect, COV_REL_ITEMS), 1);

   cover_obj_t vect15 = cover_at(db, vect, COV_REL_ITEMS, 0);
   ck_assert_int_eq(cover_get_kind(db, vect15), COV_ITEM_TOGGLE);
   loc_t vect15_loc = cover_get_loc(db, vect15, COV_ATTR_LOC);
   ck_assert(!loc_invalid_p(&vect15_loc));
   ck_assert_int_eq(cover_count(db, vect15, COV_REL_BINS), 32);

   cover_obj_t vect15_bins[32];
   cover_rel(db, vect15, COV_REL_BINS, 0, vect15_bins, 32);

   ck_assert(cover_get_flags(db, vect15_bins[0]) & COV_FLAG_TOGGLE_TO_1);
   ck_assert(cover_get_flags(db, vect15_bins[1]) & COV_FLAG_TOGGLE_TO_0);

   ck_assert_int_eq(cover_get_u32(db, vect15_bins[0], COV_ATTR_DATA, -1), 0);
   ck_assert_int_eq(cover_get_u32(db, vect15_bins[1], COV_ATTR_DATA, -1), 0);

   cover_rpt_t *rpt = cover_report_new(db, INT_MAX);

   // Should not change
   ck_assert_int_eq(cover_get_u32(db, vect15_bins[0], COV_ATTR_DATA, -1), 0);
   ck_assert_int_eq(cover_get_u32(db, vect15_bins[1], COV_ATTR_DATA, -1), 0);

   const rpt_hier_t *u1_h = rpt_get_hier(rpt, u1_inst);
   ck_assert_int_eq(u1_h->flat_stats.total[COV_ITEM_TOGGLE], 32);
   ck_assert_int_eq(u1_h->flat_stats.hit[COV_ITEM_TOGGLE], 2);

   const table_array_t *hits = &(u1_h->detail.hits[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(hits->count, 1);

   const rpt_table_t *hits_t0 = hits->items[0];
   ck_assert_int_eq(hits_t0->count, 2);
   ck_assert_int_eq(hits_t0->items[0].data, 1);
   ck_assert_ident_eq(cover_get_ident(db, hits_t0->items[0].bin, COV_ATTR_HIER),
                      "WORK.TOGGLE1.VECT(3).BIN_1_TO_0");
   ck_assert_int_eq(hits_t0->items[1].data, 1);
   ck_assert_ident_eq(cover_get_ident(db, hits_t0->items[1].bin, COV_ATTR_HIER),
                      "WORK.TOGGLE1.VECT(1).BIN_1_TO_0");

   const table_array_t *miss = &(u1_h->detail.miss[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(miss->count, 1);

   const rpt_table_t *miss_t0 = miss->items[0];
   ck_assert_int_eq(miss_t0->count, 30);
   ck_assert_int_eq(miss_t0->items[0].data, 0);
   ck_assert_ident_eq(cover_get_ident(db, miss_t0->items[0].bin, COV_ATTR_HIER),
                      "WORK.TOGGLE1.VECT(15).BIN_0_TO_1");

   cover_report_free(rpt);
   cover_data_free(db);

   fail_if_errors();
}
END_TEST

START_TEST(test_merge1)
{
   input_from_file(TESTDIR "/cover/merge1.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH);

   elab_set_generic("G_VAL", "0");

   cover_data_t *db1 = run_cover(top);

   elab_set_generic("G_VAL", "1");

   cover_data_t *db2 = run_cover(top);

   cover_merge(db1, db2, MERGE_UNION);

   cover_data_free(db2);

   cover_obj_t u1 = ck_cover_find(db1, "WORK.MERGE1");
   fail_if(cover_is_null(u1));

   cover_rpt_t *rpt = cover_report_new(db1, INT_MAX);

   const rpt_hier_t *u1_h = rpt_get_hier(rpt, u1);
   ck_assert_int_eq(u1_h->flat_stats.total[COV_ITEM_TOGGLE], 8);
   ck_assert_int_eq(u1_h->flat_stats.hit[COV_ITEM_TOGGLE], 4);

   const table_array_t *hits = &(u1_h->detail.hits[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(hits->count, 3);

   const rpt_table_t *hits_t2 = hits->items[2];
   ck_assert_int_eq(hits_t2->count, 2);
   ck_assert_int_eq(hits_t2->items[0].data, 1);
   ck_assert_ident_eq(cover_get_ident(db1, hits_t2->items[0].bin,
                                      COV_ATTR_HIER),
                      "WORK.MERGE1.TGL(0).BIN_0_TO_1");

   const table_array_t *miss = &(u1_h->detail.miss[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(hits->count, 3);

   const rpt_table_t *miss_t2 = miss->items[2];
   ck_assert_int_eq(miss_t2->count, 2);
   ck_assert_int_eq(miss_t2->items[0].data, 0);
   ck_assert_ident_eq(cover_get_ident(db1, miss_t2->items[0].bin,
                                      COV_ATTR_HIER),
                      "WORK.MERGE1.TGL(1).BIN_0_TO_1");

   cover_obj_t gen1 = ck_cover_find(db1, "WORK.MERGE1.GEN_ONE");
   fail_if(cover_is_null(gen1));

   cover_report_free(rpt);

   cover_data_free(db1);

   fail_if_errors();
}
END_TEST

START_TEST(test_merge2)
{
   input_from_file(TESTDIR "/cover/merge2.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH);

   elab_set_generic("G_VAL", "1");

   cover_data_t *db1 = run_cover(top);

   elab_set_generic("G_VAL", "2");

   cover_data_t *db2 = run_cover(top);

   cover_merge(db1, db2, MERGE_UNION);

   cover_data_free(db2);

   cover_obj_t u1 = ck_cover_find(db1, "WORK.MERGE2");
   fail_if(cover_is_null(u1));

   cover_rpt_t *rpt = cover_report_new(db1, INT_MAX);

   const rpt_hier_t *u1_h = rpt_get_hier(rpt, u1);
   ck_assert_int_eq(u1_h->flat_stats.total[COV_ITEM_TOGGLE], 6);
   ck_assert_int_eq(u1_h->flat_stats.hit[COV_ITEM_TOGGLE], 4);

   const table_array_t *hits = &(u1_h->detail.hits[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(hits->count, 1);

   const rpt_table_t *hits_t0 = hits->items[0];
   ck_assert_int_eq(hits_t0->count, 4);
   ck_assert_ident_eq(cover_get_ident(db1, hits_t0->items[0].bin,
                                      COV_ATTR_HIER),
                      "WORK.MERGE2.TGL(1).BIN_0_TO_1");

   const table_array_t *miss = &(u1_h->detail.miss[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(miss->count, 1);

   const rpt_table_t *miss_t0 = miss->items[0];
   ck_assert_int_eq(miss_t0->count, 2);
   ck_assert_int_eq(miss_t0->items[0].data, 0);
   ck_assert_ident_eq(cover_get_ident(db1, miss_t0->items[0].bin,
                                      COV_ATTR_HIER),
                      "WORK.MERGE2.TGL(2).BIN_0_TO_1");

   cover_report_free(rpt);
   cover_data_free(db1);

   fail_if_errors();
}
END_TEST

START_TEST(test_toggle2)
{
   input_from_file(TESTDIR "/cover/toggle2.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH);

   cover_data_t *db = run_cover(top);

   cover_obj_t u1_inst = ck_cover_find(db, "WORK.TOGGLE2");
   ck_assert_int_eq(u1_inst.tag, COVER_TAG_INST);

   cover_obj_t u1_root = cover_get_obj(db, u1_inst, COV_ATTR_ROOT);

   cover_obj_t s1 = cover_at(db, u1_root, COV_REL_CHILDREN, 0);
   ck_assert_ident_eq(cover_get_ident(db, s1, COV_ATTR_NAME), "S1");
   ck_assert_int_eq(cover_count(db, s1, COV_REL_ITEMS), 1);

   cover_obj_t s1_toggle = cover_at(db, s1, COV_REL_ITEMS, 0);
   ck_assert_int_eq(cover_count(db, s1_toggle, COV_REL_BINS), 10);

   cover_obj_t s1_bins[10];
   cover_rel(db, s1_toggle, COV_REL_BINS, 0, s1_bins, 10);

   ck_assert(cover_get_flags(db, s1_bins[0]) & COV_FLAG_TOGGLE_TO_1);
   ck_assert(cover_get_flags(db, s1_bins[1]) & COV_FLAG_TOGGLE_TO_0);
   ck_assert_int_eq(cover_get_u32(db, s1_bins[0], COV_ATTR_DATA, -1), 1);
   ck_assert_int_eq(cover_get_u32(db, s1_bins[1], COV_ATTR_DATA, -1), 0);
   ck_assert_ident_eq(cover_get_ident(db, s1_bins[0], COV_ATTR_HIER),
                      "WORK.TOGGLE2.S1.A.BIN_0_TO_1");
   ck_assert_ident_eq(cover_get_ident(db, s1_bins[2], COV_ATTR_HIER),
                      "WORK.TOGGLE2.S1.C(3).BIN_0_TO_1");
   ck_assert_int_eq(cover_get_u32(db, s1_bins[1], COV_ATTR_DATA, -1), 0);

   cover_rpt_t *rpt = cover_report_new(db, INT_MAX);

   const rpt_hier_t *u1_h = rpt_get_hier(rpt, u1_inst);
   ck_assert_int_eq(u1_h->flat_stats.total[COV_ITEM_TOGGLE], 10);
   ck_assert_int_eq(u1_h->flat_stats.hit[COV_ITEM_TOGGLE], 4);

   const table_array_t *hits = &(u1_h->detail.hits[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(hits->count, 1);

   const rpt_table_t *hits_t0 = hits->items[0];
   ck_assert_int_eq(hits_t0->count, 4);
   ck_assert_int_eq(hits_t0->items[0].data, 1);
   ck_assert_ident_eq(cover_get_ident(db, hits_t0->items[0].bin, COV_ATTR_HIER),
                      "WORK.TOGGLE2.S1.A.BIN_0_TO_1");
   ck_assert_int_eq(hits_t0->items[1].data, 1);
   ck_assert_ident_eq(cover_get_ident(db, hits_t0->items[1].bin, COV_ATTR_HIER),
                      "WORK.TOGGLE2.S1.C(2).BIN_0_TO_1");

   const table_array_t *miss = &(u1_h->detail.miss[COV_ITEM_TOGGLE]);
   ck_assert_int_eq(miss->count, 1);

   const rpt_table_t *miss_t0 = miss->items[0];
   ck_assert_int_eq(miss_t0->count, 6);
   ck_assert_int_eq(miss_t0->items[0].data, 0);
   ck_assert_ident_eq(cover_get_ident(db, miss_t0->items[0].bin, COV_ATTR_HIER),
                      "WORK.TOGGLE2.S1.A.BIN_1_TO_0");

   cover_report_free(rpt);
   cover_data_free(db);

   fail_if_errors();
}
END_TEST

START_TEST(test_spec1)
{
   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 0);
   cover_load_spec_file(db, TESTDIR "/cover/spec1.txt");

   // TODO: test query

   cover_data_free(db);

   fail_if_errors();
}
END_TEST

START_TEST(test_spec2)
{
   const error_t expect[] = {
      {  1, "coverage specification command must start with '+' or '-" },
      {  2, "invalid command" },
      {  3, "hierarchy name missing" },
      {  4, "unexpected 'trailing' after coverage specification command" },
      { -1, NULL }
   };
   expect_errors(expect);

   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 0);
   cover_load_spec_file(db, TESTDIR "/cover/spec2.txt");

   cover_data_free(db);

   check_expected_errors();
}
END_TEST

START_TEST(test_issue1431)
{
   input_from_file(TESTDIR "/cover/issue1431_sub.vhd");

   parse_check_and_simplify(T_ENTITY, T_ARCH);

   input_from_file(TESTDIR "/cover/issue1431.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH);

   cover_data_t *db = run_cover(top);

   cover_obj_t uut_inst = ck_cover_find(db, "WORK.ISSUE1431.UUT");
   cover_obj_t uut_root = cover_get_obj(db, uut_inst, COV_ATTR_ROOT);

   ck_assert_int_eq(cover_count(db, uut_root, COV_REL_CHILDREN), 1);

   cover_obj_t transfer = cover_at(db, uut_root, COV_REL_CHILDREN, 0);
   ck_assert_ident_eq(cover_get_ident(db, transfer, COV_ATTR_NAME), "TRANSFER");
   ck_assert_int_eq(cover_count(db, transfer, COV_REL_CHILDREN), 1);

   cover_obj_t child = cover_at(db, transfer, COV_REL_CHILDREN, 0);
   cover_obj_t item = cover_at(db, child, COV_REL_ITEMS, 0);

   cover_obj_t bin0 = cover_at(db, item, COV_REL_BINS, 0);
   ck_assert_int_eq(cover_get_u32(db, bin0, COV_ATTR_DATA, -1), 2);

   cover_data_free(db);
}
END_TEST

START_TEST(test_issue1442)
{
   input_from_file(TESTDIR "/cover/issue1442.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH);

   // Crashed before due to memory leak, just being able to "run" with cover
   // is sufficient checker
   cover_data_t *db = run_cover(top);

   cover_data_free(db);
}
END_TEST

START_TEST(test_issue1567)
{
   input_from_file(TESTDIR "/cover/issue1567.vhd");

   tree_t top = parse_check_and_simplify(T_ENTITY, T_ARCH, T_ENTITY, T_ARCH);

   cover_data_t *db = run_cover(top);
   cover_rpt_t *rpt = cover_report_new(db, INT_MAX);

   cover_obj_t u1_inst = ck_cover_find(db, "WORK.TOP.U1");
   cover_obj_t u1_root = cover_get_obj(db, u1_inst, COV_ATTR_ROOT);

   const rpt_file_t *f = rpt_get_file(rpt, u1_root);
   ck_assert_ptr_nonnull(f);

   ck_assert_int_eq(f->stats.total[COV_ITEM_STMT], 1);
   ck_assert_int_eq(f->stats.hit[COV_ITEM_STMT], 1);

   cover_report_free(rpt);
   cover_data_free(db);

   fail_if_errors();
}
END_TEST

static cover_obj_t make_cover_block(cover_data_t *db, const char *qual,
                                    cover_obj_t parent, const char *name)
{
   cover_obj_t parent_inst = cover_get_obj(db, parent, COV_ATTR_INST);

   cover_obj_t inst = cover_inst_new(db, ident_new(name), parent_inst,
                                     ident_new(name), ident_new("WORK"),
                                     ident_new(qual));
   return cover_scope_new(db, inst, COVER_NULL_OBJ, CSCOPE_INSTANCE,
                          ident_new(name), LOC_INVALID);
}

static cover_obj_t add_functional_range(cover_data_t *db, cover_obj_t scope,
                                        int64_t min, int64_t max, int32_t data)
{
   cover_obj_t item = cover_item_new(db, scope, COV_ITEM_FUNCTIONAL,
                                     LOC_INVALID, 1);
   ck_assert(!cover_is_null(item));

   cover_obj_t bin = cover_at(db, item, COV_REL_BINS, 0);
   ck_assert(!cover_is_null(bin));

   cover_add_ranges(db, bin, 1);

   cover_obj_t range = cover_at(db, bin, COV_REL_RANGES, 0);
   ck_assert(!cover_is_null(range));

   cover_put_i64(db, range, COV_ATTR_MIN, min);
   cover_put_i64(db, range, COV_ATTR_MAX, max);
   cover_merge_bin(db, bin, data);

   return item;
}

START_TEST(test_merge3)
{
   // Test that merging a cloned scope deep-copies its functional ranges.
   cover_data_t *dst = cover_data_init(COVER_MASK_ALL, 0, 1);
   cover_data_t *src = cover_data_init(COVER_MASK_ALL, 0, 1);

   cover_obj_t dst_top =
      make_cover_block(dst, "WORK.TOP", COVER_NULL_OBJ, "TOP");
   cover_obj_t src_top =
      make_cover_block(src, "WORK.TOP", COVER_NULL_OBJ, "TOP");

   // Ensure range zero in the destination has different contents. A shallow
   // copy of first_range will incorrectly refer to this range.
   add_functional_range(dst, dst_top, 100, 200, 1);

   cover_obj_t src_child =
      make_cover_block(src, "WORK.TOP.CHILD", src_top, "CHILD");
   add_functional_range(src, src_child, 7, 9, 3);

   cover_merge(dst, src, MERGE_UNION);
   cover_data_free(src);

   cover_obj_t dst_child_inst = ck_cover_find(dst, "WORK.TOP.CHILD");
   cover_obj_t dst_child = cover_get_obj(dst, dst_child_inst, COV_ATTR_ROOT);
   cover_obj_t dst_top_inst = cover_get_obj(dst, dst_top, COV_ATTR_INST);

   ck_assert(cover_is_null(cover_get_obj(dst, dst_child, COV_ATTR_PARENT)));
   ck_assert(cover_equals(cover_get_obj(dst, dst_child_inst, COV_ATTR_PARENT),
                          dst_top_inst));
   ck_assert_int_eq(cover_count(dst, dst_top, COV_REL_CHILDREN), 0);
   ck_assert(cover_equals(cover_at(dst, dst_top_inst, COV_REL_CHILDREN, 0),
                          dst_child_inst));

   cover_obj_t item = cover_at(dst, dst_child, COV_REL_ITEMS, 0);
   cover_obj_t bin = cover_at(dst, item, COV_REL_BINS, 0);
   cover_obj_t range = cover_at(dst, bin, COV_REL_RANGES, 0);

   ck_assert_int_eq(cover_get_i64(dst, range, COV_ATTR_MIN, -1), 7);
   ck_assert_int_eq(cover_get_i64(dst, range, COV_ATTR_MAX, -1), 9);
   ck_assert_int_eq(cover_get_u32(dst, bin, COV_ATTR_DATA, 0), 3);

   cover_data_free(dst);
}
END_TEST

START_TEST(test_merge4)
{
   // Test that merging searches for children in the destination database.
   cover_data_t *dst = cover_data_init(COVER_MASK_ALL, 0, 1);
   cover_data_t *src = cover_data_init(COVER_MASK_ALL, 0, 1);

   // Make the matching destination scope occur after an unrelated scope. The
   // merge must count children in the destination database, not interpret the
   // destination scope handle in the source database.
   make_cover_block(dst, "WORK.DST_EXTRA", COVER_NULL_OBJ, "EXTRA");
   make_cover_block(dst, "WORK.DST_COMMON", COVER_NULL_OBJ, "COMMON");

   make_cover_block(src, "WORK.SRC_COMMON", COVER_NULL_OBJ, "COMMON");

   cover_merge(dst, src, MERGE_UNION);

   ck_assert_int_eq(cover_count(dst, COVER_NULL_OBJ, COV_REL_CHILDREN), 2);

   cover_data_free(src);
   cover_data_free(dst);
}
END_TEST

START_TEST(test_merge5)
{
   // Test that a union merge copies an item present only in the source.
   cover_data_t *dst = cover_data_init(COVER_MASK_ALL, 0, 1);
   cover_data_t *src = cover_data_init(COVER_MASK_ALL, 0, 1);

   cover_obj_t dst_top =
      make_cover_block(dst, "WORK.TOP", COVER_NULL_OBJ, "TOP");
   cover_obj_t src_top =
      make_cover_block(src, "WORK.TOP", COVER_NULL_OBJ, "TOP");

   cover_obj_t src_item = cover_item_new(src, src_top, COV_ITEM_STMT,
                                         LOC_INVALID, 1);
   cover_obj_t src_bin = cover_at(src, src_item, COV_REL_BINS, 0);
   cover_merge_bin(src, src_bin, 5);

   cover_merge(dst, src, MERGE_UNION);

   ck_assert_int_eq(cover_count(dst, dst_top, COV_REL_ITEMS), 1);

   cover_obj_t dst_item = cover_at(dst, dst_top, COV_REL_ITEMS, 0);
   cover_obj_t dst_bin = cover_at(dst, dst_item, COV_REL_BINS, 0);
   ck_assert_int_eq(cover_get_u32(dst, dst_bin, COV_ATTR_DATA, 0), 5);

   cover_data_free(src);
   cover_data_free(dst);
}
END_TEST

static vlog_node_t parse_vlog_module(void)
{
   vlog_node_t m = vlog_parse();
   ck_assert_ptr_nonnull(m);
   ck_assert_vlog_kind(m, V_MODULE);
   lib_put_vlog(lib_work(), m);
   vlog_check(m);
   vlog_simp(m);
   return m;
}

static uint32_t ck_bin_data(const cover_data_t *db, cover_obj_t scope,
                            cover_item_kind_t kind, int nth, int bin)
{
   cover_obj_t item = cover_get_item(db, scope, kind, nth);
   ck_assert_msg(!cover_is_null(item), "no item %d", nth);
   cover_obj_t b = cover_at(db, item, COV_REL_BINS, bin);
   ck_assert(!cover_is_null(b));
   return cover_get_u32(db, b, COV_ATTR_DATA, 0);
}

START_TEST(test_vlog1)
{
   input_from_file(TESTDIR "/cover/vlog1.sv");

   vlog_node_t top[2];
   top[0] = parse_vlog_module();    // sub
   top[1] = parse_vlog_module();    // top
   ck_assert_ptr_null(vlog_parse());

   // The names of the scopes of the statements
   {
      vlog_node_t func = NULL, blk = NULL, always = NULL;
      const int ndecls = vlog_decls(top[0]);
      for (int i = 0; i < ndecls; i++) {
         if (vlog_kind(vlog_decl(top[0], i)) == V_FUNC_DECL)
            func = vlog_decl(top[0], i);
      }

      const int nstmts = vlog_stmts(top[0]);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(top[0], i);
         if (vlog_kind(s) == V_ALWAYS)
            always = s;
         else if (vlog_kind(s) == V_INITIAL)
            blk = vlog_stmt(s, 0);
      }

      ck_assert_ptr_nonnull(func);
      ck_assert_ptr_nonnull(blk);
      ck_assert_ptr_nonnull(always);

      ck_assert_str_eq(istr(vlog_cover_scope_name(func, 0)), "twice");
      ck_assert_str_eq(istr(vlog_cover_scope_name(blk, 0)), "blk");
      ck_assert_str_eq(istr(vlog_cover_scope_name(always, 3)), "_P3");
      ck_assert_str_eq(istr(vlog_cover_scope_name(vlog_stmt(always, 0), 4)),
                       "_S4");

      // Statements which can be counted
      ck_assert(vlog_cover_wants_stmt(vlog_stmt(always, 0)));
      ck_assert(!vlog_cover_wants_stmt(blk));
   }

   cover_data_t *db =
      run_cover_vlog(&top[1], 1, COVER_MASK_STMT | COVER_MASK_BRANCH);

   // The scopes are at the instance paths of the hierarchy
   cover_obj_t top_inst = ck_cover_find(db, "WORK.top");
   cover_obj_t u1_inst = ck_cover_find(db, "WORK.top.u1");
   cover_obj_t u2_inst = ck_cover_find(db, "WORK.top.u2");
   cover_obj_t g0_inst = ck_cover_find(db, "WORK.top.g[0]");
   cover_obj_t g1u_inst = ck_cover_find(db, "WORK.top.g[1].u");

   ck_assert_str_eq(istr(cover_get_ident(db, top_inst, COV_ATTR_NAME)), "top");
   ck_assert_str_eq(istr(cover_get_ident(db, u1_inst, COV_ATTR_NAME)), "u1");
   ck_assert_str_eq(istr(cover_get_ident(db, u1_inst, COV_ATTR_BLOCK_NAME)),
                    "sub");
   ck_assert_str_eq(istr(cover_get_ident(db, g0_inst, COV_ATTR_BLOCK_NAME)),
                    "g");
   ck_assert_str_eq(istr(cover_get_ident(db, g1u_inst, COV_ATTR_NAME)), "u");

   // Modules are marked, generate blocks are not
   cover_obj_t u1 = cover_get_obj(db, u1_inst, COV_ATTR_ROOT);
   ck_assert_int_eq(cover_get_kind(db, u1), CSCOPE_MODULE);
   ck_assert_int_eq(cover_get_kind(db, cover_get_obj(db, g0_inst,
                                                     COV_ATTR_ROOT)),
                    CSCOPE_INSTANCE);

   // The counters are found again for each instance with the same code
   cover_obj_t u2 = cover_get_obj(db, u2_inst, COV_ATTR_ROOT);

   cover_obj_t p1_1 = cover_get_child(db, u1, ident_new("_P1"));
   cover_obj_t p1_2 = cover_get_child(db, u2, ident_new("_P1"));
   ck_assert(!cover_is_null(p1_1));
   ck_assert(!cover_is_null(p1_2));

   // The always statement is reached once at the start and for each edge
   cover_obj_t ev1 = cover_get_child(db, p1_1, ident_new("_S0"));
   cover_obj_t ev2 = cover_get_child(db, p1_2, ident_new("_S0"));
   ck_assert_int_eq(ck_bin_data(db, ev1, COV_ITEM_STMT, 0, 0), 3);
   ck_assert_int_eq(ck_bin_data(db, ev2, COV_ITEM_STMT, 0, 0), 3);

   // The N > 1 condition is never true for u1 and always for u2
   cover_obj_t if1 = cover_get_child(db, cover_get_child(db, ev1,
                                                         ident_new("_S1")),
                                     ident_new("_B0"));
   cover_obj_t if2 = cover_get_child(db, cover_get_child(db, ev2,
                                                         ident_new("_S1")),
                                     ident_new("_B0"));
   ck_assert_int_eq(ck_bin_data(db, if1, COV_ITEM_BRANCH, 0, 0), 0);
   ck_assert_int_eq(ck_bin_data(db, if1, COV_ITEM_BRANCH, 0, 1), 2);
   ck_assert_int_eq(ck_bin_data(db, if2, COV_ITEM_BRANCH, 0, 0), 2);
   ck_assert_int_eq(ck_bin_data(db, if2, COV_ITEM_BRANCH, 0, 1), 0);

   // The XML export marks the modules
   {
      FILE *f = tmpfile();
      ck_assert_ptr_nonnull(f);
      cover_export_xml(db, f, NULL);

      const long size = ftell(f);
      ck_assert_int_gt(size, 0);
      rewind(f);

      char *tmp = xmalloc(size + 1);
      ck_assert_int_eq(fread(tmp, 1, size, f), size);
      tmp[size] = '\0';
      fclose(f);

      ck_assert_ptr_nonnull(strstr(tmp, "<scope name=\"u1\" "
                                   "block_name=\"sub\" kind=\"module\""));
      ck_assert_ptr_nonnull(strstr(tmp, "<scope name=\"g[0]\" "
                                   "block_name=\"g\""));
      ck_assert_ptr_null(strstr(tmp, "block_name=\"g\" kind"));
      free(tmp);
   }

   cover_data_free(db);
}
END_TEST

START_TEST(test_vlog2)
{
   input_from_file(TESTDIR "/cover/vlog1.sv");

   vlog_node_t top[2];
   top[0] = parse_vlog_module();    // sub
   top[1] = parse_vlog_module();    // top
   ck_assert_ptr_null(vlog_parse());

   cover_data_t *db = run_cover_vlog(&top[1], 1, COVER_MASK_TOGGLE);

   cover_obj_t u1_inst = ck_cover_find(db, "WORK.top.u1");
   cover_obj_t u1 = cover_get_obj(db, u1_inst, COV_ATTR_ROOT);

   // A port of the module has a pair of bins for each bit from the left
   cover_obj_t q = cover_get_child(db, u1, ident_new("q"));
   ck_assert(!cover_is_null(q));

   cover_obj_t item = cover_get_item(db, q, COV_ITEM_TOGGLE, 0);
   ck_assert(!cover_is_null(item));
   ck_assert_int_eq(cover_count(db, item, COV_REL_BINS), 8);

   const char *expect[] = {
      "WORK.top.u1.q[3].BIN_0_TO_1", "WORK.top.u1.q[3].BIN_1_TO_0",
      "WORK.top.u1.q[2].BIN_0_TO_1", "WORK.top.u1.q[2].BIN_1_TO_0",
      "WORK.top.u1.q[1].BIN_0_TO_1", "WORK.top.u1.q[1].BIN_1_TO_0",
      "WORK.top.u1.q[0].BIN_0_TO_1", "WORK.top.u1.q[0].BIN_1_TO_0",
   };
   const uint32_t first_tag =
      cover_get_tag(db, cover_at(db, item, COV_REL_BINS, 0));

   for (int i = 0; i < ARRAY_LEN(expect); i++) {
      cover_obj_t bin = cover_at(db, item, COV_REL_BINS, i);
      ck_assert_str_eq(istr(cover_get_ident(db, bin, COV_ATTR_HIER)),
                       expect[i]);
      ck_assert_int_eq(cover_get_tag(db, bin), first_tag + i);
      ck_assert((cover_get_flags(db, bin) & COV_FLAG_TOGGLE_PORT) != 0);
   }

   // A scalar has no index in the name and a variable is not a port
   cover_obj_t clk = cover_get_child(db, u1, ident_new("clk"));
   cover_obj_t clk_item = cover_get_item(db, clk, COV_ITEM_TOGGLE, 0);
   ck_assert_int_eq(cover_count(db, clk_item, COV_REL_BINS), 2);
   ck_assert_str_eq(
      istr(cover_get_ident(db, cover_at(db, clk_item, COV_REL_BINS, 0),
                           COV_ATTR_HIER)),
      "WORK.top.u1.clk.BIN_0_TO_1");

   cover_obj_t cnt = cover_get_child(db, u1, ident_new("cnt"));
   ck_assert(cover_is_null(cnt) == false);
   ck_assert_int_eq(cover_count(db, cover_get_item(db, cnt, COV_ITEM_TOGGLE, 0),
                                COV_REL_BINS), 64);
   ck_assert((cover_get_flags(db, cover_at(db, cover_get_item(
                  db, cnt, COV_ITEM_TOGGLE, 0), COV_REL_BINS, 0))
              & COV_FLAG_TOGGLE_SIGNAL) != 0);

   cover_data_free(db);
}
END_TEST

static cover_obj_t add_assert_item(cover_data_t *db, cover_obj_t scope,
                                   const char *base_hier, const char *label,
                                   cover_src_t src, loc_t loc, int atleast,
                                   const int32_t counts[5])
{
   cover_obj_t item = cover_item_new(db, scope, COV_ITEM_ASSERTION, loc, 5);
   ck_assert(!cover_is_null(item));

   cover_init_assert_bins(db, item, base_hier ? ident_new(base_hier) : NULL);
   cover_put_u32(db, item, COV_ATTR_SOURCE, src);
   cover_put_u32(db, item, COV_ATTR_ATLEAST, atleast);
   if (label != NULL)
      cover_put_ident(db, item, COV_ATTR_FUNC_NAME, ident_new(label));

   for (int i = 0; i < 5; i++) {
      if (counts[i] != 0) {
         cover_obj_t bin = cover_at(db, item, COV_REL_BINS, i);
         cover_merge_bin(db, bin, counts[i]);
      }
   }

   return item;
}

static char *read_stream_str(FILE *f)
{
   fflush(f);
   const long sz = ftell(f);
   ck_assert_int_ge(sz, 0);
   rewind(f);

   char *buf = xmalloc(sz + 1);
   ck_assert_int_eq(fread(buf, 1, sz, f), (size_t)sz);
   buf[sz] = '\0';
   return buf;
}

static char *read_path_str(const char *path)
{
   FILE *f = fopen(path, "r");
   ck_assert_msg(f != NULL, "failed to open %s", path);
   fseek(f, 0, SEEK_END);
   char *buf = read_stream_str(f);
   fclose(f);
   return buf;
}

typedef struct {
   cover_data_t *db;
   cover_obj_t   bin;
   int           calls;
   int32_t       delta;
} test_flush_ctx_t;

static void test_flush_cb(void *raw)
{
   test_flush_ctx_t *ctx = raw;
   ctx->calls++;
   cover_merge_bin(ctx->db, ctx->bin, ctx->delta);
}

START_TEST(test_assert_ncdb_flush)
{
   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 1);
   ck_assert(cover_enabled(db, COVER_MASK_ASSERTION));

   cover_obj_t top =
      make_cover_block(db, "WORK.TOP", COVER_NULL_OBJ, "TOP");
   file_ref_t fref = loc_file_ref(TESTDIR "/cover/vlog1.sv", NULL);
   loc_t loc = get_loc(14, 6, 14, 20, fref);

   const int32_t counts1[5] = { 10, 4, 5, 0, 1 };
   cover_obj_t a1 = add_assert_item(db, top, "WORK.TOP.ap_main", "ap_main",
                                    COV_SRC_SVA_ASSERT, loc, 1, counts1);

   cover_obj_t a2 = cover_item_new(db, top, COV_ITEM_ASSERTION, loc, 5);
   cover_init_assert_bins(db, a2, NULL);
   cover_put_u32(db, a2, COV_ATTR_SOURCE, COV_SRC_SVA_EXPECT);

   static const cover_flags_t expect_flags[5] = {
      COV_FLAG_ASSERT_ATTEMPT,
      COV_FLAG_ASSERT_PASS,
      COV_FLAG_ASSERT_VACUOUS,
      COV_FLAG_ASSERT_FAIL,
      COV_FLAG_ASSERT_DISABLED,
   };
   static const char *expect_suffix[5] = {
      "WORK.TOP.ap_main.BIN_ATTEMPTS",
      "WORK.TOP.ap_main.BIN_PASSES",
      "WORK.TOP.ap_main.BIN_VACUOUS",
      "WORK.TOP.ap_main.BIN_FAILURES",
      "WORK.TOP.ap_main.BIN_DISABLED",
   };

   for (int i = 0; i < 5; i++) {
      cover_obj_t b = cover_at(db, a1, COV_REL_BINS, i);
      ck_assert_int_eq(cover_get_flags(db, b), expect_flags[i]);
      ck_assert_ident_eq(cover_get_ident(db, b, COV_ATTR_HIER),
                         expect_suffix[i]);
      ck_assert_int_eq(cover_get_u32(db, b, COV_ATTR_DATA, -1), counts1[i]);
   }
   ck_assert_ident_eq(
      cover_get_ident(db, cover_at(db, a2, COV_REL_BINS, 0), COV_ATTR_HIER),
      "WORK.TOP.BIN_ATTEMPTS");

   // Register flush callbacks: only invoked on COV_DUMP_RUNTIME
   test_flush_ctx_t ctx1 = {
      .db = db, .bin = cover_at(db, a1, COV_REL_BINS, 1), .delta = 2
   };
   test_flush_ctx_t ctx2 = {
      .db = db, .bin = cover_at(db, a1, COV_REL_BINS, 3), .delta = 99
   };
   cover_add_flush_cb(db, test_flush_cb, &ctx1);
   cover_add_flush_cb(db, test_flush_cb, &ctx2);
   cover_remove_flush_cb(db, test_flush_cb, &ctx2);

   char tmppath[] = "/tmp/nvc-assert-ncdb-XXXXXX";
   int fd = mkstemp(tmppath);
   ck_assert_int_ge(fd, 0);
   close(fd);

   // Elab dump should NOT fire runtime flush callbacks
   fbuf_t *ef = fbuf_open(tmppath, FBUF_OUT, FBUF_CS_NONE);
   cover_write(db, ef, COV_DUMP_ELAB);
   fbuf_close(ef, NULL);
   ck_assert_int_eq(ctx1.calls, 0);
   ck_assert_int_eq(ctx2.calls, 0);

   // Runtime dump fires ctx1 once, NOT removed ctx2
   fbuf_t *wf = fbuf_open(tmppath, FBUF_OUT, FBUF_CS_NONE);
   cover_write(db, wf, COV_DUMP_RUNTIME);
   fbuf_close(wf, NULL);
   ck_assert_int_eq(ctx1.calls, 1);
   ck_assert_int_eq(ctx2.calls, 0);

   fbuf_t *rf = fbuf_open(tmppath, FBUF_IN, FBUF_CS_NONE);
   cover_data_t *rdb = cover_read(rf, 0);
   fbuf_close(rf, NULL);
   unlink(tmppath);

   ck_assert_ptr_nonnull(rdb);
   ck_assert(cover_enabled(rdb, COVER_MASK_ASSERTION));

   cover_obj_t rtop_inst = ck_cover_find(rdb, "WORK.TOP");
   cover_obj_t rtop = cover_get_obj(rdb, rtop_inst, COV_ATTR_ROOT);
   cover_obj_t ra1 = cover_get_item(rdb, rtop, COV_ITEM_ASSERTION, 0);
   ck_assert(!cover_is_null(ra1));
   ck_assert_ident_eq(cover_get_ident(rdb, ra1, COV_ATTR_FUNC_NAME), "ap_main");
   ck_assert_int_eq(cover_get_u32(rdb, ra1, COV_ATTR_SOURCE, 0),
                    COV_SRC_SVA_ASSERT);
   ck_assert_int_eq(cover_get_u32(rdb, ra1, COV_ATTR_ATLEAST, 0), 1);
   ck_assert_int_eq(cover_get_loc(rdb, ra1, COV_ATTR_LOC).first_line, 14);
   // Passes should be 4 + 2 = 6 from flush cb
   ck_assert_int_eq(
      cover_get_u32(rdb, cover_at(rdb, ra1, COV_REL_BINS, 1), COV_ATTR_DATA, 0),
      6);
   ck_assert_int_eq(
      cover_get_u32(rdb, cover_at(rdb, ra1, COV_REL_BINS, 3), COV_ATTR_DATA, 0),
      0);

   cover_data_free(rdb);
   cover_data_free(db);
   fail_if_errors();
}
END_TEST

START_TEST(test_assert_merge)
{
   cover_data_t *db1 = cover_data_init(COVER_MASK_ALL, 0, 1);
   cover_data_t *db2 = cover_data_init(COVER_MASK_ALL, 0, 1);

   cover_obj_t top1 = make_cover_block(db1, "WORK.TOP", COVER_NULL_OBJ, "TOP");
   cover_obj_t top2 = make_cover_block(db2, "WORK.TOP", COVER_NULL_OBJ, "TOP");

   // Shared assertions: ap_vac (vacuous in db1, passed in db2 -> covered)
   // and ap_fail (passed in db1, failed in db2 -> failed)
   const int32_t vac1[5] = { 3, 0, 3, 0, 0 };
   const int32_t vac2[5] = { 2, 2, 0, 0, 0 };
   add_assert_item(db1, top1, "WORK.TOP.ap_vac", "ap_vac",
                   COV_SRC_SVA_ASSERT, LOC_INVALID, 1, vac1);
   add_assert_item(db2, top2, "WORK.TOP.ap_vac", "ap_vac",
                   COV_SRC_SVA_ASSERT, LOC_INVALID, 1, vac2);

   const int32_t pass1[5] = { 4, 4, 0, 0, 0 };
   const int32_t fail2[5] = { 2, 1, 0, 1, 0 };
   add_assert_item(db1, top1, "WORK.TOP.ap_fail", "ap_fail",
                   COV_SRC_SVA_ASSUME, LOC_INVALID, 1, pass1);
   add_assert_item(db2, top2, "WORK.TOP.ap_fail", "ap_fail",
                   COV_SRC_SVA_ASSUME, LOC_INVALID, 1, fail2);

   // Only in db2: ap_extra
   const int32_t extra2[5] = { 1, 1, 0, 0, 0 };
   add_assert_item(db2, top2, "WORK.TOP.ap_extra", "ap_extra",
                   COV_SRC_PSL_ASSERT, LOC_INVALID, 1, extra2);

   cover_merge(db1, db2, MERGE_UNION);

   ck_assert_int_eq(cover_count(db1, top1, COV_REL_ITEMS), 3);

   cover_assert_info_t info;
   cover_get_assert_info(db1, cover_get_item(db1, top1, COV_ITEM_ASSERTION, 0),
                         NULL, &info);
   ck_assert_int_eq(info.counts[0], 5);
   ck_assert_int_eq(info.counts[1], 2);
   ck_assert_int_eq(info.counts[2], 3);
   ck_assert_int_eq(info.counts[3], 0);
   ck_assert(info.covered);

   cover_get_assert_info(db1, cover_get_item(db1, top1, COV_ITEM_ASSERTION, 1),
                         NULL, &info);
   ck_assert_int_eq(info.counts[0], 6);
   ck_assert_int_eq(info.counts[1], 5);
   ck_assert_int_eq(info.counts[3], 1);
   ck_assert(!info.covered);
   ck_assert_int_eq(info.status, ASSERT_STATUS_FAILED);

   cover_get_assert_info(db1, cover_get_item(db1, top1, COV_ITEM_ASSERTION, 2),
                         NULL, &info);
   ck_assert_ident_eq(info.label, "ap_extra");
   ck_assert(info.covered);

   // Test MERGE_INTERSECT omits source-only assertion while merging shared ones
   cover_data_t *idst = cover_data_init(COVER_MASK_ALL, 0, 1);
   cover_obj_t itop = make_cover_block(idst, "WORK.TOP", COVER_NULL_OBJ, "TOP");
   add_assert_item(idst, itop, "WORK.TOP.ap_vac", "ap_vac",
                   COV_SRC_SVA_ASSERT, LOC_INVALID, 1, vac1);
   cover_merge(idst, db2, MERGE_INTERSECT);
   ck_assert_int_eq(cover_count(idst, itop, COV_REL_ITEMS), 1);
   cover_get_assert_info(idst, cover_get_item(idst, itop, COV_ITEM_ASSERTION, 0),
                         NULL, &info);
   ck_assert_int_eq(info.counts[0], 5);
   ck_assert_int_eq(info.counts[1], 2);
   ck_assert(info.covered);
   cover_data_free(idst);

   cover_data_free(db2);
   cover_data_free(db1);
   fail_if_errors();
}
END_TEST

typedef struct {
   int notes;
   int warns;
} test_diag_counts_t;

static void count_diag_cb(diag_t *d, void *raw)
{
   test_diag_counts_t *cnt = raw;
   const char *txt = diag_get_text(d);
   if (strstr(txt, "excluding assertion:") != NULL)
      cnt->notes++;
   else if (strstr(txt, "already covered") != NULL)
      cnt->warns++;
}

START_TEST(test_assert_exclude_fold)
{
   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 1);

   cover_obj_t top = make_cover_block(db, "WORK.TOP", COVER_NULL_OBJ, "TOP");
   cover_obj_t g0 = make_cover_block(db, "WORK.TOP.G0", top, "G0");
   cover_obj_t g1 = make_cover_block(db, "WORK.TOP.G1", top, "G1");

   const int32_t zero_c[5] = { 0, 0, 0, 0, 0 };
   const int32_t vac_c[5]  = { 3, 0, 3, 0, 0 };
   const int32_t pass_c[5] = { 2, 2, 0, 0, 0 };
   const int32_t fail_c[5] = { 2, 1, 0, 1, 0 };

   cover_obj_t a_zero = add_assert_item(db, g0, "WORK.TOP.G0.ap_zero",
                                        "ap_zero", COV_SRC_SVA_ASSERT,
                                        LOC_INVALID, 1, zero_c);
   cover_obj_t a_vac = add_assert_item(db, g0, "WORK.TOP.G0.ap_vac",
                                       "ap_vac", COV_SRC_SVA_ASSERT,
                                       LOC_INVALID, 1, vac_c);
   cover_obj_t a_cov = add_assert_item(db, g0, "WORK.TOP.G0.ap_cov",
                                       "ap_cov", COV_SRC_SVA_ASSERT,
                                       LOC_INVALID, 1, pass_c);
   cover_obj_t a_bin = add_assert_item(db, g0, "WORK.TOP.G0.ap_bin",
                                       "ap_bin", COV_SRC_IMMEDIATE_ASSERT,
                                       LOC_INVALID, 1, fail_c);

   // G1 has matching ap_fold_target (covered) to fold into G0's ap_fold_target
   cover_obj_t a_fold_tgt = add_assert_item(db, g0, "WORK.TOP.G0.ap_fold",
                                            "ap_fold", COV_SRC_SVA_ASSERT,
                                            LOC_INVALID, 1, vac_c);
   add_assert_item(db, g1, "WORK.TOP.G1.ap_fold", "ap_fold",
                   COV_SRC_SVA_ASSERT, LOC_INVALID, 1, pass_c);

   char ef_path[] = "/tmp/nvc-assert-ef-XXXXXX";
   int fd = mkstemp(ef_path);
   ck_assert_int_ge(fd, 0);
   FILE *ef = fdopen(fd, "w");
   ck_assert_ptr_nonnull(ef);
   // 1) Base hier exact match -> excludes all 5 bins, 1 note
   // 2) Glob matching both base hier and BIN_* -> excludes all 5 bins, 1 note
   // 3) Covered assertion -> 1 warning, stays not excluded
   // 4) Individual bin hier -> excludes matched bin, 1 note
   // 5) Fold G1 into G0
   fprintf(ef,
           "exclude WORK.TOP.G0.ap_zero\n"
           "exclude WORK.TOP.G0.ap_vac*\n"
           "exclude WORK.TOP.G0.ap_cov\n"
           "exclude WORK.TOP.G0.ap_bin.BIN_FAILURES\n"
           "fold WORK.TOP.G0 WORK.TOP.G1\n");
   fclose(ef);

   test_diag_counts_t cnt = { 0, 0 };
   diag_set_consumer(count_diag_cb, &cnt);
   cover_load_exclude_file(ef_path, db);
   diag_set_consumer(NULL, NULL);
   unlink(ef_path);

   ck_assert_int_eq(cnt.notes, 3);
   ck_assert_int_eq(cnt.warns, 1);

   for (int k = 0; k < 5; k++) {
      ck_assert(cover_get_flags(db, cover_at(db, a_zero, COV_REL_BINS, k))
                & COV_FLAG_EXCLUDED);
      ck_assert(cover_get_flags(db, cover_at(db, a_vac, COV_REL_BINS, k))
                & COV_FLAG_EXCLUDED);
      ck_assert(!(cover_get_flags(db, cover_at(db, a_cov, COV_REL_BINS, k))
                  & COV_FLAG_EXCLUDED));
   }

   ck_assert(!(cover_get_flags(db, cover_at(db, a_bin, COV_REL_BINS, 0))
               & COV_FLAG_EXCLUDED));
   ck_assert(cover_get_flags(db, cover_at(db, a_bin, COV_REL_BINS, 3))
             & COV_FLAG_EXCLUDED);

   cover_assert_info_t info;
   cover_get_assert_info(db, a_cov, NULL, &info);
   ck_assert(!info.excluded);
   ck_assert(info.covered);

   cover_get_assert_info(db, a_bin, NULL, &info);
   ck_assert(info.excluded);

   // Check fold merged G1's passes into G0's ap_fold
   cover_get_assert_info(db, a_fold_tgt, NULL, &info);
   ck_assert_int_eq(info.counts[0], 5);
   ck_assert_int_eq(info.counts[1], 2);
   ck_assert_int_eq(info.counts[2], 3);
   ck_assert(info.covered);

   cover_data_free(db);
   ck_assert_int_eq(diag_count(DIAG_WARN), 1);
   ck_assert_int_eq(error_count(), 0);
}
END_TEST

START_TEST(test_assert_report_html)
{
   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 1);
   file_ref_t fref = loc_file_ref(TESTDIR "/cover/vlog1.sv", NULL);
   loc_t loc_top = get_loc(26, 0, 26, 10, fref);

   cover_obj_t root_scope = cover_get_obj(db, COVER_NULL_OBJ, COV_ATTR_ROOT);
   cover_obj_t inst_top = cover_inst_new(db, ident_new("top"), COVER_NULL_OBJ,
                                         ident_new("top"), ident_new("WORK"),
                                         ident_new("WORK.top"));
   cover_obj_t s_top = cover_scope_new(db, inst_top, root_scope, CSCOPE_MODULE,
                                       ident_new("top"), loc_top);

   const int32_t cov_c[5]  = { 5, 3, 2, 0, 0 };
   const int32_t zero_c[5] = { 0, 0, 0, 0, 0 };
   const int32_t vac_c[5]  = { 4, 0, 4, 0, 0 };
   const int32_t fail_c[5] = { 3, 2, 0, 1, 0 };
   const int32_t unp_c[5]  = { 2, 0, 0, 0, 2 };
   const int32_t excl_c[5] = { 0, 0, 0, 0, 0 };

   add_assert_item(db, s_top, "WORK.top.ap_cov", "ap_cov",
                   COV_SRC_SVA_ASSERT, get_loc(14, 6, 14, 15, fref), 1, cov_c);
   add_assert_item(db, s_top, "WORK.top.ap_zero", "ap_zero",
                   COV_SRC_SVA_ASSUME, get_loc(15, 6, 15, 15, fref), 1, zero_c);
   add_assert_item(db, s_top, "WORK.top.ap_vac", "ap_vac",
                   COV_SRC_SVA_EXPECT, get_loc(16, 9, 16, 18, fref), 1, vac_c);
   add_assert_item(db, s_top, "WORK.top.ap_fail", "ap_fail",
                   COV_SRC_PSL_ASSERT, get_loc(17, 11, 17, 20, fref), 1, fail_c);
   add_assert_item(db, s_top, "WORK.top.ap_unp", "ap_unp",
                   COV_SRC_IMMEDIATE_ASSERT, get_loc(18, 9, 18, 18, fref), 1, unp_c);
   cover_obj_t a_excl = add_assert_item(db, s_top, "WORK.top.ap_excl", "ap_excl",
                                        COV_SRC_IMMEDIATE_ASSUME,
                                        get_loc(19, 6, 19, 15, fref), 1, excl_c);
   for (int k = 0; k < 5; k++)
      cover_put_flags(db, cover_at(db, a_excl, COV_REL_BINS, k),
                      COV_FLAG_EXCLUDED);

   cover_rpt_t *rpt = cover_report_new(db, INT_MAX);
   const rpt_hier_t *h = rpt_get_hier(rpt, inst_top);
   ck_assert_int_eq(h->flat_stats.total[COV_ITEM_ASSERTION], 6);
   ck_assert_int_eq(h->flat_stats.hit[COV_ITEM_ASSERTION], 2);
   ck_assert_int_eq(h->detail.hits[COV_ITEM_ASSERTION].count, 1);
   ck_assert_int_eq(h->detail.excl[COV_ITEM_ASSERTION].count, 1);
   ck_assert_int_eq(h->detail.miss[COV_ITEM_ASSERTION].count, 4);
   cover_report_free(rpt);

   char tmpdir[] = "/tmp/nvc-assert-html-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   cover_report(tmpdir, db, 5000);

   char *idx_path LOCAL = xasprintf("%s/index.html", tmpdir);
   char *idx_html LOCAL = read_path_str(idx_path);
   ck_assert_ptr_nonnull(strstr(idx_html, ">Assertion<"));
   ck_assert_ptr_nonnull(strstr(idx_html, "sortTable(8,"));
   ck_assert_ptr_nonnull(strstr(idx_html, "33.3 % (2/6)"));

   const rpt_hier_t *rh = NULL;
   cover_rpt_t *rpt2 = cover_report_new(db, 5000);
   rh = rpt_get_hier(rpt2, inst_top);
   char *hier_path LOCAL = xasprintf("%s/hier/%s.html", tmpdir, rh->name_hash);
   cover_report_free(rpt2);

   char *hier_html LOCAL = read_path_str(hier_path);
   ck_assert_ptr_nonnull(strstr(hier_html, "selectCoverage(event, 'Assertions')"));
   ck_assert_ptr_nonnull(strstr(hier_html, "<div id=\"Assertions\""));
   ck_assert_ptr_nonnull(strstr(hier_html, "SVA assert property"));
   ck_assert_ptr_nonnull(strstr(hier_html, "ap_cov"));
   ck_assert_ptr_nonnull(strstr(hier_html, "WORK.top.ap_zero"));
   ck_assert_ptr_nonnull(strstr(hier_html, "<th>Attempts</th><th>Passes</th>"
                                "<th>Vacuous</th><th>Failures</th>"
                                "<th>Disabled</th><th>Status</th>"));
   ck_assert_ptr_nonnull(strstr(hier_html, "assert-zero-attempt"));
   ck_assert_ptr_nonnull(strstr(hier_html, "assert-vacuous-only"));
   ck_assert_ptr_nonnull(strstr(hier_html, "assert-failed"));
   ck_assert_ptr_nonnull(strstr(hier_html, "assert-unpassed"));
   ck_assert_ptr_nonnull(strstr(hier_html, "assert-covered"));
   ck_assert_ptr_nonnull(strstr(hier_html, "assert-excluded"));
   ck_assert_ptr_nonnull(strstr(hier_html, "Zero attempts"));
   ck_assert_ptr_nonnull(strstr(hier_html, "Vacuous only"));

   char *cmd LOCAL = xasprintf("rm -rf %s", tmpdir);
   ck_assert_int_eq(system(cmd), 0);

   cover_data_free(db);

   // Test --per-file merging of 5 assertion bins across two instances
   cover_data_t *pfdb =
      cover_data_init(COVER_MASK_ALL | COVER_MASK_PER_FILE_REPORT, 0, 1);
   cover_obj_t pf_root = cover_get_obj(pfdb, COVER_NULL_OBJ, COV_ATTR_ROOT);
   cover_obj_t u1 = cover_inst_new(pfdb, ident_new("u1"), COVER_NULL_OBJ,
                                   ident_new("sub"), ident_new("WORK"),
                                   ident_new("WORK.u1"));
   cover_obj_t s1 = cover_scope_new(pfdb, u1, pf_root, CSCOPE_MODULE,
                                    ident_new("u1"), get_loc(1, 0, 1, 10, fref));
   cover_obj_t u2 = cover_inst_new(pfdb, ident_new("u2"), COVER_NULL_OBJ,
                                   ident_new("sub"), ident_new("WORK"),
                                   ident_new("WORK.u2"));
   cover_obj_t s2 = cover_scope_new(pfdb, u2, pf_root, CSCOPE_MODULE,
                                    ident_new("u2"), get_loc(1, 0, 1, 10, fref));

   loc_t shared_loc = get_loc(15, 6, 15, 15, fref);
   add_assert_item(pfdb, s1, "WORK.u1.ap_shared", "ap_shared",
                   COV_SRC_SVA_ASSERT, shared_loc, 1, vac_c);
   add_assert_item(pfdb, s2, "WORK.u2.ap_shared", "ap_shared",
                   COV_SRC_SVA_ASSERT, shared_loc, 1, cov_c);

   cover_rpt_t *pfrpt = cover_report_new(pfdb, INT_MAX);
   const rpt_file_t *rf_pf = rpt_get_file(pfrpt, s1);
   ck_assert_ptr_nonnull(rf_pf);
   ck_assert_int_eq(rf_pf->stats.total[COV_ITEM_ASSERTION], 1);
   ck_assert_int_eq(rf_pf->stats.hit[COV_ITEM_ASSERTION], 1);
   ck_assert_int_eq(rf_pf->detail.hits[COV_ITEM_ASSERTION].count, 1);
   const rpt_item_t *merged_ri =
      &rf_pf->detail.hits[COV_ITEM_ASSERTION].items[0]->items[0];
   ck_assert_int_eq(merged_ri->assert_data[0], 9);   // attempts: 4 + 5
   ck_assert_int_eq(merged_ri->assert_data[1], 3);   // passes: 0 + 3
   ck_assert_int_eq(merged_ri->assert_data[2], 6);   // vacuous: 4 + 2
   ck_assert_int_eq(merged_ri->assert_data[3], 0);   // failures
   cover_report_free(pfrpt);

   char pf_tmpdir[] = "/tmp/nvc-assert-pf-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(pf_tmpdir));
   cover_report(pf_tmpdir, pfdb, 5000);
   char *pf_file_path LOCAL = xasprintf("%s/hier/vlog1.sv.html", pf_tmpdir);
   char *pf_html LOCAL = read_path_str(pf_file_path);
   ck_assert_ptr_nonnull(strstr(pf_html, "<div id=\"Assertions\""));
   ck_assert_ptr_nonnull(strstr(pf_html, "100.0 % (1/1)"));
   ck_assert_ptr_nonnull(strstr(pf_html, "<td>9</td><td>3</td><td>6</td><td>0</td><td>0</td>"));
   char *pf_cmd LOCAL = xasprintf("rm -rf %s", pf_tmpdir);
   ck_assert_int_eq(system(pf_cmd), 0);

   cover_data_free(pfdb);

   fail_if_errors();
}
END_TEST

START_TEST(test_assert_export_xml_json)
{
   cover_data_t *db = cover_data_init(COVER_MASK_STMT | COVER_MASK_FUNCTIONAL
                                      | COVER_MASK_ASSERTION, 0, 1);
   file_ref_t fref = loc_file_ref(TESTDIR "/cover/vlog1.sv", NULL);

   cover_obj_t root_scope = cover_get_obj(db, COVER_NULL_OBJ, COV_ATTR_ROOT);
   cover_obj_t top_inst = cover_inst_new(db, ident_new("top"), COVER_NULL_OBJ,
                                         ident_new("top"), ident_new("WORK"),
                                         ident_new("WORK.top"));
   cover_obj_t top_s = cover_scope_new(db, top_inst, root_scope, CSCOPE_MODULE,
                                       ident_new("top"),
                                       get_loc(26, 0, 26, 10, fref));

   cover_obj_t gen_inst = cover_inst_new(db, ident_new("g[0]"), top_inst,
                                         ident_new("g"), ident_new("WORK"),
                                         ident_new("WORK.top.g[0]"));
   cover_obj_t gen_s = cover_scope_new(db, gen_inst, top_s, CSCOPE_INSTANCE,
                                       ident_new("g[0]"),
                                       get_loc(33, 3, 33, 20, fref));
   cover_obj_t sub_s = cover_scope_new(db, gen_inst, gen_s, CSCOPE_NONE,
                                       ident_new("_P0"),
                                       get_loc(35, 3, 35, 10, fref));

   // Put assertions directly on root scope (tests root-scope XML emission too)
   const int32_t cov_c[5]  = { 6, 4, 2, 0, 0 };
   const int32_t vac_c[5]  = { 3, 0, 3, 0, 0 };
   const int32_t fail_c[5] = { 2, 1, 0, 1, 0 };
   const int32_t zero_c[5] = { 0, 0, 0, 0, 0 };

   add_assert_item(db, top_s, "WORK.top.ap_ok", "ap\"ok",
                   COV_SRC_SVA_ASSERT, get_loc(28, 3, 28, 12, fref), 1, cov_c);
   add_assert_item(db, top_s, "WORK.top.ap_vac", NULL,
                   COV_SRC_SVA_EXPECT, get_loc(29, 3, 29, 12, fref), 1, vac_c);
   cover_obj_t a_excl = add_assert_item(db, gen_s, "WORK.top.g[0].ap_ex",
                                        "ap_ex", COV_SRC_IMMEDIATE_ASSERT,
                                        get_loc(34, 6, 34, 15, fref), 1, zero_c);
   for (int k = 0; k < 5; k++)
      cover_put_flags(db, cover_at(db, a_excl, COV_REL_BINS, k),
                      COV_FLAG_EXCLUDED);
   add_assert_item(db, sub_s, "WORK.top.g[0]._P0.ap_fail", "ap_fail",
                   COV_SRC_PSL_ASSUME, get_loc(35, 3, 35, 10, fref), 1, fail_c);

   // Functional item
   cover_obj_t f_item = cover_item_new(db, top_s, COV_ITEM_FUNCTIONAL,
                                       get_loc(30, 3, 30, 10, fref), 1);
   cover_put_u32(db, f_item, COV_ATTR_SOURCE, COV_SRC_PSL_COVER);
   cover_put_ident(db, f_item, COV_ATTR_FUNC_NAME, ident_new("cov_req"));
   cover_obj_t f_bin = cover_at(db, f_item, COV_REL_BINS, 0);
   cover_put_ident(db, f_bin, COV_ATTR_HIER, ident_new("WORK.top.cov_req"));
   cover_merge_bin(db, f_bin, 3);

   // Check XML export
   FILE *xf = tmpfile();
   ck_assert_ptr_nonnull(xf);
   cover_export_xml(db, xf, TESTDIR "/cover");
   char *xml LOCAL = read_stream_str(xf);
   fclose(xf);

   ck_assert_ptr_nonnull(strstr(xml,
      "<assertion hier=\"WORK.top.ap_ok\" kind=\"assert\" language=\"sva\" "
      "label=\"ap&quot;ok\" file=\"vlog1.sv\" line=\"28\" "
      "attempts=\"6\" passes=\"4\" vacuous=\"2\" failures=\"0\" "
      "disabled=\"0\" covered=\"1\"/>"));
   ck_assert_ptr_nonnull(strstr(xml,
      "<assertion hier=\"WORK.top.ap_vac\" kind=\"expect\" language=\"sva\" "
      "file=\"vlog1.sv\" line=\"29\" "
      "attempts=\"3\" passes=\"0\" vacuous=\"3\" failures=\"0\" "
      "disabled=\"0\" covered=\"0\"/>"));
   ck_assert_ptr_nonnull(strstr(xml,
      "<assertion hier=\"WORK.top.g[0].ap_ex\" kind=\"assert\" "
      "language=\"sv-immediate\" label=\"ap_ex\" file=\"vlog1.sv\" line=\"34\" "
      "attempts=\"0\" passes=\"0\" vacuous=\"0\" failures=\"0\" "
      "disabled=\"0\" covered=\"0\" excluded=\"1\"/>"));
   ck_assert_ptr_nonnull(strstr(xml,
      "<assertion hier=\"WORK.top.g[0]._P0.ap_fail\" kind=\"assume\" "
      "language=\"psl\" label=\"ap_fail\" file=\"vlog1.sv\" line=\"35\" "
      "attempts=\"2\" passes=\"1\" vacuous=\"0\" failures=\"1\" "
      "disabled=\"0\" covered=\"0\"/>"));

   // Check Cobertura ignores COV_ITEM_ASSERTION
   FILE *cf = tmpfile();
   ck_assert_ptr_nonnull(cf);
   cover_export_cobertura(db, cf, TESTDIR "/cover");
   char *cob LOCAL = read_stream_str(cf);
   fclose(cf);
   ck_assert_ptr_null(strstr(cob, "number=\"28\""));
   ck_assert_ptr_null(strstr(cob, "number=\"34\""));

   // Check JSON export
   FILE *jf = tmpfile();
   ck_assert_ptr_nonnull(jf);
   cover_export_json(db, jf, TESTDIR "/cover");
   char *json LOCAL = read_stream_str(jf);
   fclose(jf);

   ck_assert_ptr_nonnull(strstr(json, "\"schema\":1"));
   ck_assert_ptr_nonnull(strstr(json, "\"library\":\"WORK\""));
   ck_assert_ptr_nonnull(strstr(json,
      "\"mask\":[\"statement\",\"functional\",\"assertion\"]"));
   ck_assert_ptr_nonnull(strstr(json, "\"statement\":null"));
   ck_assert_ptr_nonnull(strstr(json,
      "\"functional\":{\"covered\":1,\"total\":1,\"percent\":100.0}"));
   ck_assert_ptr_nonnull(strstr(json,
      "\"assertion\":{\"covered\":2,\"total\":4,\"percent\":50.0}"));
   ck_assert_ptr_nonnull(strstr(json,
      "\"average\":{\"covered\":3,\"total\":5,\"percent\":60.0}"));
   ck_assert_ptr_nonnull(strstr(json,
      "\"path\":\"WORK.top\",\"unit\":\"top\",\"file\":\"vlog1.sv\","
      "\"line\":26,\"generate\":false"));
   ck_assert_ptr_nonnull(strstr(json,
      "\"path\":\"WORK.top.g[0]\",\"unit\":\"g\",\"file\":\"vlog1.sv\","
      "\"line\":33,\"generate\":true"));
   ck_assert_ptr_nonnull(strstr(json, "\"label\":\"ap\\\"ok\""));
   ck_assert_ptr_nonnull(strstr(json, "\"label\":null"));
   ck_assert_ptr_nonnull(strstr(json, "\"status\":\"covered\""));
   ck_assert_ptr_nonnull(strstr(json, "\"status\":\"vacuous_only\""));
   ck_assert_ptr_nonnull(strstr(json, "\"status\":\"excluded\""));
   ck_assert_ptr_nonnull(strstr(json, "\"status\":\"failed\""));
   ck_assert_ptr_nonnull(strstr(json,
      "\"hier\":\"WORK.top.cov_req\",\"instance\":\"WORK.top\","
      "\"label\":\"cov_req\",\"file\":\"vlog1.sv\",\"line\":30,"
      "\"hits\":3,\"atleast\":1,\"covered\":true,\"excluded\":false"));

   cover_data_free(db);

   // Empty DB JSON export
   cover_data_t *edb = cover_data_init(COVER_MASK_ASSERTION, 0, 1);
   FILE *ejf = tmpfile();
   ck_assert_ptr_nonnull(ejf);
   cover_export_json(edb, ejf, NULL);
   char *ejson LOCAL = read_stream_str(ejf);
   fclose(ejf);
   ck_assert_ptr_nonnull(strstr(ejson, "\"mask\":[\"assertion\"]"));
   ck_assert_ptr_nonnull(strstr(ejson, "\"assertion\":null,\"average\":null"));
   ck_assert_ptr_nonnull(strstr(ejson, "\"instances\":[]"));
   ck_assert_ptr_nonnull(strstr(ejson, "\"assertions\":[]"));
   ck_assert_ptr_nonnull(strstr(ejson, "\"functional\":[]"));
   cover_data_free(edb);

   fail_if_errors();
}
END_TEST

START_TEST(test_cobertura_export_kinds)
{
   cover_data_t *db = cover_data_init(COVER_MASK_ALL, 0, 1);
   file_ref_t fref = loc_file_ref(TESTDIR "/cover/vlog1.sv", NULL);

   cover_obj_t root_scope = cover_get_obj(db, COVER_NULL_OBJ, COV_ATTR_ROOT);
   cover_obj_t top_inst = cover_inst_new(db, ident_new("top"), COVER_NULL_OBJ,
                                         ident_new("top"), ident_new("WORK"),
                                         ident_new("WORK.top"));
   cover_obj_t top_s = cover_scope_new(db, top_inst, root_scope, CSCOPE_MODULE,
                                       ident_new("top"),
                                       get_loc(1, 0, 1, 10, fref));

   // Line 10: COV_ITEM_STMT (covered)
   cover_obj_t s_item = cover_item_new(db, top_s, COV_ITEM_STMT,
                                       get_loc(10, 3, 10, 12, fref), 1);
   cover_merge_bin(db, cover_at(db, s_item, COV_REL_BINS, 0), 3);

   // Line 11: COV_ITEM_BRANCH (both true and false taken)
   cover_obj_t b_item = cover_item_new(db, top_s, COV_ITEM_BRANCH,
                                       get_loc(11, 3, 11, 12, fref), 2);
   cover_obj_t b0 = cover_at(db, b_item, COV_REL_BINS, 0);
   cover_obj_t b1 = cover_at(db, b_item, COV_REL_BINS, 1);
   cover_put_flags(db, b0, COV_FLAG_TRUE);
   cover_put_flags(db, b1, COV_FLAG_FALSE);
   cover_merge_bin(db, b0, 2);
   cover_merge_bin(db, b1, 1);

   // Lines 12-16: non-statement/non-branch kinds on distinct lines
   cover_obj_t t_item = cover_item_new(db, top_s, COV_ITEM_TOGGLE,
                                       get_loc(12, 3, 12, 12, fref), 2);
   cover_put_flags(db, cover_at(db, t_item, COV_REL_BINS, 0),
                   COV_FLAG_TOGGLE_TO_1 | COV_FLAG_TOGGLE_SIGNAL);
   cover_merge_bin(db, cover_at(db, t_item, COV_REL_BINS, 0), 1);

   cover_obj_t e_item = cover_item_new(db, top_s, COV_ITEM_EXPRESSION,
                                       get_loc(13, 3, 13, 12, fref), 2);
   cover_put_flags(db, cover_at(db, e_item, COV_REL_BINS, 0), COV_FLAG_TRUE);
   cover_merge_bin(db, cover_at(db, e_item, COV_REL_BINS, 0), 1);

   cover_obj_t st_item = cover_item_new(db, top_s, COV_ITEM_STATE,
                                        get_loc(14, 3, 14, 12, fref), 1);
   cover_put_flags(db, cover_at(db, st_item, COV_REL_BINS, 0), COV_FLAG_STATE);
   cover_merge_bin(db, cover_at(db, st_item, COV_REL_BINS, 0), 1);

   cover_obj_t f_item = cover_item_new(db, top_s, COV_ITEM_FUNCTIONAL,
                                       get_loc(15, 3, 15, 12, fref), 1);
   cover_put_u32(db, f_item, COV_ATTR_SOURCE, COV_SRC_PSL_COVER);
   cover_put_ident(db, f_item, COV_ATTR_FUNC_NAME, ident_new("cov_fn"));
   cover_merge_bin(db, cover_at(db, f_item, COV_REL_BINS, 0), 4);

   const int32_t cov_c[5] = { 2, 2, 0, 0, 0 };
   add_assert_item(db, top_s, "WORK.top.ap_test", "ap_test",
                   COV_SRC_SVA_ASSERT, get_loc(16, 3, 16, 12, fref), 1, cov_c);

   FILE *cf = tmpfile();
   ck_assert_ptr_nonnull(cf);
   cover_export_cobertura(db, cf, TESTDIR "/cover");
   char *cob LOCAL = read_stream_str(cf);
   fclose(cf);

   // Only STMT (line 10) and BRANCH (line 11) appear
   ck_assert_ptr_nonnull(strstr(cob, "<line number=\"10\" hits=\"3\" branch=\"false\"/>"));
   ck_assert_ptr_nonnull(strstr(cob, "<line number=\"11\" hits=\"3\" branch=\"true\" "
                                "condition-coverage=\"100 % (2/2)\""));
   ck_assert_ptr_null(strstr(cob, "number=\"12\""));
   ck_assert_ptr_null(strstr(cob, "number=\"13\""));
   ck_assert_ptr_null(strstr(cob, "number=\"14\""));
   ck_assert_ptr_null(strstr(cob, "number=\"15\""));
   ck_assert_ptr_null(strstr(cob, "number=\"16\""));

   // line-rate reflects only the 2 emitted lines; a branch line is hit
   // when its branch is and each taken outcome is a covered branch
   ck_assert_ptr_nonnull(strstr(cob,
      "line-rate=\"1.000000\" branch-rate=\"1.000000\" complexity=\"0.0\" "
      "lines-valid=\"2\" lines-covered=\"2\" "
      "branches-valid=\"2\" branches-covered=\"2\""));

   cover_data_free(db);

   fail_if_errors();
}
END_TEST

Suite *get_cover_tests(void)
{
   Suite *s = suite_create("cover");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_perfile1);
   tcase_add_test(tc, test_toggle1);
   tcase_add_test(tc, test_merge1);
   tcase_add_test(tc, test_merge2);
   tcase_add_test(tc, test_toggle2);
   tcase_add_test(tc, test_spec1);
   tcase_add_test(tc, test_spec2);
   tcase_add_test(tc, test_issue1431);
   tcase_add_test(tc, test_issue1442);
   tcase_add_test(tc, test_issue1567);
   tcase_add_test(tc, test_merge3);
   tcase_add_test(tc, test_merge4);
   tcase_add_test(tc, test_merge5);
   tcase_add_test(tc, test_vlog1);
   tcase_add_test(tc, test_vlog2);
   tcase_add_test(tc, test_assert_ncdb_flush);
   tcase_add_test(tc, test_assert_merge);
   tcase_add_test(tc, test_assert_exclude_fold);
   tcase_add_test(tc, test_assert_report_html);
   tcase_add_test(tc, test_assert_export_xml_json);
   tcase_add_test(tc, test_cobertura_export_kinds);
   suite_add_tcase(s, tc);

   return s;
}
