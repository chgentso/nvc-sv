//
//  Copyright (C) 2024-2026  Nick Gasson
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
#include "hash.h"
#include "ident.h"
#include "jit/jit.h"
#include "mir/mir-leaf.h"
#include "mir/mir-node.h"
#include "mir/mir-persist.h"
#include "mir/mir-priv.h"
#include "mir/mir-structs.h"
#include "mir/mir-unit.h"
#include "object.h"
#include "option.h"
#include "thread.h"
#include "vlog/vlog-phase.h"
#include "test_mir.h"

typedef struct _jit_func jit_func_t;
jit_func_t *jit_get_func(jit_t *j, jit_handle_t handle);
bool jit_func_mir_hash(jit_func_t *f);

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *mir_tag_name(int tag)
{
   static const char *map[] = {
      [MIR_TAG_PARAM] = "parameter",
      [MIR_TAG_VAR] = "variable",
      [MIR_TAG_EXTVAR] = "external variable",
      [MIR_TAG_LINKAGE] = "linkage",
      [MIR_TAG_BLOCK] = "block",
      [MIR_TAG_NODE] = "node",
   };

   return map[tag];
}

static void mir_match_arg(mir_unit_t *mu, mir_value_t node,
                          const mir_pattern_t *arg, int nth)
{
   if (arg->tag == MIR_TAG_NULL && arg->data == 0)
      return;

   const char *str = NULL;
   const int64_t data = arg->data;
   unsigned tag = arg->tag;

   if (arg->tag == MIR_TAG_NULL && arg->ones != 0xfffffff) {
      // Assume this is a pointer to string data
      tag = *(uint8_t *)arg->ptr;
      str = arg->ptr + 1;
   }

   mir_value_t actual = mir_get_arg(mu, node, nth);
   if (actual.tag == MIR_TAG_NULL) {
      mir_dump(mu);
      ck_abort_msg("expected node to have %s argument", ordinal_str(nth + 1));
   }
   else if (tag == MIR_TAG_CONST) {
      int64_t value;
      if (!mir_get_const(mu, actual, &value)) {
         mir_dump(mu);
         ck_abort_msg("%s argument is not constant", ordinal_str(nth + 1));
      }
      else if (value != data) {
         mir_dump(mu);
         ck_abort_msg("expected %s argument to have constant value %"PRIi64
                      " but is %"PRIi64, ordinal_str(nth + 1), data, value);
      }
   }
   else if (tag == MIR_TAG_VAR || tag == MIR_TAG_PARAM
            || tag == MIR_TAG_LINKAGE || tag == MIR_TAG_EXTVAR) {
      ck_assert_ptr_nonnull(str);

      if (actual.tag != tag) {
         mir_dump(mu);
         ck_abort_msg("expected %s for %s argument", mir_tag_name(tag),
                      ordinal_str(nth + 1));
      }

      ident_t name = mir_get_name(mu, actual);
      if (!icmp(name, str)) {
         mir_dump(mu);
         ck_abort_msg("expected %s for %s argument to have name %s but is %s",
                      mir_tag_name(tag), ordinal_str(nth + 1), str, istr(name));
      }
   }
   else if (tag == MIR_TAG_NODE || tag == MIR_TAG_BLOCK) {
      if (actual.tag != tag) {
         mir_dump(mu);
         ck_abort_msg("expected %s for %s argument", mir_tag_name(tag),
                      ordinal_str(nth + 1));
      }
      else if (data != _ && actual.id != data) {
         mir_dump(mu);
         ck_abort_msg("expected %s %%%u for %s argument but have %%%u",
                      mir_tag_name(tag), (unsigned)data, ordinal_str(nth + 1),
                      actual.id);
      }
   }
   else if (tag == MIR_TAG_ENUM) {
      if (actual.tag != tag) {
         mir_dump(mu);
         ck_abort_msg("expected enum for %s argument", ordinal_str(nth + 1));
      }
      else if (data != _ && actual.id != data) {
         mir_dump(mu);
         ck_abort_msg("expected enum %u for %s argument but have %u",
                      (unsigned)data, ordinal_str(nth + 1), actual.id);
      }
   }
   else if (tag == MIR_TEST_TAG_ARGS) {
      const int nargs = mir_count_args(mu, node);
      if (nargs != arg->data) {
         mir_dump(mu);
         ck_abort_msg("expected %u arguments but have %d",
                      (unsigned)arg->data, nargs);
      }
   }
   else if (tag == 0xff) {  // Up-ref
      ck_assert_ptr_nonnull(str);

      mir_context_t *mc = mir_get_context(mu);
      mir_unit_t *parent = mir_get_unit(mc, mir_get_name(mu, actual));
      ck_assert_ptr_nonnull(parent);

      mir_value_t next = mir_get_arg(mu, node, nth + 1);
      int64_t index;
      ck_assert(mir_get_const(mu, next, &index));

      mir_value_t var = mir_get_var(parent, index);
      ident_t name = mir_get_name(parent, var);
      if (!icmp(name, str)) {
         mir_dump(mu);
         ck_abort_msg("expected upref to have name %s but is %s",
                      str, istr(name));
      }
   }
   else {
      mir_dump(mu);
      ck_abort_msg("cannot check tag %d", tag);
   }
}

void _mir_match(mir_unit_t *mu, int nth, const mir_match_t *mm, size_t length)
{
   ck_assert_int_lt(nth, mir_count_blocks(mu));
   mir_block_t block = mir_get_block(mu, nth);

   const int nops = mir_count_nodes(mu, block);
   int eptr = 0, actual = nops;
   for (int i = 0; i < nops; i++) {
      mir_value_t node = mir_get_node(mu, block, i);
      ck_assert_int_eq(node.tag, MIR_TAG_NODE);

      const mir_op_t op = mir_get_op(mu, node);
      if (op == MIR_OP_COMMENT) {
         actual--;
         continue;
      }

      mir_set_cursor(mu, block, i);

      if (eptr >= length)
         break;

      const mir_match_t *e = &(mm[eptr++]);

      if (op != e->op) {
         mir_dump(mu);
         ck_abort_msg("expected op %d in block %d to be %s but was %s",
                      i, nth, mir_op_string(e->op), mir_op_string(op));
      }

      if (op == MIR_OP_CONST_REAL && e->arg0.bits != 0) {
         double dval;
         ck_assert(mir_get_const_real(mu, node, &dval));

         if (fabsl(dval - e->arg0.real) > 0.0001) {
            mir_dump(mu);
            ck_abort_msg("expected constant real value %f but have %f",
                         e->arg0.real, dval);
         }
      }
      else if (op == MIR_OP_CONST && e->arg0.bits != 0) {
         int64_t ival;
         ck_assert(mir_get_const(mu, node, &ival));

         if (ival != e->arg0.bits) {
            mir_dump(mu);
            ck_abort_msg("expected constant integer value %"PRIi64
                         " but have %"PRIi64, e->arg0.bits, ival);
         }
      }
      else {
         mir_match_arg(mu, node, &(e->arg0), 0);
         mir_match_arg(mu, node, &(e->arg1), 1);
         mir_match_arg(mu, node, &(e->arg2), 2);
      }
   }

   if (eptr != length || length != actual) {
      mir_dump(mu);
      ck_abort_msg("expected %zd ops in block %d but have %d",
                   length, nth, actual);
   }
}

