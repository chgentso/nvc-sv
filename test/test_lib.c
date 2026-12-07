//
//  Copyright (C) 2011-2022  Nick Gasson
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
#include "diag.h"
#include "fbuf.h"
#include "ident.h"
#include "lib.h"
#include "object.h"
#include "option.h"
#include "tree.h"
#include "type.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

static lib_t work;
static const char *tmp;

static void setup(void)
{
   tmp = getenv("ORIGINAL_TEMP");
   if (tmp == NULL) {
      tmp = getenv("TEMP");
      if (tmp == NULL)
         tmp = "/tmp";
   }

   char *spec LOCAL = xasprintf("test_lib:%s" DIR_SEP "test_lib", tmp);
   work = lib_new(spec);
   fail_if(work == NULL);
}

static void teardown(void)
{
   if (work) {
      lib_destroy(work);
      lib_free(work);

      work = NULL;
   }
}

static type_t my_int_type(void)
{
   static type_t type = NULL;

   if (type == NULL) {
      tree_t min = tree_new(T_LITERAL);
      tree_set_subkind(min, L_INT);
      tree_set_ival(min, INT64_MIN);

      tree_t max = tree_new(T_LITERAL);
      tree_set_subkind(max, L_INT);
      tree_set_ival(max, INT64_MAX);

      type = type_new(T_INTEGER);
      type_set_ident(type, ident_new("my_int_type"));

      tree_t r = tree_new(T_RANGE);
      tree_set_subkind(r, RANGE_TO);
      tree_set_left(r, min);
      tree_set_right(r, max);
      tree_set_type(r, type);

      type_add_dim(type, r);

      tree_set_type(min, type);
      tree_set_type(max, type);
   }

   return type;
}

static tree_t str_to_agg(const char *p, const char *end)
{
   tree_t t = tree_new(T_AGGREGATE);

   unsigned len = 0;
   while (*p != '\0' && p != end) {
      const char ch[] = { '\'', *p++, '\'', '\0' };

      tree_t ref = tree_new(T_REF);
      tree_set_ident(ref, ident_new(ch));

      tree_t a = tree_new(T_ASSOC);
      tree_set_subkind(a, A_POS);
      tree_set_value(a, ref);

      tree_add_assoc(t, a);

      ++len;
   }

   tree_t left = tree_new(T_LITERAL);
   tree_set_subkind(left, L_INT);
   tree_set_ival(left, 0);

   tree_t right = tree_new(T_LITERAL);
   tree_set_subkind(right, L_INT);
   tree_set_ival(right, len - 1);

   type_t type = type_new(T_ARRAY);
   type_set_ident(type, ident_new("string"));
   type_set_elem(type, my_int_type());
   type_add_index(type, my_int_type());

   tree_t r = tree_new(T_RANGE);
   tree_set_subkind(r, RANGE_DOWNTO);
   tree_set_left(r, left);
   tree_set_right(r, right);

   tree_t cons = tree_new(T_CONSTRAINT);
   tree_set_subkind(cons, C_INDEX);
   tree_add_range(cons, r);

   type_t sub = type_new(T_SUBTYPE);
   type_set_base(sub, type);
   type_set_constraint(sub, cons);

   tree_set_type(t, sub);

   return t;
}

START_TEST(test_lib_new)
{
   fail_if(work == NULL);
}
END_TEST

START_TEST(test_lib_fopen)
{
   FILE *f = lib_fopen(work, "_test", "w");
   fprintf(f, "hello world");
   fclose(f);

   lib_free(work);

   lib_add_search_path(tmp);
   work = lib_find(ident_new("test_lib"));
   fail_if(work == NULL);

   f = lib_fopen(work, "_test", "r");
   fail_if(f == NULL);
   char buf[12];
   fail_if(fgets(buf, sizeof(buf), f) == NULL);

   fail_unless(strcmp(buf, "hello world") == 0);

   fclose(f);
}
END_TEST

