//
//  Copyright (C) 2021-2025  Nick Gasson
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
#include "ident.h"
#include "jit/jit-cache.h"
#include "jit/jit-ffi.h"
#include "jit/jit-layout.h"
#include "jit/jit-priv.h"
#include "jit/jit.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "mask.h"
#include "object.h"
#include "option.h"
#include "phase.h"
#include "scan.h"
#include "thread.h"
#include "type.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <inttypes.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef __MINGW32__
#include <sys/wait.h>
#endif

#define REG(r) ((jit_value_t){ .kind = JIT_VALUE_REG, .reg = (r) })
#define CONST(i) ((jit_value_t){ .kind = JIT_VALUE_INT64, .int64 = (i) })
#define LABEL(l) ((jit_value_t){ .kind = JIT_VALUE_LABEL, .label = (l) })
#define ADDR(r, d) \
   ((jit_value_t){ .kind = JIT_ADDR_REG, .reg = (r), .disp = (d) })

static jit_handle_t compile_for_test(jit_t *j, const char *name)
{
   return jit_lazy_compile(j, ident_new(name));
}

static inline int64_t extend_value(jit_value_t value)
{
   switch (value.kind) {
   case JIT_VALUE_LABEL: return value.label;
   case JIT_VALUE_HANDLE: return value.handle;
   case JIT_VALUE_REG: return value.reg;
   case JIT_ADDR_REG: return (int64_t)value.reg << 32 | value.disp;
   default: return value.int64;
   }
}

static void check_nullary(jit_func_t *f, int nth, jit_op_t expect)
{
   jit_ir_t *ir = &(f->irbuf[nth]);
   if (ir->op == expect)
      return;

   jit_dump_with_mark(f, nth);

   if (ir->op != expect)
      ck_abort_msg("expected op %s but have %s", jit_op_name(expect),
                   jit_op_name(ir->op));
}

static void check_unary(jit_func_t *f, int nth, jit_op_t expect,
                        jit_value_t arg1)
{
   jit_ir_t *ir = &(f->irbuf[nth]);
   if (ir->op == expect && ir->arg1.kind == arg1.kind
       && extend_value(ir->arg1) == extend_value(arg1))
      return;

   jit_dump_with_mark(f, nth);

   if (ir->op != expect)
      ck_abort_msg("expected op %s but have %s", jit_op_name(expect),
                   jit_op_name(ir->op));
   else if (ir->arg1.kind != arg1.kind)
      ck_abort_msg("expected arg1 kind %d but have %d", arg1.kind,
                   ir->arg1.kind);
   else
      ck_abort_msg("expected arg1 value %"PRIi64" but have %"PRIi64,
                   extend_value(arg1), extend_value(ir->arg1));
}

static void check_binary(jit_func_t *f, int nth, jit_op_t expect,
                         jit_value_t arg1, jit_value_t arg2)
{
   jit_ir_t *ir = &(f->irbuf[nth]);
   if (ir->op == expect && ir->arg1.kind == arg1.kind
       && extend_value(ir->arg1) == extend_value(arg1)
       && ir->arg2.kind == arg2.kind
       && extend_value(ir->arg2) == extend_value(arg2))
      return;

   jit_dump_with_mark(f, nth);

   if (ir->op != expect)
      ck_abort_msg("expected op %s but have %s", jit_op_name(expect),
                   jit_op_name(ir->op));
   else if (ir->arg1.kind != arg1.kind)
      ck_abort_msg("expected arg1 kind %d but have %d", arg1.kind,
                   ir->arg1.kind);
   else if (ir->arg1.int64 != arg1.int64)
      ck_abort_msg("expected arg1 value %"PRIi64" but have %"PRIi64,
                   extend_value(arg1), extend_value(ir->arg1));
   else if (ir->arg2.kind != arg2.kind)
      ck_abort_msg("expected arg2 kind %d but have %d", arg2.kind,
                   ir->arg2.kind);
   else
      ck_abort_msg("expected arg2 value %"PRIi64" but have %"PRIi64,
                   extend_value(arg2), extend_value(ir->arg2));
}

START_TEST(test_add1)
{
   input_from_file(TESTDIR "/jit/add1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.ADD1(I)I");
   ck_assert_int_eq(jit_call(j, fn1, NULL, 5).integer, 6);
   ck_assert_int_eq(jit_call(j, fn1, NULL, INT32_C(-5)).integer, -4);

   jit_handle_t fn2 = compile_for_test(j, "WORK.PACK.ADD1(R)R");
   ck_assert_double_eq_tol(jit_call(j, fn2, NULL, 5.0).real, 6.0, 0.001);

   jit_free(j);

   fail_if_errors();
}
END_TEST

START_TEST(test_fact)
{
   input_from_file(TESTDIR "/jit/fact.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.FACT(I)I");
   ck_assert_int_eq(jit_call(j, fn1, NULL, 5).integer, 120);
   ck_assert_int_eq(jit_call(j, fn1, NULL, 8).integer, 40320);

   jit_handle_t fn2 = compile_for_test(j, "WORK.PACK.FACT_RECUR(I)I");
   ck_assert_int_eq(jit_call(j, fn2, NULL, 5).integer, 120);
   ck_assert_int_eq(jit_call(j, fn2, NULL, 8).integer, 40320);

   jit_free(j);
}
END_TEST

