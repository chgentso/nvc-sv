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
#include "formal/buchi.h"
#include "formal/sva-lvar.h"
#include "object.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"

#include <stdlib.h>
#include <string.h>

static char *emit_design(const char *name, const rtlil_design_t *d)
{
   char *tmp = nvc_temp_file();
   FILE *f = fopen(tmp, "w+b");
   ck_assert_ptr_nonnull(f);
   rtlil_write(d, f);
   fflush(f);
   const long pos = ftell(f);
   ck_assert_int_ge(pos, 0);
   rewind(f);
   const size_t len = (size_t)pos;
   char *buf = xmalloc(len + 1);
   const size_t nread = fread(buf, 1, len, f);
   ck_assert_uint_eq(nread, len);
   buf[len] = '\0';
   fclose(f);
   remove(tmp);
   free(tmp);

   const char *dump = getenv("NVC_FORMAL_DUMP");
   if (dump != NULL) {
      char path[4096];
      snprintf(path, sizeof(path), "%s/%s.il", dump, name);
      FILE *out = fopen(path, "w");
      ck_assert_ptr_nonnull(out);
      fputs(buf, out);
      fclose(out);
   }

   return buf;
}

static void has(const char *haystack, const char *needle)
{
   ck_assert_msg(strstr(haystack, needle) != NULL,
                 "expected '%s' in emitted RTLIL:\n%s", needle, haystack);
}