START_TEST(test_lib_save)
{
   {
      make_new_arena();

      tree_t ent = tree_new(T_ENTITY);
      tree_set_ident(ent, ident_new("TEST_LIB.name"));

      type_t e = type_new(T_ENUM);
      type_set_ident(e, ident_new("myenum"));
      tree_t a = tree_new(T_ENUM_LIT);
      tree_set_ident(a, ident_new("a"));
      tree_set_type(a, e);
      tree_set_pos(a, 55);
      type_enum_add_literal(e, a);
      tree_t b = tree_new(T_ENUM_LIT);
      tree_set_ident(b, ident_new("b"));
      tree_set_type(b, e);
      type_enum_add_literal(e, b);

      tree_t p1 = tree_new(T_PORT_DECL);
      tree_set_ident(p1, ident_new("foo"));
      tree_set_subkind(p1, PORT_OUT);
      tree_set_type(p1, my_int_type());
      tree_add_port(ent, p1);

      tree_t p2 = tree_new(T_PORT_DECL);
      tree_set_ident(p2, ident_new("bar"));
      tree_set_subkind(p2, PORT_IN);
      tree_set_type(p2, e);
      tree_add_port(ent, p2);

      lib_put(work, ent);

      make_new_arena();

      tree_t ar = tree_new(T_ARCH);
      tree_set_ident(ar, ident_new("TEST_LIB.arch"));
      tree_set_ident2(ar, ident_new("foo"));

      tree_t pr = tree_new(T_PROCESS);
      tree_set_ident(pr, ident_new("proc"));
      tree_add_stmt(ar, pr);

      tree_t v1 = tree_new(T_VAR_DECL);
      tree_set_ident(v1, ident_new("v1"));
      tree_set_type(v1, e);

      tree_t r = tree_new(T_REF);
      tree_set_ident(r, ident_new("v1"));
      tree_set_ref(r, v1);

      tree_t s = tree_new(T_VAR_ASSIGN);
      tree_set_ident(s, ident_new("var_assign"));
      tree_set_target(s, r);
      tree_set_value(s, r);
      tree_add_stmt(pr, s);

      tree_t c = tree_new(T_LITERAL);
      tree_set_subkind(c, L_INT);
      tree_set_ival(c, 53);

      tree_t s2 = tree_new(T_VAR_ASSIGN);
      tree_set_ident(s2, ident_new("var_assign"));
      tree_set_target(s2, r);
      tree_set_value(s2, c);
      tree_add_stmt(pr, s2);

      tree_t s3 = tree_new(T_VAR_ASSIGN);
      tree_set_ident(s3, ident_new("var_assign"));
      tree_set_target(s3, r);
      tree_set_value(s3, str_to_agg("foobar", NULL));
      tree_add_stmt(pr, s3);

      tree_t s4 = tree_new(T_ASSERT);
      tree_set_ident(s4, ident_new("assert"));
      tree_set_value(s4, c);
      tree_set_severity(s4, c);
      tree_set_message(s4, str_to_agg("message", NULL));
      tree_add_stmt(pr, s4);

      lib_put(work, ar);
   }

   lib_save(work);
   lib_free(work);

   lib_add_search_path(tmp);
   work = lib_find(ident_new("test_lib"));
   fail_if(work == NULL);

   {
      tree_t ent = lib_get(work, ident_new("TEST_LIB.name"));
      fail_if(ent == NULL);
      fail_unless(tree_kind(ent) == T_ENTITY);
      fail_unless(tree_ident(ent) == ident_new("TEST_LIB.name"));
      fail_unless(tree_ports(ent) == 2);

      tree_t p1 = tree_port(ent, 0);
      fail_unless(tree_kind(p1) == T_PORT_DECL);
      fail_unless(tree_subkind(p1) == PORT_OUT);
      fail_unless(type_kind(tree_type(p1)) == T_INTEGER);

      tree_t p2 = tree_port(ent, 1);
      fail_unless(tree_kind(p2) == T_PORT_DECL);
      fail_unless(tree_subkind(p2) == PORT_IN);

      type_t e = tree_type(p2);
      fail_unless(type_kind(e) == T_ENUM);
      fail_unless(type_enum_literals(e) == 2);
      tree_t a = type_enum_literal(e, 0);
      fail_unless(tree_kind(a) == T_ENUM_LIT);
      fail_unless(tree_ident(a) == ident_new("a"));
      fail_unless(tree_type(a) == e);
      fail_unless(tree_pos(a) == 55);
      tree_t b = type_enum_literal(e, 1);
      fail_unless(tree_kind(b) == T_ENUM_LIT);
      fail_unless(tree_ident(b) == ident_new("b"));
      fail_unless(tree_type(b) == e);

      tree_t ar = lib_get(work, ident_new("TEST_LIB.arch"));
      fail_if(ar == NULL);
      fail_unless(tree_ident(ar) == ident_new("TEST_LIB.arch"));
      fail_unless(tree_ident2(ar) == ident_new("foo"));

      tree_t pr = tree_stmt(ar, 0);
      fail_unless(tree_kind(pr) == T_PROCESS);
      fail_unless(tree_ident(pr) == ident_new("proc"));

      tree_t s = tree_stmt(pr, 0);
      fail_unless(tree_kind(s) == T_VAR_ASSIGN);

      tree_t r = tree_target(s);
      fail_unless(tree_kind(r) == T_REF);
      fail_unless(tree_value(s) == r);

      tree_t s2 = tree_stmt(pr, 1);
      fail_unless(tree_kind(s2) == T_VAR_ASSIGN);
      fail_unless(tree_target(s2) == r);

      tree_t s3 = tree_stmt(pr, 2);
      fail_unless(tree_kind(s3) == T_VAR_ASSIGN);
      fail_unless(tree_target(s3) == r);
      fail_unless(tree_kind(tree_value(s3)) == T_AGGREGATE);

      tree_t s4 = tree_stmt(pr, 3);
      fail_unless(tree_kind(s4) == T_ASSERT);
      fail_unless(tree_ident(s4) == ident_new("assert"));

      tree_t c = tree_value(s2);
      fail_unless(tree_kind(c) == T_LITERAL);
      fail_unless(tree_subkind(c) == L_INT);
      fail_unless(tree_ival(c) == 53);

      // Type declaration and reference written to different units
      // so two copies of the type declaration will be read back
      // hence can't check for pointer equality here
      fail_unless(type_eq(tree_type(tree_ref(r)), e));
   }
}
END_TEST