START_TEST(test_sum)
{
   input_from_file(TESTDIR "/jit/sum.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   int32_t data[] = { 1, 2, 3, 4, 5 };

   jit_handle_t fn1 =
      compile_for_test(j, "WORK.SUMPKG.GET_LEFT(22WORK.SUMPKG.INT_VECTOR)I");
   ck_assert_int_eq(jit_call(j, fn1, NULL, data, 1, 5).integer, 1);
   ck_assert_int_eq(jit_call(j, fn1, NULL, data, -5, 4).integer, -5);

   jit_handle_t fn2 =
      compile_for_test(j, "WORK.SUMPKG.GET_RIGHT(22WORK.SUMPKG.INT_VECTOR)I");
   ck_assert_int_eq(jit_call(j, fn2, NULL, data, 1, 5).integer, 5);
   ck_assert_int_eq(jit_call(j, fn2, NULL, data, -5, 0).integer, -6);
   ck_assert_int_eq(jit_call(j, fn2, NULL, data, -5, 2).integer, -4);

   jit_handle_t fn3 =
      compile_for_test(j, "WORK.SUMPKG.GET_LENGTH(22WORK.SUMPKG.INT_VECTOR)I");
   ck_assert_int_eq(jit_call(j, fn3, NULL, data, 1, 5).integer, 5);
   ck_assert_int_eq(jit_call(j, fn3, NULL, data, -5, 0).integer, 0);
   ck_assert_int_eq(jit_call(j, fn3, NULL, data, -5, 2).integer, 2);
   ck_assert_int_eq(jit_call(j, fn3, NULL, data, -5, -2).integer, 1);

   jit_handle_t fn4 =
      compile_for_test(j, "WORK.SUMPKG.SUM(22WORK.SUMPKG.INT_VECTOR)I");
   ck_assert_int_eq(jit_call(j, fn4, NULL, data, 1, 5).integer, 15);
   ck_assert_int_eq(jit_call(j, fn4, NULL, data, 5, -6).integer, 15);
   ck_assert_int_eq(jit_call(j, fn4, NULL, data, 1, 2).integer, 3);
   ck_assert_int_eq(jit_call(j, fn4, NULL, data, 100, 2).integer, 3);
   ck_assert_int_eq(jit_call(j, fn4, NULL, data, -10, 2).integer, 3);
   ck_assert_int_eq(jit_call(j, fn4, NULL, data, 1, 0).integer, 0);

   jit_free(j);

   fail_if_errors();
}
END_TEST

START_TEST(test_context1)
{
   input_from_file(TESTDIR "/jit/context1.vhd");

   const error_t expect[] = {
      { 16, "index 55 outside of NATURAL range 1 to 5" },
      { 16, "index -1 outside of NATURAL range 1 to 5" },
      { 22, "index -1 outside of NATURAL range 1 to 5" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));

   void *ctx = jit_link(j, handle);
   fail_if(ctx == NULL);

   int32_t *c1 = jit_get_frame_var(j, handle, ctx, ident_new("C1"));
   ck_assert_int_eq(*c1, 42);

   jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
   ck_assert_int_eq(jit_call(j, fn1, ctx, 1).integer, 10);
   ck_assert_int_eq(jit_call(j, fn1, ctx, 2).integer, 20);

   jit_scalar_t result;
   fail_if(jit_try_call(j, fn1, &result, NULL, 55));
   fail_if(jit_try_call(j, fn1, &result, NULL, -1));

   jit_handle_t fn2 =
      compile_for_test(j, "WORK.PACK.NESTED_GET_ELT(N)I");
   ck_assert_int_eq(jit_call(j, fn2, ctx, 1).integer, 10);
   ck_assert_int_eq(jit_call(j, fn2, ctx, 5).integer, 50);
   fail_if(jit_try_call(j, fn2, &result, NULL, -1));

   int x;
   jit_handle_t fn3 = compile_for_test(j, "WORK.PACK.READ_ELT(NI)");
   fail_unless(jit_try_call(j, fn3, &result, NULL, ctx, 1, &x));
   ck_assert_int_eq(x, 10);
   fail_unless(jit_try_call(j, fn3, &result, NULL, ctx, 5, &x));
   ck_assert_int_eq(x, 50);

   jit_free(j);

   check_expected_errors();
}
END_TEST

START_TEST(test_record1)
{
   input_from_file(TESTDIR "/jit/record1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY, T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t pack1_handle = jit_lazy_compile(j, ident_new("WORK.PACK1"));
   jit_handle_t pack2_handle = jit_lazy_compile(j, ident_new("WORK.PACK2"));

   eval_frame_t *pack1 = jit_link(j, pack1_handle);
   fail_if(pack1 == NULL);

   eval_frame_t *pack2 = jit_link(j, pack2_handle);
   fail_if(pack2 == NULL);

   jit_handle_t fn = compile_for_test(j, "WORK.PACK2.SUM_FIELDS()I");
   ck_assert_int_eq(jit_call(j, fn, pack2).integer, 6);

   jit_free(j);
}
END_TEST

START_TEST(test_record2)
{
   input_from_file(TESTDIR "/jit/record2.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY, T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t pack3_handle = jit_lazy_compile(j, ident_new("WORK.PACK3"));
   jit_handle_t pack4_handle = jit_lazy_compile(j, ident_new("WORK.PACK4"));

   eval_frame_t *pack3 = jit_link(j, pack3_handle);
   fail_if(pack3 == NULL);

   eval_frame_t *pack4 = jit_link(j, pack4_handle);
   fail_if(pack4 == NULL);

   jit_handle_t fn = compile_for_test(j, "WORK.PACK4.SUM_FIELDS()I");
   ck_assert_int_eq(jit_call(j, fn, pack4).integer, 21);

   jit_free(j);
}
END_TEST

START_TEST(test_record3)
{
   input_from_file(TESTDIR "/jit/record3.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY, T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t pack5_handle = jit_lazy_compile(j, ident_new("WORK.PACK5"));
   jit_handle_t pack6_handle = jit_lazy_compile(j, ident_new("WORK.PACK6"));

   eval_frame_t *pack5 = jit_link(j, pack5_handle);
   fail_if(pack5 == NULL);

   eval_frame_t *pack6 = jit_link(j, pack6_handle);
   fail_if(pack6 == NULL);

   jit_handle_t fn = compile_for_test(j, "WORK.PACK6.SUM_FIELDS()I");
   ck_assert_int_eq(jit_call(j, fn, pack6).integer, 55);

   jit_free(j);
}
END_TEST

DLLEXPORT
void _nvc_ieee_warnings(jit_scalar_t *args)
{
   args[0].integer = IEEE_WARNINGS_ON;
}

START_TEST(test_ieee_warnings)
{
   input_from_file(TESTDIR "/jit/ieeewarn.vhd");

   // This should not fold the call to IEEE_WARNINGS
   tree_t top = run_elab();
   tree_t b = tree_stmt(top, 0);

   fail_unless(tree_decls(b) == 2);
   tree_t d1 = tree_decl(b, 1);
   fail_unless(tree_kind(d1) == T_CONST_DECL);
   fail_unless(tree_ident(d1) == ident_new("E"));
   fail_unless(tree_kind(tree_value(d1)) == T_REF);

   jit_t *j = get_jit();

   jit_handle_t handle = jit_compile(j, ident_new("WORK.IEEEWARN"));

   void *pkg = jit_link(j, handle);
   fail_if(pkg == NULL);

   uint8_t *p = jit_get_frame_var(j, handle, pkg, ident_new("ENABLED"));
   ck_assert_int_eq(*p, 1);
}
END_TEST

START_TEST(test_overflow)
{
   input_from_file(TESTDIR "/jit/overflow.vhd");

   const error_t expect[] = {
      { 18, "result of 2147483647 + 1 cannot be represented as INTEGER" },
      { 18, "result of 2147483647 + 2147483647 cannot be represented as " },
      { 23, "result of -2147483648 - 53 cannot be represented as INTEGER" },
      { 28, "result of -1942444142 * 128910 cannot be represented as INTEGER" },
      { 33, "result of 5 ** 60 cannot be represented as INTEGER" },
      { 38, "value 383 outside of UINT8 range 0 to 255" },
      { 43, "value -1 outside of UINT8 range 0 to 255" },
      { 48, "value 510 outside of UINT8 range 0 to 255" },
      { 53, "result of 15 ** 26 cannot be represented as UINT8" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t add = compile_for_test(j, "WORK.OVERFLOW.ADD(II)I");
   jit_handle_t sub = compile_for_test(j, "WORK.OVERFLOW.SUB(II)I");
   jit_handle_t mul = compile_for_test(j, "WORK.OVERFLOW.MUL(II)I");
   jit_handle_t exp = compile_for_test(j, "WORK.OVERFLOW.EXP(II)I");

   jit_scalar_t result;
   fail_if(jit_try_call(j, add, &result, NULL, INT32_MAX, 1));
   fail_if(jit_try_call(j, add, &result, NULL, INT32_MAX, INT32_MAX));
   fail_if(jit_try_call(j, sub, &result, NULL, INT32_MIN, 53));
   fail_if(jit_try_call(j, mul, &result, NULL, 2352523154, 128910));
   fail_if(jit_try_call(j, exp, &result, NULL, 5, 60));

#define UINT8 "19WORK.OVERFLOW.UINT8"
   jit_handle_t addu =
      compile_for_test(j, "WORK.OVERFLOW.ADD(" UINT8 UINT8 ")" UINT8);
   jit_handle_t subu =
      compile_for_test(j, "WORK.OVERFLOW.SUB(" UINT8 UINT8 ")" UINT8);
   jit_handle_t mulu =
      compile_for_test(j, "WORK.OVERFLOW.MUL(" UINT8 UINT8 ")" UINT8);
   jit_handle_t expu =
      compile_for_test(j, "WORK.OVERFLOW.EXP(" UINT8 "I)" UINT8);
#undef UINT8

   ck_assert_int_eq(jit_call(j, addu, NULL, 5, 6).integer, 11);
   ck_assert_int_eq(jit_call(j, addu, NULL, 127, 1).integer, 128);
   fail_if(jit_try_call(j, addu, &result, NULL, 255, 128));

   ck_assert_int_eq(jit_call(j, subu, NULL, 255, 4).integer, 251);
   ck_assert_int_eq(jit_call(j, subu, NULL, 1, 1).integer, 0);
   fail_if(jit_try_call(j, subu, &result, NULL, 2, 3));

   ck_assert_int_eq(jit_call(j, mulu, NULL, 127, 2).integer, 254);
   fail_if(jit_try_call(j, mulu, &result, NULL, 255, 2));

   ck_assert_int_eq(jit_call(j, expu, NULL, 3, 3).integer, 27);
   fail_if(jit_try_call(j, expu, &result, NULL, 15, 26));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_record4)
{
   input_from_file(TESTDIR "/jit/record4.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t func1 = compile_for_test(j, "WORK.PACK5.FUNC1(I)I");
   jit_handle_t func2 = compile_for_test(j, "WORK.PACK5.FUNC2(I)I");
   jit_handle_t func3 = compile_for_test(j, "WORK.PACK5.FUNC3(I)I");
   jit_handle_t func4 = compile_for_test(j, "WORK.PACK5.FUNC4(I)I");

   ck_assert_int_eq(jit_call(j, func1, NULL, 5).integer, 40);
   ck_assert_int_eq(jit_call(j, func1, NULL, 2).integer, 7);
   ck_assert_int_eq(jit_call(j, func1, NULL, 0).integer, 0);
   ck_assert_int_eq(jit_call(j, func2, NULL, 5).integer, 40);
   ck_assert_int_eq(jit_call(j, func2, NULL, 2).integer, 7);
   ck_assert_int_eq(jit_call(j, func2, NULL, 0).integer, 0);
   ck_assert_int_eq(jit_call(j, func3, NULL, 2).integer, 6);
   ck_assert_int_eq(jit_call(j, func4, NULL, 3).integer, 27);

   jit_free(j);
   fail_if_errors();
}
END_TEST

START_TEST(test_access1)
{
   input_from_file(TESTDIR "/jit/access1.vhd");

   const error_t expect[] = {
      { 16, "null access dereference" },
      { 44, "out of memory attempting to allocate 1032 byte " },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   int32_t *p LOCAL = xmalloc_array(2, sizeof(int32_t));
   p[0] = 42;
   p[1] = 0xdeadbeef;

   jit_handle_t deref =
      compile_for_test(j, "WORK.ACCESS1.DEREF(20WORK.ACCESS1.INT_PTRI)");
   jit_call(j, deref, NULL, NULL, p, p + 1);
   ck_assert_int_eq(p[1], 42);

   jit_scalar_t result;
   fail_if(jit_try_call(j, deref, &result, NULL, NULL, NULL, p + 1));
   ck_assert_int_eq(p[1], 42);

   jit_handle_t test1 =
      compile_for_test(j, "WORK.ACCESS1.TEST1(20WORK.ACCESS1.INT_PTR)");
   jit_call(j, test1, NULL, NULL, p);
   ck_assert_int_eq(p[1], 0);

   jit_handle_t oom = compile_for_test(j, "WORK.ACCESS1.OOM");
   fail_if(jit_try_call(j, oom, &result, NULL, NULL));

   jit_handle_t gc_a_lot = compile_for_test(j, "WORK.ACCESS1.GC_A_LOT");
   fail_unless(jit_try_call(j, gc_a_lot, &result, NULL, NULL));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_array1)
{
   input_from_file(TESTDIR "/jit/array1.vhd");

   const error_t expect[] = {
      { 14, "value length 2 does not match variable A length 3" },
      { 40, "" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   int32_t a0[3] = {};
   int32_t a1[3] = { 1, 2, 3 };

   jit_handle_t assign = compile_for_test(j,
      "WORK.ARRAY1.ASSIGN(14WORK.ARRAY1.IV14WORK.ARRAY1.IV)");
   jit_call(j, assign, NULL, NULL, a0, 1, 3, a1, 1, 3);
   ck_assert_mem_eq(a0, a1, sizeof(a0));
   a1[0] = 44;
   jit_call(j, assign, NULL, NULL, a0, 1, 3, a1, -4, 3);
   ck_assert_mem_eq(a0, a1, sizeof(a0));

   a1[0] = 99;
   jit_scalar_t result;
   fail_if(jit_try_call(j, assign, &result, NULL, NULL, a0, 1, 3, a1, 1, 2));
   ck_assert_mem_ne(a0, a1, sizeof(a0));

   jit_handle_t get_ints =
      compile_for_test(j, "WORK.ARRAY1.GET_INTS(II)14WORK.ARRAY1.IV");
   fail_unless(jit_try_call(j, get_ints, &result, NULL, 5, -1));
   ck_assert_ptr_nonnull(result.pointer);

   int32_t *vals = result.pointer;
   ck_assert_ptr_nonnull(vals);
   ck_assert_int_eq(vals[0], -1);
   ck_assert_int_eq(vals[1], 0);
   ck_assert_int_eq(vals[2], 1);
   ck_assert_int_eq(vals[3], 2);
   ck_assert_int_eq(vals[4], 3);

   jit_handle_t issue94 = compile_for_test(j, "WORK.ARRAY1.ISSUE94(II)Q");
   fail_unless(jit_try_call(j, issue94, &result, NULL, 4, 4));
   ck_assert_ptr_nonnull(result.pointer);

   unsigned char *bits = result.pointer;
   ck_assert_ptr_nonnull(bits);
   ck_assert_int_eq(bits[0], 1);
   ck_assert_int_eq(bits[1], 1);
   ck_assert_int_eq(bits[2], 1);
   ck_assert_int_eq(bits[3], 1);

   jit_handle_t test2 = compile_for_test(j, "WORK.ARRAY1.TEST2(S)");
   fail_unless(jit_try_call(j, test2, &result, NULL, NULL, NULL, 1, 0));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_relop1)
{
   input_from_file(TESTDIR "/jit/relop1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

#define UINT8 "17WORK.RELOP1.UINT8"
   jit_handle_t cmpless =
      compile_for_test(j, "WORK.RELOP1.CMPLESS(" UINT8 UINT8 ")B");
#undef UINT8

   ck_assert_int_eq(jit_call(j, cmpless, NULL, 5, 6).integer, 1);
   ck_assert_int_eq(jit_call(j, cmpless, NULL, 127, 128).integer, 1);
   ck_assert_int_eq(jit_call(j, cmpless, NULL, 200, 255).integer, 1);

   jit_handle_t fcmpless = compile_for_test(j, "WORK.RELOP1.CMPLESS(RR)B");
   ck_assert_int_eq(jit_call(j, fcmpless, NULL, 5.0, 6.0).integer, 1);
   ck_assert_int_eq(jit_call(j, fcmpless, NULL, -5.0, -6.0).integer, 0);
   ck_assert_int_eq(jit_call(j, fcmpless, NULL, 0.001, 0.2).integer, 1);

   jit_free(j);
   fail_if_errors();
}
END_TEST

START_TEST(test_proc1)
{
   input_from_file(TESTDIR "/jit/proc1.vhd");

   const error_t expect[] = {
      { 48, "cannot wait inside function call" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY,
                            T_PACKAGE, T_PACK_BODY,
                            T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t add2 = compile_for_test(j, "WORK.PROC1_PACK2.ADD2(I)I");

   ck_assert_int_eq(jit_call(j, add2, NULL, 5).integer, 7);

   jit_scalar_t result;
   fail_if(jit_try_call(j, add2, &result, NULL, 10));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_unreachable)
{
   input_from_file(TESTDIR "/jit/unreachable.vhd");

   const error_t expect[] = {
      {  6, "function FUNC did not return a value" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t func = compile_for_test(j, "WORK.UNREACHABLE.FUNC(I)I");

   ck_assert_int_eq(jit_call(j, func, NULL, 5).integer, 10);

   jit_scalar_t result;
   fail_if(jit_try_call(j, func, &result, NULL, -1));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_arith1)
{
   input_from_file(TESTDIR "/jit/arith1.vhd");

   const error_t expect[] = {
      { 25, "division by zero" },
      { 35, "value inf outside of REAL range" },
      { 45, "negative exponent -1 only allowed for floating-point types" },
      { 50, "result of -(-2147483648) cannot be represented as INTEGER" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_scalar_t result;

   jit_handle_t divii = compile_for_test(j, "WORK.ARITH1.DIV(II)I");
   ck_assert_int_eq(jit_call(j, divii, NULL, 4, 2).integer, 2);
   ck_assert_int_eq(jit_call(j, divii, NULL, 5, 2).integer, 2);
   ck_assert_int_eq(jit_call(j, divii, NULL, -5, -2).integer, 2);
   ck_assert_int_eq(jit_call(j, divii, NULL, -5, -1).integer, 5);
   fail_if(jit_try_call(j, divii, &result, NULL, 1, 0));

   jit_handle_t divrr = compile_for_test(j, "WORK.ARITH1.DIV(RR)R");
   ck_assert_double_eq(jit_call(j, divrr, NULL, 4.0, 2.0).real, 2.0);
   ck_assert_double_eq(jit_call(j, divrr, NULL, 4.0, 0.5).real, 8.0);

   jit_handle_t divir = compile_for_test(j, "WORK.ARITH1.DIV(IR)R");
   ck_assert_double_eq(jit_call(j, divir, NULL, 4, 2.0).real, 2.0);
   fail_if(jit_try_call(j, divir, &result, NULL, 4, 0.0));

   jit_handle_t expr = compile_for_test(j, "WORK.ARITH1.EXP(RI)R");
   ck_assert_double_eq(jit_call(j, expr, NULL, 2.0, 4).real, 16.0);
   ck_assert_double_eq(jit_call(j, expr, NULL, 2.0, -1).real, 0.5);

   jit_handle_t expi = compile_for_test(j, "WORK.ARITH1.EXP(II)I");
   ck_assert_int_eq(jit_call(j, expi, NULL, 2, 4).integer, 16);
   fail_if(jit_try_call(j, expi, &result, NULL, 2, -1));

   jit_handle_t negi = compile_for_test(j, "WORK.ARITH1.NEG(I)I");
   ck_assert_int_eq(jit_call(j, negi, NULL, 2).integer, -2);
   ck_assert_int_eq(jit_call(j, negi, NULL, -124).integer, 124);
   fail_if(jit_try_call(j, negi, &result, NULL, INT32_MIN));

   jit_handle_t negr = compile_for_test(j, "WORK.ARITH1.NEG(R)R");
   ck_assert_double_eq(jit_call(j, negr, NULL, 2.0).real, -2.0);
   ck_assert_double_eq(jit_call(j, negr, NULL, -256.0).real, 256.0);

   jit_handle_t castri = compile_for_test(j, "WORK.ARITH1.CAST(R)I");
   ck_assert_int_eq(jit_call(j, castri, NULL, 2.0).integer, 2);
   ck_assert_int_eq(jit_call(j, castri, NULL, 1.5).integer, 2);
   ck_assert_int_eq(jit_call(j, castri, NULL, 1.4999).integer, 1);
   ck_assert_int_eq(jit_call(j, castri, NULL, -1.4999).integer, -1);

   jit_handle_t absi = compile_for_test(j, "WORK.ARITH1.ABZ(I)I");
   ck_assert_int_eq(jit_call(j, absi, NULL, 2).integer, 2);
   ck_assert_int_eq(jit_call(j, absi, NULL, 0).integer, 0);
   ck_assert_int_eq(jit_call(j, absi, NULL, -5).integer, 5);
   // Bug! needs a trap abs
   //ck_assert_int_eq(jit_call(j, absi, NULL, "i", INT32_MIN).integer, INT32_MAX);

   jit_handle_t absr = compile_for_test(j, "WORK.ARITH1.ABZ(R)R");
   ck_assert_double_eq(jit_call(j, absr, NULL, 2.0).real, 2.0);
   ck_assert_double_eq(jit_call(j, absr, NULL, -0.0).real, 0.0);
   ck_assert_double_eq(jit_call(j, absr, NULL, -4.0).real, 4.0);

   jit_handle_t modi = compile_for_test(j, "WORK.ARITH1.MODD(II)I");
   ck_assert_int_eq(jit_call(j, modi, NULL, 4, 2).integer, 0);
   ck_assert_int_eq(jit_call(j, modi, NULL, 5, 3).integer, 2);
   ck_assert_int_eq(jit_call(j, modi, NULL, -5, 3).integer, 1);
   ck_assert_int_eq(jit_call(j, modi, NULL, -512, -8).integer, 0);
   ck_assert_int_eq(jit_call(j, modi, NULL, -510, -8).integer, -6);

   jit_handle_t remi = compile_for_test(j, "WORK.ARITH1.REMM(II)I");
   ck_assert_int_eq(jit_call(j, remi, NULL, 4, 2).integer, 0);
   ck_assert_int_eq(jit_call(j, remi, NULL, 5, 3).integer, 2);
   ck_assert_int_eq(jit_call(j, remi, NULL, -5, 3).integer, -2);

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_assert1)
{
   input_from_file(TESTDIR "/jit/assert1.vhd");

   const error_t expect[] = {
      { 10, "hello world" },
      { 15, "-10 negative" },
      { 16, "too big" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_scalar_t result;
   jit_handle_t fn1 = compile_for_test(j, "WORK.ASSERT1.DO_REPORT");
   fail_unless(jit_try_call(j, fn1, &result, NULL, NULL));

   jit_handle_t fn2 = compile_for_test(j, "WORK.ASSERT1.DO_ASSERT(I)");
   fail_unless(jit_try_call(j, fn2, &result, NULL, NULL, 10));
   fail_unless(jit_try_call(j, fn2, &result, NULL, NULL, -10));
   fail_if(jit_try_call(j, fn2, &result, NULL, NULL, 555));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_case1)
{
   input_from_file(TESTDIR "/jit/case1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t test1 =
      compile_for_test(j, "WORK.CASE1.TEST1(12WORK.CASE1.T)I");
   ck_assert_int_eq(jit_call(j, test1, NULL, 0).integer, 10);
   ck_assert_int_eq(jit_call(j, test1, NULL, 1).integer, 20);
   ck_assert_int_eq(jit_call(j, test1, NULL, 2).integer, 30);

   const uint8_t one[] = { 0, 0, 0, 1 };
   const uint8_t eff[] = { 1, 1, 1, 1 };
   const uint8_t ten[] = { 1, 0, 1, 0 };

   jit_handle_t test2 = compile_for_test(j, "WORK.CASE1.TEST2(Q)I");
   ck_assert_int_eq(jit_call(j, test2, NULL, one).integer, 1);
   ck_assert_int_eq(jit_call(j, test2, NULL, eff).integer, 15);
   ck_assert_int_eq(jit_call(j, test2, NULL, ten).integer, 10);

   jit_free(j);
   fail_if_errors();
}
END_TEST

START_TEST(test_real1)
{
   input_from_file(TESTDIR "/jit/real1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t approx = compile_for_test(j, "WORK.REAL1.APPROX(RRR)B");
   ck_assert_int_eq(jit_call(j, approx, NULL, 1.0, 1.0001, 0.001).integer, 1);

   jit_free(j);
   fail_if_errors();
}
END_TEST

START_TEST(test_prot1)
{
   set_standard(STD_02);

   input_from_file(TESTDIR "/jit/prot1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t handle = compile_for_test(j, "WORK.PROT1");
   void *pkg = jit_link(j, handle);
   fail_if(pkg == NULL);

   jit_handle_t fn = compile_for_test(j, "WORK.PROT1.FETCH_AND_ADD(I)I");
   ck_assert_int_eq(jit_call(j, fn, pkg, 0).integer, 0);
   ck_assert_int_eq(jit_call(j, fn, pkg, 1).integer, 1);
   ck_assert_int_eq(jit_call(j, fn, pkg, 1).integer, 2);
   ck_assert_int_eq(jit_call(j, fn, pkg, 6).integer, 8);

   jit_free(j);
   fail_if_errors();
}
END_TEST

START_TEST(test_layout)
{
   set_standard(STD_08);

   jit_t *j = jit_new(NULL, NULL);
   const jit_layout_t *l = NULL;

   l = layout_of(std_type(NULL, STD_INTEGER));
   ck_assert_int_eq(l->nparts, 1);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 4);
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 4);

   l = signal_layout_of(std_type(NULL, STD_INTEGER));
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, sizeof(void *));
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 8);
   ck_assert_int_eq(l->parts[1].offset, 8);
   ck_assert_int_eq(l->parts[1].size, 8);
   ck_assert_int_eq(l->parts[1].repeat, 1);
   ck_assert_int_eq(l->parts[1].align, 8);

   l = layout_of(std_type(NULL, STD_REAL));
   ck_assert_int_eq(l->nparts, 1);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 8);
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 8);

   l = layout_of(std_type(NULL, STD_TIME));
   ck_assert_int_eq(l->nparts, 1);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 8);
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 8);

   l = layout_of(std_type(NULL, STD_BOOLEAN));
   ck_assert_int_eq(l->nparts, 1);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 1);
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 1);

   l = layout_of(std_type(NULL, STD_STRING));
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, sizeof(void *));
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 8);
   ck_assert_int_eq(l->parts[1].offset, sizeof(void *));
   ck_assert_int_eq(l->parts[1].size, sizeof(int64_t));
   ck_assert_int_eq(l->parts[1].repeat, 2);

   l = signal_layout_of(std_type(NULL, STD_STRING));
   ck_assert_int_eq(l->nparts, 3);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, sizeof(void *));
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 8);
   ck_assert_int_eq(l->parts[1].offset, 8);
   ck_assert_int_eq(l->parts[1].size, 8);
   ck_assert_int_eq(l->parts[1].repeat, 1);
   ck_assert_int_eq(l->parts[1].align, 8);
   ck_assert_int_eq(l->parts[2].offset, 16);
   ck_assert_int_eq(l->parts[2].size, sizeof(int64_t));
   ck_assert_int_eq(l->parts[2].repeat, 2);

   input_from_file(TESTDIR "/jit/layout.vhd");

   tree_t p = parse_check_and_simplify(T_PACKAGE);

   freeze_global_arena();
   fail_unless(parse() == NULL);

   type_t r1 = tree_type(get_decl(p, "R1"));

   l = layout_of(r1);
   ck_assert_int_eq(l->nparts, 3);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 4);
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[1].offset, 4);
   ck_assert_int_eq(l->parts[1].size, 1);
   ck_assert_int_eq(l->parts[1].repeat, 1);
   ck_assert_int_eq(l->parts[2].offset, 8);
   ck_assert_int_eq(l->parts[2].size, 8);
   ck_assert_int_eq(l->parts[2].repeat, 1);

   type_t r2 = tree_type(get_decl(p, "R2"));

   l = layout_of(r2);
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 16);
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[0].align, 8);
   ck_assert_int_eq(l->parts[1].offset, 16);
   ck_assert_int_eq(l->parts[1].size, 4);
   ck_assert_int_eq(l->parts[1].repeat, 1);

   type_t a = tree_type(get_decl(p, "A"));

   l = layout_of(a);
   ck_assert_int_eq(l->nparts, 1);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 1);
   ck_assert_int_eq(l->parts[0].repeat, 5);
   ck_assert_int_eq(l->parts[0].align, 1);

   type_t bv = tree_type(get_decl(p, "T_BYTE_VECTOR"));

   l = layout_of(bv);
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->size, sizeof(void *) + 4*sizeof(int64_t));
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, sizeof(void *));
   ck_assert_int_eq(l->parts[0].align, sizeof(void *));
   ck_assert_int_eq(l->parts[1].offset, sizeof(void *));
   ck_assert_int_eq(l->parts[1].size, sizeof(int64_t));
   ck_assert_int_eq(l->parts[1].repeat, 4);

   type_t c1 = tree_type(get_decl(p, "C1"));

   l = layout_of(c1);
   ck_assert_int_eq(l->nparts, 1);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 1);
   ck_assert_int_eq(l->parts[0].align, 1);
   ck_assert_int_eq(l->parts[0].repeat, 3 * 8);

   type_t t_array = tree_type(get_decl(p, "T_ARRAY"));

   l = signal_layout_of(t_array);
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 8);
   ck_assert_int_eq(l->parts[0].align, sizeof(void *));
   ck_assert_int_eq(l->parts[0].repeat, 1);
   ck_assert_int_eq(l->parts[1].offset, 8);
   ck_assert_int_eq(l->parts[1].size, 8);
   ck_assert_int_eq(l->parts[1].align, 8);
   ck_assert_int_eq(l->parts[1].repeat, 2);

   l = signal_layout_of(r1);
   ck_assert_int_eq(l->nparts, 3);
   for (int i = 0; i < 3; i++) {
      ck_assert_int_eq(l->parts[i].offset, 16 * i);
      ck_assert_int_eq(l->parts[i].size, 16);
      ck_assert_int_eq(l->parts[i].align, sizeof(void *));
      ck_assert_int_eq(l->parts[i].repeat, 1);
   }

   type_t bit_matrix = tree_type(get_decl(p, "T_BIT_MATRIX"));

   l = layout_of(bit_matrix);
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->size, sizeof(void *) + 4*sizeof(int64_t));
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, sizeof(void *));
   ck_assert_int_eq(l->parts[0].align, sizeof(void *));
   ck_assert_int_eq(l->parts[1].offset, sizeof(void *));
   ck_assert_int_eq(l->parts[1].size, sizeof(int64_t));
   ck_assert_int_eq(l->parts[1].repeat, 4);

   l = signal_layout_of(bit_matrix);
   ck_assert_int_eq(l->nparts, 3);
   ck_assert_int_eq(l->size, 2*sizeof(void *) + 4*sizeof(int64_t));
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, sizeof(void *));
   ck_assert_int_eq(l->parts[0].align, sizeof(void *));
   ck_assert_int_eq(l->parts[1].offset, sizeof(void *));
   ck_assert_int_eq(l->parts[1].size, sizeof(int64_t));
   ck_assert_int_eq(l->parts[1].repeat, 1);
   ck_assert_int_eq(l->parts[2].offset, 2*sizeof(void *));
   ck_assert_int_eq(l->parts[2].size, sizeof(int64_t));
   ck_assert_int_eq(l->parts[2].repeat, 4);

   type_t r3 = tree_type(get_decl(p, "R3"));

   l = signal_layout_of(r3);
   ck_assert_int_eq(l->nparts, 2);
   ck_assert_int_eq(l->size, 8*sizeof(void *));
   ck_assert_int_eq(l->parts[0].offset, 0);
   ck_assert_int_eq(l->parts[0].size, 6*sizeof(void *));
   ck_assert_int_eq(l->parts[0].align, sizeof(void *));
   ck_assert_int_eq(l->parts[1].offset, 6*sizeof(void *));
   ck_assert_int_eq(l->parts[1].size, 2*sizeof(void *));
   ck_assert_int_eq(l->parts[1].align, sizeof(void *));

   jit_free(j);
}
END_TEST

