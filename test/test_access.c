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
#include "access.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void setup(void)
{
   access_reset();
   unsetenv("NVC_ACCESS");
}

static char *norm(const char *s)
{
   static char buf[256];
   LOCAL_TEXT_BUF tb = tb_new();
   access_normalise(s, tb);
   snprintf(buf, sizeof(buf), "%s", tb_get(tb));
   return buf;
}

START_TEST(test_glob)
{
   ck_assert_str_eq(norm(":Top:DUT:sig"), "top.dut.sig");
   ck_assert_str_eq(norm("top.u_alu.SUM"), "top.u_alu.sum");
   ck_assert_str_eq(norm("..a"), "a");

   ck_assert(access_glob_match("top.dut.*", "top.dut.x"));
   ck_assert(!access_glob_match("top.dut.*", "top.dut.u0.x"));
   ck_assert(access_glob_match("top.dut.**", "top.dut.u0.x"));
   ck_assert(access_glob_match("top.**.x", "top.dut.u0.x"));
   ck_assert(!access_glob_match("top.**.x", "top.dut.u0.y"));
   ck_assert(access_glob_match("**", "a.b.c"));
   ck_assert(access_glob_match("*.x", "top.x"));
   ck_assert(!access_glob_match("*.x", "top.a.x"));
   ck_assert(access_glob_match("top.g[*].s*", "top.g[3].sig"));
   ck_assert(!access_glob_match("top.dut", "top.dut.x"));
   ck_assert(access_glob_match("top.dut.x", "top.dut.x"));
}
END_TEST

START_TEST(test_default)
{
   setup();

   // Reduced visibility (auto) is the default
   const char *why = NULL;
   ck_assert(!access_is_full(&why));
   ck_assert_str_eq(why, "default");
   ck_assert(!access_is_explicit());
   ck_assert_int_eq(access_match_path("a.b", NULL), ACCESS_NONE);

   // Implied full: --load and the like
   setup();
   access_imply_full("--load");
   ck_assert(access_is_full(&why));
   ck_assert_str_eq(why, "--load");

   // An explicit --access wins over an implied full
   setup();
   access_imply_full("--load");
   access_add_option("auto", "--access");
   ck_assert(!access_is_full(&why));
   ck_assert_str_eq(why, "--access");
   ck_assert(access_is_explicit());

   setup();
   access_add_option("auto,full", "--access");
   ck_assert(access_is_full(&why));
   ck_assert_str_eq(why, "--access=full");
}
END_TEST

START_TEST(test_specs)
{
   setup();
   access_add_option("r:Top.DUT.*,rw:top.dut.u0.**,top.x", "--access");

   const char *why = NULL;
   ck_assert_int_eq(access_match_path("top.dut.a", &why), ACCESS_READ);
   ck_assert_str_eq(why, "--access=r:Top.DUT.*");
   ck_assert_int_eq(access_match_path("top.dut.u0.q.r", &why), ACCESS_RW);
   ck_assert_str_eq(why, "--access=rw:top.dut.u0.**");
   ck_assert_int_eq(access_match_path("top.x", NULL), ACCESS_RW);
   ck_assert_int_eq(access_match_path("top.dut.u1.q", NULL), ACCESS_NONE);
   ck_assert(!access_is_full(NULL));

   // A removal undoes the earlier matches only
   setup();
   access_add_option("top.**,-top.dut.*,r:top.dut.b", "--access");
   ck_assert_int_eq(access_match_path("top.y", NULL), ACCESS_RW);
   ck_assert_int_eq(access_match_path("top.dut.a", NULL), ACCESS_NONE);
   ck_assert_int_eq(access_match_path("top.dut.b", NULL), ACCESS_READ);
   ck_assert_int_eq(access_match_path("top.dut.u.c", NULL), ACCESS_RW);
}
END_TEST

START_TEST(test_env)
{
   setup();
   setenv("NVC_ACCESS", "r:top.*", 1);
   const char *why = NULL;
   ck_assert(!access_is_full(&why));
   ck_assert_str_eq(why, "NVC_ACCESS");
   ck_assert_int_eq(access_match_path("top.a", &why), ACCESS_READ);
   ck_assert_str_eq(why, "NVC_ACCESS=r:top.*");

   // The command line wins
   setup();
   setenv("NVC_ACCESS", "full", 1);
   access_add_option("top.a", "--access");
   ck_assert(!access_is_full(NULL));
   ck_assert_int_eq(access_match_path("top.a", NULL), ACCESS_RW);

   unsetenv("NVC_ACCESS");
}
END_TEST