START_TEST(test_old_format)
{
   // A design unit analysed by nvc-sv 0.20.x must be rejected with a
   // clean error: from VHDL-2008 on, lowering a protected type instance
   // needs the 'PATH_NAME and 'INSTANCE_NAME flags that older versions
   // did not record at analysis
   const uint32_t digest_0_20 = 0xe68184d1;

   fbuf_t *f = lib_fbuf_open(work, "TEST_LIB.OLDPACK", FBUF_OUT,
                             FBUF_CS_ADLER32);
   fail_if(f == NULL);
   write_u8('T', f);
   write_u32(digest_0_20, f);
   fbuf_put_uint(f, standard());
   write_u8('\0', f);
   fbuf_close(f, NULL);

   const error_t expect[] = {
      { -1, "serialised format digest is e68184d1 expected" },
      { -1, NULL }
   };
   expect_errors(expect);

   (void)lib_get(work, ident_new("TEST_LIB.OLDPACK"));

   fail("expected a fatal error");
}
END_TEST

#if !ASAN_ENABLED
START_TEST(test_arena_grow)
{
   // A new arena commits more memory when it fills up instead of
   // failing at the size given with -M
   const size_t old_size = opt_get_size(OPT_ARENA_SIZE);
   opt_set_size(OPT_ARENA_SIZE, 64 * 1024);

   make_new_arena();

   tree_t ent = tree_new(T_ENTITY);
   tree_set_ident(ent, ident_new("TEST_LIB.big"));

   const int count = 50000;
   for (int i = 0; i < count; i++) {
      tree_t g = tree_new(T_GENERIC_DECL);
      tree_set_ident(g, ident_new("g"));
      tree_set_type(g, my_int_type());
      tree_add_generic(ent, g);
   }

   for (int i = 0; i < count; i += 997)
      ck_assert_ptr_eq(tree_ident(tree_generic(ent, i)), ident_new("g"));

   lib_put(work, ent);
   freeze_global_arena();

   ck_assert_int_eq(tree_generics(ent), count);

   opt_set_size(OPT_ARENA_SIZE, old_size);
}
END_TEST
#endif