START_TEST(test_range1)
{
   input_from_file(TESTDIR "/jit/range1.vhd");

   const error_t expect[] = {
      { 13, "0 outside of POSITIVE range 1 to 2147483647 for variable P" },
      { 13, "value -5 outside of POSITIVE range 1 to 2147483647 for" },
      { 20, "value 0 outside of PREAL range 1 to 1.7976931348623157e+308 "
        "for variable P" },
      { 20, "value -5 outside of PREAL range" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_scalar_t result;

   jit_handle_t fn1 =
      compile_for_test(j, "WORK.RANGE1.AS_POSITIVE(I)P");
   ck_assert_int_eq(jit_call(j, fn1, NULL, 1).integer, 1);
   ck_assert_int_eq(jit_call(j, fn1, NULL, 2).integer, 2);
   fail_if(jit_try_call(j, fn1, &result, NULL, 0));
   fail_if(jit_try_call(j, fn1, &result, NULL, -5));

   jit_handle_t fn2 =
      compile_for_test(j, "WORK.RANGE1.AS_POSITIVE(R)17WORK.RANGE1.PREAL");
   ck_assert_double_eq(jit_call(j, fn2, NULL, 1.0).real, 1.0);
   ck_assert_double_eq(jit_call(j, fn2, NULL, 1.001).real, 1.001);
   fail_if(jit_try_call(j, fn2, &result, NULL, 0.0));
   fail_if(jit_try_call(j, fn2, &result, NULL, -5.0));

   jit_free(j);
   check_expected_errors();
}
END_TEST

static void trace1_diag_fn(diag_t *d, void *context)
{
   ck_assert_str_eq(diag_get_text(d), "division by zero");
   ck_assert_int_eq(diag_traces(d), 3);
   ck_assert_str_eq(diag_get_trace(d, 0), "Procedure TEST3 []");
   ck_assert_str_eq(diag_get_trace(d, 1), "Procedure TEST2 []");
   ck_assert_str_eq(diag_get_trace(d, 2), "Procedure TEST1 []");
}

START_TEST(test_trace1)
{
   input_from_file(TESTDIR "/jit/trace1.vhd");

   diag_set_consumer(trace1_diag_fn, NULL);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_scalar_t result;

   jit_handle_t test1 = compile_for_test(j, "WORK.TRACE1.TEST1");
   fail_if(jit_try_call(j, test1, &result, NULL, ""));

   jit_free(j);
   fail_unless(error_count() == 1);
}
END_TEST

START_TEST(test_issue496)
{
   set_standard(STD_08);

   input_from_file(TESTDIR "/jit/issue496.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACKAGE);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_handle_t handle = compile_for_test(j, "WORK.ISSUE496");
   void *pkg = jit_link(j, handle);
   fail_if(pkg == NULL);

   char *c = jit_get_frame_var(j, handle, pkg, ident_new("C"));
   ck_assert_mem_eq(c, "one", 3);

   jit_free(j);
   fail_if_errors();
}
END_TEST

START_TEST(test_value1)
{
   input_from_file(TESTDIR "/jit/value1.vhd");

   const error_t expect[] = {
      { 365, "found invalid characters \"x\" after value \"42x\"" },
      { 519, "found invalid characters \".4\" after value \"4..4\"" },
      { 80, "\" FOO\" is not a valid unit name" },
      { 23, "\"FOO\" is not a valid enumeration value" },
      { -1, NULL },
   };
   expect_errors(expect);

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   jit_scalar_t result;

   jit_handle_t fn1 = compile_for_test(j, "WORK.VALUE1.STR_TO_INT(S)I");
   ck_assert_int_eq(jit_call(j, fn1, NULL, "123", 1, 3).integer, 123);
   ck_assert_int_eq(jit_call(j, fn1, NULL, "-5", 1, 2).integer, -5);
   ck_assert_int_eq(jit_call(j, fn1, NULL, " 42 ", 1, 4).integer, 42);
   fail_if(jit_try_call(j, fn1, &result, NULL, "42x", 1, 3));

   jit_handle_t fn2 = compile_for_test(j, "WORK.VALUE1.STR_TO_REAL(S)R");
   ck_assert_double_eq(jit_call(j, fn2, NULL, "123", 1, 3).real, 123.0);
   ck_assert_double_eq(jit_call(j, fn2, NULL, "-4.5", 1, 4).real, -4.5);
   fail_if(jit_try_call(j, fn2, &result, NULL, "4..4", 1, 4));

   jit_handle_t fn3 = compile_for_test(j, "WORK.VALUE1.STR_TO_TIME(S)T");
   ck_assert_int_eq(jit_call(j, fn3, NULL, "123 FS", 1, 6).integer, 123);
   ck_assert_int_eq(jit_call(j, fn3, NULL, " 52  PS ", 1, 8).integer, 52000);
   fail_if(jit_try_call(j, fn3, &result, NULL, "4 FOO", 1, 5));

   jit_handle_t fn4 = compile_for_test(j, "WORK.VALUE1.STR_TO_BOOL(S)B");
   ck_assert_int_eq(jit_call(j, fn4, NULL, "true", 1, 4).integer, 1);
   ck_assert_int_eq(jit_call(j, fn4, NULL, " FALSE ", 1, 7).integer, 0);
   fail_if(jit_try_call(j, fn4, &result, NULL, "FOO", 1, 3));

   jit_free(j);
   check_expected_errors();
}
END_TEST

START_TEST(test_assemble1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "RECV  R0, #0       \n"
      "MOV   R1, #2       \n"
      "ADD   R1, R0, R1   \n"
      "SEND  #0, R1       \n"
      "RET                \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   tlab_t tlab = jit_null_tlab(j);
   jit_scalar_t result, p0 = { .integer = 5 };
   fail_unless(jit_fastcall(j, h1, &result, p0, p0, &tlab));

   ck_assert_int_eq(result.integer, 7);

   jit_free(j);
}
END_TEST

START_TEST(test_assemble2)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV    R0, #0       \n"
      "L1: CMP.EQ  R0, #0       \n"
      "    JUMP.T  L2           \n"
      "    SUB     R0, R0, #1   \n"
      "    JUMP    L1           \n"
      "L2: SEND    #0, R0       \n"
      "    RET                  \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   tlab_t tlab = jit_null_tlab(j);
   jit_scalar_t result, p0 = { .integer = 5 };
   fail_unless(jit_fastcall(j, h1, &result, p0, p0, &tlab));

   ck_assert_int_eq(result.integer, 0);

   jit_free(j);
}
END_TEST

START_TEST(test_cfg1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV    R0, #0       \n"
      "    MOV     R1, #1       \n"
      "L1: CMP.EQ  R0, #0       \n"
      "    JUMP.T  L2           \n"
      "    MUL     R1, R1, R0   \n"
      "    SUB     R0, R0, #1   \n"
      "    JUMP    L1           \n"
      "L2: SEND    #0, R1       \n"
      "    RET                  \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   tlab_t tlab = jit_null_tlab(j);
   jit_scalar_t result, p0 = { .integer = 5 };
   fail_unless(jit_fastcall(j, h1, &result, p0, p0, &tlab));

   ck_assert_int_eq(result.integer, 120);

   jit_func_t *f = jit_get_func(j, h1);
   jit_cfg_t *cfg = jit_get_cfg(f);

   ck_assert_int_eq(cfg->nblocks, 4);

   ck_assert_int_eq(cfg->blocks[0].returns, 0);
   ck_assert_int_eq(cfg->blocks[0].aborts, 0);
   ck_assert_int_eq(cfg->blocks[0].in.count, 0);
   ck_assert_int_eq(cfg->blocks[0].out.count, 1);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[0].out, 0), 1);
   ck_assert_int_eq(cfg->blocks[0].livein.size, 3);
   ck_assert_int_eq(cfg->blocks[0].livein.bits, 0);
   ck_assert_int_eq(cfg->blocks[0].liveout.size, 3);
   ck_assert_int_eq(cfg->blocks[0].liveout.bits, 0x3);
   ck_assert_int_eq(cfg->blocks[0].varkill.size, 3);
   ck_assert_int_eq(cfg->blocks[0].varkill.bits, 0x3);

   ck_assert_int_eq(cfg->blocks[1].in.count, 2);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].in, 0), 0);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].in, 1), 2);
   ck_assert_int_eq(cfg->blocks[1].out.count, 2);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].out, 0), 2);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].out, 1), 3);
   ck_assert_int_eq(cfg->blocks[1].livein.bits, 0x3);
   ck_assert_int_eq(cfg->blocks[1].liveout.bits, 0x3);
   ck_assert_int_eq(cfg->blocks[1].varkill.bits, 0b100);

   ck_assert_int_eq(cfg->blocks[2].in.count, 1);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[2].in, 0), 1);
   ck_assert_int_eq(cfg->blocks[2].out.count, 1);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[2].out, 0), 1);
   ck_assert_int_eq(cfg->blocks[2].livein.bits, 0x3);
   ck_assert_int_eq(cfg->blocks[2].liveout.bits, 0x3);
   ck_assert_int_eq(cfg->blocks[2].varkill.bits, 0x3);

   ck_assert_int_eq(cfg->blocks[3].returns, 1);
   ck_assert_int_eq(cfg->blocks[3].in.count, 1);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[3].in, 0), 1);
   ck_assert_int_eq(cfg->blocks[3].out.count, 0);
   ck_assert_int_eq(cfg->blocks[3].livein.bits, 0x2);
   ck_assert_int_eq(cfg->blocks[3].liveout.bits, 0);
   ck_assert_int_eq(cfg->blocks[3].varkill.bits, 0);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MUL     R0, #2, #3    \n"
      "    MUL.8   R0, #100, #5  \n"
      "    ADD     R0, #5, #-7   \n"
      "    SUB     R0, #12, #30  \n"
      "    ADD     R1, R2, R3    \n"
      "    ADD     R4, R2, R3    \n"
      "    MUL     R1, R2, #3    \n"
      "    MUL     R4, #3, R2    \n"
      "    MOV     R1, #666      \n"
      "    MUL     R5, #3, R2    \n"
      "    MUL     R1, #1, R2    \n"
      "    MUL     R1, #0, R2    \n"
      "    ADD     R1, R1, #0    \n"
      "    SUB     R1, R1, #0    \n"
      "    SUB     R2, #0, R2    \n"
      "    SUB.O   R2, #0, R2    \n"
      "    $EXP    R3, #3, #4    \n"
      "    $EXP    R3, #2, R2    \n"
      "    RET                   \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[0].op, J_MOV);
   ck_assert_int_eq(f->irbuf[0].arg1.int64, 6);

   ck_assert_int_eq(f->irbuf[1].op, J_MUL);
   ck_assert_int_eq(f->irbuf[1].size, JIT_SZ_8);

   ck_assert_int_eq(f->irbuf[2].op, J_MOV);
   ck_assert_int_eq(f->irbuf[2].arg1.int64, -2);

   ck_assert_int_eq(f->irbuf[3].op, J_MOV);
   ck_assert_int_eq(f->irbuf[3].arg1.int64, -18);

   ck_assert_int_eq(f->irbuf[5].op, J_MOV);
   ck_assert_int_eq(f->irbuf[5].arg1.reg, f->irbuf[4].result);

   check_unary(f, 7, J_MOV, REG(f->irbuf[6].result));
   check_binary(f, 9, J_MUL, REG(2), CONST(3));

   ck_assert_int_eq(f->irbuf[10].op, J_MOV);
   ck_assert_int_eq(f->irbuf[10].arg1.reg, 2);

   ck_assert_int_eq(f->irbuf[11].op, J_MOV);
   ck_assert_int_eq(f->irbuf[11].arg1.int64, 0);

   ck_assert_int_eq(f->irbuf[12].op, J_NOP);

   ck_assert_int_eq(f->irbuf[13].op, J_NOP);

   ck_assert_int_eq(f->irbuf[14].op, J_NEG);
   ck_assert_int_eq(f->irbuf[14].arg1.kind, JIT_VALUE_REG);
   ck_assert_int_eq(f->irbuf[14].arg1.reg, 2);

   ck_assert_int_eq(f->irbuf[15].op, J_SUB);

   ck_assert_int_eq(f->irbuf[16].op, J_MOV);
   ck_assert_int_eq(f->irbuf[16].arg1.int64, 81);

   ck_assert_int_eq(f->irbuf[17].op, J_SHL);
   ck_assert_int_eq(f->irbuf[17].arg1.int64, 1);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn2)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV     R0, #2        \n"
      "    ADD     R1, R0, #1    \n"
      "L1: ADD     R1, R0, #1    \n"
      "    ADD     R0, R0, #1    \n"
      "    JUMP    L1            \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[2].op, J_ADD);
   ck_assert_int_eq(f->irbuf[2].arg1.reg, 0);
   ck_assert_int_eq(f->irbuf[2].arg2.int64, 1);

   ck_assert_int_eq(f->irbuf[3].op, J_MOV);
   ck_assert_int_eq(f->irbuf[3].arg1.reg, 1);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn3)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV     R0, #2          \n"
      "    $COPY   R0, [R1], [R2]  \n"
      "    MOV     R0, #2          \n"
      "    $COPY   R0, [R3], [R4]  \n"
      "    SUB     R46, #1, R41    \n"
      "    ADD     R58, R41, #1    \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[2].op, J_MOV);
   ck_assert_int_eq(f->irbuf[2].arg1.kind, JIT_VALUE_INT64);
   ck_assert_int_eq(f->irbuf[2].arg1.int64, 2);

   ck_assert_int_eq(f->irbuf[5].op, J_ADD);
   ck_assert_int_eq(f->irbuf[5].arg2.kind, JIT_VALUE_INT64);
   ck_assert_int_eq(f->irbuf[5].arg2.int64, 1);

   jit_free(j);
}
END_TEST

START_TEST(test_issue575)
{
   input_from_file(TESTDIR "/jit/issue575.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   struct {
      int32_t x;
      uint8_t y[3];
   } rec = { 42, { 0, 0, 0 } };

   jit_handle_t fn =
      compile_for_test(j, "WORK.ISSUE575.TEST(17WORK.ISSUE575.RECJ)");
   jit_call(j, fn, NULL, NULL, &rec, 1);

   ck_assert_int_eq(rec.x, 42);
   for (int i = 0; i < 3; i++)
      ck_assert_int_eq(rec.y[i], 1);

   jit_free(j);
}
END_TEST

START_TEST(test_cfg2)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV    R0, #0       \n"
      "    $CASE   R0, #1, L1   \n"
      "    $CASE   R0, #2, L2   \n"
      "    $CASE   R0, #3, L3   \n"
      "    JUMP    L4           \n"
      "L1: RET                  \n"
      "L2: RET                  \n"
      "L3: RET                  \n"
      "L4: RET                  \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   tlab_t tlab = jit_null_tlab(j);
   jit_scalar_t result, p0 = { .integer = 5 };
   fail_unless(jit_fastcall(j, h1, &result, p0, p0, &tlab));

   ck_assert_int_eq(result.integer, 5);

   jit_func_t *f1 = jit_get_func(j, h1);
   jit_cfg_t *cfg1 = jit_get_cfg(f1);

   ck_assert_int_eq(cfg1->nblocks, 6);
   ck_assert_int_eq(cfg1->blocks[1].first, 4);

   const char *text2 =
      "    RECV    R0, #0       \n"
      "    $CASE   R0, #2, L1   \n"
      "    $CASE   R0, #3, L2   \n"
      "    SEND    #0, #55      \n"
      "    RET                  \n"
      "L1: RET                  \n"
      "L2: RET                  \n";

   jit_handle_t h2 = jit_assemble(j, ident_new("myfunc2"), text2);

   fail_unless(jit_fastcall(j, h2, &result, p0, p0, &tlab));
   ck_assert_int_eq(result.integer, 55);

   jit_func_t *f2 = jit_get_func(j, h2);
   jit_cfg_t *cfg2 = jit_get_cfg(f2);

   ck_assert_int_eq(cfg2->nblocks, 4);
   ck_assert_int_eq(cfg2->blocks[1].first, 3);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn4)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV     R0, #5          \n"
      "    ADD     R1, R0, #2      \n"
      "    CMP.EQ  #1, #1          \n"
      "    CSEL    R2, #5, #6      \n"
      "    CSET    R3              \n"
      "    DIV     R5, R4, #2      \n"
      "    DIV     R6, #7, #5      \n"
      "    DIV     R7, #4, #0      \n"
      "    DIV     R8, R7, #1      \n"
      "    MUL     R9, R7, #16     \n"
      "    MUL     R10, R7, #16    \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   check_unary(f, 1, J_MOV, CONST(7));
   check_unary(f, 3, J_MOV, CONST(5));
   check_unary(f, 4, J_MOV, CONST(1));
   check_binary(f, 5, J_DIV, REG(4), CONST(2));
   check_unary(f, 6, J_MOV, CONST(1));
   check_binary(f, 7, J_DIV, CONST(4), CONST(0));
   check_unary(f, 8, J_MOV, REG(7));
   check_binary(f, 9, J_SHL, REG(7), CONST(4));
   check_unary(f, 10, J_MOV, REG(9));

   jit_free(j);
}
END_TEST

START_TEST(test_lvn5)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    JUMP    L1              \n"
      "L1: NOP                     \n"
      "    JUMP    L2              \n"
      "    MOV     R0, R2          \n"
      "L2: JUMP    L3              \n"
      "    NOP                     \n"
      "L3: NOP                     \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f1 = jit_get_func(j, h1);
   jit_do_lvn(f1);

   ck_assert_int_eq(f1->irbuf[0].op, J_NOP);
   check_unary(f1, 2, J_JUMP, LABEL(6));

   const char *text2 =
      "    CMP.EQ  #1, #1       \n"
      "    JUMP.T  L1           \n"
      "    NOP                  \n"
      "L1: NOP                  \n"
      "    CMP.EQ  #1, #0       \n"
      "    JUMP.T  L1           \n"
      "    RET                  \n";

   jit_handle_t h2 = jit_assemble(j, ident_new("myfunc2"), text2);

   jit_func_t *f2 = jit_get_func(j, h2);
   jit_do_lvn(f2);

   check_unary(f2, 1, J_JUMP, LABEL(3));
   ck_assert_int_eq(f2->irbuf[1].cc, JIT_CC_NONE);
   ck_assert_int_eq(f2->irbuf[5].op, J_NOP);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn6)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV         R29, R28       \n"
      "    MOV         R32, #1        \n"
      "    MOV         R33, #-1       \n"
      "    CMP.EQ      #1, #1         \n"
      "    MOV         R34, R33       \n"
      "    ADD         R35, R34, #1   \n"
      "    CLAMP       R36, R35       \n"
      "    NEG         R37, #1        \n"
      "    XOR         R38, R37, R36  \n"
      "    ASR         R39, R38, #63  \n"
      "    XOR         R40, R39, R38  \n"
      "    XOR         R50, #0, R49   \n"
      "    XOR         R52, R51, #0   \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   check_unary(f, 4, J_MOV, CONST(-1));
   check_unary(f, 5, J_MOV, CONST(0));;
   check_unary(f, 6, J_MOV, CONST(0));
   check_unary(f, 7, J_MOV, CONST(-1));
   check_unary(f, 8, J_MOV, CONST(-1));
   check_unary(f, 9, J_MOV, CONST(-1));
   check_unary(f, 10, J_MOV, CONST(0));
   ck_assert_int_eq(f->irbuf[11].op, J_MOV);
   ck_assert_int_eq(f->irbuf[12].op, J_MOV);

   jit_free(j);
}
END_TEST

START_TEST(test_cprop1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV    R1, #0     \n"
      "    MOV    R2, R1     \n"
      "    MOV    R3, R2     \n"
      "    ADD    R4, R3, R1 \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_cprop(f);

   check_unary(f, 0, J_MOV, CONST(0));
   check_unary(f, 1, J_MOV, CONST(0));
   check_unary(f, 2, J_MOV, CONST(0));
   check_binary(f, 3, J_ADD, CONST(0), CONST(0));

   jit_free(j);
}
END_TEST

START_TEST(test_dce1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV    R1, #0     \n"
      "    MOV    R3, R2     \n"
      "    ADD    R6, R4, R2 \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_dce(f);

   ck_assert_int_eq(f->irbuf[0].op, J_NOP);
   ck_assert_int_eq(f->irbuf[1].op, J_NOP);
   ck_assert_int_eq(f->irbuf[2].op, J_NOP);

   jit_free(j);
}
END_TEST

START_TEST(test_nops1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    ADD    R1, R1, #2   \n"
      "    NOP                 \n"
      "    NOP                 \n"
      "    ADD    R2, R1, R1   \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f1 = jit_get_func(j, h1);
   jit_delete_nops(f1);

   ck_assert_int_eq(f1->nirs, 2);

   check_binary(f1, 0, J_ADD, REG(1), CONST(2));
   check_binary(f1, 1, J_ADD, REG(1), REG(1));

   const char *text2 =
      "    NOP                 \n"
      "    ADD    R1, R1, #2   \n"
      "    NOP                 \n"
      "L1: NOP                 \n"
      "    JUMP   L1           \n";

   jit_handle_t h2 = jit_assemble(j, ident_new("myfunc2"), text2);

   jit_func_t *f2 = jit_get_func(j, h2);
   jit_delete_nops(f2);

   ck_assert_int_eq(f2->nirs, 2);

   check_binary(f2, 0, J_ADD, REG(1), CONST(2));
   check_unary(f2, 1, J_JUMP, LABEL(1));
   ck_assert_int_eq(f2->irbuf[1].target, 1);

   jit_free(j);
}
END_TEST

START_TEST(test_issue608)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV    R0, #0          \n"
      "    RECV    R1, #1          \n"
      "    JUMP    L1              \n"
      "L1: MOV     R2, #5          \n"
      "    $COPY   R2, [R1], [R0]  \n"
      "    RET                     \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_cfg_t *cfg = jit_get_cfg(f);

   ck_assert_int_eq(cfg->nblocks, 2);
   ck_assert_int_eq(cfg->blocks[0].liveout.bits, 0x3);
   ck_assert_int_eq(cfg->blocks[1].livein.bits, 0x3);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn7)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV    R1, #8            \n"
      "    $MOVE  R1, [R2], [CP+0]  \n"
      "    MOV    R3, #0            \n"
      "    $COPY  R3, [R1], [R2]    \n"
      "    $MOVE  R7, [R2], [CP+6]  \n"
      "                             \n"
      "00 01 02 03 04 05 06 07      \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[1].op, J_STORE);
   ck_assert_int_eq(f->irbuf[1].arg1.int64, UINT64_C(0x706050403020100));

   ck_assert_int_eq(f->irbuf[3].op, J_NOP);
   ck_assert_int_eq(f->irbuf[4].op, MACRO_COPY);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn8)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV     R1, #8        \n"
      "    $BZERO  R1, [R2]      \n"
      "    MOV     R3, #0        \n"
      "    $BZERO  R3, [R4]      \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[1].op, J_STORE);
   ck_assert_int_eq(f->irbuf[1].arg1.int64, 0);

   ck_assert_int_eq(f->irbuf[3].op, J_NOP);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn9)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV         R1, #32                        \n"
      "    $MEMSET.16  R1, [R2], #0xffff              \n"
      "    $MEMSET.32  R1, [R2], #0xabababab          \n"
      "    $MEMSET.64  R1, [R2], #0x0101010101010101  \n"
      "    $MEMSET.32  R3, [R4], #0                   \n"
      "    MOV         R3, #0                         \n"
      "    $MEMSET.8   R3, [R2], #0xf0                \n"
      "    MOV         R4, #4                         \n"
      "    $MEMSET.8   R4, [R0+20], #1                \n"
      "    $MEMSET.16  R4, [R0+20], #0x2233           \n"
      "    MOV         R4, #8                         \n"
      "    $MEMSET.16  R4, [R0+20], #0x2233           \n"
      "    $MEMSET.32  R4, [R0+20], #0x11223344       \n"
      "    $MEMSET.64  R4, [R0+20], #0xbeef           \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[1].size, JIT_SZ_8);
   ck_assert_int_eq(f->irbuf[1].arg2.int64, 0xff);

   ck_assert_int_eq(f->irbuf[2].size, JIT_SZ_8);
   ck_assert_int_eq(f->irbuf[2].arg2.int64, 0xab);

   ck_assert_int_eq(f->irbuf[3].size, JIT_SZ_8);
   ck_assert_int_eq(f->irbuf[3].arg2.int64, 1);

   ck_assert_int_eq(f->irbuf[4].op, MACRO_BZERO);
   ck_assert_int_eq(f->irbuf[4].size, JIT_SZ_UNSPEC);
   ck_assert_int_eq(f->irbuf[4].arg2.kind, JIT_VALUE_INVALID);

   ck_assert_int_eq(f->irbuf[6].op, J_NOP);

   ck_assert_int_eq(f->irbuf[8].op, J_STORE);
   ck_assert_int_eq(f->irbuf[8].size, JIT_SZ_32);
   ck_assert_int_eq(f->irbuf[8].arg1.int64, 0x1010101);

   ck_assert_int_eq(f->irbuf[9].op, J_STORE);
   ck_assert_int_eq(f->irbuf[9].size, JIT_SZ_32);
   ck_assert_int_eq(f->irbuf[9].arg1.int64, 0x22332233);

   ck_assert_int_eq(f->irbuf[11].op, J_STORE);
   ck_assert_int_eq(f->irbuf[11].size, JIT_SZ_64);
   ck_assert_int_eq(f->irbuf[11].arg1.int64, 0x2233223322332233);

   ck_assert_int_eq(f->irbuf[12].op, J_STORE);
   ck_assert_int_eq(f->irbuf[12].size, JIT_SZ_64);
   ck_assert_int_eq(f->irbuf[12].arg1.int64, 0x1122334411223344);

   ck_assert_int_eq(f->irbuf[13].op, J_STORE);
   ck_assert_int_eq(f->irbuf[13].size, JIT_SZ_64);
   ck_assert_int_eq(f->irbuf[13].arg1.int64, 0xbeef);

   jit_free(j);
}
END_TEST