START_TEST(test_rtlil_basic)
{
   rtlil_design_t *d = rtlil_design_new();
   ck_assert_int_eq(rtlil_module_count(d), 0);

   rtlil_mod_t *m = rtlil_add_module(d, "top");
   ck_assert_ptr_nonnull(m);
   ck_assert_ptr_eq(rtlil_find_module(d, "top"), m);
   ck_assert_ptr_null(rtlil_find_module(d, "missing"));
   ck_assert_int_eq(rtlil_module_count(d), 1);
   ck_assert_ptr_eq(rtlil_module_at(d, 0), m);
   ck_assert_str_eq(rtlil_module_name(m), "top");

   rtlil_wire_t *a = rtlil_add_wire(m, "a", 1, RTLIL_PORT_INPUT);
   rtlil_wire_t *b = rtlil_add_wire(m, "b", 8, RTLIL_PORT_INPUT);
   rtlil_wire_t *y = rtlil_add_wire(m, "y", 8, RTLIL_PORT_OUTPUT);
   ck_assert_int_eq(rtlil_wire_width(b), 8);
   ck_assert_int_eq(rtlil_wire_dir(y), RTLIL_PORT_OUTPUT);
   ck_assert_str_eq(rtlil_wire_name(a), "a");
   ck_assert_ptr_eq(rtlil_find_wire(m, "b"), b);
   ck_assert_ptr_null(rtlil_find_wire(m, "nope"));

   rtlil_sig_t sa = rtlil_sig_from_wire(m, a);
   rtlil_sig_t sb = rtlil_sig_from_wire(m, b);
   rtlil_sig_t c = rtlil_sig_const(m, 8, 0xa5);
   rtlil_sig_t sum = rtlil_binop(m, "$add", sb, c, 8, false, false);
   rtlil_sig_t sy = rtlil_sig_from_wire(m, y);
   rtlil_cell_t *conn = rtlil_add_cell(m, "$buf", "drive_y");
   rtlil_cell_param_int(conn, "WIDTH", 8);
   rtlil_cell_connect(conn, "A", sum);
   rtlil_cell_connect(conn, "Y", sy);
   (void)sa;

   char *il = emit_design("rtlil_basic", d);
   has(il, "autoidx 1\n");
   has(il, "module \\top\n");
   has(il, "  wire input 1 \\a\n");
   has(il, "  wire width 8 input 2 \\b\n");
   has(il, "  wire width 8 output 3 \\y\n");
   has(il, "cell $add \\auto_c1\n");
   has(il, "    parameter \\A_WIDTH 8\n");
   has(il, "    connect \\A \\b\n");
   has(il, "    connect \\B 8'10100101\n");
   has(il, "cell $buf \\drive_y\n");
   free(il);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_rtlil_sigs)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");
   rtlil_wire_t *w = rtlil_add_wire(m, "w", 8, RTLIL_PORT_INPUT);

   rtlil_sig_t sw = rtlil_sig_from_wire(m, w);
   rtlil_sig_t sl = rtlil_sig_slice(m, sw, 2, 3);
   ck_assert_int_eq(sl.width, 3);
   ck_assert_int_eq(sl.bits[0].bit, 2);
   ck_assert_int_eq(sl.bits[2].bit, 4);

   rtlil_sig_t sb = rtlil_sig_bit(m, sw, 7);
   ck_assert_int_eq(sb.width, 1);
   ck_assert_int_eq(sb.bits[0].bit, 7);

   rtlil_sig_t parts[2] = { rtlil_sig_const(m, 4, 0x3), sl };
   rtlil_sig_t cat = rtlil_sig_concat(m, parts, 2);
   ck_assert_int_eq(cat.width, 7);
   ck_assert(cat.bits[0].wire == w && cat.bits[0].bit == 2);
   ck_assert(cat.bits[2].wire == w && cat.bits[2].bit == 4);
   ck_assert(cat.bits[3].is_const && cat.bits[3].cval == RTLIL_CONST_1);
   ck_assert(cat.bits[4].is_const && cat.bits[4].cval == RTLIL_CONST_1);
   ck_assert(cat.bits[5].is_const && cat.bits[5].cval == RTLIL_CONST_0);
   ck_assert(cat.bits[6].is_const && cat.bits[6].cval == RTLIL_CONST_0);

   rtlil_sig_t rep = rtlil_sig_replicate(m, sl, 2);
   ck_assert_int_eq(rep.width, 6);
   ck_assert_int_eq(rep.bits[0].bit, 2);
   ck_assert_int_eq(rep.bits[3].bit, 2);

   rtlil_sig_t sx = rtlil_sig_const_bits(m, 4, "1010");
   ck_assert(sx.bits[0].cval == RTLIL_CONST_0);
   ck_assert(sx.bits[3].cval == RTLIL_CONST_1);

   rtlil_sig_t zx = rtlil_sig_const_bits(m, 3, "xz1");
   ck_assert(zx.bits[2].cval == RTLIL_CONST_X);
   ck_assert(zx.bits[1].cval == RTLIL_CONST_Z);
   ck_assert(zx.bits[0].cval == RTLIL_CONST_1);

   rtlil_sig_t s8 = rtlil_sig_const_bits(m, 8, "11110000");
   rtlil_sig_t s12 = rtlil_sig_resize(m, s8, 12, true);
   ck_assert_int_eq(s12.width, 12);
   ck_assert(s12.bits[11].cval == RTLIL_CONST_1);
   ck_assert(s12.bits[0].cval == RTLIL_CONST_0);
   rtlil_sig_t z12 = rtlil_sig_resize(m, s8, 12, false);
   ck_assert(z12.bits[11].cval == RTLIL_CONST_0);

   rtlil_sig_t trunc = rtlil_sig_resize(m, s8, 4, false);
   ck_assert_int_eq(trunc.width, 4);
   ck_assert(trunc.bits[3].cval == RTLIL_CONST_0);

   rtlil_sig_t x = rtlil_sig_x(m, 2);
   ck_assert(x.bits[0].cval == RTLIL_CONST_X);
   rtlil_sig_t z = rtlil_sig_z(m, 2);
   ck_assert(z.bits[1].cval == RTLIL_CONST_Z);
   rtlil_sig_t zero = rtlil_sig_zero(m, 3);
   ck_assert(zero.bits[2].cval == RTLIL_CONST_0);
   rtlil_sig_t one = rtlil_sig_one(m, 3);
   ck_assert(one.bits[0].cval == RTLIL_CONST_1);
   ck_assert(one.bits[1].cval == RTLIL_CONST_0);

   rtlil_sig_t y = rtlil_sig_from_wire(m,
      rtlil_add_wire(m, "y", 3, RTLIL_PORT_OUTPUT));
   rtlil_cell_t *c = rtlil_add_cell(m, "$buf", "sl_buf");
   rtlil_cell_param_int(c, "WIDTH", 3);
   rtlil_cell_connect(c, "A", sl);
   rtlil_cell_connect(c, "Y", y);

   char *il = emit_design("rtlil_sigs", d);
   has(il, "connect \\A \\w [4:2]");
   free(il);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_rtlil_comb_cells)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");
   rtlil_wire_t *a = rtlil_add_wire(m, "a", 4, RTLIL_PORT_INPUT);
   rtlil_wire_t *b = rtlil_add_wire(m, "b", 4, RTLIL_PORT_INPUT);
   rtlil_wire_t *s = rtlil_add_wire(m, "s", 1, RTLIL_PORT_INPUT);
   rtlil_sig_t sa = rtlil_sig_from_wire(m, a);
   rtlil_sig_t sb = rtlil_sig_from_wire(m, b);
   rtlil_sig_t ss = rtlil_sig_from_wire(m, s);

   rtlil_not(m, sa);
   rtlil_pos(m, sa);
   rtlil_neg(m, sa);
   rtlil_logic_not(m, sa);
   rtlil_reduce_and(m, sa);
   rtlil_reduce_or(m, sa);
   rtlil_reduce_xor(m, sa);
   rtlil_reduce_bool(m, sa);
   rtlil_and(m, sa, sb);
   rtlil_or(m, sa, sb);
   rtlil_xor(m, sa, sb);
   rtlil_xnor(m, sa, sb);
   rtlil_add(m, sa, sb);
   rtlil_sub(m, sa, sb);
   rtlil_mul(m, sa, sb);
   rtlil_shl(m, sa, sb);
   rtlil_shr(m, sa, sb);
   rtlil_sshl(m, sa, sb);
   rtlil_sshr(m, sa, sb);
   rtlil_eq(m, sa, sb);
   rtlil_ne(m, sa, sb);
   rtlil_eqx(m, sa, sb);
   rtlil_nex(m, sa, sb);
   rtlil_lt(m, sa, sb);
   rtlil_le(m, sa, sb);
   rtlil_gt(m, sa, sb);
   rtlil_ge(m, sa, sb);
   rtlil_logic_and(m, sa, sb);
   rtlil_logic_or(m, sa, sb);
   rtlil_mux(m, ss, sa, sb);

   rtlil_sig_t cases[3] = { sa, sb, rtlil_not(m, sa) };
   rtlil_sig_t sel = rtlil_sig_const(m, 3, 5);
   rtlil_pmux(m, sel, cases, 3, rtlil_sig_zero(m, 4));

   char *il = emit_design("rtlil_comb", d);
   static const char *const cells[] = {
      "$not", "$pos", "$neg", "$logic_not", "$reduce_and", "$reduce_or",
      "$reduce_xor", "$reduce_bool", "$and", "$or", "$xor", "$xnor",
      "$add", "$sub", "$mul", "$shl", "$shr", "$sshl", "$sshr", "$eq",
      "$ne", "$eqx", "$nex", "$lt", "$le", "$gt", "$ge", "$logic_and",
      "$logic_or", "$mux", "$pmux"
   };
   for (size_t i = 0; i < ARRAY_LEN(cells); i++) {
      char needle[64];
      snprintf(needle, sizeof(needle), "cell %s ", cells[i]);
      has(il, needle);
   }
   has(il, "    parameter \\WIDTH 4\n");
   has(il, "    parameter \\S_WIDTH 3\n");
   has(il, "    connect \\S 3'101\n");
   // S[0] selects cases[0] (\\a) in the LSBs of B; S[2] selects cases[2] in MSBs
   has(il, "    connect \\B { \\auto_w31 \\b \\a }\n");
   free(il);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_rtlil_wide_chunks_and_strings)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");

   // Build a signal with >128 distinct chunks to exercise dynamic chunk growth
   const int n = 160;
   rtlil_sig_t parts[160];
   for (int i = 0; i < n; i++) {
      char wname[32];
      snprintf(wname, sizeof(wname), "w_%d", i);
      rtlil_wire_t *w = rtlil_add_wire(m, wname, 1, RTLIL_PORT_INPUT);
      parts[i] = rtlil_sig_from_wire(m, w);
   }
   rtlil_sig_t big = rtlil_sig_concat(m, parts, n);

   // Pass stack-allocated strings to param/connect APIs and clobber them
   rtlil_cell_t *c = rtlil_add_cell(m, "$buf", "wide_buf");
   char pname[16], pval[16], portname[16];
   strcpy(pname, "NOTE");
   strcpy(pval, "hello");
   strcpy(portname, "A");
   rtlil_cell_param_int(c, "WIDTH", n);
   rtlil_cell_param_str(c, pname, pval);
   rtlil_cell_connect(c, portname, big);
   memset(pname, 'X', sizeof(pname) - 1);
   memset(pval, 'Y', sizeof(pval) - 1);
   memset(portname, 'Z', sizeof(portname) - 1);

   rtlil_wire_t *y = rtlil_add_wire(m, "y", n, RTLIL_PORT_OUTPUT);
   rtlil_cell_connect(c, "Y", rtlil_sig_from_wire(m, y));

   char *il = emit_design("rtlil_wide", d);
   has(il, "    parameter \\NOTE \"hello\"\n");
   has(il, "    connect \\A { \\w_0 \\w_1 ");
   has(il, " \\w_159 }\n");
   free(il);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_rtlil_seq_formal_cells)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");
   rtlil_wire_t *clk = rtlil_add_wire(m, "clk", 1, RTLIL_PORT_INPUT);
   rtlil_wire_t *rst = rtlil_add_wire(m, "rst", 1, RTLIL_PORT_INPUT);
   rtlil_wire_t *en = rtlil_add_wire(m, "en", 1, RTLIL_PORT_INPUT);
   rtlil_wire_t *d_in = rtlil_add_wire(m, "d", 4, RTLIL_PORT_INPUT);
   rtlil_sig_t sclk = rtlil_sig_from_wire(m, clk);
   rtlil_sig_t srst = rtlil_sig_from_wire(m, rst);
   rtlil_sig_t sen = rtlil_sig_from_wire(m, en);
   rtlil_sig_t sd = rtlil_sig_from_wire(m, d_in);

   rtlil_dff(m, "u_dff", sclk, sd, true);
   rtlil_sdff(m, "u_sdff", sclk, sd, srst, rtlil_sig_const(m, 4, 9),
              true, false);
   rtlil_adff(m, "u_adff", sclk, sd, srst, rtlil_sig_const_bits(m, 4, "10xz"),
              false, true);
   rtlil_dffe(m, "u_dffe", sclk, sen, sd, true, true);
   rtlil_ff(m, "u_ff", sd);
   rtlil_sig_t init = rtlil_initstate(m);
   rtlil_sig_t any1 = rtlil_anyseq(m, 4);
   rtlil_sig_t any2 = rtlil_anyconst(m, 2);

   rtlil_assert(m, "u_assert", any1, init);
   rtlil_assume(m, "u_assume", sd, sen);
   rtlil_cover(m, "u_cover", any2, rtlil_sig_one(m, 1));
   rtlil_fair(m, "u_fair", any2, rtlil_sig_one(m, 1));
   rtlil_live(m, "u_live", any1, init);

   char *il = emit_design("rtlil_seq_formal", d);
   static const char *const cells[] = {
      "$dff", "$sdff", "$adff", "$dffe", "$ff", "$initstate", "$anyseq",
      "$anyconst", "$assert", "$assume", "$cover", "$fair", "$live"
   };
   for (size_t i = 0; i < ARRAY_LEN(cells); i++) {
      char needle[64];
      snprintf(needle, sizeof(needle), "cell %s ", cells[i]);
      has(il, needle);
   }
   has(il, "    parameter \\SRST_VALUE 4'1001\n");
   has(il, "    parameter \\ARST_VALUE 4'10xz\n");
   has(il, "    parameter \\CLK_POLARITY 1'1\n");
   has(il, "    parameter \\CLK_POLARITY 1'0\n");
   has(il, "    parameter \\EN_POLARITY 1'1\n");
   has(il, "    parameter \\WIDTH 4\n");
   has(il, "cell $assert \\u_assert\n");
   free(il);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_rtlil_wire_accessors_and_src)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");
   rtlil_wire_t *a = rtlil_add_wire(m, "a", 1, RTLIL_PORT_INPUT);
   rtlil_wire_t *y = rtlil_add_wire(m, "y", 1, RTLIL_PORT_OUTPUT);
   ck_assert_int_eq(rtlil_wire_count(m), 2);
   ck_assert_ptr_eq(rtlil_wire_at(m, 0), a);
   ck_assert_ptr_eq(rtlil_wire_at(m, 1), y);

   rtlil_sig_t sa = rtlil_sig_from_wire(m, a);
   rtlil_sig_t sy = rtlil_sig_from_wire(m, y);
   rtlil_cell_t *c = rtlil_add_cell(m, "$buf", "u_buf");
   rtlil_cell_param_int(c, "WIDTH", 1);
   rtlil_cell_set_src(c, "top.sv:12");
   rtlil_cell_connect(c, "A", sa);
   rtlil_cell_connect(c, "Y", sy);

   char *il = emit_design("rtlil_wire_src", d);
   has(il, "  attribute \\src \"top.sv:12\"\n  cell $buf \\u_buf\n");
   free(il);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_synth_ctx_genvars)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");
   synth_ctx_t *ctx = synth_ctx_new(m, NULL);
   vlog_node_t g0 = (vlog_node_t)(uintptr_t)0x10;
   vlog_node_t g1 = (vlog_node_t)(uintptr_t)0x20;
   int64_t v = 0;
   ck_assert(!synth_ctx_lookup_genvar(ctx, g0, &v));
   synth_ctx_add_genvar(ctx, g0, 3);
   synth_ctx_add_genvar(ctx, g1, 7);
   ck_assert(synth_ctx_lookup_genvar(ctx, g0, &v) && v == 3);
   ck_assert(synth_ctx_lookup_genvar(ctx, g1, &v) && v == 7);
   synth_ctx_clear_genvars(ctx);
   ck_assert(!synth_ctx_lookup_genvar(ctx, g0, &v));
   synth_ctx_free(ctx);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_synth_ctx_lvars)
{
   rtlil_design_t *d = rtlil_design_new();
   rtlil_mod_t *m = rtlil_add_module(d, "top");
   synth_ctx_t *ctx = synth_ctx_new(m, NULL);
   rtlil_wire_t *w0 = rtlil_add_wire(m, "lv0", 4, RTLIL_PORT_NONE);
   rtlil_wire_t *w1 = rtlil_add_wire(m, "lv1", 8, RTLIL_PORT_NONE);
   rtlil_sig_t s0 = rtlil_sig_from_wire(m, w0);
   rtlil_sig_t s1 = rtlil_sig_from_wire(m, w1);
   vlog_node_t d0 = (vlog_node_t)(uintptr_t)0x100;
   vlog_node_t d1 = (vlog_node_t)(uintptr_t)0x200;

   rtlil_sig_t out = { 0, NULL };
   ck_assert(!synth_ctx_lookup_lvar(ctx, d0, &out));
   synth_ctx_set_lvar(ctx, d0, s0);
   synth_ctx_set_lvar(ctx, d1, s1);
   ck_assert(synth_ctx_lookup_lvar(ctx, d0, &out) && out.width == 4);
   ck_assert(synth_ctx_lookup_lvar(ctx, d1, &out) && out.width == 8);
   // Override existing binding
   synth_ctx_set_lvar(ctx, d0, s1);
   ck_assert(synth_ctx_lookup_lvar(ctx, d0, &out) && out.width == 8);
   synth_ctx_clear_lvars(ctx);
   ck_assert(!synth_ctx_lookup_lvar(ctx, d0, &out));

   synth_ctx_free(ctx);
   rtlil_design_free(d);
}
END_TEST