START_TEST(test_file)
{
   setup();

   char tmpl[] = "access_XXXXXX";
   int fd = mkstemp(tmpl);
   ck_assert_int_ge(fd, 0);
   FILE *f = fdopen(fd, "w");
   fprintf(f, "# comment\n\n  r:top.u0.*   # trailing\n:top:u1:**\n"
           "-top.u1.x\n");
   fclose(f);

   access_add_file(tmpl);
   remove(tmpl);

   const char *why = NULL;
   ck_assert_int_eq(access_match_path("top.u0.a", &why), ACCESS_READ);
   ck_assert(strstr(why, ":3=r:top.u0.*") != NULL);
   ck_assert_int_eq(access_match_path("top.u1.g.b", NULL), ACCESS_RW);
   ck_assert_int_eq(access_match_path("top.u1.x", NULL), ACCESS_NONE);
   ck_assert(!access_is_full(NULL));
}
END_TEST

START_TEST(test_wave)
{
   // The waveform dump reads what it writes
   setup();
   ck_assert(!access_has_wave_specs());
   access_imply_wave_glob(NULL, true, "--wave");
   const char *why = NULL;
   ck_assert(access_has_wave_specs());
   ck_assert_int_eq(access_match_path("top.dut.u.x", &why), ACCESS_READ);
   ck_assert_str_eq(why, "--wave");
   ck_assert(!access_is_full(NULL));   // Not full, the dump reads all

   setup();
   access_imply_wave_glob(NULL, true, "--wave");
   access_imply_wave_glob(":top:dut:*", true, "--wave");
   access_imply_wave_glob("*:x", false, "--wave");
   access_add_option("auto", "--access");
   ck_assert(!access_is_full(NULL));
   ck_assert_int_eq(access_match_path("top.dut.u.y", &why), ACCESS_READ);
   ck_assert_str_eq(why, "--wave (include top.dut.**)");
   ck_assert_int_eq(access_match_path("top.dut.u.x", NULL), ACCESS_NONE);
   ck_assert_int_eq(access_match_path("top.y", NULL), ACCESS_NONE);

   // Explicit specifications and the dump are separate groups
   setup();
   access_add_option("top.x,-top.y", "--access");
   ck_assert(access_has_specs());
   ck_assert(!access_has_wave_specs());
   access_imply_wave_glob(NULL, true, "--wave");
   access_imply_wave_glob("*:x", false, "--wave");
   ck_assert(access_has_wave_specs());
   ck_assert_int_eq(access_match_path("top.x", NULL), ACCESS_RW);
   ck_assert_int_eq(access_match_path("top.y", NULL), ACCESS_READ);
   ck_assert_int_eq(access_match_path("a.x", NULL), ACCESS_NONE);

   // --cover reads everything, without activating wave specs
   setup();
   access_imply_read_all("--cover");
   access_add_option("auto", "--access");
   ck_assert(access_has_specs());
   ck_assert(!access_has_wave_specs());
   ck_assert_int_eq(access_match_path("top.y", &why), ACCESS_READ);
   ck_assert_str_eq(why, "--cover");
}
END_TEST

START_TEST(test_report_file)
{
   setup();
   ck_assert_ptr_null(access_report_file());
   access_set_report(NULL);
   ck_assert_str_eq(access_report_file(), "");
   access_set_report("x.txt");
   ck_assert_str_eq(access_report_file(), "x.txt");
   ck_assert_str_eq(access_level_str(ACCESS_NONE), "-");
   ck_assert_str_eq(access_level_str(ACCESS_READ), "r");
   ck_assert_str_eq(access_level_str(ACCESS_RW), "rw");
   setup();
}
END_TEST

Suite *get_access_tests(void)
{
   Suite *s = suite_create("access");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_glob);
   tcase_add_test(tc, test_default);
   tcase_add_test(tc, test_specs);
   tcase_add_test(tc, test_env);
   tcase_add_test(tc, test_file);
   tcase_add_test(tc, test_wave);
   tcase_add_test(tc, test_report_file);
   suite_add_tcase(s, tc);

   return s;
}