START_TEST(test_cfg3)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV    R0, #0       \n"
      "    MOV     R1, #1       \n"
      "    CMP.EQ  R0, #1       \n"
      "    JUMP    L1           \n"
      "L1: JUMP.T  L2           \n"
      "L2: CMP.EQ  R0, #0       \n"
      "    JUMP.T  L1           \n"
      "    RET                  \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_cfg_t *cfg = jit_get_cfg(f);

   ck_assert_int_eq(cfg->nblocks, 4);

   ck_assert_int_eq(cfg->blocks[0].returns, 0);
   ck_assert_int_eq(cfg->blocks[0].aborts, 0);
   ck_assert_int_eq(cfg->blocks[0].in.count, 0);
   ck_assert_int_eq(cfg->blocks[0].out.count, 1);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[0].out, 0), 1);
   ck_assert_int_eq(cfg->blocks[0].livein.size, 3);
   ck_assert_int_eq(cfg->blocks[0].livein.bits, 0);
   ck_assert_int_eq(cfg->blocks[0].liveout.size, 3);
   ck_assert_int_eq(cfg->blocks[0].liveout.bits, 0b101);
   ck_assert_int_eq(cfg->blocks[0].varkill.size, 3);
   ck_assert_int_eq(cfg->blocks[0].varkill.bits, 0b111);

   ck_assert_int_eq(cfg->blocks[1].in.count, 2);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].in, 0), 0);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].in, 1), 2);
   ck_assert_int_eq(cfg->blocks[1].out.count, 2);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].out, 0), 2);
   ck_assert_int_eq(jit_get_edge(&cfg->blocks[1].out, 1), 2);
   ck_assert_int_eq(cfg->blocks[1].livein.bits, 0b101);
   ck_assert_int_eq(cfg->blocks[1].liveout.bits, 0b1);
   ck_assert_int_eq(cfg->blocks[1].varkill.bits, 0);

   jit_free(j);
}
END_TEST

START_TEST(test_dce2)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    CMP.EQ    R0, #1           \n"
      "    CMP.LT    #0, #1           \n"
      "    JUMP.T    L1               \n"
      "L1: NOP                        \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_dce(f);

   ck_assert_int_eq(f->irbuf[0].op, J_NOP);
   ck_assert_int_eq(f->irbuf[1].op, J_CMP);

   jit_free(j);
}
END_TEST

START_TEST(test_code1)
{
   const error_t expect[] = {
      { LINE_INVALID, "JIT code buffer for test too small" },
      { -1, NULL },
   };
   expect_errors(expect);

   code_cache_t *code = code_cache_new();

   code_blob_t *blob = code_blob_new(code, ident_new("test"), 100);
   ck_assert_ptr_nonnull(blob);

   void *mem LOCAL = xcalloc(1024 * 1024);

   code_blob_emit(blob, mem, 128);
   fail_if(blob->overflow);

   code_blob_emit(blob, mem, 1024 * 1024);
   fail_unless(blob->overflow);

   jit_entry_fn_t entry = NULL;
   code_blob_finalise(blob, &entry);
   ck_assert_ptr_null(entry);

   for (int i = 0; i < 50; i++) {
      const size_t size = rand() % (1024 * 1024);

      blob = code_blob_new(code, ident_new("loop"), size);
      ck_assert_ptr_nonnull(blob);

      code_blob_emit(blob, mem, size);
      fail_if(blob->overflow);

      code_blob_finalise(blob, &entry);
   }

   code_cache_free(code);

   check_expected_errors();
}
END_TEST

START_TEST(test_lvn10)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV        R0, #0    \n"
      "    RECV        R1, #1    \n"
      "    RECV        R2, #2    \n"
      "    SEND        #0, R0    \n"
      "    SEND        #1, R1    \n"
      "    SEND        #2, R2    \n"
      "    $EXIT       #1        \n"
      "    RECV        R3, #0    \n"
      "    SEND        #0, R3    \n"
      "    RET                   \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[3].op, J_NOP);
   ck_assert_int_eq(f->irbuf[4].op, J_NOP);
   ck_assert_int_eq(f->irbuf[5].op, J_NOP);
   ck_assert_int_eq(f->irbuf[8].op, J_NOP);

   jit_free(j);
}
END_TEST

START_TEST(test_cprop2)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV    R1, R0      \n"
      "    MOV    R2, R1      \n"
      "    ADD    R0, R0, #1  \n"
      "    ADD    R1, R1, #1  \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f1 = jit_get_func(j, h1);
   jit_do_cprop(f1);

   check_unary(f1, 0, J_MOV, REG(0));
   check_unary(f1, 1, J_MOV, REG(0));
   check_binary(f1, 2, J_ADD, REG(0), CONST(1));
   check_binary(f1, 3, J_ADD, REG(1), CONST(1));

   jit_free(j);
}
END_TEST

START_TEST(test_mem2reg1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    $SALLOC   R0, #0, #4   \n"
      "    $SALLOC   R1, #8, #7   \n"
      "    $SALLOC   R2, #16, #8  \n"
      "    LOAD.32   R3, [R0]     \n"
      "    LOAD.32   R4, [R2]     \n"
      "    STORE.32  #5, [R0]     \n"
      ;

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_mem2reg(f);

   check_nullary(f, 0, J_NOP);
   check_binary(f, 1, MACRO_SALLOC, CONST(0), CONST(7));
   check_binary(f, 2, MACRO_SALLOC, CONST(8), CONST(8));
   check_unary(f, 3, J_MOV, REG(0));
   check_unary(f, 4, J_LOAD, ADDR(2, 0));
   check_unary(f, 5, J_MOV, CONST(5));

   ck_assert_int_eq(f->framesz, 16);

   jit_free(j);
}
END_TEST

START_TEST(test_lscan1)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    MOV    R1, R0      \n"
      "    ADD    R0, R0, #1  \n"
      "    ADD    R1, R1, #1  \n"
      "    MUL    R2, R0, R1  \n"
      "    SEND   #0, R2      \n"
      "    RET                \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);

   phys_slot_t *slots LOCAL = xmalloc_array(f->nregs, sizeof(phys_slot_t));
   const int spills = jit_do_lscan(f, slots, ~UINT64_C(0x3));

   ck_assert_int_eq(spills, 1);

   ck_assert_int_eq(slots[0], 0);
   ck_assert_int_eq(slots[1], 1);
   ck_assert_int_eq(slots[2], STACK_BASE);

   check_unary(f, 0, J_MOV, REG(0));
   check_binary(f, 1, J_ADD, REG(0), CONST(1));
   check_binary(f, 2, J_ADD, REG(1), CONST(1));

   jit_free(j);
}
END_TEST

START_TEST(test_trim1)
{
   set_standard(STD_08);

   input_from_file(TESTDIR "/jit/trim1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());

   static const struct {
      const char *fn;
      int32_t delta;
   } cases[] = {
      { "FUNC1()Q", +8 },
      { "FUNC2()J", 0 },
      { "FUNC3(I)C", 0 },
      { "FUNC4()Q", +16 },  // Context pointer plus array
      { "PROC1", 0 },
      { "FUNC5(I)I", 0 },
      { "FUNC6()J", 0 },
      { "FUNC7(I)I", 0 },
   };

   jit_handle_t pack = jit_compile(j, ident_new("WORK.TRIM1"));
   void *context = jit_link(j, pack);
   ck_assert_ptr_nonnull(context);

   tlab_t *tlab = tlab_acquire(j);

   for (int i = 0; i < ARRAY_LEN(cases); i++) {
      ident_t fn = ident_sprintf("WORK.TRIM1.%s", cases[i].fn);
      jit_handle_t handle = jit_compile(j, fn);

      jit_scalar_t arg0 = { .pointer = context };
      jit_scalar_t arg1 = { .integer = 42 };
      jit_scalar_t result;

      const uint32_t entry = ((rand() % (tlab->limit / 2)) + 7) & ~7;
      tlab->alloc = entry;

      jit_fastcall(j, handle, &result, arg0, arg1, tlab);

      ck_assert_msg(tlab->alloc == entry + cases[i].delta,
                    "%s: expected alloc delta %+d but have %+d",
                    cases[i].fn, cases[i].delta, tlab->alloc - entry);
   }

   tlab_release(j, tlab);
   jit_free(j);
}
END_TEST

START_TEST(test_lvn11)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    SHL         R0, #0, #1   \n"
      "    OR          R1, #1, R0   \n"
      "    OR          R2, R1, #0   \n"
      "    RECV        R3, #0       \n"
      "    SHL         R4, R3, #0   \n"
      "    ASR         R5, R4, #0   \n"
      "    SHR         R6, #8, #5   \n"
      "    SHR         R7, R5, R6   \n"
      "    SEND        #0, R7       \n"
      "    RET                      \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   check_unary(f, 0, J_MOV, CONST(0));
   check_unary(f, 1, J_MOV, CONST(1));
   check_unary(f, 2, J_MOV, CONST(1));
   check_unary(f, 4, J_MOV, REG(3));
   check_unary(f, 5, J_MOV, REG(4));
   check_unary(f, 6, J_MOV, CONST(0));
   check_unary(f, 7, J_MOV, REG(4));

   jit_free(j);
}
END_TEST

START_TEST(test_lvn12)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    RECV        R2, #0       \n"
      "    MOV         R0, R2       \n"
      "    SEND        #0, R0       \n"
      "    CALL        <FUNC>       \n"
      "    RECV        R1, #0       \n"
      "    REM         R0, R1, #2   \n"
      "    CMP.EQ      R0, #0       \n"
      "    CSET        R1           \n"
      "    SEND        #0, R1       \n"   // Should not remove this
      "    RECV        R1, #0       \n"
      "    CSEL        R1, R2, R3   \n"
      "    SEND        #0, R1       \n"   // Should not remove this
      "    RET                      \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   check_unary(f, 0, J_RECV, CONST(0));
   check_nullary(f, 2, J_NOP);
   check_unary(f, 4, J_RECV, CONST(0));
   check_nullary(f, 7, J_CSET);
   check_binary(f, 8, J_SEND, CONST(0), REG(1));
   check_binary(f, 11, J_SEND, CONST(0), REG(1));

   jit_free(j);
}
END_TEST

START_TEST(test_lvn13)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    SHR         R0, #-16, #2 \n"   // Logical: zeros shift in
      "    ASR         R1, #-16, #2 \n"
      "    SEND        #0, R0       \n"
      "    SEND        #1, R1       \n"
      "    RET                      \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc1"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   check_unary(f, 0, J_MOV, CONST((int64_t)(UINT64_C(-16) >> 2)));
   check_unary(f, 1, J_MOV, CONST(-4));

   jit_free(j);
}
END_TEST

START_TEST(test_lvn14)
{
   jit_t *j = jit_new(NULL, NULL);

   const char *text1 =
      "    DIV.64      R0, #-9223372036854775808, #-1 \n"
      "    DIV.32      R1, #-2147483648, #-1          \n"
      "    $EXP        R2, #3, #-2                    \n"
      "    $EXP        R3, #2, #-1                    \n"
      "    $EXP        R4, #2, #5                     \n"
      "    SEND        #0, R0                         \n"
      "    SEND        #1, R1                         \n"
      "    SEND        #2, R2                         \n"
      "    SEND        #3, R3                         \n"
      "    SEND        #4, R4                         \n"
      "    RET                                        \n";

   jit_handle_t h1 = jit_assemble(j, ident_new("myfunc14"), text1);

   jit_func_t *f = jit_get_func(j, h1);
   jit_do_lvn(f);

   // INT_MIN / -1 and negative exponents must not be folded (or turned into SHL)
   ck_assert_int_eq(f->irbuf[0].op, J_DIV);
   ck_assert_int_eq(f->irbuf[1].op, J_DIV);
   ck_assert_int_eq(f->irbuf[2].op, MACRO_EXP);
   ck_assert_int_eq(f->irbuf[3].op, MACRO_EXP);
   check_unary(f, 4, J_MOV, CONST(32));

   int64_t r = 123;
   ck_assert(!ipow_safe(2, -1, &r));

   jit_free(j);
}
END_TEST

START_TEST(test_lvn15)
{
   jit_t *j = jit_new(NULL, NULL);

   // R32-6: MUL with overflow/carry cc must not drop flags on constant/identity
   // rewrites, and MUL with cc=NONE and constant arg1 must preserve INT64 kind.
   // R32-7: $EXP with a register holding constant 2 must emit J_SHL #1, exp
   // (INT64 kind), not J_SHL R1, exp (REG kind).
   const char *text =
      "    CMP.EQ      #1, #1         \n"
      "    MUL.32.O    R1, R0, #0     \n"
      "    MUL.32.O    R2, R0, #1     \n"
      "    MUL.32.O    R3, #2, #3     \n"
      "    MUL.32      R4, #1, #7     \n"
      "    MOV         R5, #2         \n"
      "    $EXP        R6, R5, R0     \n"
      "    SEND        #0, R1         \n"
      "    SEND        #1, R2         \n"
      "    SEND        #2, R3         \n"
      "    SEND        #3, R4         \n"
      "    SEND        #4, R6         \n"
      "    RET                        \n";

   jit_handle_t h = jit_assemble(j, ident_new("myfunc15"), text);

   jit_func_t *f = jit_get_func(j, h);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[1].op, J_MUL);
   ck_assert_int_eq(f->irbuf[1].cc, JIT_CC_O);
   ck_assert_int_eq(f->irbuf[2].op, J_MUL);
   ck_assert_int_eq(f->irbuf[2].cc, JIT_CC_O);
   ck_assert_int_eq(f->irbuf[3].op, J_MUL);
   ck_assert_int_eq(f->irbuf[3].cc, JIT_CC_O);

   check_unary(f, 4, J_MOV, CONST(7));

   ck_assert_int_eq(f->irbuf[6].op, J_SHL);
   ck_assert_int_eq(f->irbuf[6].arg1.kind, JIT_VALUE_INT64);
   ck_assert_int_eq(f->irbuf[6].arg1.int64, 1);

   jit_free(j);
}
END_TEST

START_TEST(test_lvn16)
{
   jit_t *j = jit_new(NULL, NULL);

   // Duplicate trapping arithmetic ops must not be CSE'd to J_MOV because
   // that would drop the overflow flag write.
   const char *text =
      "    MUL.32.O    R1, R0, R2     \n"
      "    CMP.EQ      R1, #0         \n"
      "    MUL.32.O    R3, R0, R2     \n"
      "    SEND        #0, R1         \n"
      "    SEND        #1, R3         \n"
      "    RET                        \n";

   jit_handle_t h = jit_assemble(j, ident_new("myfunc16"), text);

   jit_func_t *f = jit_get_func(j, h);
   jit_do_lvn(f);

   ck_assert_int_eq(f->irbuf[0].op, J_MUL);
   ck_assert_int_eq(f->irbuf[0].cc, JIT_CC_O);
   ck_assert_int_eq(f->irbuf[2].op, J_MUL);
   ck_assert_int_eq(f->irbuf[2].cc, JIT_CC_O);

   jit_free(j);
}
END_TEST

static unsigned count_cache_objs(const char *dir, size_t *total_bytes,
                                 char **first_file)
{
   unsigned count = 0;
   if (total_bytes != NULL)
      *total_bytes = 0;
   if (first_file != NULL)
      *first_file = NULL;

   DIR *root = opendir(dir);
   if (root == NULL)
      return 0;

   struct dirent *de;
   while ((de = readdir(root)) != NULL) {
      if (de->d_name[0] == '\0' || de->d_name[1] == '\0'
          || de->d_name[2] != '\0'
          || !isxdigit((unsigned char)de->d_name[0])
          || !isxdigit((unsigned char)de->d_name[1]))
         continue;

      char *sub LOCAL = xasprintf("%s/%s", dir, de->d_name);
      DIR *sd = opendir(sub);
      if (sd == NULL)
         continue;

      struct dirent *fe;
      while ((fe = readdir(sd)) != NULL) {
         const size_t nlen = strlen(fe->d_name);
         if (nlen >= 3 && strcmp(fe->d_name + nlen - 2, ".o") == 0) {
            char *fpath = xasprintf("%s/%s", sub, fe->d_name);
            struct stat st;
            if (stat(fpath, &st) == 0 && S_ISREG(st.st_mode)) {
               count++;
               if (total_bytes != NULL)
                  *total_bytes += (size_t)st.st_size;
               if (first_file != NULL && *first_file == NULL)
                  *first_file = fpath;
               else
                  free(fpath);
            }
            else
               free(fpath);
         }
      }
      closedir(sd);
   }
   closedir(root);
   return count;
}

static void rm_cache_dir(const char *dir)
{
   DIR *root = opendir(dir);
   if (root != NULL) {
      struct dirent *de;
      while ((de = readdir(root)) != NULL) {
         if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
         char *p LOCAL = xasprintf("%s/%s", dir, de->d_name);
         struct stat st;
         if (stat(p, &st) == 0 && S_ISDIR(st.st_mode))
            rm_cache_dir(p);
         else
            (void)unlink(p);
      }
      closedir(root);
   }
   (void)rmdir(dir);
}