START_TEST(test_buchi_and_lvar_predicates)
{
   make_new_arena();
   // Build small synthetic V_SVA_OP trees to unit-test sva_has_liveness()
   // and sva_lvar_max_lifetime() directly.
   vlog_node_t leaf = vlog_new(V_NUMBER);
   vlog_set_number(leaf, number_from_int(1));

   ck_assert(!sva_has_liveness(leaf));
   ck_assert(!sva_lvar_needed(leaf));
   ck_assert_int_eq(sva_lvar_max_lifetime(leaf), 1);

   // s_eventually leaf -> liveness = true, lifetime = -1
   vlog_node_t sev = vlog_new(V_SVA_OP);
   vlog_set_subkind(sev, V_SVA_S_EVENTUALLY);
   vlog_add_param(sev, leaf);
   ck_assert(sva_has_liveness(sev));
   ck_assert_int_eq(sva_lvar_max_lifetime(sev), -1);

   // always leaf -> safety (not liveness), but not(always leaf) -> liveness!
   vlog_node_t alw = vlog_new(V_SVA_OP);
   vlog_set_subkind(alw, V_SVA_ALWAYS);
   vlog_add_param(alw, leaf);
   ck_assert(!sva_has_liveness(alw));

   vlog_node_t not_alw = vlog_new(V_SVA_OP);
   vlog_set_subkind(not_alw, V_SVA_NOT);
   vlog_add_param(not_alw, alw);
   ck_assert(sva_has_liveness(not_alw));

   // Bounded delay: leaf ##2 leaf -> lifetime = 3
   vlog_node_t two = vlog_new(V_NUMBER);
   vlog_set_number(two, number_from_int(2));
   vlog_node_t dly = vlog_new(V_SVA_OP);
   vlog_set_subkind(dly, V_SVA_DELAY);
   vlog_set_left(dly, two);
   vlog_set_right(dly, two);
   vlog_add_param(dly, leaf);
   vlog_add_param(dly, leaf);
   ck_assert_int_eq(sva_lvar_max_lifetime(dly), 3);

   // Match item wraps sequence -> sva_lvar_needed() = true
   vlog_node_t m = vlog_new(V_SVA_OP);
   vlog_set_subkind(m, V_SVA_MATCH);
   vlog_add_param(m, dly);
   ck_assert(sva_lvar_needed(m));
   ck_assert_int_eq(sva_lvar_max_lifetime(m), 3);
}
END_TEST

Suite *get_formal_synth_tests(void)
{
   Suite *s = suite_create("formal_synth");

   TCase *tc_core = nvc_unit_test();
   tcase_add_test(tc_core, test_rtlil_basic);
   tcase_add_test(tc_core, test_rtlil_sigs);
   tcase_add_test(tc_core, test_rtlil_comb_cells);
   tcase_add_test(tc_core, test_rtlil_wide_chunks_and_strings);
   tcase_add_test(tc_core, test_rtlil_seq_formal_cells);
   tcase_add_test(tc_core, test_rtlil_wire_accessors_and_src);
   tcase_add_test(tc_core, test_synth_ctx_genvars);
   tcase_add_test(tc_core, test_synth_ctx_lvars);
   tcase_add_test(tc_core, test_buchi_and_lvar_predicates);
   suite_add_tcase(s, tc_core);

   return s;
}
