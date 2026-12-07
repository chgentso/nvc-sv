//
//  Copyright (C) 2022-2024  Nick Gasson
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
#include "common.h"
#include "lib.h"
#include "option.h"
#include "phase.h"
#include "sdf/sdf-annot.h"
#include "sdf/sdf-phase.h"
#include "util.h"
#include "ident.h"
#include "scan.h"
#include "type.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"

#include <math.h>

#define fail_unless_floats_equal(a, b) fail_unless(fabs(a - b) < 0.00001);

START_TEST(test_parse1)
{
   input_from_file(TESTDIR "/sdf/parse1.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse2)
{
   input_from_file(TESTDIR "/sdf/parse2.sdf");

   const error_t expect[] = {
      { 2, "Invalid SDF version: \"FOR_SURE_INVALID_SDF_VERSION\". "
           "SDF version shall contain one of: \"1.0\", \"2.0\", \"2.1\", \"3.0\" or \"4.0\"" },
      { -1, NULL }
   };
   expect_errors(expect);

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   check_expected_errors();
}
END_TEST

START_TEST(test_parse3)
{
   input_from_file(TESTDIR "/sdf/parse3.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse4)
{
   input_from_file(TESTDIR "/sdf/parse4.sdf");

   const error_t expect[] = {
      { 6, "Used hierarchy separator: / but hierarchy separator defined in SDF header is: ." },
      { -1, NULL }
   };
   expect_errors(expect);

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   check_expected_errors();
}
END_TEST

START_TEST(test_parse5)
{
   input_from_file(TESTDIR "/sdf/parse5.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse6)
{
   input_from_file(TESTDIR "/sdf/parse6.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse7)
{
   input_from_file(TESTDIR "/sdf/parse7.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse8)
{
   input_from_file(TESTDIR "/sdf/parse8.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse9)
{
   input_from_file(TESTDIR "/sdf/parse9.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse10)
{
   input_from_file(TESTDIR "/sdf/parse10.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse11)
{
   input_from_file(TESTDIR "/sdf/parse11.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse12)
{
   input_from_file(TESTDIR "/sdf/parse12.sdf");

   const error_t expect[] = {
      //      { 9, "'delval_list' shall have at most 12 'delval' entries" },
      { -1, NULL }
   };
   expect_errors(expect);

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   check_expected_errors();
}
END_TEST

START_TEST(test_parse13)
{
   input_from_file(TESTDIR "/sdf/parse13.sdf");

   const error_t expect[] = {
      { 4, "unexpected ( while parsing delay file, expecting )" },
      // { 7, "Duplicit header item" },
      { -1, NULL }
   };

   expect_errors(expect);

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   check_expected_errors();
}
END_TEST

START_TEST(test_parse14)
{
   input_from_file(TESTDIR "/sdf/parse14.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse15)
{
   input_from_file(TESTDIR "/sdf/parse15.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse16)
{
   input_from_file(TESTDIR "/sdf/parse16.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse17)
{
   input_from_file(TESTDIR "/sdf/parse17.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse18)
{
   input_from_file(TESTDIR "/sdf/parse18.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse19)
{
   input_from_file(TESTDIR "/sdf/parse19.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse20)
{
   input_from_file(TESTDIR "/sdf/parse20.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse21)
{
   input_from_file(TESTDIR "/sdf/parse21.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse22)
{
   input_from_file(TESTDIR "/sdf/parse22.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse23)
{
   input_from_file(TESTDIR "/sdf/parse23.sdf");

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();
}
END_TEST

START_TEST(test_parse24)
{
   input_from_file(TESTDIR "/sdf/parse24.sdf");

   const error_t expect[] = {
      { 8, "'rtripple' shall have at least one number specified"},
      { 12, "'tripple' shall have at least one number specified"},
      { -1, NULL }
   };
   expect_errors(expect);

   sdf_file_t *file = sdf_parse("dummy.sdf", S_F_MIN_MAX_SPEC_ALL);
   ck_assert_ptr_nonnull(file);

   check_expected_errors();
}
END_TEST

static char *read_gold(const char *path)
{
   FILE *f = fopen(path, "r");
   ck_assert_ptr_nonnull(f);

   char *buf = xmalloc(65536);
   const size_t n = fread(buf, 1, 65535, f);
   buf[n] = '\0';
   fclose(f);
   return buf;
}

START_TEST(test_records1)
{
   sdf_annot_t *a = sdf_annot_new();
   ck_assert(sdf_annot_add_records(a, TESTDIR "/sdf/records1.txt"));

   const sdf_inst_t *u1 = sdf_annot_instance(a, ident_new("top.u1"),
                                             NULL, NULL);
   ck_assert_ptr_nonnull(u1);
   ck_assert_int_eq(u1->nrecs, 6);
   ck_assert_int_eq(u1->recs[0].kind, SDF_R_IOPATH);
   ck_assert_int_eq(u1->recs[0].present, 0xfff);
   ck_assert_int_eq(u1->recs[0].dst_bit, -1);
   ck_assert_int_eq(u1->vals[u1->recs[0].vals + SDF_T_0X], 10);
   ck_assert_int_eq(u1->recs[1].flags, SDF_RF_INCREMENT);
   ck_assert_int_eq(u1->recs[1].src_bit, 2);
   ck_assert_int_eq(u1->recs[3].flags, SDF_RF_PERCENT);
   ck_assert_int_eq(u1->recs[4].present, 2);
   ck_assert_ptr_null(sdf_annot_instance(a, ident_new("top.u3"), NULL, NULL));

   const sdf_inst_t *u2 = sdf_annot_instance(a, ident_new("top.u2"),
                                             NULL, NULL);
   ck_assert_ptr_nonnull(u2);
   ck_assert_int_eq(u2->recs[0].kind, SDF_R_NET);
   ck_assert_ptr_eq(u2->recs[0].src_inst, ident_new("top.u1"));
   ck_assert_int_eq(u2->recs[2].target, -1);
   ck_assert_int_eq(u2->recs[5].nvals, 2);
   ck_assert_int_eq(u2->recs[5].present, 2);
   ck_assert_int_eq(u2->recs[3].present, 0xfff);

   text_buf_t *tb = tb_new();
   sdf_annot_dump(a, tb);
   char *gold = read_gold(TESTDIR "/sdf/records1.dump");
   ck_assert_str_eq(tb_get(tb), gold);

   // The dump is itself valid input and dumps the same again
   const char *tmp = "records1.tmp";
   FILE *f = fopen(tmp, "w");
   ck_assert_ptr_nonnull(f);
   fputs(tb_get(tb), f);
   fclose(f);

   sdf_annot_t *b = sdf_annot_new();
   ck_assert(sdf_annot_add_records(b, tmp));
   text_buf_t *tb2 = tb_new();
   sdf_annot_dump(b, tb2);
   ck_assert_str_eq(tb_get(tb2), gold);
   remove(tmp);

   free(gold);
   tb_free(tb);
   tb_free(tb2);
   sdf_annot_free(a);
   sdf_annot_free(b);

   fail_if_errors();
}
END_TEST

START_TEST(test_records2)
{
   const error_t expect[] = {
      { LINE_INVALID, "records2.txt:2: expected 1, 2, 3, 6 or 12 delay "
        "values but have 4" },
      { LINE_INVALID, "records3.txt:2: unknown record type 'X'" },
      { LINE_INVALID, "records4.txt:1: record before the first 'I' line" },
      { LINE_INVALID, "cannot open SDF records file" },
      { -1, NULL }
   };
   expect_errors(expect);

   sdf_annot_t *a = sdf_annot_new();
   ck_assert(!sdf_annot_add_records(a, TESTDIR "/sdf/records2.txt"));
   ck_assert(!sdf_annot_add_records(a, TESTDIR "/sdf/records3.txt"));
   ck_assert(!sdf_annot_add_records(a, TESTDIR "/sdf/records4.txt"));
   ck_assert(!sdf_annot_add_records(a, TESTDIR "/sdf/nonexistent.txt"));
   sdf_annot_free(a);

   check_expected_errors();
}
END_TEST

START_TEST(test_expand)
{
   const int64_t one[] = { 7 };
   int64_t out[SDF_NVALS];
   uint16_t present;

   ck_assert(sdf_expand_delvals(one, 1, 1, out, &present));
   ck_assert_int_eq(present, 0xfff);
   for (int i = 0; i < SDF_NVALS; i++)
      ck_assert_int_eq(out[i], 7);

   // A missing member leaves what depends on it missing
   const int64_t two[] = { 0, 9 };
   ck_assert(sdf_expand_delvals(two, 2, 2, out, &present));
   ck_assert_int_eq(present, (1 << SDF_T_10) | (1 << SDF_T_1Z)
                    | (1 << SDF_T_Z0) | (1 << SDF_T_1X) | (1 << SDF_T_X0));
   ck_assert_int_eq(out[SDF_T_Z0], 9);

   ck_assert(!sdf_expand_delvals(two, 4, 3, out, &present));
}
END_TEST

static void check_store(const char *sdf, sdf_flags_t spec, const char *gold)
{
   input_from_file(sdf);

   sdf_file_t *file = sdf_parse("dummy.sdf", spec);
   ck_assert_ptr_nonnull(file);

   fail_if_errors();

   text_buf_t *tb = tb_new();
   sdf_file_dump(file, tb);

   if (getenv("SDF_UPDATE_GOLD") != NULL) {
      FILE *f = fopen(gold, "w");
      fputs(tb_get(tb), f);
      fclose(f);
   }

   char *expect = read_gold(gold);
   ck_assert_str_eq(tb_get(tb), expect);

   free(expect);
   tb_free(tb);
   sdf_file_free(file);
}

START_TEST(test_store1)
{
   check_store(TESTDIR "/sdf/store1.sdf", S_F_MIN_MAX_SPEC_ALL,
               TESTDIR "/sdf/store1.typ.dump");
   check_store(TESTDIR "/sdf/store1.sdf", S_F_MIN_VALUES,
               TESTDIR "/sdf/store1.min.dump");
   check_store(TESTDIR "/sdf/store1.sdf", S_F_MAX_VALUES,
               TESTDIR "/sdf/store1.max.dump");
}
END_TEST

static vlog_node_t find_module(vlog_node_t *mods, int n, const char *name)
{
   for (int i = 0; i < n; i++) {
      const char *id = istr(vlog_ident2(mods[i]));
      const char *dot = strrchr(id, '.');
      if (strcmp(dot ? dot + 1 : id, name) == 0)
         return mods[i];
   }
   ck_abort_msg("no module %s", name);
}

START_TEST(test_annot1)
{
   input_from_file(TESTDIR "/sdf/annot_cells.v");

   vlog_node_t mods[8];
   int nmods = 0;
   vlog_node_t m;
   while (nmods < 8 && (m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      mods[nmods++] = m;
   }
   fail_if_errors();

   vlog_node_t lut = find_module(mods, nmods, "sdflut");
   vlog_node_t reg = find_module(mods, nmods, "sdfreg");
   vlog_node_t bus = find_module(mods, nmods, "sdfbus");

   sdf_annot_t *a = sdf_annot_new();
   sdf_annot_set_options(a, false, false, "annot1.log");
   ck_assert(sdf_annot_add_file(a, TESTDIR "/sdf/annot1.sdf",
                                ident_new("top"), 1, NULL));

   ck_assert_ptr_null(sdf_annot_instance(a, ident_new("top"), NULL, NULL));
   sdf_annot_instance(a, ident_new("top.u1"), lut, lut);
   sdf_annot_instance(a, ident_new("top.u2"), reg, reg);
   sdf_annot_instance(a, ident_new("top.u3"), lut, lut);
   sdf_annot_instance(a, ident_new("top.b"), bus, bus);
   // u1 is also named as an sdfreg: ignored for the lut
   sdf_annot_finish(a);

   text_buf_t *tb = tb_new();
   sdf_annot_dump(a, tb);

   if (getenv("SDF_UPDATE_GOLD") != NULL) {
      FILE *f = fopen(TESTDIR "/sdf/annot1.dump", "w");
      fputs(tb_get(tb), f);
      fclose(f);
   }

   char *gold = read_gold(TESTDIR "/sdf/annot1.dump");
   ck_assert_str_eq(tb_get(tb), gold);
   free(gold);
   tb_free(tb);
   sdf_annot_free(a);

   FILE *log = fopen("annot1.log", "r");
   ck_assert_ptr_nonnull(log);
   char line[512];
   text_buf_t *lb = tb_new();
   while (fgets(line, sizeof(line), log))
      tb_cat(lb, line);
   fclose(log);

   if (getenv("SDF_UPDATE_GOLD") != NULL) {
      FILE *f = fopen(TESTDIR "/sdf/annot1.log.txt", "w");
      fputs(tb_get(lb), f);
      fclose(f);
   }

   gold = read_gold(TESTDIR "/sdf/annot1.log.txt");
   ck_assert_str_eq(tb_get(lb), gold);
   free(gold);
   tb_free(lb);
   remove("annot1.log");
}
END_TEST

Suite *get_sdf_tests(void)
{
   Suite *s = suite_create("sdf");

   TCase *tc_core = nvc_unit_test();
   tcase_add_test(tc_core, test_parse1);
   tcase_add_test(tc_core, test_parse2);
   tcase_add_test(tc_core, test_parse3);
   tcase_add_test(tc_core, test_parse4);
   tcase_add_test(tc_core, test_parse5);
   tcase_add_test(tc_core, test_parse6);
   tcase_add_test(tc_core, test_parse7);
   tcase_add_test(tc_core, test_parse8);
   tcase_add_test(tc_core, test_parse9);
   tcase_add_test(tc_core, test_parse10);
   tcase_add_test(tc_core, test_parse11);
   tcase_add_test(tc_core, test_parse12);
   tcase_add_test(tc_core, test_parse13);
   tcase_add_test(tc_core, test_parse14);
   tcase_add_test(tc_core, test_parse15);
   tcase_add_test(tc_core, test_parse16);
   tcase_add_test(tc_core, test_parse17);
   tcase_add_test(tc_core, test_parse18);
   tcase_add_test(tc_core, test_parse19);
   tcase_add_test(tc_core, test_parse20);
   tcase_add_test(tc_core, test_parse21);
   tcase_add_test(tc_core, test_parse22);
   tcase_add_test(tc_core, test_parse23);
   tcase_add_test(tc_core, test_parse24);
   tcase_add_test(tc_core, test_store1);
   tcase_add_test(tc_core, test_annot1);
   tcase_add_test(tc_core, test_records1);
   tcase_add_test(tc_core, test_records2);
   tcase_add_test(tc_core, test_expand);
   suite_add_tcase(s, tc_core);

   return s;
}