START_TEST(test_cache_sha256)
{
   static const struct {
      const char *input;
      const char *hex;
   } vectors[] = {
      { "",
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
      { "abc",
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
      { "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" },
   };

   for (size_t i = 0; i < ARRAY_LEN(vectors); i++) {
      jit_cache_key_t key;
      jit_cache_sha256(vectors[i].input, strlen(vectors[i].input), key.bytes);
      char hex[65];
      jit_cache_hex(&key, hex);
      ck_assert_str_eq(hex, vectors[i].hex);
   }

   // Many blocks: one million times 'a'
   char *million LOCAL = xmalloc(1000000);
   memset(million, 'a', 1000000);
   jit_cache_key_t key;
   jit_cache_sha256(million, 1000000, key.bytes);
   char hex[65];
   jit_cache_hex(&key, hex);
   ck_assert_str_eq(hex, "cdc76e5c9914fb9281a1c7e284d73e67"
                    "f1809a48a497200e046d39ccc7112cd0");
}
END_TEST

START_TEST(test_cache_eviction)
{
   char tmpl[] = "/tmp/nvc-jitcache-evict-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_size(OPT_JIT_CACHE_LIMIT, 4096);

   jit_cache_cfg_t cfg = { .code_model = 1, .reloc_mode = 0 };
   jit_cache_t *c = jit_cache_new("x86_64-pc-linux-gnu", "", "", "test", &cfg);
   fail_unless(jit_cache_enabled(c));

   uint8_t *payload LOCAL = xcalloc(2048);
   for (int i = 0; i < 6; i++) {
      memset(payload, i + 1, 2048);
      jit_cache_key_t k;
      memset(&k, i + 1, sizeof(k));
      jit_cache_store(c, &k, payload, 2048, NULL);
      if (i < 5)
         thread_sleep(2000);
   }

   size_t total = 0;
   const unsigned n = count_cache_objs(dir, &total, NULL);
   ck_assert_uint_gt(n, 0);
   ck_assert_uint_le(total, 4096);

   // Newest entry should still hit
   jit_cache_key_t last;
   memset(&last, 6, sizeof(last));
   void *out = NULL;
   size_t out_sz = 0;
   fail_unless(jit_cache_lookup(c, &last, &out, &out_sz));
   ck_assert_uint_eq(out_sz, 2048);
   free(out);

   jit_cache_free(c);
   rm_cache_dir(dir);
}
END_TEST

START_TEST(test_cache_ignores_parent_dir_objs)
{
   char tmpl[] = "/tmp/nvc-jitcache-parent-XXXXXX";
   char *parent = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(parent);

   char *dir LOCAL = xasprintf("%s/cache", parent);
   char *decoy_o LOCAL = xasprintf("%s/decoy.o", parent);
   char *decoy_tmp LOCAL = xasprintf("%s/.tmp.decoy", parent);

   uint8_t decoy_buf[8192];
   memset(decoy_buf, 0x33, sizeof(decoy_buf));
   int dfd = open(decoy_o, O_WRONLY | O_CREAT | O_TRUNC, 0644);
   ck_assert_int_ge(dfd, 0);
   ck_assert_int_eq(write(dfd, decoy_buf, sizeof(decoy_buf)),
                    (ssize_t)sizeof(decoy_buf));
   close(dfd);

   int tfd = open(decoy_tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
   ck_assert_int_ge(tfd, 0);
   close(tfd);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_size(OPT_JIT_CACHE_LIMIT, 4096);

   jit_cache_cfg_t cfg = { .code_model = 1, .reloc_mode = 0 };
   jit_cache_t *c = jit_cache_new("x86_64-pc-linux-gnu", "", "", "test", &cfg);
   fail_unless(jit_cache_enabled(c));

   uint8_t *payload LOCAL = xcalloc(2048);
   for (int i = 0; i < 4; i++) {
      memset(payload, i + 1, 2048);
      jit_cache_key_t k;
      memset(&k, i + 1, sizeof(k));
      jit_cache_store(c, &k, payload, 2048, NULL);
      if (i < 3)
         thread_sleep(2000);
   }

   size_t total = 0;
   const unsigned n = count_cache_objs(dir, &total, NULL);
   ck_assert_uint_gt(n, 0);
   ck_assert_uint_le(total, 4096);

   struct stat st;
   ck_assert_int_eq(stat(decoy_o, &st), 0);
   ck_assert_int_eq(st.st_size, (off_t)sizeof(decoy_buf));
   ck_assert_int_eq(stat(decoy_tmp, &st), 0);

   jit_cache_clear();
   ck_assert_uint_eq(count_cache_objs(dir, NULL, NULL), 0);
   ck_assert_int_eq(stat(decoy_o, &st), 0);
   ck_assert_int_eq(stat(decoy_tmp, &st), 0);

   jit_cache_free(c);
   rm_cache_dir(parent);
}
END_TEST

START_TEST(test_island_cpool)
{
   // An island load and store whose state pointer is the address of a
   // constant array has a constant-pool address and a variable element index
   mir_context_t *mc = get_mir();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("ISLAND_CPOOL"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_off = mir_offset_type(mu);
   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_type_t t_vec = mir_vec2_type(mu, 64, false);

   mir_set_result(mu, t_i64);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t idx = mir_add_param(mu, t_off, MIR_NULL_STAMP, ident_new("idx"));

   mir_value_t vals[4];
   for (int i = 0; i < 4; i++)
      vals[i] = mir_const(mu, t_i64, 100 + i);
   mir_value_t ca = mir_const_array(mu, mir_carray_type(mu, 4, t_i64), vals, 4);
   mir_value_t tbl = mir_build_address_of(mu, ca);
   mir_value_t state = tbl;

   mir_value_t zero = mir_const(mu, t_off, 0);
   mir_value_t minus1 = mir_const(mu, t_off, -1);

   mir_value_t row = mir_build_island_load(mu, t_vec, state, zero, minus1, idx);

   mir_build_return(mu, mir_build_cast(mu, t_i64, row));

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);

   jit_t *j = jit_new(get_registry(), mc);

   jit_handle_t h = jit_lazy_compile(j, ident_new("ISLAND_CPOOL"));
   for (int i = 0; i < 4; i++)
      ck_assert_int_eq(jit_call(j, h, NULL, (int64_t)i).integer, 100 + i);

   jit_free(j);
}
END_TEST

typedef struct {
   int      width;
   size_t   esz;
   uint64_t a0, a1;
   uint64_t b0, b1;
   uint64_t a0_alt, a1_alt;
   uint64_t b0_alt, b1_alt;
} packed_island_case_t;

static const packed_island_case_t packed_island_cases[] = {
   {  1,  1, 0x1ULL, 0, 0x1ULL, 0,
             0x0ULL, 0, 0x1ULL, 0 },
   {  8,  1, 0xffULL, 0, 0x85ULL, 0,
             0x9aULL, 0, 0xf0ULL, 0 },
   { 13,  2, 0x1a5fULL, 0, 0x15a3ULL, 0,
             0x1fffULL, 0, 0x0801ULL, 0 },
   { 16,  2, 0x8000ULL, 0, 0xfaceULL, 0,
             0xffffULL, 0, 0x8001ULL, 0 },
   { 24,  4, 0x80a5c3ULL, 0, 0xf12345ULL, 0,
             0xffffffULL, 0, 0x800002ULL, 0 },
   { 32,  4, 0xdeadbeefULL, 0, 0x80000001ULL, 0,
             0x87654321ULL, 0, 0xffffffffULL, 0 },
   { 48,  8, 0x8000deadbeefULL, 0, 0xfedcba987654ULL, 0,
             0xffffffffffffULL, 0, 0x800000000001ULL, 0 },
   { 64,  8, 0x8000112233445566ULL, 0, 0xfedcba9876543210ULL, 0,
             0xffffffffffffffffULL, 0, 0x8000000000000001ULL, 0 },
   { 72, 16, 0xdeadbeefcafebabeULL, 0x85ULL, 0x8000000000000001ULL, 0xf3ULL,
             0x1122334455667788ULL, 0xffULL, 0xfedcba9876543210ULL, 0x80ULL },
};

static const int64_t PACKED_A_OFF    = 64;
static const int64_t PACKED_B_OFF    = 192;
static const int64_t PACKED_IN_A     = 320;
static const int64_t PACKED_IN_B     = 336;
static const int64_t PACKED_OUT_A    = 352;
static const int64_t PACKED_OUT_B    = 368;
static const int64_t PACKED_OUT2_A   = 384;
static const int64_t PACKED_OUT2_B   = 400;

static void build_island_packed_unit(const char *name, int width,
                                     bool is_vec4, bool has_b, int const_elem)
{
   mir_context_t *mc = get_mir();
   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_u8  = mir_int_type(mu, 0, 255);
   mir_type_t t_ptr = mir_pointer_type(mu, t_u8);
   mir_type_t t_off = mir_offset_type(mu);
   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_type_t t_vec = is_vec4
      ? mir_vec4_type(mu, width, false)
      : mir_vec2_type(mu, width, false);
   mir_type_t t_wide = width < 64
      ? (is_vec4 ? mir_vec4_type(mu, 64, false) : mir_vec2_type(mu, 64, false))
      : t_vec;

   mir_set_result(mu, t_i64);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t state = mir_add_param(mu, t_ptr, MIR_NULL_STAMP,
                                     ident_new("state"));
   mir_value_t elem_p = mir_add_param(mu, t_off, MIR_NULL_STAMP,
                                      ident_new("elem"));
   mir_value_t op = mir_add_param(mu, t_off, MIR_NULL_STAMP, ident_new("op"));

   mir_value_t elem = const_elem >= 0 ? mir_const(mu, t_off, const_elem) : elem_p;
   mir_value_t zero = mir_const(mu, t_off, 0);
   mir_value_t a_off = mir_const(mu, t_off, PACKED_A_OFF);
   mir_value_t b_off = mir_const(mu, t_off, has_b ? PACKED_B_OFF : -1);
   mir_value_t in_a = mir_const(mu, t_off, PACKED_IN_A);
   mir_value_t in_b = mir_const(mu, t_off, is_vec4 ? PACKED_IN_B : -1);
   mir_value_t out_a = mir_const(mu, t_off, PACKED_OUT_A);
   mir_value_t out_b = mir_const(mu, t_off, is_vec4 ? PACKED_OUT_B : -1);
   mir_value_t out2_a = mir_const(mu, t_off, PACKED_OUT2_A);
   mir_value_t out2_b = mir_const(mu, t_off, is_vec4 ? PACKED_OUT2_B : -1);

   mir_block_t b_store = mir_add_block(mu);
   mir_block_t b_rest  = mir_add_block(mu);
   mir_block_t b_load  = mir_add_block(mu);
   mir_block_t b_gvn   = mir_add_block(mu);

   mir_value_t is_store = mir_build_cmp(mu, MIR_CMP_EQ, op, zero);
   mir_build_cond(mu, is_store, b_store, b_rest);

   // op == 0: store packed
   mir_set_cursor(mu, b_store, MIR_APPEND);
   mir_value_t sval = mir_build_island_load(mu, t_vec, state, in_a, in_b, zero);
   mir_build_island_store_packed(mu, state, a_off, b_off, elem, sval);
   mir_build_return(mu, mir_const(mu, t_i64, 0));

   // op == 1: load packed (widen <64 to 64 without masking to test zext)
   mir_set_cursor(mu, b_rest, MIR_APPEND);
   mir_value_t is_load = mir_build_cmp(mu, MIR_CMP_EQ, op,
                                       mir_const(mu, t_off, 1));
   mir_build_cond(mu, is_load, b_load, b_gvn);

   mir_set_cursor(mu, b_load, MIR_APPEND);
   mir_value_t lval = mir_build_island_load_packed(mu, t_vec, state,
                                                   a_off, b_off, elem);
   if (width < 64)
      lval = mir_build_cast(mu, t_wide, lval);
   mir_build_island_store(mu, state, out_a, out_b, zero, lval);
   mir_build_return(mu, mir_const(mu, t_i64, 1));

   // op == 2: load -> store -> load to verify GVN does not CSE across store
   mir_set_cursor(mu, b_gvn, MIR_APPEND);
   mir_value_t g1 = mir_build_island_load_packed(mu, t_vec, state,
                                                 a_off, b_off, elem);
   mir_value_t gnew = mir_build_island_load(mu, t_vec, state, in_a, in_b, zero);
   mir_build_island_store_packed(mu, state, a_off, b_off, elem, gnew);
   mir_value_t g2 = mir_build_island_load_packed(mu, t_vec, state,
                                                 a_off, b_off, elem);
   if (width < 64) {
      g1 = mir_build_cast(mu, t_wide, g1);
      g2 = mir_build_cast(mu, t_wide, g2);
   }
   mir_build_island_store(mu, state, out_a, out_b, zero, g1);
   mir_build_island_store(mu, state, out2_a, out2_b, zero, g2);
   mir_build_return(mu, mir_const(mu, t_i64, 2));

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);
}

static void put_packed_bytes(uint8_t *dst, size_t esz, uint64_t lo, uint64_t hi)
{
   if (esz <= 8)
      memcpy(dst, &lo, esz);
   else {
      memcpy(dst, &lo, 8);
      memcpy(dst + 8, &hi, esz - 8);
   }
}

static void check_island_packed_tier(jit_t *j, bool compiled)
{
   static const struct {
      const char *tag;
      bool        is_vec4;
      bool        has_b;
      int         const_elem;
   } modes[] = {
      { "V4_B_RT",  true,  true,  -1 },
      { "V4_B_C2",  true,  true,   2 },
      { "V4_NB_RT", true,  false, -1 },
      { "V2_B_RT",  false, true,  -1 },
      { "V2_NB_C1", false, false,  1 },
   };

   for (size_t ci = 0; ci < ARRAY_LEN(packed_island_cases); ci++) {
      const packed_island_case_t *c = &packed_island_cases[ci];
      const int nwords = (c->width + 63) / 64;
      const uint64_t dirty_lo = c->width < 64
         ? ~((UINT64_C(1) << c->width) - 1) : 0;
      const uint64_t dirty_hi = c->width > 64 && (c->width & 63)
         ? ~((UINT64_C(1) << (c->width & 63)) - 1) : 0;

      for (size_t mi = 0; mi < ARRAY_LEN(modes); mi++) {
         char name[64];
         snprintf(name, sizeof(name), "ISLAND_PACKED_%d_%s",
                  c->width, modes[mi].tag);
         jit_handle_t h = jit_lazy_compile(j, ident_new(name));

         const int e_lo = modes[mi].const_elem >= 0 ? modes[mi].const_elem : 0;
         const int e_hi = modes[mi].const_elem >= 0 ? modes[mi].const_elem : 3;

         for (int elem = e_lo; elem <= e_hi; elem++) {
            uint64_t raw[64];
            uint8_t *buf = (uint8_t *)raw;

            // 1. Store packed: check exact stride, top_mask, and no clobber
            uint8_t expect[320];
            for (size_t i = 0; i < sizeof(expect); i++)
               buf[i] = expect[i] = (uint8_t)(0xA5 ^ (i * 37 + 13));

            uint64_t in_a[2] = { c->a0 | dirty_lo, c->a1 | dirty_hi };
            uint64_t in_b[2] = { c->b0 | dirty_lo, c->b1 | dirty_hi };
            memcpy(buf + PACKED_IN_A, in_a, 16);
            memcpy(buf + PACKED_IN_B, in_b, 16);

            ck_assert_int_eq(
               jit_call(j, h, NULL, buf, (int64_t)elem, (int64_t)0).integer, 0);

            put_packed_bytes(expect + PACKED_A_OFF + elem * c->esz,
                             c->esz, c->a0, c->a1);
            if (modes[mi].has_b) {
               if (modes[mi].is_vec4)
                  put_packed_bytes(expect + PACKED_B_OFF + elem * c->esz,
                                   c->esz, c->b0, c->b1);
               else
                  memset(expect + PACKED_B_OFF + elem * c->esz, 0, c->esz);
            }

            ck_assert_msg(memcmp(buf, expect, sizeof(expect)) == 0,
                          "%s elem=%d store mismatch (compiled=%d)",
                          name, elem, compiled);

            // 2. Load packed: surround with 0xff bytes to prove exact width
            //    and zero-extension (j_uload, not sign-extending j_load)
            memset(buf, 0xff, 320);
            put_packed_bytes(buf + PACKED_A_OFF + elem * c->esz,
                             c->esz, c->a0, c->a1);
            if (modes[mi].has_b)
               put_packed_bytes(buf + PACKED_B_OFF + elem * c->esz,
                                c->esz, c->b0, c->b1);

            uint64_t out_a[2] = { UINT64_C(0xcccccccccccccccc),
                                  UINT64_C(0xcccccccccccccccc) };
            uint64_t out_b[2] = { UINT64_C(0xcccccccccccccccc),
                                  UINT64_C(0xcccccccccccccccc) };
            memcpy(buf + PACKED_OUT_A, out_a, 16);
            memcpy(buf + PACKED_OUT_B, out_b, 16);

            ck_assert_int_eq(
               jit_call(j, h, NULL, buf, (int64_t)elem, (int64_t)1).integer, 1);

            memcpy(out_a, buf + PACKED_OUT_A, 16);
            memcpy(out_b, buf + PACKED_OUT_B, 16);
            ck_assert_msg(out_a[0] == c->a0,
                          "%s elem=%d load a0: got %"PRIx64" want %"PRIx64,
                          name, elem, out_a[0], c->a0);
            if (nwords > 1)
               ck_assert_msg(out_a[1] == c->a1,
                             "%s elem=%d load a1: got %"PRIx64" want %"PRIx64,
                             name, elem, out_a[1], c->a1);
            if (modes[mi].is_vec4) {
               const uint64_t wb0 = modes[mi].has_b ? c->b0 : 0;
               const uint64_t wb1 = modes[mi].has_b ? c->b1 : 0;
               ck_assert_msg(out_b[0] == wb0,
                             "%s elem=%d load b0: got %"PRIx64" want %"PRIx64,
                             name, elem, out_b[0], wb0);
               if (nwords > 1)
                  ck_assert_msg(out_b[1] == wb1,
                                "%s elem=%d load b1: got %"PRIx64" want %"PRIx64,
                                name, elem, out_b[1], wb1);
            }

            // 3. GVN check: load -> store(alt) -> load must see old then alt
            uint64_t alt_a[2] = { c->a0_alt | dirty_lo, c->a1_alt | dirty_hi };
            uint64_t alt_b[2] = { c->b0_alt | dirty_lo, c->b1_alt | dirty_hi };
            memcpy(buf + PACKED_IN_A, alt_a, 16);
            memcpy(buf + PACKED_IN_B, alt_b, 16);

            ck_assert_int_eq(
               jit_call(j, h, NULL, buf, (int64_t)elem, (int64_t)2).integer, 2);

            uint64_t out2_a[2], out2_b[2];
            memcpy(out_a, buf + PACKED_OUT_A, 16);
            memcpy(out_b, buf + PACKED_OUT_B, 16);
            memcpy(out2_a, buf + PACKED_OUT2_A, 16);
            memcpy(out2_b, buf + PACKED_OUT2_B, 16);

            ck_assert_uint_eq(out_a[0], c->a0);
            ck_assert_uint_eq(out2_a[0], c->a0_alt);
            if (nwords > 1) {
               ck_assert_uint_eq(out_a[1], c->a1);
               ck_assert_uint_eq(out2_a[1], c->a1_alt);
            }
            if (modes[mi].is_vec4) {
               const uint64_t wb0 = modes[mi].has_b ? c->b0 : 0;
               const uint64_t wb0_alt = modes[mi].has_b ? c->b0_alt : 0;
               ck_assert_uint_eq(out_b[0], wb0);
               ck_assert_uint_eq(out2_b[0], wb0_alt);
               if (nwords > 1) {
                  const uint64_t wb1 = modes[mi].has_b ? c->b1 : 0;
                  const uint64_t wb1_alt = modes[mi].has_b ? c->b1_alt : 0;
                  ck_assert_uint_eq(out_b[1], wb1);
                  ck_assert_uint_eq(out2_b[1], wb1_alt);
               }
            }
         }

         if (compiled)
            ck_assert_ptr_ne(jit_get_func(j, h)->entry, jit_interp);
         else
            ck_assert_ptr_eq(jit_get_func(j, h)->entry, jit_interp);
      }
   }
}

START_TEST(test_island_packed_ops)
{
   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);

   static const struct {
      const char *tag;
      bool        is_vec4;
      bool        has_b;
      int         const_elem;
   } modes[] = {
      { "V4_B_RT",  true,  true,  -1 },
      { "V4_B_C2",  true,  true,   2 },
      { "V4_NB_RT", true,  false, -1 },
      { "V2_B_RT",  false, true,  -1 },
      { "V2_NB_C1", false, false,  1 },
   };

   for (size_t ci = 0; ci < ARRAY_LEN(packed_island_cases); ci++) {
      for (size_t mi = 0; mi < ARRAY_LEN(modes); mi++) {
         char name[64];
         snprintf(name, sizeof(name), "ISLAND_PACKED_%d_%s",
                  packed_island_cases[ci].width, modes[mi].tag);
         build_island_packed_unit(name, packed_island_cases[ci].width,
                                  modes[mi].is_vec4, modes[mi].has_b,
                                  modes[mi].const_elem);
      }
   }

   jit_t *j = jit_new(get_registry(), get_mir());
   check_island_packed_tier(j, false);   // Interpreted
   jit_free(j);

#ifdef ENABLE_LLVM
   j = jit_new(get_registry(), get_mir());
   jit_register_llvm_plugin(j);
   check_island_packed_tier(j, true);    // LLVM compiled
   jit_free(j);
#endif
}
END_TEST

static jit_handle_t build_shift_unit(jit_t *j, const char *name,
                                     mir_vec_op_t op)
{
   mir_context_t *mc = get_mir();

   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_type_t t_vec = mir_vec2_type(mu, 60, true);

   mir_set_result(mu, t_i64);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t x = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("x"));
   mir_value_t n = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("n"));

   mir_value_t r = mir_build_binary(mu, op, t_vec, mir_build_cast(mu, t_vec, x),
                                    mir_build_cast(mu, t_vec, n));
   mir_build_return(mu, mir_build_cast(mu, t_i64, r));

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);

   return jit_lazy_compile(j, ident_new(name));
}