static tree_t make_dep_pkg(const char *pkg_name, const char *type_name,
                           uint32_t checksum)
{
   make_new_arena();

   tree_t pkg = tree_new(T_PACKAGE);
   tree_set_ident(pkg, ident_new(pkg_name));

   type_t t = type_new(T_ENUM);
   type_set_ident(t, ident_new(type_name));

   tree_t lit = tree_new(T_ENUM_LIT);
   tree_set_ident(lit, ident_new("L0"));
   tree_set_type(lit, t);
   type_enum_add_literal(t, lit);

   tree_t td = tree_new(T_TYPE_DECL);
   tree_set_ident(td, ident_new(type_name));
   tree_set_type(td, t);
   tree_add_decl(pkg, td);

   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(pkg)), checksum);
   return pkg;
}

static uint32_t write_unit_to_lib(tree_t unit, const char *fname)
{
   fbuf_t *f = lib_fbuf_open(work, fname, FBUF_OUT, FBUF_CS_ADLER32);
   fail_if(f == NULL);

   ident_wr_ctx_t ident_ctx = ident_write_begin(f);
   loc_wr_ctx_t *loc_ctx = loc_write_begin(f);
   object_write(tree_to_object(unit), f, ident_ctx, loc_ctx);
   loc_write_end(loc_ctx);
   ident_write_end(ident_ctx);

   uint32_t checksum = 0;
   fbuf_close(f, &checksum);
   return checksum;
}

START_TEST(test_deterministic_write)
{
   // Build 1: PA then PB, dependencies discovered in order [PA, PB]
   tree_t pa1 = make_dep_pkg("TEST_LIB.PA", "ta", 0x11111111);
   tree_t pb1 = make_dep_pkg("TEST_LIB.PB", "tb", 0x22222222);

   make_new_arena();
   tree_t u1 = tree_new(T_PACKAGE);
   tree_set_ident(u1, ident_new("TEST_LIB.U"));

   tree_t v1a = tree_new(T_VAR_DECL);
   tree_set_ident(v1a, ident_new("va"));
   tree_set_type(v1a, tree_type(tree_decl(pa1, 0)));

   tree_t v1b = tree_new(T_VAR_DECL);
   tree_set_ident(v1b, ident_new("vb"));
   tree_set_type(v1b, tree_type(tree_decl(pb1, 0)));

   tree_add_decl(u1, v1a);
   tree_add_decl(u1, v1b);
   freeze_global_arena();

   const uint32_t cs1 = write_unit_to_lib(u1, "U1");

   // Build 2: shift runtime arena keys with dummy arenas, create PB before
   // PA, and trigger dependency barrier in reverse order [PB, PA]
   (void)make_dep_pkg("TEST_LIB.DUMMY1", "td1", 0x33333333);
   (void)make_dep_pkg("TEST_LIB.DUMMY2", "td2", 0x44444444);
   tree_t pb2 = make_dep_pkg("TEST_LIB.PB", "tb", 0x22222222);
   tree_t pa2 = make_dep_pkg("TEST_LIB.PA", "ta", 0x11111111);

   make_new_arena();
   tree_t u2 = tree_new(T_PACKAGE);
   tree_set_ident(u2, ident_new("TEST_LIB.U"));

   tree_t v2a = tree_new(T_VAR_DECL);
   tree_set_ident(v2a, ident_new("va"));

   tree_t v2b = tree_new(T_VAR_DECL);
   tree_set_ident(v2b, ident_new("vb"));

   tree_set_type(v2b, tree_type(tree_decl(pb2, 0)));
   tree_set_type(v2a, tree_type(tree_decl(pa2, 0)));

   tree_add_decl(u2, v2a);
   tree_add_decl(u2, v2b);
   freeze_global_arena();

   const uint32_t cs2 = write_unit_to_lib(u2, "U2");

   ck_assert_uint_eq(cs1, cs2);

   FILE *f1 = lib_fopen(work, "U1", "rb");
   FILE *f2 = lib_fopen(work, "U2", "rb");
   fail_if(f1 == NULL || f2 == NULL);

   uint8_t buf1[4096], buf2[4096];
   const size_t n1 = fread(buf1, 1, sizeof(buf1), f1);
   const size_t n2 = fread(buf2, 1, sizeof(buf2), f2);
   ck_assert(feof(f1) && feof(f2));
   ck_assert_uint_eq(n1, n2);
   ck_assert_int_eq(memcmp(buf1, buf2, n1), 0);

   fclose(f1);
   fclose(f2);

   // Round-trip read back the canonicalized file
   fbuf_t *rf = lib_fbuf_open(work, "U2", FBUF_IN, FBUF_CS_ADLER32);
   fail_if(rf == NULL);
   ident_rd_ctx_t ident_ctx = ident_read_begin(rf);
   loc_rd_ctx_t *loc_ctx = loc_read_begin(rf);
   object_t *robj = object_read(rf, NULL, ident_ctx, loc_ctx);
   loc_read_end(loc_ctx);
   ident_read_end(ident_ctx);
   fbuf_close(rf, NULL);

   tree_t ru = tree_from_object(robj);
   fail_if(ru == NULL);
   ck_assert_ptr_eq(tree_ident(ru), ident_new("TEST_LIB.U"));
   ck_assert_uint_eq(tree_decls(ru), 2);
}
END_TEST