START_TEST(test_sanity1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("test"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t i32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   fail_unless(mir_equals(i32, mir_int_type(mu, INT32_MIN, INT32_MAX)));
   fail_if(mir_equals(i32, mir_int_type(mu, 0, INT32_MAX)));
   fail_if(mir_equals(i32, mir_int_type(mu, INT32_MIN, 0)));

   mir_set_result(mu, i32);

   mir_value_t p1 = mir_add_param(mu, i32, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, i32, MIR_NULL_STAMP, ident_new("p2"));
   fail_if(mir_equals(p1, p2));

   mir_comment(mu, "hello, world!");

   mir_value_t one = mir_const(mu, i32, 1);
   ck_assert_int_eq(one.tag, MIR_TAG_CONST);

   mir_value_t two = mir_const(mu, i32, 2);
   ck_assert_int_eq(two.tag, MIR_TAG_CONST);

   fail_if(mir_equals(one, two));

   mir_value_t three = mir_build_add(mu, i32, one, two);

   int64_t cval;
   ck_assert(mir_get_const(mu, three, &cval));
   ck_assert_int_eq(cval, 3);

   mir_build_consume(mu, three);

   mir_value_t zero = mir_build_sub(mu, i32, one, one);
   ck_assert(mir_get_const(mu, zero, &cval));
   ck_assert_int_eq(cval, 0);

   mir_value_t cancel = mir_build_sub(mu, i32, p1, p1);
   ck_assert(mir_get_const(mu, cancel, &cval));
   ck_assert_int_eq(cval, 0);

   mir_value_t var = mir_add_var(mu, i32, MIR_NULL_STAMP, ident_new("var"), 0);
   ck_assert_int_eq(var.tag, MIR_TAG_VAR);

   mir_build_store(mu, var, one);

   mir_value_t load = mir_build_load(mu, var);
   ck_assert_int_eq(load.tag, MIR_TAG_NODE);

   mir_type_t t_double = mir_double_type(mu);

   mir_value_t pi = mir_const_real(mu, t_double, 3.142);
   ck_assert_int_eq(pi.tag, MIR_TAG_NODE);

   mir_value_t args[] = { pi, load };
   mir_value_t fcall = mir_build_fcall(mu, ident_new("func"), i32,
                                       MIR_NULL_STAMP, args, ARRAY_LEN(args));
   ck_assert_int_eq(fcall.tag, MIR_TAG_NODE);

   mir_value_t add = mir_build_add(mu, i32, p1, p2);
   mir_value_t result = mir_build_add(mu, i32, add, three);
   mir_build_return(mu, result);

   static const mir_match_t bb0[] = {
      { MIR_OP_STORE, VAR("var") },
      { MIR_OP_LOAD, VAR("var") },
      { MIR_OP_CONST_REAL, REAL(3.142) },
      { MIR_OP_FCALL, LINK("func") },
      { MIR_OP_ADD },
      { MIR_OP_ADD, NODE(_), CONST(3) },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_arith1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("arith1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);

   mir_value_t one = mir_const(mu, t_int32, 1);
   mir_value_t zero = mir_const(mu, t_int32, 0);
   mir_value_t min32 = mir_const(mu, t_int32, INT32_MIN);
   mir_value_t max32 = mir_const(mu, t_int32, INT32_MAX);
   mir_value_t max64 = mir_const(mu, t_int32, INT64_MAX);

   mir_value_t add1 = mir_build_add(mu, t_int32, max32, one);
   ck_assert_int_eq(add1.tag, MIR_TAG_NODE);

   int64_t cval;
   ck_assert(mir_get_const(mu, add1, &cval));
   ck_assert_int_eq(cval, INT32_MAX + UINT64_C(1));

   mir_value_t add2 = mir_build_add(mu, t_int32, max32, zero);
   ck_assert(mir_equals(add2, max32));

   mir_value_t ovf1 = mir_build_add(mu, t_int32, max64, one);
   ck_assert_int_eq(ovf1.tag, MIR_TAG_NODE);
   ck_assert(!mir_get_const(mu, ovf1, &cval));

   mir_value_t bigconst = mir_const(mu, t_int32, (1 << (_MIR_ID_BITS - 1)) - 1);
   ck_assert_int_eq(bigconst.tag, MIR_TAG_CONST);

   mir_value_t add3 = mir_build_add(mu, t_int32, bigconst, one);
   ck_assert_int_eq(add3.tag, MIR_TAG_NODE);

   mir_value_t neg1 = mir_build_neg(mu, t_int32, one);
   mir_assert_const_eq(mu, neg1, -1);

   mir_value_t locus1 = mir_build_debug_locus(mu, NULL);
   mir_value_t neg2 = mir_build_trap_neg(mu, t_int32, min32, locus1);
   ck_assert_int_eq(neg2.tag, MIR_TAG_NODE);

   mir_value_t p1 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p1"));

   mir_value_t mul1 = mir_build_mul(mu, t_int32, p1, one);
   ck_assert(mir_equals(mul1, p1));

   mir_value_t mul2 = mir_build_mul(mu, t_int32, one, p1);
   ck_assert(mir_equals(mul2, p1));

   mir_value_t mul3 = mir_build_trap_mul(mu, t_int32, p1, p1, locus1);
   ck_assert_int_eq(mul3.tag, MIR_TAG_NODE);
   ck_assert(!mir_get_const(mu, mul3, &cval));

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_real1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("real1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_double = mir_double_type(mu);

   mir_value_t one = mir_const_real(mu, t_double, 1.0);
   mir_value_t zero = mir_const_real(mu, t_double, 0.0);

   double cval;

   mir_value_t add1 = mir_build_add(mu, t_double, one, zero);
   ck_assert_int_eq(add1.tag, MIR_TAG_NODE);
   ck_assert(mir_get_const_real(mu, add1, &cval));
   ck_assert_double_eq(cval, 1.0);

   mir_value_t add2 = mir_build_add(mu, t_double, zero, one);
   ck_assert_int_eq(add2.tag, MIR_TAG_NODE);
   ck_assert(mir_get_const_real(mu, add2, &cval));
   ck_assert_double_eq(cval, 1.0);

   mir_value_t add3 = mir_build_add(mu, t_double, one, one);
   ck_assert_int_eq(add3.tag, MIR_TAG_NODE);
   ck_assert(mir_get_const_real(mu, add3, &cval));
   ck_assert_double_eq(cval, 2.0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_control1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("control1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_bool = mir_bool_type(mu);
   mir_value_t p1 = mir_add_param(mu, t_bool, MIR_NULL_STAMP, ident_new("p1"));

   mir_block_t b1 = mir_add_block(mu);
   mir_block_t b2 = mir_add_block(mu);
   mir_block_t b3 = mir_add_block(mu);

   mir_build_cond(mu, p1, b1, b2);

   mir_set_cursor(mu, b1, MIR_APPEND);
   mir_build_jump(mu, b3);

   mir_set_cursor(mu, b2, MIR_APPEND);
   mir_build_cond(mu, mir_const(mu, t_bool, 1), b3, b2);

   mir_value_t last = mir_get_node(mu, b2, 0);
   ck_assert_int_eq(mir_get_op(mu, last), MIR_OP_JUMP);

   mir_set_cursor(mu, b3, MIR_APPEND);
   mir_build_return(mu, MIR_NULL_VALUE);

   mir_optimise(mu, MIR_PASS_GVN);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_insert1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("insert1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_value_t before = mir_build_debug_locus(mu, NULL);
   mir_value_t after = mir_build_debug_locus(mu, NULL);

   mir_block_t block = mir_get_block(mu, 0);
   mir_set_cursor(mu, block, 1);
   mir_value_t insert1 = mir_build_debug_locus(mu, NULL);
   mir_value_t insert2 = mir_build_debug_locus(mu, NULL);

   ck_assert_int_eq(mir_count_nodes(mu, block), 4);
   ck_assert(mir_equals(mir_get_node(mu, block, 0), before));
   ck_assert(mir_equals(mir_get_node(mu, block, 1), insert1));
   ck_assert(mir_equals(mir_get_node(mu, block, 2), insert2));
   ck_assert(mir_equals(mir_get_node(mu, block, 3), after));

   unsigned pos;
   ck_assert(mir_equals(mir_get_cursor(mu, &pos), block));
   ck_assert_int_eq(pos, 3);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_gvn1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("gvn1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_value_t p1 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p2"));

   mir_set_result(mu, t_int32);

   mir_block_t b1 = mir_add_block(mu);
   mir_block_t b2 = mir_add_block(mu);
   mir_block_t b3 = mir_add_block(mu);

   mir_value_t ten = mir_const(mu, t_int32, 10);

   mir_value_t add1 = mir_build_add(mu, t_int32, p1, p2);
   mir_value_t sub1 = mir_build_sub(mu, t_int32, add1, p2);
   mir_value_t mul1 = mir_build_mul(mu, t_int32, sub1, p1);
   mir_value_t cmp1 = mir_build_cmp(mu, MIR_CMP_EQ, mul1, ten);
   mir_value_t cmp2 = mir_build_cmp(mu, MIR_CMP_EQ, ten, sub1);
   mir_value_t and = mir_build_and(mu, cmp1, cmp2);
   mir_value_t or = mir_build_or(mu, and, cmp2);
   mir_value_t not = mir_build_not(mu, or);

   mir_build_cond(mu, not, b1, b2);

   mir_set_cursor(mu, b1, MIR_APPEND);
   mir_value_t add2 = mir_build_add(mu, t_int32, p2, p1);
   mir_build_jump(mu, b3);

   mir_set_cursor(mu, b2, MIR_APPEND);
   mir_value_t add3 = mir_build_add(mu, t_int32, p1, p2);
   mir_build_jump(mu, b3);

   mir_set_cursor(mu, b3, MIR_APPEND);
   mir_value_t phi = mir_build_phi(mu, t_int32, 2);
   mir_set_input(mu, phi, 0, b1, add2);
   mir_set_input(mu, phi, 1, b2, add3);
   mir_build_return(mu, phi);

   mir_optimise(mu, MIR_PASS_GVN);

   static const mir_match_t bb0[] = {
      { MIR_OP_ADD, PARAM("p1"), PARAM("p2") },
      { MIR_OP_SUB, NODE(0), PARAM("p2") },
      { MIR_OP_MUL, PARAM("p1"), PARAM("p1") },
      { MIR_OP_CMP, ENUM(MIR_CMP_EQ), NODE(2), CONST(10) },
      { MIR_OP_CMP, ENUM(MIR_CMP_EQ), PARAM("p1"), CONST(10) },
      { MIR_OP_AND, NODE(3), NODE(4) },
      { MIR_OP_OR, NODE(4), NODE(5) },
      { MIR_OP_NOT, NODE(6) },
      { MIR_OP_COND, NODE(7), BLOCK(1), BLOCK(2) },
   };
   mir_match(mu, 0, bb0);

   static const mir_match_t bb3[] = {
      { MIR_OP_PHI, BLOCK(1), NODE(0) },
      { MIR_OP_RETURN, NODE(0) },
   };
   mir_match(mu, 3, bb3);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_dce1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("dce1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_type_t t_ptr = mir_pointer_type(mu, t_int32);

   mir_value_t p1 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p2"));
   mir_value_t p3 = mir_add_param(mu, t_ptr, MIR_NULL_STAMP, ident_new("p3"));

   mir_set_result(mu, t_int32);

   mir_build_store(mu, p3, p2);

   mir_value_t add1 = mir_build_add(mu, t_int32, p1, p2);
   mir_build_add(mu, t_int32, add1, p2);
   mir_build_return(mu, p1);

   mir_optimise(mu, MIR_PASS_DCE);

   static const mir_match_t bb0[] = {
      { MIR_OP_STORE, PARAM("p3"), PARAM("p2") },
      { MIR_OP_RETURN, PARAM("p1") },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_uarray1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("uarray1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_type_t t_intptr = mir_pointer_type(mu, t_int32);

   mir_stamp_t stamp1 = mir_int_stamp(mu, 1, 10);

   mir_value_t p1 = mir_add_param(mu, t_intptr, stamp1, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p2"));

   const mir_dim_t dims[] = {
      { mir_const(mu, t_int32, 1), p2, mir_const(mu, t_int32, RANGE_TO) },
   };
   mir_value_t wrap1 = mir_build_wrap(mu, p1, dims, ARRAY_LEN(dims));
   mir_value_t unwrap1 = mir_build_unwrap(mu, wrap1);
   ck_assert_int_eq(p1.bits, unwrap1.bits);

   static const mir_match_t bb0[] = {
      { MIR_OP_WRAP, PARAM("p1") },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_logical1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("logical1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_bool = mir_bool_type(mu);
   mir_value_t p1 = mir_add_param(mu, t_bool, MIR_NULL_STAMP, ident_new("p1"));

   mir_value_t t = mir_const(mu, t_bool, 1), f = mir_const(mu, t_bool, 0);

   mir_value_t not1 = mir_build_not(mu, t);
   mir_assert_const_eq(mu, not1, 0);

   mir_value_t not2 = mir_build_not(mu, f);
   mir_assert_const_eq(mu, not2, 1);

   mir_value_t not3 = mir_build_not(mu, p1);
   mir_value_t not4 = mir_build_not(mu, not3);
   ck_assert_int_eq(not4.bits, p1.bits);

   mir_value_t or1 = mir_build_or(mu, t, f);
   mir_assert_const_eq(mu, or1, 1);

   mir_value_t or2 = mir_build_or(mu, f, f);
   mir_assert_const_eq(mu, or2, 0);

   mir_value_t or3 = mir_build_or(mu, p1, t);
   mir_assert_const_eq(mu, or3, 1);

   mir_value_t or4 = mir_build_or(mu, f, p1);
   ck_assert_int_eq(or4.bits, p1.bits);

   mir_value_t xor1 = mir_build_xor(mu, t, f);
   mir_assert_const_eq(mu, xor1, 1);

   mir_value_t xor2 = mir_build_xor(mu, p1, p1);
   mir_assert_const_eq(mu, xor2, 0);

   mir_value_t and1 = mir_build_and(mu, t, f);
   mir_assert_const_eq(mu, and1, 0);

   mir_value_t and2 = mir_build_and(mu, t, t);
   mir_assert_const_eq(mu, and2, 1);

   mir_value_t and3 = mir_build_and(mu, p1, f);
   mir_assert_const_eq(mu, and3, 0);

   mir_value_t and4 = mir_build_and(mu, p1, t);
   ck_assert_int_eq(and4.bits, p1.bits);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_signal1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("uarray1"), NULL,
                                 MIR_UNIT_INSTANCE, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_type_t t_intsig = mir_signal_type(mu, t_int32);
   mir_type_t t_offset = mir_offset_type(mu);

   mir_stamp_t pos = mir_int_stamp(mu, 1, INT32_MAX);

   mir_value_t p1 = mir_add_param(mu, t_intsig, pos, ident_new("p1"));

   mir_value_t r1 = mir_build_resolved(mu, p1);

   mir_value_t locus1 = mir_build_debug_locus(mu, NULL);
   mir_value_t s1 = mir_build_init_signal(mu, t_int32,
                                          mir_const(mu, t_offset, 1),
                                          mir_const(mu, t_offset, 4),
                                          mir_const(mu, t_offset, 42),
                                          mir_const(mu, t_int32, 0), locus1,
                                          MIR_NULL_VALUE);
   ck_assert(mir_is_signal(mu, s1));

   mir_block_t block1 = mir_add_block(mu);
   mir_build_jump(mu, block1);

   mir_set_cursor(mu, block1, MIR_APPEND);

   mir_value_t r2 = mir_build_resolved(mu, p1);
   mir_value_t load1 = mir_build_load(mu, r2);
   ck_assert(mir_is_integral(mu, load1));

   mir_build_load(mu, r1);

   mir_build_return(mu, MIR_NULL_VALUE);

   mir_optimise(mu, MIR_PASS_GVN);

   static const mir_match_t bb0[] = {
      { MIR_OP_RESOLVED, PARAM("p1") },
      { MIR_OP_DEBUG_LOCUS },
      { MIR_OP_INIT_SIGNAL },
      { MIR_OP_JUMP, BLOCK(1) },
   };
   mir_match(mu, 0, bb0);

   static const mir_match_t bb1[] = {
      { MIR_OP_RESOLVED, PARAM("p1") },
      { MIR_OP_LOAD, NODE(0) },
      { MIR_OP_LOAD, NODE(0) },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 1, bb1);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_select1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("select1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_type_t t_bool = mir_bool_type(mu);

   mir_set_result(mu, t_int32);

   mir_value_t p1 = mir_add_param(mu, t_bool, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p2"));

   mir_value_t zero = mir_const(mu, t_bool, 0);
   mir_value_t one = mir_const(mu, t_bool, 1);
   mir_value_t two = mir_const(mu, t_int32, 2);

   mir_value_t s1 = mir_build_select(mu, t_int32, one, one, two);
   mir_assert_const_eq(mu, s1, 1);

   mir_value_t s2 = mir_build_select(mu, t_int32, zero, one, two);
   mir_assert_const_eq(mu, s2, 2);

   mir_value_t s3 = mir_build_select(mu, t_int32, p1, two, two);
   mir_assert_const_eq(mu, s3, 2);

   mir_value_t s4 = mir_build_select(mu, t_int32, p1, p2, one);
   mir_value_t s5 = mir_build_select(mu, t_int32, p1, p2, one);

   mir_build_return(mu, mir_build_add(mu, t_int32, s4, s5));

   mir_optimise(mu, MIR_PASS_GVN | MIR_PASS_DCE);

   static const mir_match_t bb0[] = {
      { MIR_OP_SELECT, PARAM("p1"), PARAM("p2"), CONST(1) },
      { MIR_OP_ADD, NODE(0), NODE(0) },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_modrem1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("modrem1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_stamp_t pos = mir_int_stamp(mu, 0, INT32_MAX);

   mir_set_result(mu, t_int32);

   mir_value_t p1 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, t_int32, pos, ident_new("p2"));

   mir_value_t zero = mir_const(mu, t_int32, 0);
   mir_value_t one = mir_const(mu, t_int32, 1);
   mir_value_t two = mir_const(mu, t_int32, 2);

   mir_value_t v1 = mir_build_rem(mu, t_int32, p1, p2);
   mir_value_t v2 = mir_build_rem(mu, t_int32, p1, p2);

   mir_value_t v3 = mir_build_rem(mu, t_int32, one, two);
   mir_assert_const_eq(mu, v3, 1);

   mir_value_t v4 = mir_build_mod(mu, t_int32, p2, two);
   ck_assert_int_eq(mir_get_op(mu, v4), MIR_OP_REM);

   mir_value_t v5 = mir_build_mod(mu, t_int32,
                                  mir_const(mu, t_int32, -5),
                                  mir_const(mu, t_int32, 3));
   ck_assert_int_eq(mir_get_op(mu, v5), MIR_OP_MOD);

   mir_value_t cmp = mir_build_cmp(mu, MIR_CMP_GEQ, v4, zero);

   mir_value_t sel1 = mir_build_select(mu, t_int32, cmp, v1, v2);
   mir_value_t sel2 = mir_build_select(mu, t_int32, cmp, v4, v1);

   mir_build_return(mu, mir_build_select(mu, t_int32, cmp, sel1, sel2));

   mir_optimise(mu, MIR_PASS_GVN | MIR_PASS_DCE);

   static const mir_match_t bb0[] = {
      { MIR_OP_REM, PARAM("p1"), PARAM("p2") },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_cmp1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("cmp1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   static const struct {
      int64_t left, right;
      mir_cmp_t cmp;
      int result;
   } cases[] = {
      { 0, 0, MIR_CMP_EQ, 1},
      { INT64_MAX, INT64_MAX, MIR_CMP_EQ, 1},
      { INT64_MAX, INT64_MIN, MIR_CMP_EQ, 0},
      { 1, 0, MIR_CMP_NEQ, 1 },
      { 1, 1, MIR_CMP_NEQ, 0 },
      { -1, 0, MIR_CMP_LT, 1 },
      { 5, 0, MIR_CMP_LT, 0 },
      { 1, 0, MIR_CMP_GT, 1 },
      { -5, -2, MIR_CMP_GT, 0 },
      { 6, 6, MIR_CMP_GEQ, 1 },
      { 6, 7, MIR_CMP_GEQ, 0 },
      { 6, 6, MIR_CMP_LEQ, 1 },
      { 6, 7, MIR_CMP_LEQ, 1 },
   };

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);

   for (int i = 0; i < ARRAY_LEN(cases); i++) {
      mir_value_t left = mir_const(mu, t_int32, cases[i].left);
      mir_value_t right = mir_const(mu, t_int32, cases[i].right);
      mir_value_t value = mir_build_cmp(mu, cases[i].cmp, left, right);

      int64_t result;
      ck_assert(mir_get_const(mu, value, &result));
      ck_assert_msg(result == cases[i].result,
                    "%"PRIi64" <%d> %"PRIi64" ==> %"PRIi64" != %d",
                    cases[i].left, cases[i].cmp, cases[i].right,
                    result, cases[i].result);
   }

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_wait1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("wait1"), NULL,
                                 MIR_UNIT_PROCESS, NULL);

   ident_t pack = ident_new("foo");
   ident_t func = ident_new("func");

   mir_value_t p1 = mir_build_link_package(mu, pack);
   mir_value_t p2 = mir_build_link_package(mu, pack);
   mir_build_fcall(mu, func, MIR_NULL_TYPE, MIR_NULL_STAMP, &p1, 1);
   mir_build_fcall(mu, func, MIR_NULL_TYPE, MIR_NULL_STAMP, &p2, 1);

   mir_block_t b1 = mir_add_block(mu);
   mir_build_wait(mu, b1);

   mir_set_cursor(mu, b1, MIR_APPEND);

   mir_value_t p3 = mir_build_link_package(mu, pack);
   mir_build_fcall(mu, func, MIR_NULL_TYPE, MIR_NULL_STAMP, &p3, 1);

   mir_build_return(mu, MIR_NULL_VALUE);

   mir_optimise(mu, MIR_PASS_GVN | MIR_PASS_DCE);

   static const mir_match_t bb0[] = {
      { MIR_OP_LINK_PACKAGE, LINK("foo") },
      { MIR_OP_FCALL, LINK("func") },
      { MIR_OP_FCALL, LINK("func") },
      { MIR_OP_WAIT, BLOCK(1) },
   };
   mir_match(mu, 0, bb0);

   static const mir_match_t bb1[] = {
      { MIR_OP_LINK_PACKAGE, LINK("foo") },
      { MIR_OP_FCALL, LINK("func") },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 1, bb1);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

static void defer1_cb(mir_unit_t *mu, object_t *obj)
{
   ck_assert_int_eq(mir_get_kind(mu), MIR_UNIT_PROCEDURE);
}

START_TEST(test_defer1)
{
   mir_context_t *mc = mir_context_new();

   make_new_arena();

   ident_t name = ident_new("testfn");
   object_t *obj = tree_to_object(tree_new(T_FUNC_BODY));

   mir_defer(mc, name, NULL, MIR_UNIT_PROCEDURE, defer1_cb, obj);

   mir_unit_t *mu = mir_get_unit(mc, name);
   ck_assert_int_eq(mir_get_kind(mu), MIR_UNIT_PROCEDURE);

   mir_shape_t *sh = mir_get_shape(mc, name);
   ck_assert_ptr_nonnull(sh);

   mir_unit_free(mu);
   ck_assert_ptr_eq(sh, mir_get_shape(mc, name));

   mir_context_free(mc);
}
END_TEST

START_TEST(test_array1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("array1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_type_t t_array = mir_carray_type(mu, 3, t_int32);
   mir_type_t t_offset = mir_offset_type(mu);

   ck_assert_int_eq(mir_get_class(mu, t_array), MIR_TYPE_CARRAY);
   ck_assert_int_eq(mir_get_size(mu, t_array), 3);

   const mir_value_t elts[] = {
      mir_const(mu, t_int32, 1),
      mir_const(mu, t_int32, 2),
      mir_const(mu, t_int32, 541241251),
   };
   mir_value_t a1 = mir_const_array(mu, t_array, elts, ARRAY_LEN(elts));

   mir_value_t p1 = mir_build_address_of(mu, a1);
   ck_assert(mir_is(mu, p1, MIR_TYPE_POINTER));

   mir_value_t e1 = mir_build_array_ref(mu, p1, mir_const(mu, t_offset, 1));
   mir_value_t v1 = mir_build_load(mu, e1);
   mir_value_t zero = mir_const(mu, t_int32, 0);
   mir_value_t c1 = mir_build_cmp(mu, MIR_CMP_LT, v1, zero);
   mir_assert_const_eq(mu, c1, 0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_case1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("case1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);

   mir_block_t b1 = mir_add_block(mu);
   mir_block_t b2 = mir_add_block(mu);

   mir_value_t cases1[] = { mir_const(mu, t_int32, 42) };
   mir_block_t blocks1[] = { b2 };
   mir_build_case(mu, mir_const(mu, t_int32, 66), b1, cases1, blocks1, 1);

   mir_set_cursor(mu, b1, MIR_APPEND);

   mir_value_t cases2[] = { mir_const(mu, t_int32, 5) };
   mir_block_t blocks2[] = { b2 };
   mir_build_case(mu, mir_const(mu, t_int32, 5), b1, cases2, blocks2, 1);

   static const mir_match_t bb0[] = {
      { MIR_OP_JUMP, BLOCK(1) },
   };
   mir_match(mu, 0, bb0);

   static const mir_match_t bb1[] = {
      { MIR_OP_JUMP, BLOCK(2) },
   };
   mir_match(mu, 1, bb1);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_record1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("record1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_set_result(mu, t_int32);

   const mir_type_t fields[] = { t_int32, t_int32 };
   mir_type_t t_rec = mir_record_type(mu, ident_new("t_rec"), fields,
                                      ARRAY_LEN(fields));

   mir_type_t dup = mir_record_type(mu, ident_new("t_rec"), fields,
                                    ARRAY_LEN(fields));
   ck_assert(mir_equals(t_rec, dup));

   mir_value_t p1 = mir_add_param(mu, mir_pointer_type(mu, t_rec),
                                  MIR_NULL_STAMP, ident_new("p1"));

   mir_value_t v1 = mir_add_var(mu, t_rec, MIR_NULL_STAMP, ident_new("v1"), 0);

   mir_value_t vals[] = {
      mir_const(mu, t_int32, 1),
      mir_const(mu, t_int32, 2),
   };

   mir_value_t c1 = mir_const_record(mu, t_rec, vals, ARRAY_LEN(vals));
   mir_build_copy(mu, v1, mir_build_address_of(mu, c1), MIR_NULL_VALUE);

   mir_value_t rr1 = mir_build_record_ref(mu, p1, 0);
   mir_build_return(mu, mir_build_load(mu, rr1));

   static const mir_match_t bb0[] = {
      { MIR_OP_CONST_RECORD, CONST(1), CONST(2) },
      { MIR_OP_ADDRESS_OF },
      { MIR_OP_COPY, VAR("v1") },
      { MIR_OP_RECORD_REF, PARAM("p1") },
      { MIR_OP_LOAD },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_alias1)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("alias1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_char = mir_int_type(mu, 0, UINT8_MAX);
   mir_type_t t_string3 = mir_carray_type(mu, 3, t_char);
   mir_type_t t_offset = mir_offset_type(mu);

   mir_value_t vals[] = {
      mir_const(mu, t_char, 'a'),
      mir_const(mu, t_char, 'b'),
      mir_const(mu, t_char, 'c'),
   };

   mir_value_t array1 = mir_const_array(mu, t_string3, vals, ARRAY_LEN(vals));
   ck_assert_int_eq(mir_get_mem(mu, array1), MIR_MEM_CONST);

   mir_value_t v1 = mir_add_var(mu, t_string3, MIR_NULL_STAMP,
                                ident_new("v1"), 0);
   ck_assert_int_eq(mir_get_mem(mu, v1), MIR_MEM_STACK);

   mir_value_t v2 = mir_add_var(mu, t_string3, MIR_NULL_STAMP,
                                ident_new("v2"), MIR_VAR_HEAP);
   ck_assert_int_eq(mir_get_mem(mu, v2), MIR_MEM_LOCAL);

   mir_value_t ptr1 = mir_build_address_of(mu, array1);
   ck_assert_int_eq(mir_get_mem(mu, ptr1), MIR_MEM_CONST);

   mir_value_t ref1 = mir_build_array_ref(mu, v1, mir_const(mu, t_offset, 1));
   ck_assert_int_eq(mir_get_mem(mu, ref1), MIR_MEM_STACK);

   ck_assert(!mir_may_alias(mu, array1, v1));
   ck_assert(!mir_may_alias(mu, array1, ptr1));
   ck_assert(!mir_may_alias(mu, v1, ptr1));
   ck_assert(mir_may_alias(mu, v1, ref1));
   ck_assert(!mir_may_alias(mu, v1, v2));

   mir_build_return(mu, MIR_NULL_VALUE);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_cast1)
{
   mir_unit_t *mu = mir_unit_new(get_mir(), ident_new("alias1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_offset = mir_offset_type(mu);
   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);

   mir_value_t p1 = mir_add_param(mu, t_offset, mir_int_stamp(mu, 0, INT64_MAX),
                                  ident_new("p1"));
   mir_value_t zero = mir_const(mu, t_int32, 0);

   mir_value_t cast1 = mir_build_cast(mu, t_int32, p1);
   mir_value_t cmp1 = mir_build_cmp(mu, MIR_CMP_LT, cast1, zero);
   mir_assert_const_eq(mu, cmp1, 0);

   mir_type_t t_acc = mir_access_type(mu, t_int32);
   mir_value_t p2 = mir_add_param(mu, t_acc, MIR_NULL_STAMP, ident_new("p2"));
   mir_value_t cast2 = mir_build_cast(mu, t_offset, p2);
   mir_value_t cast3 = mir_build_cast(mu, t_acc, cast2);
   mir_build_consume(mu, cast3);

   mir_type_t t_ctx = mir_context_type(mu, ident_new("ctx"));
   mir_value_t p3 = mir_add_param(mu, t_ctx, MIR_NULL_STAMP, ident_new("p3"));
   mir_value_t cast4 = mir_build_cast(mu, t_offset, p3);
   mir_value_t cast5 = mir_build_cast(mu, t_ctx, cast4);
   mir_build_consume(mu, cast5);

   mir_build_return(mu, MIR_NULL_VALUE);

   mir_unit_free(mu);
}
END_TEST

START_TEST(test_vec1)
{
   mir_unit_t *mu = mir_unit_new(get_mir(), ident_new("vec1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_vec2_8 = mir_vec2_type(mu, 8, false);
   mir_type_t t_vec2_9 = mir_vec2_type(mu, 9, false);

   mir_set_result(mu, t_vec2_9);

   mir_value_t p1 = mir_add_param(mu, t_vec2_8, MIR_NULL_STAMP,
                                  ident_new("p1"));

   mir_value_t c1 = mir_const_vec(mu, t_vec2_8, 5, 0);
   mir_value_t add1 = mir_build_binary(mu, MIR_VEC_ADD, t_vec2_8, p1, c1);
   mir_value_t cast1 = mir_build_cast(mu, t_vec2_9, add1);
   mir_value_t cast2 = mir_build_cast(mu, t_vec2_9, c1);
   mir_value_t add2 = mir_build_binary(mu, MIR_VEC_ADD, t_vec2_9, cast1, cast2);

   mir_type_t t_carray9 = mir_carray_type(mu, 9, mir_int_type(mu, 0, 3));
   mir_value_t tmp1 = mir_add_var(mu, t_carray9, MIR_NULL_STAMP,
                                  ident_new("tmp1"), MIR_VAR_TEMP);

   mir_value_t unpack1 = mir_build_unpack(mu, add2, 0, tmp1);
   mir_value_t pack1 = mir_build_pack(mu, t_vec2_9, unpack1);

   mir_type_t t_offset = mir_offset_type(mu);

   mir_value_t zero = mir_const(mu, t_offset, 0);
   mir_value_t extract1 = mir_build_extract(mu, t_vec2_9, pack1, zero);

   mir_build_return(mu, extract1);

   mir_optimise(mu, MIR_PASS_O1);

   static const mir_match_t bb0[] = {
      { MIR_OP_CONST_VEC },
      { MIR_OP_BINARY, ENUM(MIR_VEC_ADD), PARAM("p1"), NODE(0) },
      { MIR_OP_CAST, NODE(1) },
      { MIR_OP_CONST_VEC },
      { MIR_OP_BINARY, ENUM(MIR_VEC_ADD), NODE(2), NODE(3) },
      { MIR_OP_UNPACK },
      { MIR_OP_PACK, VAR("tmp1") },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
}
END_TEST

START_TEST(test_vec2)
{
   mir_unit_t *mu = mir_unit_new(get_mir(), ident_new("vec2"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_vec2_8 = mir_vec2_type(mu, 8, false);
   mir_type_t t_vec2_1 = mir_vec2_type(mu, 1, false);
   mir_type_t t_offset = mir_offset_type(mu);

   mir_value_t const1 = mir_const_vec(mu, t_vec2_8, 1, 0);
   mir_value_t cast1 = mir_build_cast(mu, t_vec2_1, const1);
   ck_assert_int_eq(mir_get_op(mu, cast1), MIR_OP_CONST_VEC);

   mir_value_t cast2 = mir_build_cast(mu, t_offset, const1);
   mir_assert_const_eq(mu, cast2, 1);

   mir_unit_free(mu);
}
END_TEST

START_TEST(test_check1)
{
   mir_unit_t *mu = mir_unit_new(get_mir(), ident_new("check1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_bool = mir_bool_type(mu);
   mir_value_t p1 = mir_add_param(mu, t_bool, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t locus = mir_build_debug_locus(mu, NULL);

   mir_build_dir_check(mu, p1, mir_const(mu, t_bool, RANGE_TO), locus);
   mir_build_dir_check(mu, p1, p1, locus);

   static const mir_match_t bb0[] = {
      { MIR_OP_DEBUG_LOCUS },
      { MIR_OP_DIR_CHECK, PARAM("p1"), CONST(0) },
   };
   mir_match(mu, 0, bb0);
}
END_TEST

START_TEST(test_cfg1)
{
   mir_unit_t *mu = mir_unit_new(get_mir(), ident_new("cfg1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_build_return(mu, MIR_NULL_VALUE);

   mir_block_t b2 = mir_add_block(mu);
   mir_block_t b3 = mir_add_block(mu);

   mir_set_cursor(mu, b2, MIR_APPEND);

   mir_type_t t_offset = mir_offset_type(mu);

   mir_build_debug_out(mu, mir_const(mu, t_offset, 42));
   mir_build_jump(mu, b3);

   mir_set_cursor(mu, b3, MIR_APPEND);

   mir_build_debug_out(mu, mir_const(mu, t_offset, 111));
   mir_build_jump(mu, b2);

   mir_optimise(mu, MIR_PASS_CFG);

   for (int i = 1; i <= 2; i++) {
      static const mir_match_t bb[] = {
         { MIR_OP_UNREACHABLE },
      };
      mir_match(mu, i, bb);
   }
}
END_TEST

START_TEST(test_dce2)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("dce2"), NULL,
                                 MIR_UNIT_INSTANCE, NULL);

   // These should not be optimised out even if the result is not used
   mir_build_package_init(mu, ident_new("pack"), MIR_NULL_VALUE);
   mir_build_instance_init(mu, ident_new("inst"), NULL, 0);

   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_type_t t_array = mir_carray_type(mu, 4, t_int32);

   mir_value_t vals[] = {
      mir_const(mu, t_int32, 1),
      mir_const(mu, t_int32, 2),
      mir_const(mu, t_int32, 3),
      mir_const(mu, t_int32, 4),
   };
   mir_value_t src = mir_build_address_of(mu, mir_const_array(mu, t_array,
                                                              vals, 4));
   mir_value_t dst = mir_add_var(mu, t_array, MIR_NULL_STAMP,
                                 ident_new("dst"), MIR_VAR_TEMP);

   // Copy is a side-effecting memory operation even though it has a type
   mir_build_copy(mu, dst, src, MIR_NULL_VALUE);

   mir_build_set(mu, dst, src, mir_const(mu, t_int32, 5));

   mir_build_return(mu, MIR_NULL_VALUE);

   mir_optimise(mu, MIR_PASS_DCE);

   static const mir_match_t bb0[] = {
      { MIR_OP_PACKAGE_INIT, LINK("pack") },
      { MIR_OP_INSTANCE_INIT, LINK("inst") },
      { MIR_OP_CONST_ARRAY },
      { MIR_OP_ADDRESS_OF },
      { MIR_OP_COPY, VAR("dst") },
      { MIR_OP_SET, VAR("dst"), NODE(_), CONST(5) },
      { MIR_OP_RETURN },
   };
   mir_match(mu, 0, bb0);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_gvn2)
{
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("gvn2"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_bool = mir_bool_type(mu);
   mir_type_t t_int32 = mir_int_type(mu, INT32_MIN, INT32_MAX);

   mir_set_result(mu, t_int32);

   mir_value_t cond = mir_add_param(mu, t_bool, MIR_NULL_STAMP,
                                    ident_new("cond"));
   mir_value_t p1 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu, t_int32, MIR_NULL_STAMP, ident_new("p2"));
   mir_value_t x = mir_add_var(mu, t_int32, MIR_NULL_STAMP, ident_new("x"), 0);

   mir_block_t b1 = mir_add_block(mu);
   mir_block_t b2 = mir_add_block(mu);

   mir_build_store(mu, x, p1);
   mir_build_cond(mu, cond, b1, b2);

   mir_set_cursor(mu, b1, MIR_APPEND);
   mir_build_store(mu, x, p2);
   mir_build_return(mu, mir_build_load(mu, x));

   mir_set_cursor(mu, b2, MIR_APPEND);
   mir_value_t load = mir_build_load(mu, x);
   mir_build_return(mu, load);

   mir_optimise(mu, MIR_PASS_GVN);

   static const mir_match_t bb1[] = {
      { MIR_OP_STORE, VAR("x"), PARAM("p2") },
      { MIR_OP_LOAD, VAR("x") },
      { MIR_OP_RETURN, PARAM("p2") },
   };
   mir_match(mu, 1, bb1);

   static const mir_match_t bb2[] = {
      { MIR_OP_LOAD, VAR("x") },
      { MIR_OP_RETURN, NODE(_) },  // TODO: could return p2 directly
   };
   mir_match(mu, 2, bb2);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_dump1)
{
   // Dumping a constant array whose elements are outside the range of an
   // unsigned char must not pass them to isprint
   mir_context_t *mc = mir_context_new();

   mir_unit_t *mu = mir_unit_new(mc, ident_new("dump1"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   mir_type_t t_int64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_type_t t_array = mir_carray_type(mu, 3, t_int64);

   const mir_value_t elems[] = {
      mir_const(mu, t_int64, INT64_C(-4294967256)),
      mir_const(mu, t_int64, 65),
      mir_const(mu, t_int64, INT64_C(0x180000000)),   // INT_MIN as an int
   };
   mir_value_t array = mir_const_array(mu, t_array, elems, ARRAY_LEN(elems));
   mir_build_consume(mu, array);
   mir_build_return(mu, MIR_NULL_VALUE);

   fflush(stdout);
   const int saved = dup(STDOUT_FILENO);
   const int null = open("/dev/null", O_WRONLY);
   ck_assert_int_ge(saved, 0);
   ck_assert_int_ge(null, 0);
   dup2(null, STDOUT_FILENO);
   mir_dump(mu);
   fflush(stdout);
   dup2(saved, STDOUT_FILENO);
   close(null);
   close(saved);

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

typedef struct {
   mir_context_t *mc;
   ident_t        name1;
   ident_t        name2;
   mir_unit_t    *u1;
   mir_unit_t    *u2;
} persist_mt_arg_t;

static void *persist_mt_worker(void *arg)
{
   persist_mt_arg_t *a = arg;
   a->u1 = mir_get_unit(a->mc, a->name1);
   a->u2 = mir_get_unit(a->mc, a->name2);
   return NULL;
}

START_TEST(test_persist1)
{
   // Create a persistent elaborated tree arena with known checksum
   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   ident_t top_ident = ident_new("WORK.PERSIST1.elab");
   tree_set_ident(top, top_ident);

   tree_t sig_decl = tree_new(T_SIGNAL_DECL);
   tree_set_ident(sig_decl, ident_new("SIG0"));
   tree_set_loc(sig_decl, &(const loc_t){ .first_line = 12, .first_column = 3,
                                          .line_delta = 0, .column_delta = 4,
                                          .file_ref = loc_file_ref("persist1.sv", NULL) });
   tree_add_decl(top, sig_decl);
   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(top)), 0x1234abcd);

   mir_context_t *src = mir_context_new();

   // Instance unit with shape, objmap (AST object + W_COUNTERS), var flags
   ident_t inst_name = ident_new("WORK.PERSIST1_INST");
   mir_unit_t *mu_inst = mir_unit_new(src, inst_name, tree_to_object(top),
                                      MIR_UNIT_INSTANCE, NULL);
   mir_type_t t_vec2 = mir_vec2_type(mu_inst, 8, true);
   mir_type_t t_vec4 = mir_vec4_type(mu_inst, 128, false);
   mir_type_t t_i32  = mir_int_type(mu_inst, INT32_MIN, INT32_MAX);
   mir_type_t t_rec_fields[] = { t_i32, t_vec2 };
   mir_type_t t_rec = mir_record_type(mu_inst, ident_new("R_PAIR"),
                                      t_rec_fields, ARRAY_LEN(t_rec_fields));
   mir_value_t v_sig = mir_add_var(mu_inst, t_vec4, MIR_NULL_STAMP,
                                   ident_new("v_sig"), MIR_VAR_SIGNAL | MIR_VAR_CONST);
   mir_value_t v_cnt = mir_add_var(mu_inst, t_rec, MIR_NULL_STAMP,
                                   ident_new("v_cnt"), MIR_VAR_TEMP);
   mir_put_object(mu_inst, tree_to_object(sig_decl), v_sig);
   mir_put_object(mu_inst, well_known(W_COUNTERS), v_cnt);
   mir_build_return(mu_inst, MIR_NULL_VALUE);
   mir_optimise(mu_inst, MIR_PASS_O1);
   mir_put_unit(src, mu_inst);
   mir_shape_t *inst_shape = mir_get_shape(src, inst_name);
   ck_assert_ptr_nonnull(inst_shape);

   // Function 1: eligible for lazy persistence (!has_loci), exercises
   // CONST_VEC (wide), CONST_REAL, >4-arg argspill, and vregs
   ident_t fn1_name = ident_new("WORK.PERSIST1_FN1");
   mir_unit_t *mu_fn1 = mir_unit_new(src, fn1_name, NULL,
                                     MIR_UNIT_FUNCTION, inst_shape);
   mir_type_t f1_i32 = mir_int_type(mu_fn1, INT32_MIN, INT32_MAX);
   mir_type_t f1_dbl = mir_double_type(mu_fn1);
   mir_type_t f1_v4  = mir_vec4_type(mu_fn1, 64, false);
   mir_type_t f1_ca  = mir_carray_type(mu_fn1, 3, f1_i32);
   (void)f1_ca;
   mir_set_result(mu_fn1, f1_i32);
   mir_value_t p0 = mir_add_param(mu_fn1, f1_i32, MIR_NULL_STAMP, ident_new("p0"));
   mir_value_t p1 = mir_add_param(mu_fn1, f1_i32, MIR_NULL_STAMP, ident_new("p1"));
   mir_value_t p2 = mir_add_param(mu_fn1, f1_i32, MIR_NULL_STAMP, ident_new("p2"));
   mir_value_t p3 = mir_add_param(mu_fn1, f1_i32, MIR_NULL_STAMP, ident_new("p3"));
   mir_value_t p4 = mir_add_param(mu_fn1, f1_i32, MIR_NULL_STAMP, ident_new("p4"));
   mir_value_t p5 = mir_add_param(mu_fn1, f1_i32, MIR_NULL_STAMP, ident_new("p5"));
   mir_value_t v_real = mir_const_real(mu_fn1, f1_dbl, 2.718281828);
   mir_value_t v_vec  = mir_const_vec(mu_fn1, f1_v4, UINT64_C(0xdeadbeefcafebabe),
                                      UINT64_C(0x12345678));
   mir_build_consume(mu_fn1, v_real);
   mir_build_consume(mu_fn1, v_vec);
   mir_value_t call_args[6] = { p0, p1, p2, p3, p4, p5 };
   mir_value_t fcall = mir_build_fcall(mu_fn1, ident_new("EXT_FN6"), f1_i32,
                                       MIR_NULL_STAMP, call_args, 6);
   mir_build_return(mu_fn1, fcall);
   mir_optimise(mu_fn1, MIR_PASS_O1);
   mir_put_unit(src, mu_fn1);

   uint8_t expect_h1[32];
   bool has_loci1 = true;
   ck_assert(mir_unit_cache_hash(mu_fn1, expect_h1, &has_loci1));
   ck_assert(!has_loci1);

   // Function 2: second lazy unit for multi-threaded materialization test
   ident_t fn2_name = ident_new("WORK.PERSIST1_FN2");
   mir_unit_t *mu_fn2 = mir_unit_new(src, fn2_name, NULL,
                                     MIR_UNIT_FUNCTION, NULL);
   mir_type_t f2_v2 = mir_vec2_type(mu_fn2, 32, true);
   mir_set_result(mu_fn2, f2_v2);
   mir_value_t fp0 = mir_add_param(mu_fn2, f2_v2, MIR_NULL_STAMP, ident_new("x"));
   mir_build_return(mu_fn2, fp0);
   mir_optimise(mu_fn2, MIR_PASS_O1);
   mir_put_unit(src, mu_fn2);

   uint8_t expect_h2[32];
   bool has_loci2 = true;
   ck_assert(mir_unit_cache_hash(mu_fn2, expect_h2, &has_loci2));
   ck_assert(!has_loci2);

   // Function 3: carries MIR_OP_DEBUG_LOCUS (eagerly loaded, not a lazy stub)
   ident_t fn_loci_name = ident_new("WORK.PERSIST1_LOCI");
   mir_unit_t *mu_loci = mir_unit_new(src, fn_loci_name, tree_to_object(sig_decl),
                                      MIR_UNIT_FUNCTION, inst_shape);
   mir_type_t f3_i32 = mir_int_type(mu_loci, INT32_MIN, INT32_MAX);
   mir_set_result(mu_loci, f3_i32);
   mir_value_t loc_val = mir_build_debug_locus(mu_loci, tree_to_object(sig_decl));
   mir_build_consume(mu_loci, loc_val);
   mir_build_return(mu_loci, mir_const(mu_loci, f3_i32, 77));
   mir_optimise(mu_loci, MIR_PASS_O1);
   mir_put_unit(src, mu_loci);

   uint8_t expect_hloci[32];
   bool has_loci3 = false;
   ck_assert(mir_unit_cache_hash(mu_loci, expect_hloci, &has_loci3));
   ck_assert(has_loci3);

   // Deferred callback round-trip entry
   ident_t def_name = ident_new("WORK.PERSIST1_PROC");
   mir_defer(src, def_name, inst_name, MIR_UNIT_PROCESS,
             vlog_lower_persist_cb_fn(1), tree_to_object(sig_decl));

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, NULL, true);

   char tmp_path[128];
   checked_sprintf(tmp_path, sizeof(tmp_path), "mir_persist1_%d.elab.mir",
                   (int)getpid());
   ck_assert(mir_persist_write_file(tmp_path, top, src, &fp, fp_digest));

   // Non-persistent scratch arena object must cause write rejection
   make_scratch_arena();
   tree_t tmp_obj = tree_new(T_SIGNAL_DECL);
   tree_set_ident(tmp_obj, ident_new("SCRATCH"));
   mir_context_t *bad_src = mir_context_new();
   mir_unit_t *mu_bad = mir_unit_new(bad_src, ident_new("WORK.PERSIST1_BAD"),
                                     tree_to_object(tmp_obj), MIR_UNIT_FUNCTION,
                                     NULL);
   mir_build_return(mu_bad, MIR_NULL_VALUE);
   mir_put_unit(bad_src, mu_bad);
   char bad_path[128];
   checked_sprintf(bad_path, sizeof(bad_path), "mir_persist_bad_%d.elab.mir",
                   (int)getpid());
   fail_if(mir_persist_write_file(bad_path, top, bad_src, &fp, fp_digest));
   remove(bad_path);
   mir_context_free(bad_src);
   discard_global_arena();

   // Load into fresh context and check precomputed hash fast path & eager load
   mir_context_t *dst = mir_context_new();
   ck_assert(mir_persist_load_file(tmp_path, dst, top, &fp, fp_digest,
                                   true, true));

   mir_persist_stats_t stats = {};
   mir_persist_get_stats(dst, &stats);
   ck_assert(stats.loaded);
   ck_assert_int_eq(stats.lazy_stubs, 2);
   ck_assert_int_eq(stats.lazy_materialized, 0);

   uint8_t got_h1[32] = {};
   object_t *pre_obj = (object_t *)0x1;
   bool got_loci = true;
   ck_assert(mir_get_precomputed_hash(dst, fn1_name, got_h1, &pre_obj, &got_loci));
   ck_assert_mem_eq(got_h1, expect_h1, 32);
   ck_assert_ptr_null(pre_obj);
   ck_assert(!got_loci);

   // Querying precomputed hash must NOT materialize the stub
   mir_persist_get_stats(dst, &stats);
   ck_assert_int_eq(stats.lazy_materialized, 0);

   // Eagerly loaded loci unit & instance shape must work immediately
   mir_shape_t *dst_shape = mir_get_shape(dst, inst_name);
   ck_assert_ptr_nonnull(dst_shape);
   mir_unit_t *dst_loci = mir_get_unit(dst, fn_loci_name);
   ck_assert_ptr_nonnull(dst_loci);
   uint8_t got_hloci[32] = {};
   bool got_loci3 = false;
   ck_assert(mir_unit_cache_hash(dst_loci, got_hloci, &got_loci3));
   ck_assert(got_loci3);
   ck_assert_mem_eq(got_hloci, expect_hloci, 32);
   ck_assert(mir_contains_unit(dst, def_name));

   // Concurrent multi-threaded materialization of lazy stubs
   persist_mt_arg_t mt[4];
   nvc_thread_t *threads[4];
   for (int i = 0; i < 4; i++) {
      mt[i] = (persist_mt_arg_t){ .mc = dst, .name1 = fn1_name, .name2 = fn2_name };
      threads[i] = thread_create(persist_mt_worker, &mt[i], "persist-mt-%d", i);
   }
   for (int i = 0; i < 4; i++)
      thread_join(threads[i]);

   for (int i = 0; i < 4; i++) {
      ck_assert_ptr_eq(mt[i].u1, mt[0].u1);
      ck_assert_ptr_eq(mt[i].u2, mt[0].u2);
   }

   mir_persist_get_stats(dst, &stats);
   ck_assert_int_eq(stats.lazy_materialized, 2);

   mir_unit_t *dst_fn1 = mt[0].u1;
   ck_assert_int_eq(mir_count_params(dst_fn1), 6);
   ck_assert_int_eq(mir_count_vregs(dst_fn1), mir_count_vregs(mu_fn1));
   uint8_t mat_h1[32] = {};
   bool mat_loci1 = true;
   ck_assert(mir_unit_cache_hash(dst_fn1, mat_h1, &mat_loci1));
   ck_assert(!mat_loci1);
   ck_assert_mem_eq(mat_h1, expect_h1, 32);

   // Reject mismatched options fingerprint, wrong checksum, corrupt payload
   mir_persist_fp_t bad_fp = fp;
   bad_fp.opt_flags ^= MIR_FP_ACCESS_FULL;
   mir_context_t *rej1 = mir_context_new();
   fail_if(mir_persist_load_file(tmp_path, rej1, top, &bad_fp, fp_digest,
                                 true, true));
   mir_context_free(rej1);

   arena_set_checksum(object_arena(tree_to_object(top)), 0xdead0001);
   mir_context_t *rej2 = mir_context_new();
   fail_if(mir_persist_load_file(tmp_path, rej2, top, &fp, fp_digest,
                                 true, true));
   mir_context_free(rej2);

   int cfd = open(tmp_path, O_RDWR | O_BINARY);
   ck_assert_int_ge(cfd, 0);
   uint8_t zero_byte = 0;
   ck_assert_int_eq(test_pwrite(cfd, &zero_byte, 1, 2), 1);
   close(cfd);

   mir_context_t *rej3 = mir_context_new();
   fail_if(mir_persist_load_file(tmp_path, rej3, top, &fp, fp_digest,
                                 false, false));
   mir_context_free(rej3);

   const char *saved_env = getenv("NVC_ELAB_MIR");
   char *saved_copy LOCAL = saved_env != NULL ? xstrdup(saved_env) : NULL;
   setenv("NVC_ELAB_MIR", "0", 1);
   fail_if(mir_persist_enabled());
   if (saved_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");

   remove(tmp_path);
   mir_context_free(dst);
   mir_context_free(src);
}
END_TEST

START_TEST(test_persist_scratch_locus)
{
   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   tree_set_ident(top, ident_new("WORK.SCRATCH_LOCUS_TOP.ELAB"));
   tree_t persistent_decl = tree_new(T_SIGNAL_DECL);
   tree_set_ident(persistent_decl, ident_new("PERSISTENT_SIG"));
   tree_add_decl(top, persistent_decl);
   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(top)), 0x11223344);

   mir_context_t *mc = mir_context_new();
   mir_unit_t *mu = mir_unit_new(mc, ident_new("WORK.SCRATCH_LOCUS_FN"),
                                 tree_to_object(persistent_decl),
                                 MIR_UNIT_FUNCTION, NULL);
   mir_type_t t_i32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_set_result(mu, t_i32);

   make_scratch_arena();
   tree_t scratch_node = tree_new(T_SIGNAL_DECL);
   tree_set_ident(scratch_node, ident_new("SCRATCH_NODE"));
   mir_value_t locus = mir_build_debug_locus(mu, tree_to_object(scratch_node));
   mir_build_consume(mu, locus);
   mir_build_return(mu, mir_const(mu, t_i32, 9));
   discard_global_arena();

   mir_put_unit(mc, mu);

   object_t *got_locus = mir_get_locus(mu, locus);
   ck_assert_ptr_eq(got_locus, tree_to_object(persistent_decl));
   fail_if(object_is_scratch(got_locus));

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, NULL, true);

   char tmp_path[128];
   checked_sprintf(tmp_path, sizeof(tmp_path), "mir_scratch_locus_%d.elab.mir",
                   (int)getpid());
   ck_assert(mir_persist_write_file(tmp_path, top, mc, &fp, fp_digest));

   mir_context_t *dst = mir_context_new();
   ck_assert(mir_persist_load_file(tmp_path, dst, top, &fp, fp_digest,
                                   true, true));
   mir_unit_t *dst_mu = mir_get_unit(dst, ident_new("WORK.SCRATCH_LOCUS_FN"));
   ck_assert_ptr_nonnull(dst_mu);

   remove(tmp_path);
   mir_context_free(dst);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_persist_null_objmap)
{
   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   tree_set_ident(top, ident_new("WORK.NULL_OBJMAP_TOP.ELAB"));
   tree_t sig1 = tree_new(T_SIGNAL_DECL);
   tree_set_ident(sig1, ident_new("SIG1"));
   tree_add_decl(top, sig1);
   tree_t sig2 = tree_new(T_SIGNAL_DECL);
   tree_set_ident(sig2, ident_new("SIG2"));
   tree_add_decl(top, sig2);
   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(top)), 0x22334455);

   mir_context_t *mc = mir_context_new();
   mir_unit_t *mu = mir_unit_new(mc, ident_new("WORK.NULL_OBJMAP_INST"),
                                 tree_to_object(top), MIR_UNIT_INSTANCE, NULL);
   mir_type_t t_i32 = mir_int_type(mu, INT32_MIN, INT32_MAX);
   mir_value_t v1 = mir_add_var(mu, t_i32, MIR_NULL_STAMP, ident_new("v1"), 0);
   mir_value_t v2 = mir_add_var(mu, t_i32, MIR_NULL_STAMP, ident_new("v2"), 0);
   mir_put_object(mu, tree_to_object(sig1), v1);
   mir_put_object(mu, tree_to_object(sig2), v2);
   // Restoring absence with MIR_NULL_VALUE must remove from objmap cleanly
   mir_put_object(mu, tree_to_object(sig2), MIR_NULL_VALUE);
   mir_build_return(mu, MIR_NULL_VALUE);
   mir_put_unit(mc, mu);

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, NULL, true);

   char tmp_path[128];
   checked_sprintf(tmp_path, sizeof(tmp_path), "mir_null_objmap_%d.elab.mir",
                   (int)getpid());
   ck_assert(mir_persist_write_file(tmp_path, top, mc, &fp, fp_digest));

   mir_context_t *dst = mir_context_new();
   ck_assert(mir_persist_load_file(tmp_path, dst, top, &fp, fp_digest,
                                   true, true));
   mir_unit_t *dst_mu = mir_get_unit(dst, ident_new("WORK.NULL_OBJMAP_INST"));
   ck_assert_ptr_nonnull(dst_mu);
   int hops = -1;
   ck_assert(!mir_is_null(mir_search_object(dst_mu, tree_to_object(sig1),
                                             &hops)));
   ck_assert(mir_is_null(mir_search_object(dst_mu, tree_to_object(sig2),
                                            &hops)));

   remove(tmp_path);
   mir_context_free(dst);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_persist_fp_rtl_islands)
{
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);

   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   tree_set_ident(top, ident_new("WORK.FP_ISLANDS_TOP.ELAB"));
   freeze_global_arena();

   mir_persist_fp_t fp_off_auto, fp_off_isl, fp_mod_auto, fp_mod_isl;
   uint8_t d_off_auto[32], d_off_isl[32], d_mod_auto[32], d_mod_isl[32];

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
   mir_persist_fp_collect(&fp_off_auto, d_off_auto, top, NULL, true);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
   mir_persist_fp_collect(&fp_off_isl, d_off_isl, top, NULL, false);

   ck_assert_int_eq(fp_off_auto.sv_engine, SV_ENGINE_ISLANDS);
   ck_assert_mem_eq(&fp_off_auto, &fp_off_isl, sizeof(fp_off_auto));
   ck_assert_mem_eq(d_off_auto, d_off_isl, 32);

   mir_context_t *mc = mir_context_new();
   mir_persist_attach_elab_meta(mc, NULL, 0, &fp_off_auto, d_off_auto);
   ck_assert(mir_persist_fp_matches_context(mc, top, NULL));

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_MODULE);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
   mir_persist_fp_collect(&fp_mod_auto, d_mod_auto, top, NULL, true);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
   mir_persist_fp_collect(&fp_mod_isl, d_mod_isl, top, NULL, false);

   ck_assert_int_eq(fp_mod_auto.sv_engine, SV_ENGINE_ISLANDS);
   ck_assert_mem_eq(&fp_mod_auto, &fp_mod_isl, sizeof(fp_mod_auto));
   ck_assert_mem_eq(d_mod_auto, d_mod_isl, 32);

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
   mir_persist_fp_t fp_hier;
   uint8_t d_hier[32];
   mir_persist_fp_collect(&fp_hier, d_hier, top, NULL, true);
   ck_assert_int_eq(fp_hier.sv_engine, SV_ENGINE_AUTO);

   mir_persist_attach_elab_meta(mc, NULL, 0, &fp_hier, d_hier);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
   fail_if(mir_persist_fp_matches_context(mc, top, NULL));

   mir_context_free(mc);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_SV_ENGINE, saved_engine);
}
END_TEST

typedef struct {
   ident_t name_omitted;
   ident_t name_hash;
   ident_t name_bad_lazy;
   ident_t last_name;
   int     calls;
} test_missing_ctx_t;

static mir_unit_t *make_const_add_fn(mir_context_t *mc, ident_t name,
                                     int64_t bias)
{
   mir_unit_t *mu = mir_unit_new(mc, name, NULL, MIR_UNIT_FUNCTION, NULL);
   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_set_result(mu, t_i64);
   mir_value_t p0 = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("x"));
   mir_value_t p1 = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("y"));
   mir_value_t sum = mir_build_add(mu, t_i64, p0, p1);
   mir_value_t res = mir_build_add(mu, t_i64, sum, mir_const(mu, t_i64, bias));
   mir_build_return(mu, res);
   mir_optimise(mu, MIR_PASS_O1);
   return mu;
}

static mir_unit_t *test_missing_recover_cb(mir_context_t *mc, ident_t name,
                                           void *arg)
{
   test_missing_ctx_t *ctx = arg;
   ctx->calls++;
   ctx->last_name = name;

   int64_t bias = -1;
   if (name == ctx->name_omitted)
      bias = 42;
   else if (name == ctx->name_hash)
      bias = 55;
   else if (name == ctx->name_bad_lazy)
      bias = 99;
   else
      return NULL;

   mir_unit_t *mu = make_const_add_fn(mc, name, bias);
   mir_put_unit(mc, mu);
   return mir_get_unit(mc, name);
}

START_TEST(test_persist_missing_recovery)
{
   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   tree_set_ident(top, ident_new("WORK.MISSING_TOP.ELAB"));
   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(top)), 0x33445566);

   ident_t name_keep     = ident_new("WORK.MR_KEEP");
   ident_t name_omitted  = ident_new("WORK.MR_OMITTED");
   ident_t name_hash     = ident_new("WORK.MR_HASH");
   ident_t name_bad_lazy = ident_new("WORK.MR_BAD_LAZY");
   ident_t name_absent   = ident_new("WORK.MR_ABSENT");

   mir_context_t *src = mir_context_new();
   mir_put_unit(src, make_const_add_fn(src, name_keep, 11));
   mir_put_unit(src, make_const_add_fn(src, name_bad_lazy, 77));

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, NULL, true);

   char tmp_path[128];
   checked_sprintf(tmp_path, sizeof(tmp_path), "mir_missing_%d.elab.mir",
                   (int)getpid());
   ck_assert(mir_persist_write_file(tmp_path, top, src, &fp, fp_digest));

   mir_context_t *dst = mir_context_new();
   ck_assert(mir_persist_load_file(tmp_path, dst, top, &fp, fp_digest,
                                   true, true));

   // Corrupt the lazy compressed payload of name_bad_lazy on disk
   void *stub_ptr = chash_get(dst->map, name_bad_lazy);
   ck_assert_ptr_nonnull(stub_ptr);
   ck_assert_int_eq(pointer_tag(stub_ptr), UNIT_LAZY_PERSIST);
   const mir_lazy_stub_t *stub = untag_pointer(stub_ptr, mir_lazy_stub_t);
   ck_assert_int_gt(stub->comp_len, 0);

   int fd = open(tmp_path, O_RDWR | O_BINARY);
   ck_assert_int_ge(fd, 0);
   uint8_t byte = 0;
   ck_assert_int_eq(test_pread(fd, &byte, 1, (off_t)stub->off), 1);
   byte ^= 0xff;
   ck_assert_int_eq(test_pwrite(fd, &byte, 1, (off_t)stub->off), 1);
   close(fd);

   test_missing_ctx_t rctx = {
      .name_omitted  = name_omitted,
      .name_hash     = name_hash,
      .name_bad_lazy = name_bad_lazy,
   };
   mir_set_missing_handler(dst, test_missing_recover_cb, &rctx);

   jit_t *j = jit_new(NULL, dst);
   tlab_t tlab = jit_null_tlab(j);
   jit_scalar_t p0 = { .integer = 100 };
   jit_scalar_t p1 = { .integer = 200 };
   jit_scalar_t res = {};

   // 1. Valid persisted unit runs without hitting missing handler
   jit_handle_t h_keep = jit_compile(j, name_keep);
   fail_unless(jit_fastcall(j, h_keep, &res, p0, p1, &tlab));
   ck_assert_int_eq(res.integer, 311);
   ck_assert_int_eq(rctx.calls, 0);

   // 2. Unit completely omitted from .elab.mir recovers at compile/run time
   jit_handle_t h_omit = jit_compile(j, name_omitted);
   fail_unless(jit_fastcall(j, h_omit, &res, p0, p1, &tlab));
   ck_assert_int_eq(res.integer, 342);
   ck_assert_int_eq(rctx.calls, 1);
   ck_assert_ident_eq(rctx.last_name, "WORK.MR_OMITTED");

   // 3. JIT MIR hash lookup also triggers missing recovery cleanly
   jit_handle_t h_hash = jit_lazy_compile(j, name_hash);
   ck_assert(jit_func_mir_hash(jit_get_func(j, h_hash)));
   ck_assert_int_eq(rctx.calls, 2);
   jit_compile(j, name_hash);
   fail_unless(jit_fastcall(j, h_hash, &res, p0, p1, &tlab));
   ck_assert_int_eq(res.integer, 355);
   ck_assert_int_eq(rctx.calls, 2);

   // 4. Corrupt lazy persisted stub drops stub and falls back to recovery
   jit_handle_t h_bad = jit_compile(j, name_bad_lazy);
   fail_unless(jit_fastcall(j, h_bad, &res, p0, p1, &tlab));
   ck_assert_int_eq(res.integer, 399);
   ck_assert_int_eq(rctx.calls, 3);
   ck_assert(mir_contains_unit(dst, name_bad_lazy));

   // 5. Genuinely nonexistent unit returns NULL cleanly without looping
   ck_assert_ptr_null(mir_try_recover_missing(dst, name_absent));
   ck_assert_int_eq(rctx.calls, 4);
   jit_handle_t h_abs = jit_lazy_compile(j, name_absent);
   fail_if(jit_func_mir_hash(jit_get_func(j, h_abs)));
   ck_assert_int_eq(rctx.calls, 5);

   mir_persist_stats_t pstats;
   mir_persist_get_stats(dst, &pstats);
   ck_assert(pstats.loaded);
   ck_assert_uint_eq(pstats.recovered_units, 3);

   jit_free(j);
   remove(tmp_path);
   mir_context_free(dst);
   mir_context_free(src);
}
END_TEST

START_TEST(test_persist_missing_fatal)
{
   test_missing_ctx_t rctx = {};
   mir_context_t *mc = mir_context_new();
   mir_set_missing_handler(mc, test_missing_recover_cb, &rctx);

   const error_t expect[] = {
      { LINE_INVALID, "missing body for WORK.GENUINELY_MISSING" },
      { -1, NULL }
   };
   expect_errors(expect);

   jit_t *j = jit_new(NULL, mc);
   (void)jit_compile(j, ident_new("WORK.GENUINELY_MISSING"));

   jit_free(j);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_persist_leaf_table)
{
   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   tree_set_ident(top, ident_new("WORK.LEAF_PERSIST_TOP.ELAB"));
   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(top)), 0x11223344);

   mir_context_t *src = mir_context_new();
   const uint8_t res0 = mir_leaf_intern_res_fn(
      src, ident_new("NVC.VERILOG"), ident_new("NVC.VERILOG.T_WIRE$resolution"));
   ck_assert_uint_eq(res0, 0);

   const leaf_part_t parts[2] = {
      { .hops = 1, .slot = 3, .bit_offset = 0 },
      { .hops = 2, .slot = 5, .bit_offset = 4 },
   };
   const leaf_link_t link = {
      .starts     = 0x5,
      .const_mask = 0x2,
      .const_a    = 0x2,
      .const_b    = 0x0,
      .width      = 4,
   };
   const uint32_t link_idx = mir_leaf_add_link(src, &link, parts, 2);
   ck_assert_uint_eq(link_idx, 0);

   const leaf_port_t ports[3] = {
      { .kind = LEAF_PORT_ALIAS, .hops = 1, .res_idx = LEAF_RES_NONE,
        .slot = 2, .bit_offset = 7 },
      { .kind = LEAF_PORT_LOCAL, .res_idx = res0, .init_val = 2, .elem_size = 1,
        .wrap_decl_idx = 4, .sig_flags = 0x123, .bit_offset = 1 },
      { .kind = LEAF_PORT_LINK, .res_idx = res0, .link_dir = 1, .init_val = 2,
        .elem_size = 1, .wrap_decl_idx = 6, .sig_flags = 0x456,
        .bit_offset = 4, .link_idx = link_idx },
   };
   rt_path_shape_hdr_t shdr = { .width = 1, .npaths = 1, .ndsts = 1,
                                .ninsts = 1, .kind = RT_PD_KIND_NET };
   uint16_t shape_idx = 0;
   ck_assert(mir_leaf_intern_stage_shape(src, &shdr, sizeof(shdr),
                                         NULL, 0, &shape_idx));
   ck_assert_uint_eq(shape_idx, 0);

   rt_path_vals_hdr_t vhdr = {
      .nentries = 1, .nvals = 1,
      .flags = RT_PD_VALS_ALL_SAME_DLY | RT_PD_VALS_UNIFORM_TRANS,
      .uniform_d = 250000, .uniform_r = -1, .uniform_e = -1,
   };
   rt_path_val_entry_t ve = { .val_off = 0, .vclass = RT_PD_CLASS_1,
                              .reject = -1, .error = -1 };
   int64_t vp[1] = { 250000 };
   const uint32_t val_off = mir_leaf_add_cval(src, &vhdr, &ve, vp);

   const int64_t tslots[2] = { 100000, 50000 };
   const uint32_t tcheck_off = mir_leaf_intern_tcheck_slots(src, tslots, 2);
   ck_assert_uint_eq(tcheck_off, 0);
   ck_assert_uint_eq(mir_leaf_intern_tcheck_slots(src, tslots, 2), 0);

   const leaf_stage_t stages[1] = {
      { .kind = LEAF_STAGE_NET, .dst_hops = 1, .port_idx = 1,
        .shape_idx = shape_idx, .dst_slot = 3, .dst_bit_offset = 0,
        .val_off = val_off },
   };

   ident_t q0 = ident_new("TOP.U0");
   ident_t b0 = ident_new("WORK.CELL0");
   const leaf_desc_t d0 = {
      .qual            = q0,
      .body_name       = b0,
      .flags           = LEAF_F_PARAM_SHARED | LEAF_F_SDF_TCHECK,
      .param_vec2_mask = 0x5,
      .tcheck_off      = tcheck_off,
   };
   mir_leaf_put_desc(src, &d0, ports, 3, stages, 1);

   ident_t q1 = ident_new("TOP.U0.G0");
   ident_t b1 = ident_new("WORK.CELL0.G0");
   const leaf_desc_t d1 = {
      .qual      = q1,
      .body_name = b1,
   };
   mir_leaf_put_desc(src, &d1, NULL, 0, NULL, 0);

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, NULL, true);

   char tmp_path[128];
   checked_sprintf(tmp_path, sizeof(tmp_path), "mir_persist_leaf_%d.elab.mir",
                   (int)getpid());
   ck_assert(mir_persist_write_file(tmp_path, top, src, &fp, fp_digest));

   mir_context_t *dst = mir_context_new();
   ck_assert(mir_persist_load_file(tmp_path, dst, top, &fp, fp_digest,
                                   true, true));

   const mir_leaf_table_t *lt = mir_get_leaf_table(dst);
   ck_assert_ptr_nonnull(lt);
   ck_assert_uint_eq(lt->nres_fns, 1);
   ck_assert_uint_eq(lt->nparts, 2);
   ck_assert_uint_eq(lt->nlinks, 1);
   ck_assert_uint_eq(lt->nports, 3);
   ck_assert_uint_eq(lt->ndescs, 2);
   ck_assert(lt->res_fns[0].pkg_name == ident_new("NVC.VERILOG"));
   ck_assert(lt->res_fns[0].var_name
             == ident_new("NVC.VERILOG.T_WIRE$resolution"));

   const leaf_desc_t *rd0 = mir_get_leaf_desc(dst, q0);
   ck_assert_ptr_nonnull(rd0);
   ck_assert(rd0->body_name == b0);
   ck_assert_uint_eq(rd0->nports, 3);
   ck_assert_uint_eq(rd0->flags, LEAF_F_PARAM_SHARED | LEAF_F_SDF_TCHECK);
   ck_assert_uint_eq(rd0->param_vec2_mask, 0x5);
   ck_assert_uint_eq(rd0->nstages, 1);
   ck_assert_uint_eq(rd0->tcheck_off, 0);
   ck_assert_uint_eq(lt->nstages, 1);
   ck_assert_uint_eq(lt->nstage_shapes, 1);
   ck_assert_uint_eq(lt->ntcheck_slots, 2);
   ck_assert_int_eq(lt->tcheck_slots[0], 100000);
   ck_assert_int_eq(lt->tcheck_slots[1], 50000);
   int64_t cd = 0, cr = 0;
   pd_cval_entry_get(&(lt->cvals), lt->stages[rd0->stage_base].val_off,
                     0, 0, &cd, &cr);
   ck_assert_int_eq(cd, 250000);
   ck_assert_uint_eq(lt->ports[rd0->port_base + 0].kind, LEAF_PORT_ALIAS);
   ck_assert_int_eq(lt->ports[rd0->port_base + 0].bit_offset, 7);
   ck_assert_uint_eq(lt->ports[rd0->port_base + 2].kind, LEAF_PORT_LINK);
   ck_assert_uint_eq(lt->links[0].const_mask, 0x2);
   ck_assert_uint_eq(lt->links[0].nparts, 2);
   ck_assert_int_eq(lt->parts[1].bit_offset, 4);

   const leaf_desc_t *rd1 = mir_get_leaf_desc(dst, q1);
   ck_assert_ptr_nonnull(rd1);
   ck_assert(rd1->body_name == b1);
   ck_assert_uint_eq(rd1->nports, 0);
   ck_assert_ptr_null(mir_get_leaf_desc(dst, ident_new("TOP.MISSING")));

   remove(tmp_path);
   mir_context_free(dst);
   mir_context_free(src);
}
END_TEST

START_TEST(test_typetab_grow_recursive)
{
   mir_context_t *mc = mir_context_new();
   mir_unit_t *mu = mir_unit_new(mc, ident_new("typetab_grow"), NULL,
                                 MIR_UNIT_FUNCTION, NULL);

   type_tab_t *tab0 = load_acquire(&mc->typetab);
   int seed = 0;
   while (relaxed_load(&tab0->next_id) < tab0->max_types / 2)
      (void)mir_int_type(mu, 0, ++seed);

   // mir_install_type for a record allocates pointer types for each field;
   // at next_id == max_types / 2 the second pointer triggers mir_grow_table
   // while the outer mir_try_build_type still holds tab0.
   const mir_type_t edge_fields[] = {
      mir_int_type(mu, 0, 1),
      mir_int_type(mu, 0, 2),
   };
   ident_t edge_name = ident_new("t_edge_rec");
   mir_type_t edge_rec = mir_record_type(mu, edge_name, edge_fields,
                                         ARRAY_LEN(edge_fields));
   ck_assert_ptr_ne(load_acquire(&mc->typetab), tab0);
   ck_assert(mir_equals(edge_rec,
                        mir_record_type(mu, edge_name, edge_fields,
                                        ARRAY_LEN(edge_fields))));

   enum { N = 200 };
   mir_type_t recs[N], carrays[N], uarrays[N];
   for (int i = 0; i < N; i++) {
      mir_type_t f0 = mir_int_type(mu, 10000, 10000 + i * 2 + 1);
      mir_type_t f1 = mir_int_type(mu, 10000, 10000 + i * 2 + 2);
      const mir_type_t fields[] = { f0, f1 };
      char name[32];
      checked_sprintf(name, sizeof(name), "t_grow_rec_%d", i);
      recs[i] = mir_record_type(mu, ident_new(name), fields, ARRAY_LEN(fields));

      mir_type_t ce = mir_int_type(mu, 20000, 20000 + i + 1);
      carrays[i] = mir_carray_type(mu, i + 1, ce);

      mir_type_t ue = mir_int_type(mu, 30000, 30000 + i + 1);
      uarrays[i] = mir_uarray_type(mu, 1, ue);
   }

   for (int i = 0; i < N; i++) {
      mir_type_t f0 = mir_int_type(mu, 10000, 10000 + i * 2 + 1);
      mir_type_t f1 = mir_int_type(mu, 10000, 10000 + i * 2 + 2);
      const mir_type_t fields[] = { f0, f1 };
      char name[32];
      checked_sprintf(name, sizeof(name), "t_grow_rec_%d", i);
      ck_assert(mir_equals(recs[i], mir_record_type(mu, ident_new(name),
                                                    fields, ARRAY_LEN(fields))));

      mir_type_t ce = mir_int_type(mu, 20000, 20000 + i + 1);
      ck_assert(mir_equals(carrays[i], mir_carray_type(mu, i + 1, ce)));

      mir_type_t ue = mir_int_type(mu, 30000, 30000 + i + 1);
      ck_assert(mir_equals(uarrays[i], mir_uarray_type(mu, 1, ue)));
   }

   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

START_TEST(test_ra_many_vregs)
{
   // Regression: mir_vreg_t.first was uint16_t and silently wrapped at 65536
   // when a single MIR unit had >= 65535 simultaneously live virtual registers.
   const unsigned N = 65600;

   make_new_arena();
   tree_t top = tree_new(T_ELAB);
   tree_set_ident(top, ident_new("WORK.MANY_VREGS_TOP.ELAB"));
   freeze_global_arena();
   arena_set_checksum(object_arena(tree_to_object(top)), 0x11223344);

   mir_context_t *src = mir_context_new();
   ident_t fn_name = ident_new("WORK.MANY_VREGS_FN");
   mir_unit_t *mu = mir_unit_new(src, fn_name, NULL, MIR_UNIT_FUNCTION, NULL);
   mir_type_t t_i64 = mir_int_type(mu, INT64_MIN, INT64_MAX);
   mir_set_result(mu, t_i64);
   mir_value_t p0 = mir_add_param(mu, t_i64, MIR_NULL_STAMP, ident_new("x"));

   mir_value_t *vals = xmalloc_array(N, sizeof(mir_value_t));
   for (unsigned i = 0; i < N; i++)
      vals[i] = mir_build_add(mu, t_i64, p0, mir_const(mu, t_i64, i + 1));

   // Consume all N values in reverse so all N live ranges overlap at once
   mir_value_t acc = vals[0];
   for (unsigned i = N - 1; i > 0; i--)
      acc = mir_build_add(mu, t_i64, acc, vals[i]);
   mir_build_return(mu, acc);

   mir_optimise(mu, MIR_PASS_O1);

   const unsigned num_vregs = mir_count_vregs(mu);
   ck_assert_uint_ge(num_vregs, N);
   ck_assert_uint_lt(num_vregs, MIR_VREG_MAX);

   bool *seen = xcalloc_array(num_vregs, sizeof(bool));
   bool saw_high = false;
   for (unsigned i = 0; i < N; i++) {
      mir_vreg_t vr = mir_get_vreg(mu, vals[i]);
      ck_assert_uint_ne(vr.first, MIR_VREG_MAX);
      ck_assert_uint_lt(vr.first, num_vregs);
      ck_assert_uint_eq(vr.width, 1);
      ck_assert_msg(!seen[vr.first],
                    "duplicate vreg %u for live value %u", vr.first, i);
      seen[vr.first] = true;
      if (vr.first >= 65536u)
         saw_high = true;
   }
   ck_assert(saw_high);

   // Verify .elab.mir persistence preserves vreg indices > 65535
   mir_put_unit(src, mu);

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, NULL, true);

   char tmp_path[128];
   checked_sprintf(tmp_path, sizeof(tmp_path), "mir_many_vregs_%d.elab.mir",
                   (int)getpid());
   ck_assert(mir_persist_write_file(tmp_path, top, src, &fp, fp_digest));

   mir_context_t *dst = mir_context_new();
   ck_assert(mir_persist_load_file(tmp_path, dst, top, &fp, fp_digest,
                                   true, true));
   mir_unit_t *mu2 = mir_get_unit(dst, fn_name);
   ck_assert_ptr_nonnull(mu2);
   ck_assert_uint_eq(mir_count_vregs(mu2), num_vregs);

   memset(seen, 0, num_vregs * sizeof(bool));
   for (unsigned i = 0; i < N; i++) {
      mir_vreg_t vr = mir_get_vreg(mu2, vals[i]);
      ck_assert_uint_ne(vr.first, MIR_VREG_MAX);
      ck_assert_uint_lt(vr.first, num_vregs);
      ck_assert_uint_eq(vr.width, 1);
      ck_assert(!seen[vr.first]);
      seen[vr.first] = true;
   }

   remove(tmp_path);
   free(seen);
   free(vals);
   mir_context_free(dst);
   mir_context_free(src);
}
END_TEST

START_TEST(test_gvn_instance_signal_pressure)
{
   // Distant store-to-load forwarding of persistent instance variables must
   // not keep every signal's init_signal value live across the whole init body.
   const unsigned N = 512;

   mir_context_t *mc = mir_context_new();
   mir_unit_t *mu = mir_unit_new(mc, ident_new("WORK.INST_SIG_PRESSURE"), NULL,
                                 MIR_UNIT_INSTANCE, NULL);
   mir_type_t t_byte = mir_int_type(mu, 0, 255);
   mir_type_t t_sig = mir_signal_type(mu, t_byte);
   mir_type_t t_off = mir_offset_type(mu);

   mir_value_t *vars = xmalloc_array(N, sizeof(mir_value_t));
   for (unsigned i = 0; i < N; i++) {
      char name[32];
      checked_sprintf(name, sizeof(name), "w%u", i);
      vars[i] = mir_add_var(mu, t_sig, MIR_NULL_STAMP, ident_new(name),
                            MIR_VAR_SIGNAL);
      mir_value_t sig = mir_build_init_signal(
         mu, t_byte, mir_const(mu, t_off, 1), mir_const(mu, t_off, 1),
         mir_const(mu, t_byte, 0), mir_const(mu, t_off, 0),
         mir_build_debug_locus(mu, NULL), MIR_NULL_VALUE);
      mir_build_store(mu, vars[i], sig);
   }

   for (unsigned i = 0; i < N; i++) {
      mir_value_t ld = mir_build_load(mu, vars[i]);
      mir_build_consume(mu, ld);
   }
   mir_build_return(mu, MIR_NULL_VALUE);

   mir_optimise(mu, MIR_PASS_O1);

   // Without distant forwarding, vregs are immediately reused (only a handful)
   ck_assert_uint_lt(mir_count_vregs(mu), 32u);

   free(vars);
   mir_unit_free(mu);
   mir_context_free(mc);
}
END_TEST

Suite *get_mir_tests(void)
{
   Suite *s = suite_create("mir");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_sanity1);
   tcase_add_test(tc, test_arith1);
   tcase_add_test(tc, test_real1);
   tcase_add_test(tc, test_control1);
   tcase_add_test(tc, test_insert1);
   tcase_add_test(tc, test_gvn1);
   tcase_add_test(tc, test_dce1);
   tcase_add_test(tc, test_uarray1);
   tcase_add_test(tc, test_logical1);
   tcase_add_test(tc, test_signal1);
   tcase_add_test(tc, test_select1);
   tcase_add_test(tc, test_modrem1);
   tcase_add_test(tc, test_cmp1);
   tcase_add_test(tc, test_wait1);
   tcase_add_test(tc, test_defer1);
   tcase_add_test(tc, test_array1);
   tcase_add_test(tc, test_case1);
   tcase_add_test(tc, test_record1);
   tcase_add_test(tc, test_alias1);
   tcase_add_test(tc, test_cast1);
   tcase_add_test(tc, test_vec1);
   tcase_add_test(tc, test_vec2);
   tcase_add_test(tc, test_check1);
   tcase_add_test(tc, test_cfg1);
   tcase_add_test(tc, test_dce2);
   tcase_add_test(tc, test_gvn2);
   tcase_add_test(tc, test_dump1);
   tcase_add_test(tc, test_persist1);
   tcase_add_test(tc, test_persist_scratch_locus);
   tcase_add_test(tc, test_persist_null_objmap);
   tcase_add_test(tc, test_persist_fp_rtl_islands);
   tcase_add_test(tc, test_persist_missing_recovery);
   tcase_add_test(tc, test_persist_leaf_table);
   tcase_add_test(tc, test_typetab_grow_recursive);
   tcase_add_test(tc, test_ra_many_vregs);
   tcase_add_test(tc, test_gvn_instance_signal_pressure);
   tcase_add_exit_test(tc, test_persist_missing_fatal, 1);
   suite_add_tcase(s, tc);

   return s;
}