static void check_shift_range(jit_t *j, bool compiled)
{
   // A shift by 64 or more places: an arithmetic shift right fills with
   // the sign, the others give zero (the LLVM shift is poison there)
   static const struct {
      mir_vec_op_t op;
      const char  *name;
      int64_t      x, n, expect;
   } cases[] = {
      { MIR_VEC_SRA, "SHIFT_RANGE_SRA", -0x4b78de7, 64, -1 },
      { MIR_VEC_SRA, "SHIFT_RANGE_SRA", -0x4b78de7, 127, -1 },
      { MIR_VEC_SRA, "SHIFT_RANGE_SRA", 0x4b78de7, 100, 0 },
      { MIR_VEC_SRA, "SHIFT_RANGE_SRA", -0x4b78de7, 4, -0x4b78de7 >> 4 },
      { MIR_VEC_SRL, "SHIFT_RANGE_SRL", -0x4b78de7, 64, 0 },
      { MIR_VEC_SLL, "SHIFT_RANGE_SLL", -0x4b78de7, 70, 0 },
   };

   const uint64_t mask = (UINT64_C(1) << 60) - 1;
   for (int i = 0; i < ARRAY_LEN(cases); i++) {
      jit_handle_t h = jit_lazy_compile(j, ident_new(cases[i].name));
      const int64_t r = jit_call(j, h, NULL, cases[i].x, cases[i].n).integer;
      ck_assert_msg((r & mask) == (cases[i].expect & mask),
                    "%s %"PRIi64" by %"PRIi64": %"PRIx64, cases[i].name,
                    cases[i].x, cases[i].n, r & mask);
      if (compiled)
         ck_assert_ptr_ne(jit_get_func(j, h)->entry, jit_interp);
   }
}

START_TEST(test_shift_range)
{
   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);

   jit_t *j = jit_new(get_registry(), get_mir());
   build_shift_unit(j, "SHIFT_RANGE_SRA", MIR_VEC_SRA);
   build_shift_unit(j, "SHIFT_RANGE_SRL", MIR_VEC_SRL);
   build_shift_unit(j, "SHIFT_RANGE_SLL", MIR_VEC_SLL);

   check_shift_range(j, false);   // Interpreted
#ifdef ENABLE_LLVM
   jit_free(j);

   j = jit_new(get_registry(), get_mir());
   jit_register_llvm_plugin(j);
   check_shift_range(j, true);
#endif

   jit_free(j);
}
END_TEST

static jit_handle_t build_vec2_mask_unit(jit_t *j, const char *name)
{
   mir_context_t *mc = get_mir();
   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_type_t t_u8  = mir_int_type(mu, 0, 255);
   mir_type_t t_v8  = mir_vec2_type(mu, 8, false);
   mir_set_result(mu, t_i64);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t x_u8 = mir_add_param(mu, t_u8, MIR_NULL_STAMP, ident_new("x"));
   mir_value_t y_u8 = mir_add_param(mu, t_u8, MIR_NULL_STAMP, ident_new("y"));

   // Overflowing U8 add leaves bit 8 set in the 64-bit JIT register (0x100)
   mir_value_t sum = mir_build_add(mu, t_u8, x_u8, y_u8);
   mir_value_t v_zero = mir_build_cast(mu, t_v8, sum);
   mir_value_t c_zero = mir_const_vec(mu, t_v8, 0, 0);
   mir_value_t c_one  = mir_const_vec(mu, t_v8, 1, 0);
   mir_value_t c_ff   = mir_const_vec(mu, t_v8, 0xff, 0);

   // Bit 0: LOG_EQ(0x100 masked to 8b, 0) == 1
   mir_value_t b0 = mir_build_binary(mu, MIR_VEC_LOG_EQ, t_v8, v_zero, c_zero);
   // Bit 1: LOG_NEQ(0x100 masked to 8b, 0) == 0
   mir_value_t b1 = mir_build_binary(mu, MIR_VEC_LOG_NEQ, t_v8, v_zero, c_zero);
   // Bit 2: LOG_OR(v_zero, 0) == 0
   mir_value_t b2 = mir_build_binary(mu, MIR_VEC_LOG_OR, t_v8, v_zero, c_zero);
   // Bit 3: LOG_AND(v_zero, 1) == 0
   mir_value_t b3 = mir_build_binary(mu, MIR_VEC_LOG_AND, t_v8, v_zero, c_one);
   // Bit 4: SRL(v_zero, 1) == 0 -> LOG_EQ(..., 0) == 1
   mir_value_t srl = mir_build_binary(mu, MIR_VEC_SRL, t_v8, v_zero, c_one);
   mir_value_t b4 = mir_build_binary(mu, MIR_VEC_LOG_EQ, t_v8, srl, c_zero);
   // Bit 5: LT(v_zero, 1) == 1
   mir_value_t b5 = mir_build_binary(mu, MIR_VEC_LT, t_v8, v_zero, c_one);
   // Bit 6: unary LOG_NOT(v_zero) == 1
   mir_value_t b6 = mir_build_unary(mu, MIR_VEC_LOG_NOT, t_v8, v_zero);
   // Bit 7: unary BIT_OR(v_zero) == 0
   mir_value_t b7 = mir_build_unary(mu, MIR_VEC_BIT_OR, t_v8, v_zero);
   // Bit 8: unary BIT_AND(BIT_NOT(v_zero)) == 1 (all 8 bits 1)
   mir_value_t inv = mir_build_unary(mu, MIR_VEC_BIT_NOT, t_v8, v_zero);
   mir_value_t b8 = mir_build_unary(mu, MIR_VEC_BIT_AND, t_v8, inv);
   // Bit 9: LOG_EQ(inv, 0xff) == 1
   mir_value_t b9 = mir_build_binary(mu, MIR_VEC_LOG_EQ, t_v8, inv, c_ff);

   mir_value_t bits[10] = { b0, b1, b2, b3, b4, b5, b6, b7, b8, b9 };
   mir_value_t acc = mir_const(mu, t_i64, 0);
   for (int i = 0; i < 10; i++) {
      mir_value_t ci = mir_build_cast(mu, t_i64, bits[i]);
      mir_value_t sh = mir_build_mul(mu, t_i64, ci,
                                     mir_const(mu, t_i64, INT64_C(1) << i));
      acc = mir_build_add(mu, t_i64, acc, sh);
   }
   mir_build_return(mu, acc);

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);
   return jit_lazy_compile(j, ident_new(name));
}

START_TEST(test_vec2_high_bits_masking)
{
   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);

   // Expected bitmask: b0=1, b1=0, b2=0, b3=0, b4=1, b5=1, b6=1, b7=0, b8=1, b9=1
   const int64_t expect = (1 << 0) | (1 << 4) | (1 << 5) | (1 << 6)
      | (1 << 8) | (1 << 9);

   jit_t *j = jit_new(get_registry(), get_mir());
   jit_handle_t h = build_vec2_mask_unit(j, "VEC2_HIGH_MASK");
   const int64_t r_int = jit_call(j, h, NULL, 255, 1).integer;
   ck_assert_int_eq(r_int, expect);
#ifdef ENABLE_LLVM
   jit_free(j);
   j = jit_new(get_registry(), get_mir());
   jit_register_llvm_plugin(j);
   h = jit_lazy_compile(j, ident_new("VEC2_HIGH_MASK"));
   const int64_t r_llvm = jit_call(j, h, NULL, 255, 1).integer;
   ck_assert_int_eq(r_llvm, expect);
   ck_assert_ptr_ne(jit_get_func(j, h)->entry, jit_interp);
#endif
   jit_free(j);
}
END_TEST

#ifdef ENABLE_LLVM
START_TEST(test_llvm_no_slp)
{
   // The island optimisation pipeline must not run the SLP vectorizer: it
   // dominated the compile time of large island functions.  Eight byte
   // compares of unrelated values against a constant array are the pattern
   // it turns into vector instructions.
   const char *name = "WORK.SLP.$vhdl_island_slp";
   const char *dump = "WORK.SLP.$vhdl_island_slp.final.ll";
   const char *initial = "WORK.SLP.$vhdl_island_slp.initial.ll";

   // The cache makes the constant pool a symbol, which SLP can see through
   char tmpl[] = "/tmp/nvc-jit-slp-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);
   opt_set_str(OPT_LLVM_VERBOSE, "$vhdl_island_slp");

   mir_context_t *mc = get_mir();

   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_off = mir_offset_type(mu);
   mir_type_t t_u8 = mir_int_type(mu, 0, 255);
   mir_type_t t_bool = mir_bool_type(mu);

   mir_set_result(mu, t_bool);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t p = mir_add_param(mu, mir_pointer_type(mu, t_u8),
                                 MIR_NULL_STAMP, ident_new("p"));

   mir_value_t vals[8];
   for (int i = 0; i < 8; i++)
      vals[i] = mir_const(mu, t_u8, 3 * i + 1);
   mir_value_t ca = mir_const_array(mu, mir_carray_type(mu, 8, t_u8), vals, 8);
   mir_value_t tbl = mir_build_address_of(mu, ca);

   mir_value_t acc = mir_const(mu, t_bool, 1);
   for (int i = 0; i < 8; i++) {
      mir_value_t off = mir_const(mu, t_off, i);
      mir_value_t a = mir_build_load(mu, mir_build_array_ref(mu, p, off));
      mir_value_t b = mir_build_load(mu, mir_build_array_ref(mu, tbl, off));
      acc = mir_build_and(mu, acc, mir_build_cmp(mu, MIR_CMP_EQ, a, b));
   }

   mir_build_return(mu, acc);

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);

   jit_t *j = jit_new(get_registry(), mc);
   jit_register_llvm_plugin(j);

   uint8_t d[8];
   for (int i = 0; i < 8; i++)
      d[i] = 3 * i + 1;

   jit_handle_t h = jit_lazy_compile(j, ident_new(name));
   ck_assert_int_eq(jit_call(j, h, NULL, d).integer, 1);
   d[5]++;
   ck_assert_int_eq(jit_call(j, h, NULL, d).integer, 0);

   jit_free(j);

   FILE *f = fopen(dump, "r");
   ck_assert_ptr_nonnull(f);

   char line[1024];
   bool vectors = false;
   while (fgets(line, sizeof(line), f)) {
      if (strstr(line, " x i") != NULL && strchr(line, '<') != NULL)
         vectors = true;
   }
   fclose(f);
   unlink(initial);
   unlink(dump);

   rm_cache_dir(dir);
   opt_set_str(OPT_LLVM_VERBOSE, NULL);

   ck_assert(!vectors);
}
END_TEST
#endif

START_TEST(test_cache_multi_instance)
{
   char tmpl[] = "/tmp/nvc-jitcache-share-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);

   jit_t *j = jit_new(NULL, NULL);

   const char *text_callee0 =
      "    RECV    R0, #0    \n"
      "    ADD     R0, R0, #10 \n"
      "    SEND    #0, R0    \n"
      "    RET               \n";
   const char *text_callee1 =
      "    RECV    R0, #0    \n"
      "    ADD     R0, R0, #20 \n"
      "    SEND    #0, R0    \n"
      "    RET               \n";

   const char *text_caller0 =
      "    RECV    R0, #0    \n"
      "    SEND    #0, R0    \n"
      "    CALL    <CALLEE0> \n"
      "    RECV    R1, #0    \n"
      "    SEND    #0, R1    \n"
      "    RET               \n";
   const char *text_caller1 =
      "    RECV    R0, #0    \n"
      "    SEND    #0, R0    \n"
      "    CALL    <CALLEE1> \n"
      "    RECV    R1, #0    \n"
      "    SEND    #0, R1    \n"
      "    RET               \n";

   (void)jit_assemble(j, ident_new("CALLEE0"), text_callee0);
   (void)jit_assemble(j, ident_new("CALLEE1"), text_callee1);
   jit_handle_t h0 = jit_assemble(j, ident_new("CALLER0"), text_caller0);
   jit_handle_t h1 = jit_assemble(j, ident_new("CALLER1"), text_caller1);

   jit_cache_cfg_t cfg = { .code_model = 1, .reloc_mode = 0 };
   jit_cache_t *c = jit_cache_new("x86_64-pc-linux-gnu", "", "", "test", &cfg);

   jit_func_t *f0 = jit_get_func(j, h0);
   jit_func_t *f1 = jit_get_func(j, h1);

   jit_cache_key_t k0, k1, k1_o2;
   void **r0 = NULL, **r1 = NULL, **r2 = NULL;
   unsigned nr0 = 0, nr1 = 0, nr2 = 0;
   jit_cache_prepare(c, f0, false, 1, &k0, &r0, &nr0, NULL);
   jit_cache_prepare(c, f1, false, 1, &k1, &r1, &nr1, NULL);
   jit_cache_prepare(c, f0, false, 2, &k1_o2, &r2, &nr2, NULL);

   ck_assert_uint_eq(nr0, 1);
   ck_assert_uint_eq(nr1, 1);
   ck_assert_mem_eq(k0.bytes, k1.bytes, sizeof(k0.bytes));
   ck_assert_int_ne(memcmp(k0.bytes, k1_o2.bytes, sizeof(k0.bytes)), 0);
   ck_assert_ptr_ne(r0[0], r1[0]);

   free(r0);
   free(r1);
   free(r2);
   jit_cache_free(c);
   jit_free(j);
   rm_cache_dir(dir);
}
END_TEST

#ifdef ENABLE_LLVM
START_TEST(test_llvm_huge_reopt)
{
   // A huge island function is first compiled without optimisation, then
   // again with optimisation once hot, and an earlier run's optimised code
   // is installed from the cache straight away
   const char *name = "WORK.BIG.$island_comb0";
   const int nops = 17000;   // At least two JIT instructions each

   char tmpl[] = "/tmp/nvc-jit-reopt-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);
   opt_set_int(OPT_JIT_REOPT_THRESHOLD, 3);

   mir_context_t *mc = get_mir();

   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_set_result(mu, t_int);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t x = mir_add_param(mu, t_int, MIR_NULL_STAMP, ident_new("x"));

   mir_value_t three = mir_const(mu, t_int, 3);
   mir_value_t acc = x;
   for (int i = 0; i < nops; i++) {
      if (i > 0 && i % 4000 == 0) {
         // Short blocks: see test_llvm_huge_block_no_reopt
         mir_block_t next = mir_add_block(mu);
         mir_build_jump(mu, next);
         mir_set_cursor(mu, next, MIR_APPEND);
      }
      acc = mir_build_add(mu, t_int, mir_build_mul(mu, t_int, acc, three), x);
   }

   mir_build_return(mu, acc);

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);

   uint64_t expect[4];
   for (int k = 0; k < 4; k++) {
      uint64_t a = k + 1;
      for (int i = 0; i < nops; i++)
         a = a * 3 + (k + 1);
      expect[k] = a;
   }

   for (int run = 0; run < 2; run++) {
      jit_t *j = jit_new(get_registry(), mc);
      jit_register_llvm_plugin(j);

      jit_handle_t h = jit_lazy_compile(j, ident_new(name));
      jit_func_t *f = jit_get_func(j, h);

      for (int k = 0; k < 4; k++) {
         const int64_t r = jit_call(j, h, NULL, (int64_t)(k + 1)).integer;
         ck_assert_int_eq(r, (int64_t)expect[k]);
         ck_assert_ptr_ne(f->entry, jit_interp);
         ck_assert_uint_gt(f->nirs, 32768);

         if (run == 0 && k < 2) {
            // Unoptimised code behind the call counting entry point
            ck_assert_int_eq(f->reopt, 0);
            ck_assert_ptr_nonnull(f->reopt_entry);
            ck_assert_ptr_ne(f->entry, f->reopt_entry);
         }
         else {
            // The third call compiled it again, or an earlier run did
            ck_assert_int_eq(f->reopt, 1);
            ck_assert_ptr_ne(f->entry, f->reopt_entry);
            if (run == 1)
               ck_assert_ptr_null(f->reopt_entry);
         }
      }

      jit_free(j);
   }

   rm_cache_dir(dir);
   opt_set_int(OPT_JIT_REOPT_THRESHOLD, 20000);
}
END_TEST

START_TEST(test_llvm_huge_block_no_reopt)
{
   // Optimised code generation time grows faster than linearly with the
   // length of a basic block and cannot be interrupted, so a huge island
   // function with a very long block keeps its unoptimised code
   const char *name = "WORK.BIG.$island_comb1";
   const int nops = 33000;   // At least two JIT instructions each, one block

   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);
   opt_set_int(OPT_JIT_REOPT_THRESHOLD, 1);

   mir_context_t *mc = get_mir();

   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_set_result(mu, t_int);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t x = mir_add_param(mu, t_int, MIR_NULL_STAMP, ident_new("x"));

   mir_value_t three = mir_const(mu, t_int, 3);
   mir_value_t acc = x;
   for (int i = 0; i < nops; i++)
      acc = mir_build_add(mu, t_int, mir_build_mul(mu, t_int, acc, three), x);

   mir_build_return(mu, acc);

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);

   jit_t *j = jit_new(get_registry(), mc);
   jit_register_llvm_plugin(j);

   jit_handle_t h = jit_lazy_compile(j, ident_new(name));
   jit_func_t *f = jit_get_func(j, h);

   for (int k = 0; k < 3; k++) {
      uint64_t expect = k + 1;
      for (int i = 0; i < nops; i++)
         expect = expect * 3 + (k + 1);

      const int64_t r = jit_call(j, h, NULL, (int64_t)(k + 1)).integer;
      ck_assert_int_eq(r, (int64_t)expect);
      ck_assert_ptr_ne(f->entry, jit_interp);
      ck_assert_uint_gt(f->nirs, 65536);
      ck_assert_int_eq(f->reopt, 0);
      ck_assert_ptr_null(f->reopt_entry);
   }

   jit_free(j);
   opt_set_int(OPT_JIT_REOPT_THRESHOLD, 20000);
}
END_TEST
#endif

START_TEST(test_cache_binary_id)
{
   const char *id1 = jit_cache_binary_id();
   const char *id2 = jit_cache_binary_id();
   ck_assert_ptr_nonnull(id1);
   ck_assert_uint_gt(strlen(id1), 0);
   ck_assert_str_eq(id1, id2);
#if defined(__linux__)
   ck_assert(strncmp(id1, "elf-build-id:", 13) == 0
             || strncmp(id1, "file-sha256:", 12) == 0);
#endif

   char tmpl[] = "/tmp/nvc-jitcache-binid-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   char *p1 LOCAL = xasprintf("%s/bin1", dir);
   char *p2 LOCAL = xasprintf("%s/bin2", dir);
   char *p3 LOCAL = xasprintf("%s/bin3", dir);

   FILE *fp = fopen(p1, "wb");
   ck_assert_ptr_nonnull(fp);
   fwrite("nvc-binary-content-A", 1, 20, fp);
   fclose(fp);

   fp = fopen(p2, "wb");
   ck_assert_ptr_nonnull(fp);
   fwrite("nvc-binary-content-B", 1, 20, fp);
   fclose(fp);

   fp = fopen(p3, "wb");
   ck_assert_ptr_nonnull(fp);
   fwrite("nvc-binary-content-A", 1, 20, fp);
   fclose(fp);

   char *fid1 LOCAL = jit_cache_file_id(p1);
   char *fid2 LOCAL = jit_cache_file_id(p2);
   char *fid3 LOCAL = jit_cache_file_id(p3);
   ck_assert_ptr_nonnull(fid1);
   ck_assert_ptr_nonnull(fid2);
   ck_assert_ptr_nonnull(fid3);
   ck_assert_str_eq(fid1, fid3);
   ck_assert_str_ne(fid1, fid2);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);

   jit_t *j = jit_new(NULL, NULL);
   const char *text =
      "    RECV    R0, #0    \n"
      "    ADD     R0, R0, #1    \n"
      "    SEND    #0, R0    \n"
      "    RET               \n";
   jit_handle_t h = jit_assemble(j, ident_new("BINID_FN"), text);
   jit_func_t *f = jit_get_func(j, h);

   jit_cache_cfg_t cfg = { .code_model = 1, .reloc_mode = 0 };
   char *fp1 LOCAL = xasprintf("1.24:same-sha:%s", fid1);
   char *fp2 LOCAL = xasprintf("1.24:same-sha:%s", fid2);
   char *fp3 LOCAL = xasprintf("1.24:same-sha:%s", fid3);

   jit_cache_t *c1 = jit_cache_new("x86_64-pc-linux-gnu", "", "", fp1, &cfg);
   jit_cache_t *c2 = jit_cache_new("x86_64-pc-linux-gnu", "", "", fp2, &cfg);
   jit_cache_t *c3 = jit_cache_new("x86_64-pc-linux-gnu", "", "", fp3, &cfg);

   jit_cache_key_t k1, k2, k3;
   void **r1 = NULL, **r2 = NULL, **r3 = NULL;
   unsigned nr1 = 0, nr2 = 0, nr3 = 0;
   jit_cache_prepare(c1, f, false, 1, &k1, &r1, &nr1, NULL);
   jit_cache_prepare(c2, f, false, 1, &k2, &r2, &nr2, NULL);
   jit_cache_prepare(c3, f, false, 1, &k3, &r3, &nr3, NULL);

   ck_assert_mem_eq(k1.bytes, k3.bytes, sizeof(k1.bytes));
   ck_assert_int_ne(memcmp(k1.bytes, k2.bytes, sizeof(k1.bytes)), 0);

   free(r1);
   free(r2);
   free(r3);
   jit_cache_free(c1);
   jit_cache_free(c2);
   jit_cache_free(c3);
   jit_free(j);
   (void)unlink(p1);
   (void)unlink(p2);
   (void)unlink(p3);
   rm_cache_dir(dir);
}
END_TEST