START_TEST(test_negative_lookup_cache)
{
   ident_t name = ident_new("TEST_LIB.LATE_UNIT");

   // First and second lookups miss and populate the negative cache
   ck_assert_ptr_eq(lib_get(work, name), NULL);
   ck_assert_ptr_eq(lib_get(work, name), NULL);
   ck_assert_uint_eq(lib_get_mtime(work, name), 0);

   // Switching work to another library must not share negative entries
   char *spec2 LOCAL = xasprintf("test_lib2:%s" DIR_SEP "test_lib2", tmp);
   lib_t work2 = lib_new(spec2);
   fail_if(work2 == NULL);
   lib_set_work(work2);

   ident_t name2 = ident_new("TEST_LIB2.LATE_UNIT");
   ck_assert_ptr_eq(lib_get(work2, name2), NULL);

   make_new_arena();
   tree_t ent2 = tree_new(T_ENTITY);
   tree_set_ident(ent2, name2);
   lib_put(work2, ent2);
   ck_assert_ptr_eq(lib_get(work2, name2), ent2);

   // Original library still has its negative entry until populated
   lib_set_work(work);
   ck_assert_ptr_eq(lib_get(work, name), NULL);

   // Putting a unit under that name must replace the negative entry
   make_new_arena();
   tree_t ent = tree_new(T_ENTITY);
   tree_set_ident(ent, name);
   lib_put(work, ent);

   ck_assert_ptr_eq(lib_get(work, name), ent);
   ck_assert_uint_ne(lib_get_mtime(work, name), 0);

   // A library found later on a newly added -L search path must be discoverable
   char *sp_dir LOCAL = xasprintf("%s" DIR_SEP "test_lib_sp", tmp);
   make_dir("%s", sp_dir);
   char *sp_spec LOCAL = xasprintf("late_lib:%s" DIR_SEP "late_lib", sp_dir);
   lib_t late = lib_new(sp_spec);
   fail_if(late == NULL);

   ident_t lname = ident_new("LATE_LIB.LATE_ENT");
   make_new_arena();
   tree_t lent = tree_new(T_ENTITY);
   tree_set_ident(lent, lname);
   lib_put(late, lent);
   lib_save(late);
   lib_free(late);

   // Not on search path yet -> lib_find misses
   ck_assert_ptr_eq(lib_find(ident_new("LATE_LIB")), NULL);

   // Adding search path makes it discoverable and unit readable
   lib_add_search_path(sp_dir);
   lib_t found = lib_find(ident_new("LATE_LIB"));
   fail_if(found == NULL);
   fail_if(lib_get(found, lname) == NULL);

   lib_destroy(found);
   lib_free(found);
   remove(sp_dir);

   lib_set_work(NULL);
   lib_destroy(work2);
   lib_free(work2);
}
END_TEST

Suite *get_lib_tests(void)
{
   Suite *s = suite_create("lib");

   TCase *tc_core = nvc_unit_test();
   tcase_add_checked_fixture(tc_core, setup, teardown);
   tcase_add_test(tc_core, test_lib_new);
   tcase_add_test(tc_core, test_lib_fopen);
   tcase_add_test(tc_core, test_lib_save);
   tcase_add_exit_test(tc_core, test_old_format, 1);
#if !ASAN_ENABLED
   tcase_add_test(tc_core, test_arena_grow);
#endif
   tcase_add_test(tc_core, test_deterministic_write);
   tcase_add_test(tc_core, test_negative_lookup_cache);
   suite_add_tcase(s, tc_core);

   return s;
}