#ifdef ENABLE_LLVM
START_TEST(test_cache_cold_warm_and_corrupt)
{
   char tmpl[] = "/tmp/nvc-jitcache-e2e-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   input_from_file(TESTDIR "/jit/context1.vhd");
   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);

   // Cold run populates cache
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      jit_handle_t fn2 = compile_for_test(j, "WORK.PACK.NESTED_GET_ELT(N)I");
      ck_assert_int_eq(jit_call(j, fn1, ctx, 1).integer, 10);
      ck_assert_int_eq(jit_call(j, fn1, ctx, 2).integer, 20);
      ck_assert_int_eq(jit_call(j, fn2, ctx, 5).integer, 50);

      jit_func_t *f1 = jit_get_func(j, fn1);
      ck_assert_ptr_ne(f1->entry, jit_interp);
      jit_free(j);
   }

   char *obj_path = NULL;
   const unsigned ncold = count_cache_objs(dir, NULL, &obj_path);
   ck_assert_uint_gt(ncold, 0);
   ck_assert_ptr_nonnull(obj_path);

   // Warm run hits cache without adding entries
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      jit_handle_t fn2 = compile_for_test(j, "WORK.PACK.NESTED_GET_ELT(N)I");
      ck_assert_int_eq(jit_call(j, fn1, ctx, 1).integer, 10);
      ck_assert_int_eq(jit_call(j, fn1, ctx, 2).integer, 20);
      ck_assert_int_eq(jit_call(j, fn2, ctx, 5).integer, 50);

      jit_free(j);
   }
   ck_assert_uint_eq(count_cache_objs(dir, NULL, NULL), ncold);

   // Corrupt one cached object file and verify graceful fallback
   {
      int fd = open(obj_path, O_RDWR);
      ck_assert_int_ge(fd, 0);
      uint8_t junk[4] = { 0xde, 0xad, 0xbe, 0xef };
      ck_assert_int_eq(write(fd, junk, sizeof(junk)), (ssize_t)sizeof(junk));
      close(fd);
   }
   free(obj_path);

   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      ck_assert_int_eq(jit_call(j, fn1, ctx, 1).integer, 10);
      jit_free(j);
   }
   ck_assert_uint_eq(count_cache_objs(dir, NULL, NULL), ncold);

   // Clear and verify OPT_JIT_CACHE=0 writes nothing
   jit_cache_clear();
   ck_assert_uint_eq(count_cache_objs(dir, NULL, NULL), 0);

   opt_set_int(OPT_JIT_CACHE, 0);
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      ck_assert_int_eq(jit_call(j, fn1, ctx, 2).integer, 20);
      jit_free(j);
   }
   ck_assert_uint_eq(count_cache_objs(dir, NULL, NULL), 0);

   // Unwritable cache dir gracefully disables cache without crashing
   char *bad_file LOCAL = xasprintf("%s/not_a_dir", dir);
   int bfd = open(bad_file, O_WRONLY | O_CREAT, 0644);
   ck_assert_int_ge(bfd, 0);
   close(bfd);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, bad_file);
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      ck_assert_int_eq(jit_call(j, fn1, ctx, 1).integer, 10);
      jit_free(j);
   }

   rm_cache_dir(dir);
}
END_TEST

#ifndef __MINGW32__
START_TEST(test_cache_shutdown_no_late_store)
{
   char tmpl[] = "/tmp/nvc-jitcache-shut-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   input_from_file(TESTDIR "/jit/context1.vhd");
   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 1);
   opt_set_int(OPT_SIM_THREADS, 1);
   opt_set_int(OPT_JIT_WORKERS, 2);

   fflush(NULL);
   pid_t pid = fork();
   ck_assert_int_ge(pid, 0);

   if (pid == 0) {
      setenv("NVC_JIT_SLOW_COMPILE", "300", 1);

      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      if (ctx == NULL)
         _Exit(2);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      if (jit_call(j, fn1, ctx, 1).integer != 10)
         _Exit(3);

      // Give the worker time to pick up the job and enter the delay hook
      usleep(30000);

      // jit_free sets shutdown=true and abandons the worker after 200 ms
      const bool freed = jit_free(j);
      if (freed)
         _Exit(4);

      // Direct store for a shut-down jit_t must be rejected even while cached
      jit_cache_cfg_t cfg = { .code_model = 1, .reloc_mode = 0 };
      jit_cache_t *c = jit_cache_new("x86_64-pc-linux-gnu", "", "", "test", &cfg);
      jit_cache_key_t k;
      memset(&k, 0x5a, sizeof(k));
      uint8_t payload[64];
      memset(payload, 0xa5, sizeof(payload));
      jit_cache_store(c, &k, payload, sizeof(payload), j);
      jit_cache_free(c);
      if (count_cache_objs(dir, NULL, NULL) != 0)
         _Exit(5);

      jit_cache_clear();
      opt_set_int(OPT_JIT_CACHE, 0);

      // Wait past the 300 ms compile delay and confirm no late .o appeared
      usleep(350000);
      if (count_cache_objs(dir, NULL, NULL) != 0)
         _Exit(6);

      _Exit(0);
   }

   int status = 0;
   ck_assert_int_eq(waitpid(pid, &status, 0), pid);
   rm_cache_dir(dir);
   ck_assert(WIFEXITED(status));
   ck_assert_int_eq(WEXITSTATUS(status), 0);
}
END_TEST
#endif

START_TEST(test_cache_hot_hints)
{
   char tmpl[] = "/tmp/nvc-jitcache-hints-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   input_from_file(TESTDIR "/jit/context1.vhd");
   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_int(OPT_JIT_THRESHOLD, 100);
   opt_set_int(OPT_JIT_ASYNC, 0);

   // First run: GET_ELT is interpreted until it reaches the threshold
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      jit_func_t *f1 = jit_get_func(j, fn1);
      ck_assert_int_eq(jit_call(j, fn1, ctx, 1).integer, 10);
      ck_assert_ptr_eq(f1->entry, jit_interp);

      for (int i = 0; i < 150; i++)
         ck_assert_int_eq(jit_call(j, fn1, ctx, 1 + i % 5).integer,
                          10 * (1 + i % 5));
      ck_assert_ptr_ne(f1->entry, jit_interp);

      jit_free(j);
   }

   char *hints LOCAL = xasprintf("%s/hints", dir);
   struct stat st;
   ck_assert_int_eq(stat(hints, &st), 0);

   // Second run: the code comes from the cache at the first call
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
      void *ctx = jit_link(j, handle);
      fail_if(ctx == NULL);

      jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
      jit_func_t *f1 = jit_get_func(j, fn1);
      ck_assert_int_eq(jit_call(j, fn1, ctx, 3).integer, 30);
      ck_assert_ptr_ne(f1->entry, jit_interp);

      // Never hot: still interpreted
      jit_handle_t fn2 = compile_for_test(j, "WORK.PACK.NESTED_GET_ELT(N)I");
      jit_func_t *f2 = jit_get_func(j, fn2);
      ck_assert_int_eq(jit_call(j, fn2, ctx, 5).integer, 50);
      ck_assert_ptr_eq(f2->entry, jit_interp);

      jit_free(j);
   }

   jit_cache_clear();
   ck_assert_int_ne(stat(hints, &st), 0);

   opt_set_int(OPT_JIT_CACHE, 0);
   rm_cache_dir(dir);
}
END_TEST

START_TEST(test_loop_tier_up)
{
   input_from_file(TESTDIR "/jit/loop1.vhd");
   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 100);
   opt_set_int(OPT_JIT_ASYNC, 0);

   jit_t *j = jit_new(get_registry(), get_mir());
   jit_register_llvm_plugin(j);

   unsigned expect = 0;
   for (unsigned i = 1; i <= 100000; i++)
      expect = (expect + i) % 1000;

   // One call with a long loop counts towards the threshold: the next call
   // runs compiled code
   jit_handle_t fn = compile_for_test(j, "WORK.PACK.COUNT(N)N");
   jit_func_t *f = jit_get_func(j, fn);
   ck_assert_int_eq(jit_call(j, fn, NULL, 100).integer, 50);
   ck_assert_ptr_eq(f->entry, jit_interp);
   ck_assert_int_eq(jit_call(j, fn, NULL, 100000).integer, expect);
   ck_assert_ptr_ne(f->entry, jit_interp);
   ck_assert_int_eq(jit_call(j, fn, NULL, 100000).integer, expect);

   jit_free(j);
}
END_TEST

#ifndef __MINGW32__
#ifdef ENABLE_LLVM
START_TEST(test_silent_native_recurse)
{
   // A function that is already native when speculative constant folding
   // starts must still not overflow the stack on unbounded recursion
   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 0);

   input_from_file(TESTDIR "/jit/recurse1.vhd");

   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   jit_t *j = jit_new(get_registry(), get_mir());
   jit_register_llvm_plugin(j);

   jit_handle_t depth = compile_for_test(j, "WORK.RECURSE1.DEPTH(I)I");

   jit_scalar_t result;
   fail_unless(jit_try_call(j, depth, &result, NULL, -3));
   ck_assert_int_eq(result.integer, 3);
   fail_unless(jit_try_call(j, depth, &result, NULL, -5));
   ck_assert_ptr_ne(jit_get_func(j, depth)->entry, jit_interp);

   jit_set_silent(j, true);
   fail_if(jit_try_call(j, depth, &result, NULL, 1));
   fail_unless(jit_try_call(j, depth, &result, NULL, -4));
   ck_assert_int_eq(result.integer, 4);
   jit_set_silent(j, false);

   jit_free(j);
}
END_TEST
#endif

START_TEST(test_fatal_exit_async_llvm)
{
   input_from_file(TESTDIR "/jit/context1.vhd");
   parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);

   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 1);
   opt_set_int(OPT_SIM_THREADS, 1);
   opt_set_int(OPT_JIT_WORKERS, 2);

   for (int iter = 0; iter < 8; iter++) {
      int pfd[2];
      ck_assert_int_eq(pipe(pfd), 0);

      fflush(NULL);
      pid_t pid = fork();
      ck_assert_int_ge(pid, 0);

      if (pid == 0) {
         close(pfd[0]);
         FILE *fp = fdopen(pfd[1], "w");
         if (fp == NULL)
            _Exit(99);

         jit_t *j = jit_new(get_registry(), get_mir());
         jit_register_llvm_plugin(j);

         jit_handle_t handle = jit_lazy_compile(j, ident_new("WORK.PACK"));
         void *ctx = jit_link(j, handle);
         if (ctx == NULL)
            _Exit(98);

         jit_handle_t fn1 = compile_for_test(j, "WORK.PACK.GET_ELT(N)I");
         jit_handle_t fn2 = compile_for_test(j, "WORK.PACK.NESTED_GET_ELT(N)I");
         (void)jit_call(j, fn1, ctx, 1);
         (void)jit_call(j, fn2, ctx, 5);

         // Leave buffered output to verify fatal_exit flushes stdio before _Exit
         fputs("FATAL_FLUSH_OK\n", fp);
         fatal_exit(42);
      }

      close(pfd[1]);
      char buf[64] = {};
      ssize_t total = 0;
      for (;;) {
         ssize_t n = read(pfd[0], buf + total, sizeof(buf) - 1 - total);
         if (n <= 0)
            break;
         total += n;
      }
      close(pfd[0]);

      int status = 0;
      ck_assert_int_eq(waitpid(pid, &status, 0), pid);
      ck_assert_msg(WIFEXITED(status),
                    "iter %d: child terminated by signal %d",
                    iter, WIFSIGNALED(status) ? WTERMSIG(status) : -1);
      ck_assert_int_eq(WEXITSTATUS(status), 42);
      ck_assert_str_eq(buf, "FATAL_FLUSH_OK\n");
   }
}
END_TEST
#endif
#endif

START_TEST(test_jit_workers_option)
{
   unsetenv("NVC_JIT_WORKERS");
   unsetenv("NVC_THREADS");
   set_default_options();

   ck_assert_int_eq(opt_get_int(OPT_SIM_THREADS), 1);
   const int def = opt_get_int(OPT_JIT_WORKERS);
   if (thread_max_workers() > 1) {
      ck_assert_int_ge(def, 1);
      ck_assert_int_le(def, 4);
      ck_assert_int_eq(def, MIN(4, MAX(1, (int)thread_max_workers() / 2)));
   }
   else
      ck_assert_int_eq(def, 0);

   setenv("NVC_JIT_WORKERS", "0", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_JIT_WORKERS), 0);
   ck_assert_int_eq(opt_get_int(OPT_SIM_THREADS), 1);

   setenv("NVC_JIT_WORKERS", "1", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_JIT_WORKERS), 1);
   ck_assert_int_eq(opt_get_int(OPT_SIM_THREADS), 1);

   setenv("NVC_JIT_WORKERS", "4", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_JIT_WORKERS), 4);
   ck_assert_int_eq(opt_get_int(OPT_SIM_THREADS), 1);

   setenv("NVC_JIT_WORKERS", "8", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_JIT_WORKERS), 8);
   ck_assert_int_eq(opt_get_int(OPT_SIM_THREADS), 1);

   setenv("NVC_JIT_WORKERS", "9999", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_JIT_WORKERS),
                    MAX(1, MAX_THREADS - 1 - 4));
   ck_assert_int_eq(opt_get_int(OPT_SIM_THREADS), 1);

   unsetenv("NVC_JIT_WORKERS");
   set_default_options();
}
END_TEST

typedef struct {
   int      done;
   int      main_calls;
   int      delay_us;
   uint64_t tid_mask;
} pool_test_ctx_t;

static pool_test_ctx_t pool_test_ctx;

static void *pool_test_init(jit_t *j)
{
   (void)j;
   return &pool_test_ctx;
}

static void pool_test_cgen(jit_t *j, jit_handle_t handle, void *context)
{
   (void)j;
   (void)handle;
   pool_test_ctx_t *ctx = context;
   const int tid = thread_id();
   if (tid == 0)
      atomic_add(&ctx->main_calls, 1);
   else if (tid > 0 && tid < 64)
      __atomic_fetch_or(&ctx->tid_mask, UINT64_C(1) << tid, __ATOMIC_SEQ_CST);

   if (ctx->delay_us > 0)
      thread_sleep(ctx->delay_us);

   atomic_add(&ctx->done, 1);
}

static void pool_test_cleanup(void *context)
{
   (void)context;
}

START_TEST(test_jit_pool_workers)
{
   const jit_plugin_t plugin = {
      .init    = pool_test_init,
      .cgen    = pool_test_cgen,
      .cleanup = pool_test_cleanup,
   };

   const char *body =
      "RECV  R0, #0       \n"
      "ADD   R0, R0, #1   \n"
      "SEND  #0, R0       \n"
      "RET                \n";

   // NVC_JIT_WORKERS=0 compiles synchronously on the main thread
   opt_set_int(OPT_SIM_THREADS, 1);
   opt_set_int(OPT_JIT_ASYNC, 1);
   opt_set_int(OPT_JIT_WORKERS, 0);
   pool_test_ctx = (pool_test_ctx_t){};

   {
      jit_t *j = jit_new(NULL, NULL);
      jit_add_tier(j, 1, &plugin);
      tlab_t tlab = jit_null_tlab(j);

      for (int i = 0; i < 8; i++) {
         char name[32];
         snprintf(name, sizeof(name), "POOL_SYNC_%d", i);
         jit_handle_t h = jit_assemble(j, ident_new(name), body);
         jit_scalar_t result, p0 = { .integer = i };
         fail_unless(jit_fastcall(j, h, &result, p0, p0, &tlab));
         ck_assert_int_eq(result.integer, i + 1);
      }

      ck_assert_int_eq(atomic_load(&pool_test_ctx.done), 8);
      ck_assert_int_eq(atomic_load(&pool_test_ctx.main_calls), 8);
      ck_assert_uint_eq(atomic_load(&pool_test_ctx.tid_mask), 0);

      jit_free(j);
   }

   // NVC_JIT_WORKERS=4 with OPT_SIM_THREADS=1 drains the hot queue across
   // multiple worker threads concurrently
   opt_set_int(OPT_SIM_THREADS, 1);
   opt_set_int(OPT_JIT_ASYNC, 1);
   opt_set_int(OPT_JIT_WORKERS, 4);
   pool_test_ctx = (pool_test_ctx_t){ .delay_us = 5000 };

   {
      jit_t *j = jit_new(NULL, NULL);
      jit_add_tier(j, 1, &plugin);
      tlab_t tlab = jit_null_tlab(j);

      for (int i = 0; i < 16; i++) {
         char name[32];
         snprintf(name, sizeof(name), "POOL_PAR_%d", i);
         jit_handle_t h = jit_assemble(j, ident_new(name), body);
         jit_scalar_t result, p0 = { .integer = i };
         fail_unless(jit_fastcall(j, h, &result, p0, p0, &tlab));
         ck_assert_int_eq(result.integer, i + 1);
      }

      for (int wait = 0; wait < 5000 && atomic_load(&pool_test_ctx.done) < 16;
           wait++)
         thread_sleep(1000);

      ck_assert_int_eq(atomic_load(&pool_test_ctx.done), 16);
      ck_assert_int_eq(atomic_load(&pool_test_ctx.main_calls), 0);

      const uint64_t mask = atomic_load(&pool_test_ctx.tid_mask);
      const int distinct = __builtin_popcountll(mask);
      ck_assert_int_ge(distinct, 2);
      ck_assert_int_le(distinct, 4);

      jit_free(j);
   }
}
END_TEST

#ifdef ENABLE_LLVM
static void build_pool_add_unit(const char *name, int64_t delta)
{
   mir_context_t *mc = get_mir();

   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_set_result(mu, t_i64);

   mir_add_param(mu, mir_context_type(mu, ident_new("WORK")), MIR_NULL_STAMP,
                 ident_new("context"));
   mir_value_t x = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("x"));

   mir_value_t r = mir_build_add(mu, t_i64, x, mir_const(mu, t_i64, delta));
   mir_build_return(mu, r);

   mir_optimise(mu, MIR_PASS_O1);
   mir_put_unit(mc, mu);
}

START_TEST(test_jit_pool_llvm_concurrent)
{
   enum { NFUNCS = 12 };
   char names[NFUNCS][32];
   for (int i = 0; i < NFUNCS; i++) {
      snprintf(names[i], sizeof(names[i]), "WORK.JITPOOL.FN_%d", i);
      build_pool_add_unit(names[i], i + 1);
   }

   // Concurrent LLVM tier-up across 4 JIT workers with OPT_SIM_THREADS=1
   opt_set_int(OPT_JIT_CACHE, 0);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   opt_set_int(OPT_JIT_ASYNC, 1);
   opt_set_int(OPT_SIM_THREADS, 1);
   opt_set_int(OPT_JIT_WORKERS, 4);

   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      jit_handle_t handles[NFUNCS];
      for (int i = 0; i < NFUNCS; i++)
         handles[i] = jit_lazy_compile(j, ident_new(names[i]));

      // Trigger tier-up for all functions
      for (int i = 0; i < NFUNCS; i++)
         ck_assert_int_eq(jit_call(j, handles[i], NULL, (int64_t)10).integer,
                          10 + i + 1);

      int compiled = 0;
      for (int round = 0; round < 30000 && compiled < NFUNCS; round++) {
         compiled = 0;
         for (int i = 0; i < NFUNCS; i++) {
            const int64_t x = 100 + round + i;
            ck_assert_int_eq(jit_call(j, handles[i], NULL, x).integer,
                             x + i + 1);
            if (load_acquire(&jit_get_func(j, handles[i])->entry) != jit_interp)
               compiled++;
         }
         if (compiled < NFUNCS)
            thread_sleep(1000);
      }

      ck_assert_int_eq(compiled, NFUNCS);

      for (int i = 0; i < NFUNCS; i++)
         ck_assert_int_eq(jit_call(j, handles[i], NULL, (int64_t)42).integer,
                          42 + i + 1);

      jit_free(j);
   }

   // NVC_JIT_WORKERS=0 compiles synchronously on first tier-up call
   opt_set_int(OPT_JIT_WORKERS, 0);
   {
      jit_t *j = jit_new(get_registry(), get_mir());
      jit_register_llvm_plugin(j);

      for (int i = 0; i < NFUNCS; i++) {
         jit_handle_t h = jit_lazy_compile(j, ident_new(names[i]));
         ck_assert_int_eq(jit_call(j, h, NULL, (int64_t)7).integer, 7 + i + 1);
         ck_assert_ptr_ne(load_acquire(&jit_get_func(j, h)->entry), jit_interp);
         ck_assert_int_eq(jit_call(j, h, NULL, (int64_t)9).integer, 9 + i + 1);
      }

      jit_free(j);
   }
}
END_TEST
#endif

static void hash_mir_sample(mir_context_t *mc, const char *name,
                            bool swap_intern_order, bool use_sub,
                            int64_t mult_const, const char *callee,
                            bool i32_mode, mir_var_flags_t var_flags,
                            uint8_t digest_out[32], bool *has_loci_out)
{
   mir_unit_t *mu = mir_unit_new(mc, ident_new(name), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   if (swap_intern_order) {
      (void)mir_bool_type(mu);
      (void)mir_real_type(mu, -1.0, 1.0);
      (void)mir_int_type(mu, 0, 255);
      (void)mir_int_stamp(mu, -100, 100);
   }

   mir_type_t t_int = i32_mode
      ? mir_int_type(mu, INT32_MIN, INT32_MAX)
      : mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_stamp_t s_int = i32_mode
      ? mir_int_stamp(mu, -1000, 1000)
      : mir_int_stamp(mu, INT64_MIN, INT64_MAX);
   mir_type_t t_ctx = mir_context_type(mu, ident_new("WORK"));

   mir_set_result(mu, t_int);
   mir_add_param(mu, t_ctx, MIR_NULL_STAMP, ident_new("context"));
   mir_value_t x = mir_add_param(mu, t_int, s_int, ident_new("x"));
   mir_value_t v = mir_add_var(mu, t_int, s_int, ident_new("tmp"), var_flags);

   mir_value_t c = mir_const(mu, t_int, mult_const);
   mir_value_t prod = mir_build_mul(mu, t_int, x, c);
   mir_value_t call = mir_build_fcall(mu, ident_new(callee), t_int, s_int,
                                      &x, 1);
   mir_value_t combined = use_sub
      ? mir_build_sub(mu, t_int, prod, call)
      : mir_build_add(mu, t_int, prod, call);
   mir_build_store(mu, v, combined);
   mir_build_return(mu, mir_build_load(mu, v));

   ck_assert(mir_unit_cache_hash(mu, digest_out, has_loci_out));
   mir_unit_free(mu);
}

START_TEST(test_mir_cache_hash)
{
   opt_set_int(OPT_DEBUG_STMTS, 0);

   mir_context_t *mc = get_mir();

   uint8_t d_base[32], d_swap[32], d_sub[32], d_const[32];
   uint8_t d_callee[32], d_type[32], d_vflag[32];
   bool loci = true;

   hash_mir_sample(mc, "WORK.H.U0", false, false, 3, "WORK.H.FN1", false, 0,
                   d_base, &loci);
   ck_assert(!loci);

   hash_mir_sample(mc, "WORK.H.U1", true, false, 3, "WORK.H.FN1", false, 0,
                   d_swap, &loci);
   ck_assert_mem_eq(d_base, d_swap, 32);

   hash_mir_sample(mc, "WORK.H.U2", false, true, 3, "WORK.H.FN1", false, 0,
                   d_sub, &loci);
   ck_assert_mem_ne(d_base, d_sub, 32);

   hash_mir_sample(mc, "WORK.H.U3", false, false, 5, "WORK.H.FN1", false, 0,
                   d_const, &loci);
   ck_assert_mem_ne(d_base, d_const, 32);

   hash_mir_sample(mc, "WORK.H.U4", false, false, 3, "WORK.H.FN2", false, 0,
                   d_callee, &loci);
   ck_assert_mem_ne(d_base, d_callee, 32);

   hash_mir_sample(mc, "WORK.H.U5", false, false, 3, "WORK.H.FN1", true, 0,
                   d_type, &loci);
   ck_assert_mem_ne(d_base, d_type, 32);

   hash_mir_sample(mc, "WORK.H.U6", false, false, 3, "WORK.H.FN1", false,
                   MIR_VAR_TEMP, d_vflag, &loci);
   ck_assert_mem_ne(d_base, d_vflag, 32);

   // Bail-out: MIR_UNIT_THUNK
   {
      mir_unit_t *mu = mir_unit_new(mc, ident_new("WORK.H.THUNK"), NULL,
                                    MIR_UNIT_THUNK, NULL);
      mir_type_t t_int = mir_int_type(mu, INT64_MIN, INT64_MAX);
      mir_set_result(mu, t_int);
      mir_build_return(mu, mir_const(mu, t_int, 1));
      uint8_t d[32];
      ck_assert(!mir_unit_cache_hash(mu, d, NULL));
      mir_unit_free(mu);
   }

   // Bail-out: MIR_OP_CONTEXT_UPREF hops == 0 allowed, hops > 0 rejected
   {
      mir_unit_t *parent = mir_unit_new(mc, ident_new("WORK.H.PARENT"), NULL,
                                        MIR_UNIT_PACKAGE, NULL);
      mir_type_t pt_i = mir_int_type(parent, INT64_MIN, INT64_MAX);
      mir_add_var(parent, pt_i, MIR_NULL_STAMP, ident_new("PV"), 0);
      mir_build_return(parent, MIR_NULL_VALUE);
      mir_put_unit(mc, parent);
      mir_shape_t *pshape = mir_get_shape(mc, ident_new("WORK.H.PARENT"));
      ck_assert_ptr_nonnull(pshape);

      mir_unit_t *c0 = mir_unit_new(mc, ident_new("WORK.H.UP0"), NULL,
                                    MIR_UNIT_FUNCTION, pshape);
      mir_set_result(c0, mir_context_type(c0, ident_new("WORK.H.UP0")));
      mir_build_return(c0, mir_build_context_upref(c0, 0));
      uint8_t d[32];
      ck_assert(mir_unit_cache_hash(c0, d, NULL));
      mir_unit_free(c0);

      mir_unit_t *c1 = mir_unit_new(mc, ident_new("WORK.H.UP1"), NULL,
                                    MIR_UNIT_FUNCTION, pshape);
      mir_set_result(c1, mir_context_type(c1, ident_new("WORK.H.PARENT")));
      mir_build_return(c1, mir_build_context_upref(c1, 1));
      ck_assert(!mir_unit_cache_hash(c1, d, NULL));
      mir_unit_free(c1);

      // Bail-out: MIR_OP_VAR_UPREF
      mir_unit_t *vu = mir_unit_new(mc, ident_new("WORK.H.VUP"), NULL,
                                    MIR_UNIT_FUNCTION, pshape);
      mir_type_t t_i = mir_int_type(vu, INT64_MIN, INT64_MAX);
      mir_set_result(vu, t_i);
      mir_build_return(vu, mir_build_load(vu, mir_build_var_upref(vu, 1, 0)));
      ck_assert(!mir_unit_cache_hash(vu, d, NULL));
      mir_unit_free(vu);

      // Bail-out: MIR_OP_LINK_VAR
      mir_unit_t *lv = mir_unit_new(mc, ident_new("WORK.H.LV"), NULL,
                                    MIR_UNIT_FUNCTION, NULL);
      mir_type_t lt_i = mir_int_type(lv, INT64_MIN, INT64_MAX);
      mir_set_result(lv, lt_i);
      mir_value_t ctxp = mir_build_link_package(lv, ident_new("WORK.H.PARENT"));
      mir_value_t varp = mir_build_link_var(lv, ctxp, ident_new("PV"), lt_i);
      mir_build_return(lv, mir_build_load(lv, varp));
      ck_assert(!mir_unit_cache_hash(lv, d, NULL));
      mir_unit_free(lv);

      // Bail-out: MIR_OP_STMT_PROBE
      mir_unit_t *sp = mir_unit_new(mc, ident_new("WORK.H.SP"), NULL,
                                    MIR_UNIT_FUNCTION, NULL);
      mir_type_t sp_i = mir_int_type(sp, INT64_MIN, INT64_MAX);
      mir_set_result(sp, sp_i);
      mir_value_t loc = mir_build_debug_locus(sp, NULL);
      mir_build_stmt_probe(sp, loc, 1);
      mir_build_return(sp, mir_const(sp, sp_i, 0));
      ck_assert(!mir_unit_cache_hash(sp, d, NULL));
      mir_unit_free(sp);
   }
}
END_TEST

#ifdef ENABLE_LLVM
static void v5_diag_consumer(diag_t *d, void *context)
{
   bool *saw = context;
   if (strstr(diag_get_text(d), "division by zero") != NULL
       && diag_traces(d) >= 1)
      *saw = true;
}

static void build_v5_units(mir_context_t *mc, object_t *locus_obj)
{
   // Callee: return x * 2 + 5
   {
      mir_unit_t *mu = mir_unit_new(mc, ident_new("WORK.V5.CALLEE(I)I"),
                                    NULL, MIR_UNIT_FUNCTION, NULL);
      mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
      mir_set_result(mu, t_i64);
      mir_add_param(mu, mir_context_type(mu, ident_new("WORK.V5")),
                    MIR_NULL_STAMP, ident_new("context"));
      mir_value_t x = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("x"));
      mir_value_t two = mir_const(mu, t_i64, 2);
      mir_value_t five = mir_const(mu, t_i64, 5);
      mir_build_return(mu, mir_build_add(mu, t_i64,
                                         mir_build_mul(mu, t_i64, x, two),
                                         five));
      mir_optimise(mu, MIR_PASS_O1);
      mir_put_unit(mc, mu);
   }

   // Caller: uses cpool array, RELOC_CALL, and MIR_OP_DEBUG_LOCUS (zero_check)
   {
      mir_unit_t *mu = mir_unit_new(mc, ident_new("WORK.V5.MAIN(II)I"),
                                    NULL, MIR_UNIT_FUNCTION, NULL);
      mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
      mir_type_t t_off = mir_offset_type(mu);
      mir_set_result(mu, t_i64);
      mir_add_param(mu, mir_context_type(mu, ident_new("WORK.V5")),
                    MIR_NULL_STAMP, ident_new("context"));
      mir_value_t x = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("x"));
      mir_value_t y = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("y"));

      mir_value_t vals[4] = {
         mir_const(mu, t_i64, 100),
         mir_const(mu, t_i64, 200),
         mir_const(mu, t_i64, 300),
         mir_const(mu, t_i64, 400),
      };
      mir_value_t ca = mir_const_array(mu, mir_carray_type(mu, 4, t_i64),
                                       vals, 4);
      mir_value_t tbl = mir_build_address_of(mu, ca);
      mir_value_t idx = mir_build_cast(mu, t_off,
                                       mir_build_and(mu, x,
                                                     mir_const(mu, t_i64, 3)));
      mir_value_t elt = mir_build_load(mu, mir_build_array_ref(mu, tbl, idx));

      mir_value_t locus = mir_build_debug_locus(mu, locus_obj);
      mir_build_zero_check(mu, y, locus);
      mir_value_t quot = mir_build_div(mu, t_i64, elt, y);

      mir_value_t cal = mir_build_fcall(mu, ident_new("WORK.V5.CALLEE(I)I"),
                                        t_i64, MIR_NULL_STAMP, &x, 1);
      mir_build_return(mu, mir_build_add(mu, t_i64, quot, cal));

      mir_optimise(mu, MIR_PASS_O1);
      mir_put_unit(mc, mu);
   }
}

START_TEST(test_cache_v5_mir_roundtrip)
{
   char tmpl[] = "/tmp/nvc-jitcache-v5-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   // Parse a real VHDL unit for signal_only and a real locus tree node
   input_from_file(TESTDIR "/jit/loop1.vhd");
   tree_t body = parse_check_and_simplify(T_PACKAGE, T_PACK_BODY);
   object_t *locus_obj = tree_to_object(body);

   mir_context_t *mc = get_mir();
   build_v5_units(mc, locus_obj);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   opt_set_int(OPT_JIT_ASYNC, 0);

   // 1. Cold run at threshold=100 populates cache entries + hints
   opt_set_int(OPT_JIT_THRESHOLD, 100);
   {
      jit_t *j = jit_new(get_registry(), mc);
      jit_register_llvm_plugin(j);

      jit_handle_t h_main = compile_for_test(j, "WORK.V5.MAIN(II)I");
      jit_handle_t h_sig = compile_for_test(j, "WORK.PACK.COUNT(N)N");
      for (int i = 0; i < 110; i++) {
         const int64_t x = i % 4;
         const int64_t expect = (100 * (x + 1)) / 2 + (x * 2 + 5);
         ck_assert_int_eq(jit_call(j, h_main, NULL, x, (int64_t)2).integer,
                          expect);
         ck_assert_int_eq(jit_call(j, h_sig, NULL, (int64_t)100).integer, 50);
      }
      ck_assert_ptr_ne(jit_get_func(j, h_main)->entry, jit_interp);
      ck_assert_ptr_ne(jit_get_func(j, h_sig)->entry, jit_interp);
      ck_assert(jit_func_signal_only(j, h_sig));

      jit_free(j);
   }

   // 2. Warm run with fresh jit_t at threshold=100 (hinted): zero jit_irgen!
   {
      jit_t *j = jit_new(get_registry(), mc);
      jit_register_llvm_plugin(j);

      jit_handle_t h_main = compile_for_test(j, "WORK.V5.MAIN(II)I");
      jit_handle_t h_sig = compile_for_test(j, "WORK.PACK.COUNT(N)N");
      jit_func_t *f_main = jit_get_func(j, h_main);
      jit_func_t *f_sig = jit_get_func(j, h_sig);

      ck_assert_int_eq(jit_call(j, h_main, NULL, (int64_t)2, (int64_t)3).integer,
                       (300 / 3) + (2 * 2 + 5));
      ck_assert_ptr_null(f_main->irbuf);
      ck_assert_ptr_ne(f_main->entry, jit_interp);
      ck_assert(ffi_spec_valid(f_main->spec));

      ck_assert_int_eq(jit_call(j, h_sig, NULL, (int64_t)100).integer, 50);
      ck_assert_ptr_null(f_sig->irbuf);
      ck_assert_ptr_ne(f_sig->entry, jit_interp);
      ck_assert(jit_func_signal_only(j, h_sig));

      // Trigger RELOC_LOCUS + jit_stack_trace lazy IRgen fallback via y=0
      bool saw_trace = false;
      diag_set_consumer(v5_diag_consumer, &saw_trace);
      jit_scalar_t res = {};
      fail_if(jit_try_call(j, h_main, &res, NULL, (int64_t)1, (int64_t)0));
      ck_assert(saw_trace);
      ck_assert_int_eq(error_count(), 1);
      ck_assert_ptr_nonnull(f_main->irbuf);
      ck_assert_int_eq(jit_call(j, h_main, NULL, (int64_t)3, (int64_t)4).integer,
                       (400 / 4) + (3 * 2 + 5));
      diag_set_consumer(NULL, NULL);

      jit_free(j);
   }

   // 3. Warm run with fresh jit_t at threshold=1 WITHOUT hints: zero jit_irgen!
   char *hints LOCAL = xasprintf("%s/hints", dir);
   (void)unlink(hints);
   opt_set_int(OPT_JIT_THRESHOLD, 1);
   {
      jit_t *j = jit_new(get_registry(), mc);
      jit_register_llvm_plugin(j);

      jit_handle_t h_main = compile_for_test(j, "WORK.V5.MAIN(II)I");
      jit_func_t *f_main = jit_get_func(j, h_main);

      ck_assert_int_eq(jit_call(j, h_main, NULL, (int64_t)1, (int64_t)2).integer,
                       (200 / 2) + (1 * 2 + 5));
      ck_assert_ptr_null(f_main->irbuf);
      ck_assert_ptr_ne(f_main->entry, jit_interp);
      ck_assert_ptr_nonnull(f_main->cpool);

      jit_free(j);
   }

   opt_set_int(OPT_JIT_THRESHOLD, 100);
   opt_set_int(OPT_JIT_CACHE, 0);
   rm_cache_dir(dir);
}
END_TEST
#endif

Suite *get_jit_tests(void)
{
   Suite *s = suite_create("jit");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_add1);
   tcase_add_test(tc, test_fact);
   tcase_add_test(tc, test_sum);
   tcase_add_test(tc, test_context1);
   tcase_add_test(tc, test_record1);
   tcase_add_test(tc, test_record2);
   tcase_add_test(tc, test_record3);
   tcase_add_test(tc, test_ieee_warnings);
   tcase_add_test(tc, test_overflow);
   tcase_add_test(tc, test_record4);
   tcase_add_test(tc, test_access1);
   tcase_add_test(tc, test_array1);
   tcase_add_test(tc, test_relop1);
   tcase_add_test(tc, test_proc1);
   tcase_add_test(tc, test_unreachable);
   tcase_add_test(tc, test_arith1);
   tcase_add_test(tc, test_assert1);
   tcase_add_test(tc, test_case1);
   tcase_add_test(tc, test_real1);
   tcase_add_test(tc, test_prot1);
   tcase_add_test(tc, test_layout);
   tcase_add_test(tc, test_range1);
   tcase_add_test(tc, test_trace1);
   tcase_add_test(tc, test_issue496);
   tcase_add_test(tc, test_value1);
   tcase_add_test(tc, test_assemble1);
   tcase_add_test(tc, test_assemble2);
   tcase_add_test(tc, test_cfg1);
   tcase_add_test(tc, test_lvn1);
   tcase_add_test(tc, test_lvn2);
   tcase_add_test(tc, test_lvn3);
   tcase_add_test(tc, test_issue575);
   tcase_add_test(tc, test_cfg2);
   tcase_add_test(tc, test_lvn4);
   tcase_add_test(tc, test_lvn5);
   tcase_add_test(tc, test_lvn6);
   tcase_add_test(tc, test_cprop1);
   tcase_add_test(tc, test_dce1);
   tcase_add_test(tc, test_nops1);
   tcase_add_test(tc, test_issue608);
   tcase_add_test(tc, test_lvn7);
   tcase_add_test(tc, test_lvn8);
   tcase_add_test(tc, test_lvn9);
   tcase_add_test(tc, test_cfg3);
   tcase_add_test(tc, test_dce2);
   tcase_add_test(tc, test_code1);
   tcase_add_test(tc, test_lvn10);
   tcase_add_test(tc, test_cprop2);
   tcase_add_test(tc, test_mem2reg1);
   tcase_add_test(tc, test_lscan1);
   tcase_add_test(tc, test_trim1);
   tcase_add_test(tc, test_lvn11);
   tcase_add_test(tc, test_lvn12);
   tcase_add_test(tc, test_lvn13);
   tcase_add_test(tc, test_lvn14);
   tcase_add_test(tc, test_lvn15);
   tcase_add_test(tc, test_lvn16);
   tcase_add_test(tc, test_cache_sha256);
   tcase_add_test(tc, test_cache_eviction);
   tcase_add_test(tc, test_cache_ignores_parent_dir_objs);
   tcase_add_test(tc, test_island_cpool);
   tcase_add_test(tc, test_island_packed_ops);
   tcase_add_test(tc, test_cache_multi_instance);
   tcase_add_test(tc, test_cache_binary_id);
   tcase_add_test(tc, test_shift_range);
   tcase_add_test(tc, test_vec2_high_bits_masking);
   tcase_add_test(tc, test_jit_workers_option);
   tcase_add_test(tc, test_jit_pool_workers);
   tcase_add_test(tc, test_mir_cache_hash);
#ifdef ENABLE_LLVM
   tcase_add_test(tc, test_llvm_no_slp);
   tcase_add_test(tc, test_llvm_huge_reopt);
   tcase_add_test(tc, test_llvm_huge_block_no_reopt);
   tcase_add_test(tc, test_cache_cold_warm_and_corrupt);
#ifndef __MINGW32__
   tcase_add_test(tc, test_cache_shutdown_no_late_store);
#endif
   tcase_add_test(tc, test_cache_hot_hints);
   tcase_add_test(tc, test_loop_tier_up);
   tcase_add_test(tc, test_jit_pool_llvm_concurrent);
   tcase_add_test(tc, test_cache_v5_mir_roundtrip);
#ifndef __MINGW32__
   tcase_add_test(tc, test_fatal_exit_async_llvm);
#ifdef ENABLE_LLVM
   tcase_add_test(tc, test_silent_native_recurse);
#endif
#endif
#endif
   suite_add_tcase(s, tc);

   return s;
}
