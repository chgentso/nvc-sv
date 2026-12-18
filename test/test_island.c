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
#include "jit/jit.h"
#include "lib.h"
#include "mir/mir-unit.h"
#include "phase.h"
#include "rt/island.h"
#include "rt/sva.h"
#include "scan.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"

#include <assert.h>
#include <string.h>

static vlog_node_t build_inst_body(const char *src)
{
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_island.sv", NULL),
                     SOURCE_VERILOG);

   vlog_node_t m = vlog_parse();
   ck_assert_ptr_nonnull(m);
   ck_assert_vlog_kind(m, V_MODULE);
   ck_assert_ptr_null(vlog_parse());
   lib_put_vlog(lib_work(), m);
   vlog_check(m);
   fail_if_errors();

   vlog_simp(m);

   vlog_node_t body = vlog_new_instance(m, NULL, vlog_ident(m));
   vlog_fold(body, get_mir(), get_jit());
   fail_if_errors();

   return body;
}

static const island_sig_t *find_sig(const vlog_island_t *isl, const char *name)
{
   ident_t id = ident_new(name);
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      if (isl->sigs[i].name == id)
         return &(isl->sigs[i]);
   }
   return NULL;
}

START_TEST(test_island_pure_rtl)
{
   const char *src =
      "module pure_rtl (\n"
      "  input  logic        clk1,\n"
      "  input  logic        clk2,\n"
      "  input  logic        rst_n,\n"
      "  input  logic [7:0]  a,\n"
      "  input  bit   [7:0]  b,\n"
      "  output logic [7:0]  y,\n"
      "  output bit   [31:0] cnt_o\n"
      ");\n"
      "  logic [7:0]  comb1, comb2;\n"
      "  logic [15:0] mem [0:3];\n"
      "  bit   [31:0] cnt_q;\n"
      "  assign comb1 = a + b;\n"
      "  always_comb begin\n"
      "    comb2 = comb1 ^ 8'h5a;\n"
      "  end\n"
      "  always_ff @(posedge clk1 or negedge rst_n) begin\n"
      "    if (!rst_n) begin\n"
      "      y <= 8'h0;\n"
      "      for (int i = 0; i < 4; i++)\n"
      "        mem[i] <= 16'h0;\n"
      "    end else begin\n"
      "      y <= comb2;\n"
      "      mem[a[1:0]] <= {comb1, comb2};\n"
      "    end\n"
      "  end\n"
      "  always_ff @(negedge clk2) begin\n"
      "    cnt_q <= cnt_q + 32'd1;\n"
      "  end\n"
      "  assign cnt_o = cnt_q;\n"
      "endmodule\n";

   vlog_node_t body = build_inst_body(src);
   vlog_island_plan_t *plan = vlog_island_analyze(body, false);

   ck_assert_int_eq(plan->nislands, 1);
   ck_assert_int_eq(plan->n_total_procs, 5);
   ck_assert_int_eq(plan->n_fused_procs, 5);
   ck_assert_int_eq(plan->nejected_procs, 0);
   ck_assert_int_eq(plan->n_ejected_sigs, 0);

   const vlog_island_t *isl = plan->islands[0];
   ck_assert_int_eq(isl->n_assign, 2);
   ck_assert_int_eq(isl->n_comb, 1);
   ck_assert_int_eq(isl->n_ff, 2);
   ck_assert_int_eq(isl->ndomains, 2);
   ck_assert_int_eq(isl->comb_sccs, 0);
   ck_assert_int_eq(isl->comb_levels, 2);
   ck_assert_int_eq(isl->ntopo, 3);

   // Verify topological ordering: assign comb1 precedes always_comb comb2
   int idx_assign_comb1 = -1, idx_comb2 = -1;
   for (uint32_t i = 0; i < isl->nprocs; i++) {
      if (isl->procs[i].kind == IPROC_ASSIGN && isl->procs[i].nwrites == 1
          && isl->sigs[isl->procs[i].writes[0]].name == ident_new("comb1"))
         idx_assign_comb1 = (int)i;
      if (isl->procs[i].kind == IPROC_COMB)
         idx_comb2 = (int)i;
   }
   ck_assert_int_ge(idx_assign_comb1, 0);
   ck_assert_int_ge(idx_comb2, 0);
   ck_assert_int_lt(isl->procs[idx_assign_comb1].topo_order,
                    isl->procs[idx_comb2].topo_order);

   const island_sig_t *s_clk1 = find_sig(isl, "clk1");
   const island_sig_t *s_rst = find_sig(isl, "rst_n");
   const island_sig_t *s_a = find_sig(isl, "a");
   const island_sig_t *s_b = find_sig(isl, "b");
   const island_sig_t *s_y = find_sig(isl, "y");
   const island_sig_t *s_comb1 = find_sig(isl, "comb1");
   const island_sig_t *s_mem = find_sig(isl, "mem");
   const island_sig_t *s_cntq = find_sig(isl, "cnt_q");

   ck_assert_ptr_nonnull(s_clk1);
   ck_assert_int_eq(s_clk1->kind, ISIG_CLOCK);
   ck_assert_ptr_nonnull(s_rst);
   ck_assert_int_eq(s_rst->kind, ISIG_RESET);
   ck_assert_ptr_nonnull(s_a);
   ck_assert_int_eq(s_a->kind, ISIG_BOUNDARY_IN);
   ck_assert(!s_a->two_state);
   ck_assert_uint_ne(s_a->b_off, UINT32_MAX);
   ck_assert_ptr_nonnull(s_b);
   ck_assert_int_eq(s_b->kind, ISIG_BOUNDARY_IN);
   ck_assert(s_b->two_state);
   ck_assert_uint_eq(s_b->b_off, UINT32_MAX);
   ck_assert_ptr_nonnull(s_y);
   ck_assert_int_eq(s_y->kind, ISIG_BOUNDARY_OUT);
   ck_assert_ptr_nonnull(s_comb1);
   ck_assert_int_eq(s_comb1->kind, ISIG_INTERNAL);
   ck_assert_ptr_nonnull(s_mem);
   ck_assert_int_eq(s_mem->kind, ISIG_INTERNAL);
   ck_assert_int_eq(s_mem->nelems, 4);
   ck_assert_int_eq(s_mem->width, 16);
   ck_assert_ptr_nonnull(s_cntq);
   ck_assert_int_eq(s_cntq->kind, ISIG_INTERNAL);
   ck_assert(s_cntq->two_state);

   // Total state bytes = header(8) + 4*16(clk1,rst_n,a,y) + 2*8(b,cnt_q)
   //   + 3*16(comb1,comb2,mem? mem is 4*8*2=64) + 8(cnt_o)
   // Verify alignment and consistency
   ck_assert_uint_eq(isl->header_bytes, 8);
   ck_assert_uint_eq(isl->state_bytes % 8, 0);
   ck_assert_uint_gt(isl->state_bytes, isl->header_bytes);

   vlog_island_plan_free(plan);
}
END_TEST

START_TEST(test_island_mixed_ejections)
{
   const char *src =
      "module mixed_eject (\n"
      "  input  logic clk,\n"
      "  input  logic d,\n"
      "  inout  wire  io_p,\n"
      "  output logic q_o\n"
      ");\n"
      "  logic init_drv, obs_sig, dly_out;\n"
      "  wire  md_wire;\n"
      "  logic q_int;\n"
      "  initial begin\n"
      "    init_drv = 1'b0;\n"
      "  end\n"
      "  assign #5 dly_out = d;\n"
      "  assign md_wire = d ? 1'b1 : 1'bz;\n"
      "  assign md_wire = ~d ? 1'b0 : 1'bz;\n"
      "  always_ff @(posedge clk) begin\n"
      "    q_int <= d & init_drv & md_wire;\n"
      "  end\n"
      "  always_comb begin\n"
      "    obs_sig = q_int ^ dly_out;\n"
      "    q_o = obs_sig;\n"
      "  end\n"
      "  initial begin\n"
      "    if (obs_sig) $display(\"hi\");\n"
      "  end\n"
      "  assert property (@(posedge clk) q_o == q_int);\n"
      "endmodule\n";

   vlog_node_t body = build_inst_body(src);
   vlog_island_plan_t *plan = vlog_island_analyze(body, false);

   ck_assert_int_eq(plan->nislands, 1);
   // Eligible: always_ff and always_comb (2)
   // Ejected: 2x initial, 1x #5 assign, 2x multi-driver assign, 1x SVA
   ck_assert_int_eq(plan->n_fused_procs, 2);
   ck_assert_int_ge(plan->nejected_procs, 6);
   ck_assert_int_eq(plan->proc_eject_counts[IPROC_EJ_INITIAL], 2);
   ck_assert_int_eq(plan->proc_eject_counts[IPROC_EJ_DELAY], 1);
   ck_assert_int_eq(plan->proc_eject_counts[IPROC_EJ_MULTI_DRIVER_TARGET], 2);
   ck_assert_int_ge(plan->proc_eject_counts[IPROC_EJ_SVA_HELPER], 1);
   ck_assert_int_eq(plan->proc_eject_counts[IPROC_EJ_SVA_KERNEL], 1);

   const vlog_island_t *isl = plan->islands[0];
   const island_sig_t *s_init = find_sig(isl, "init_drv");
   const island_sig_t *s_dly = find_sig(isl, "dly_out");
   const island_sig_t *s_md = find_sig(isl, "md_wire");
   const island_sig_t *s_obs = find_sig(isl, "obs_sig");
   const island_sig_t *s_qint = find_sig(isl, "q_int");

   ck_assert_ptr_nonnull(s_init);
   ck_assert_int_eq(s_init->kind, ISIG_BOUNDARY_IN);
   ck_assert_ptr_nonnull(s_dly);
   ck_assert_int_eq(s_dly->kind, ISIG_BOUNDARY_IN);
   ck_assert_ptr_nonnull(s_md);
   ck_assert_int_eq(s_md->kind, ISIG_BOUNDARY_IN);
   ck_assert_int_eq(s_md->eject_reason, ISIG_EJ_MULTI_DRIVER);
   ck_assert_ptr_nonnull(s_obs);
   ck_assert_int_eq(s_obs->kind, ISIG_BOUNDARY_OUT);
   ck_assert_ptr_nonnull(s_qint);
   ck_assert_int_eq(s_qint->kind, ISIG_BOUNDARY_OUT);

   vlog_island_plan_free(plan);
}
END_TEST

START_TEST(test_island_comb_cycle)
{
   const char *src =
      "module comb_cycle (\n"
      "  input  logic en,\n"
      "  output logic y\n"
      ");\n"
      "  logic a, b, c;\n"
      "  assign a = b & en;\n"
      "  assign b = ~a;\n"
      "  assign c = ~c;\n"
      "  assign y = a ^ c;\n"
      "endmodule\n";

   vlog_node_t body = build_inst_body(src);
   vlog_island_plan_t *plan = vlog_island_analyze(body, false);

   ck_assert_int_eq(plan->nislands, 1);
   ck_assert_int_eq(plan->n_fused_procs, 4);
   ck_assert_int_eq(plan->islands[0]->comb_sccs, 2);

   vlog_island_plan_free(plan);
}
END_TEST

START_TEST(test_island_mixed_vhdl_and_func)
{
   const char *src =
      "module mixed_func (\n"
      "  input  logic       clk,\n"
      "  input  logic [3:0] a,\n"
      "  output logic [3:0] y\n"
      ");\n"
      "  localparam logic [3:0] LUT [0:1] = '{4'h5, 4'ha};\n"
      "  function automatic logic [3:0] f(input logic [3:0] x);\n"
      "    return x ^ LUT[x[0]];\n"
      "  endfunction\n"
      "  logic [3:0] m_bad;\n"
      "  always_ff @(posedge clk) begin\n"
      "    y <= f(a);\n"
      "  end\n"
      "  always_ff @(posedge clk) begin\n"
      "    m_bad = a;\n"
      "  end\n"
      "endmodule\n";

   vlog_node_t body = build_inst_body(src);
   vlog_island_plan_t *plan = vlog_island_analyze(body, true);

   ck_assert_int_eq(plan->nislands, 1);
   ck_assert_int_eq(plan->n_fused_procs, 1);
   ck_assert_int_eq(plan->proc_eject_counts[IPROC_EJ_MIXED_ASSIGN_IN_FF], 1);
   ck_assert_int_ge(plan->sig_eject_counts[ISIG_EJ_MIXED_PORT], 3);

   vlog_island_plan_free(plan);
}
END_TEST

START_TEST(test_island_spec_pack)
{
   // Mode B layout: an 11-bit std_logic vector, a 70-bit bit vector, a 3x5
   // std_logic 2D array, a boolean and a 4-byte integer
   enum { NSIGS = 5 };
   static const uint32_t width[NSIGS]  = { 11, 70, 5, 1, 1 };
   static const uint32_t nelems[NSIGS] = { 1, 1, 3, 1, 1 };
   static const uint32_t b_off[NSIGS]  = { 8, 24, 96, 112, 120 };
   static const uint32_t b_bytes[NSIGS] = { 11, 70, 15, 1, 4 };
   static const uint32_t a_off[NSIGS]  = { 8, 16, 32, 56, 64 };
   static const uint32_t a_flags[NSIGS] = {
      RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC_ELEM, RT_ISIG_TWO_STATE,
      RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC_ELEM, RT_ISIG_TWO_STATE, 0,
   };

   rt_island_sig_t sigs[NSIGS] = {};
   for (int i = 0; i < NSIGS; i++) {
      sigs[i].a_off = b_off[i];
      sigs[i].width = width[i];
      sigs[i].nelems = nelems[i];
      sigs[i].nwords = (width[i] + 63) / 64;
      sigs[i].flags = RT_ISIG_IN;   // Live: converted by the state check
   }

   uint32_t spec_a_off[NSIGS], spec_a_flags[NSIGS], spec_b_bytes[NSIGS];
   memcpy(spec_a_off, a_off, sizeof(a_off));
   memcpy(spec_a_flags, a_flags, sizeof(a_flags));
   memcpy(spec_b_bytes, b_bytes, sizeof(b_bytes));

   rt_island_spec_t spec = {
      .state_bytes = 72,
      .stride      = 128,
      .hdr_bytes   = 8,
      .a_off       = spec_a_off,
      .a_flags     = spec_a_flags,
      .b_bytes     = spec_b_bytes,
   };
   rt_island_t isl = { .sigs = sigs, .nsigs = NSIGS, .spec = &spec };

   uint8_t b[128] = {}, b2[128] = {};
   uint64_t a[16];
   for (int i = 0; i < 8; i++)
      b[i] = 0x11 * i;   // Header bytes copied unchanged
   for (int k = 0; k < 11; k++)
      b[8 + k] = 2 + ((k * 7) % 3 == 0);   // '0' and '1'
   for (int k = 0; k < 70; k++)
      b[24 + k] = (k % 5) == 1;
   for (int k = 0; k < 15; k++)
      b[96 + k] = 2 + (k % 2);
   b[112] = 1;
   memcpy(b + 120, "\x78\x56\x34\x12", 4);

   ck_assert(rt_island_spec_pack(&isl, b, (uint8_t *)a));
   ck_assert_int_eq(a[1] & 0x7ff, 0x492);   // Bit 0 is the last element
   ck_assert_int_eq(a[7] & 1, 1);
   ck_assert_int_eq(((uint8_t *)a)[64], 0x78);

   rt_island_spec_unpack(&isl, (uint8_t *)a, b2);
   for (int i = 0; i < NSIGS; i++)
      ck_assert_mem_eq(b + b_off[i], b2 + b_off[i], b_bytes[i]);
   ck_assert_mem_eq(b, b2, 8);

   // Every std_logic value other than '0' and '1' makes the state unclean
   for (int sig = 0; sig < 3; sig += 2) {
      for (uint8_t v = 0; v < 9; v++) {
         uint8_t *p = b + b_off[sig] + (sig == 0 ? 10 : 7);
         const uint8_t save = *p;
         *p = v;
         ck_assert_int_eq(rt_island_spec_pack(&isl, b, (uint8_t *)a),
                          v == 2 || v == 3);
         *p = save;
      }
   }

   // A bit or boolean byte above 1 is not a BIT value either
   b[24 + 3] = 2;
   ck_assert(!rt_island_spec_pack(&isl, b, (uint8_t *)a));
}
END_TEST

// The word-wise conversion must agree with the byte-wise definition for every
// byte value, width and element count: bit set iff the byte is ZERO + 1,
// clean iff every byte is ZERO or ZERO + 1
START_TEST(test_island_spec_pack_widths)
{
   static const uint32_t widths[] = {
      1, 2, 3, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 70, 127, 128, 130,
   };
   uint64_t seed = UINT64_C(0x9e3779b97f4a7c15);

   for (int is_std = 0; is_std < 2; is_std++) {
      const uint8_t zero = is_std ? 2 : 0;
      for (size_t wi = 0; wi < ARRAY_LEN(widths); wi++) {
         for (uint32_t nelems = 1; nelems <= 3; nelems += 2) {
            const uint32_t width = widths[wi];
            const uint32_t nwords = (width + 63) / 64;
            const uint32_t nbytes = width * nelems;

            rt_island_sig_t sig = {
               .a_off = 8, .width = width, .nelems = nelems, .nwords = nwords,
               .flags = RT_ISIG_IN,
            };
            uint32_t a_off = 8, a_flags = RT_ISIG_TWO_STATE
               | (is_std ? RT_ISIG_STD_LOGIC_ELEM : 0), b_bytes = nbytes;
            rt_island_spec_t spec = {
               .state_bytes = 8 + nwords * nelems * 8,
               .hdr_bytes   = 8,
               .a_off       = &a_off,
               .a_flags     = &a_flags,
               .b_bytes     = &b_bytes,
            };
            rt_island_t isl = { .sigs = &sig, .nsigs = 1, .spec = &spec };

            uint8_t *b = xcalloc(8 + nbytes);
            uint64_t *a = xcalloc(8 + nwords * nelems * 8 + 8);
            uint64_t *want = xcalloc(nwords * nelems * 8);

            // Clean and unclean inputs: values 0..8 (every std_logic value)
            // and arbitrary bytes
            for (int iter = 0; iter < 200; iter++) {
               bool clean = true;
               memset(want, 0, nwords * nelems * 8);
               for (uint32_t i = 0; i < nbytes; i++) {
                  seed = seed * UINT64_C(6364136223846793005) + 1442695040888963407;
                  const uint32_t r = (uint32_t)(seed >> 33);
                  uint8_t v;
                  if (iter < 100)
                     v = zero + (r & 1);   // Clean
                  else if (iter < 150)
                     v = r % 9;
                  else
                     v = r & 0xff;
                  if (iter >= 100 && (r >> 12) % 8 != 0)
                     v = zero + (r & 1);   // Mostly clean with a few others
                  b[8 + i] = v;

                  const uint8_t d = v - zero;
                  clean &= (d <= 1);
                  if (d == 1) {
                     const uint32_t e = i / width, k = i % width;
                     const uint32_t lsb = width - 1u - k;
                     want[e * nwords + lsb / 64] |= UINT64_C(1) << (lsb & 63);
                  }
               }

               memset(a, 0xa5, 8 + nwords * nelems * 8 + 8);
               ck_assert_int_eq(rt_island_spec_pack(&isl, b, (uint8_t *)a),
                                clean);
               ck_assert_mem_eq(a + 1, want, nwords * nelems * 8);
               // Nothing is written past the signal
               ck_assert_int_eq(((uint8_t *)a)[8 + nwords * nelems * 8], 0xa5);
            }

            free(b);
            free(a);
            free(want);
         }
      }
   }
}
END_TEST

static int64_t eval_dry_pred(jit_t *jit, mir_context_t *mc, vlog_node_t body,
                             const vlog_island_t *isl, uint32_t pidx,
                             const char *sym_name, uint8_t *state)
{
   ident_t sym = ident_new(sym_name);
   mir_unit_t *mu = vlog_lower_island_report_pred_unit(
      mc, body, vlog_ident(body), sym, isl, pidx, true);
   ck_assert_ptr_nonnull(mu);
   mir_put_unit(mc, mu);

   jit_handle_t h = jit_compile(jit, sym);
   ck_assert_uint_ne(h, JIT_HANDLE_INVALID);

   jit_scalar_t res = jit_call(jit, h, NULL, state);
   return res.integer;
}

static void set_sig_4s(uint8_t *state, const island_sig_t *s,
                       uint64_t a, uint64_t b)
{
   ck_assert_ptr_nonnull(s);
   *(uint64_t *)(state + s->a_off) = a;
   if (s->b_off != UINT32_MAX)
      *(uint64_t *)(state + s->b_off) = b;
}

START_TEST(test_island_report_and_dry_pred)
{
   const char *src =
      "module rep_mod (\n"
      "  input  logic       clk,\n"
      "  input  logic       en,\n"
      "  input  logic       err,\n"
      "  input  logic [1:0] sel,\n"
      "  output logic       q\n"
      ");\n"
      "  localparam bit VERBOSE_P = 1'b0;\n"
      "  always_ff @(posedge clk) q <= en;\n"
      "  // 0: clocked $display guarded by en && err\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (en && err) $display(\"%m err @%0t sel=%0d\", $time, sel);\n"
      "  end\n"
      "  // 1: constant-false guard (dead)\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (VERBOSE_P && en) $display(\"never\");\n"
      "  end\n"
      "  // 2: simple immediate assert\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (en) assert (!err) else $error(\"bad\");\n"
      "  end\n"
      "  // 3: unique case report with automatic local temp\n"
      "  always_ff @(posedge clk) begin\n"
      "    automatic logic [1:0] k;\n"
      "    k = sel;\n"
      "    unique case (k)\n"
      "      2'd0: ;\n"
      "      2'd1: if (err) $warning(\"w1\");\n"
      "      2'd2: ;\n"
      "    endcase\n"
      "  end\n"
      "  // Non-report: static block-local variable holds state across edges\n"
      "  always_ff @(posedge clk) begin\n"
      "    int cnt;\n"
      "    cnt = cnt + 1;\n"
      "    if (cnt == 10) $display(\"10\");\n"
      "  end\n"
      "  // Non-report: $monitor must stay syscall\n"
      "  always_ff @(posedge clk) $monitor(\"m=%b\", en);\n"
      "  // Concurrent assertion: sva_helper + sva_kernel\n"
      "  assert property (@(posedge clk) en |-> !err);\n"
      "endmodule\n";

   vlog_node_t body = build_inst_body(src);
   vlog_island_plan_t *plan = vlog_island_analyze(body, false);

   ck_assert_int_eq(plan->nislands, 1);
   ck_assert_int_eq(plan->n_report_procs, 4);
   // $monitor itself plus its synthesized $postponed_s* helper processes
   ck_assert_int_ge(plan->proc_eject_counts[IPROC_EJ_SYSCALL], 1);
   ck_assert_int_ge(plan->proc_eject_counts[IPROC_EJ_SVA_HELPER], 1);
   ck_assert_int_eq(plan->proc_eject_counts[IPROC_EJ_SVA_KERNEL], 1);

   const vlog_island_t *isl = plan->islands[0];
   ck_assert_int_eq(isl->n_ff, 1);
   ck_assert_int_eq(isl->n_report, 4);
   ck_assert_int_eq(isl->n_report_dead, 1);
   ck_assert_int_eq(isl->ndomains, 1);
   ck_assert_int_eq(isl->domains[0].nff_procs, 1);
   ck_assert_int_eq(isl->domains[0].nreport_procs, 4);

   // Collect the 4 IPROC_REPORT process indices in order
   uint32_t rprocs[4];
   unsigned nr = 0;
   for (uint32_t i = 0; i < isl->nprocs; i++) {
      if (isl->procs[i].kind == IPROC_REPORT)
         rprocs[nr++] = i;
   }
   ck_assert_uint_eq(nr, 4);
   ck_assert(!isl->procs[rprocs[0]].report_dead);
   ck_assert(isl->procs[rprocs[1]].report_dead);
   ck_assert(!isl->procs[rprocs[2]].report_dead);
   ck_assert(!isl->procs[rprocs[3]].report_dead);

   const island_sig_t *s_en = find_sig(isl, "en");
   const island_sig_t *s_err = find_sig(isl, "err");
   const island_sig_t *s_sel = find_sig(isl, "sel");

   uint8_t *state = xcalloc(RT_ISLAND_STRIDE(isl->state_bytes) * 2);
   jit_t *jit = get_jit();
   mir_context_t *mc = get_mir();

   // Proc 0: if (en && err) $display(...)
   set_sig_4s(state, s_en, 0, 0);
   set_sig_4s(state, s_err, 0, 0);
   ck_assert_int_eq(eval_dry_pred(jit, mc, body, isl, rprocs[0],
                                  "WORK.REP_MOD.$dry0", state), 0);
   set_sig_4s(state, s_en, 1, 0);
   set_sig_4s(state, s_err, 1, 0);
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry0")),
                             NULL, state).integer, 1);
   // en=1, err=X -> condition is X -> false -> hit=0
   set_sig_4s(state, s_err, 1, 1);
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry0")),
                             NULL, state).integer, 0);

   // Proc 1: constant-false guard -> always 0
   set_sig_4s(state, s_en, 1, 0);
   ck_assert_int_eq(eval_dry_pred(jit, mc, body, isl, rprocs[1],
                                  "WORK.REP_MOD.$dry1", state), 0);

   // Proc 2: if (en) assert (!err) else $error(...)
   set_sig_4s(state, s_en, 1, 0);
   set_sig_4s(state, s_err, 0, 0);   // !err == 1 -> pass -> hit=0
   ck_assert_int_eq(eval_dry_pred(jit, mc, body, isl, rprocs[2],
                                  "WORK.REP_MOD.$dry2", state), 0);
   set_sig_4s(state, s_err, 1, 0);   // !err == 0 -> fail -> hit=1
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry2")),
                             NULL, state).integer, 1);
   set_sig_4s(state, s_err, 1, 1);   // !err == X -> fail -> hit=1
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry2")),
                             NULL, state).integer, 1);
   set_sig_4s(state, s_en, 0, 0);    // en == 0 -> skipped -> hit=0
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry2")),
                             NULL, state).integer, 0);

   // Proc 3: unique case (k): 0->ok, 1->if(err) warn, 2->ok, 3->unique violation!
   set_sig_4s(state, s_sel, 0, 0);
   set_sig_4s(state, s_err, 0, 0);
   ck_assert_int_eq(eval_dry_pred(jit, mc, body, isl, rprocs[3],
                                  "WORK.REP_MOD.$dry3", state), 0);
   set_sig_4s(state, s_sel, 1, 0);
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry3")),
                             NULL, state).integer, 0);
   set_sig_4s(state, s_err, 1, 0);
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry3")),
                             NULL, state).integer, 1);
   set_sig_4s(state, s_sel, 3, 0);   // No case item matches -> unique violation -> hit=1!
   set_sig_4s(state, s_err, 0, 0);
   ck_assert_int_eq(jit_call(jit, jit_compile(jit, ident_new("WORK.REP_MOD.$dry3")),
                             NULL, state).integer, 1);

   free(state);
   vlog_island_plan_free(plan);
}
END_TEST

static void verify_quiet_masks_sound(sva_t *s, const uint64_t *qbits,
                                     int nleaves, bool is_cover, bool has_pass)
{
   uint8_t armed = 99;
   sva_set_notify(s, &armed);
   ck_assert_uint_eq(armed, 0);

   const unsigned nmasks = 1u << nleaves;
   for (unsigned m = 0; m < nmasks; m++) {
      if (!((qbits[m >> 6] >> (m & 63u)) & 1u))
         continue;

      const unsigned fails = sva_tick(s, (uint64_t)m, 0);
      ck_assert_uint_eq(fails, 0);
      ck_assert_uint_eq(sva_result(s, SVA_RESULT_FAIL_ACTIONS), 0);
      if (is_cover)
         ck_assert_uint_eq(sva_result(s, SVA_RESULT_SUCCESSES), 0);
      else if (has_pass)
         ck_assert_uint_eq(sva_result(s, SVA_RESULT_PASS_ACTIONS), 0);
      ck_assert_uint_eq(armed, 0);
   }
}

START_TEST(test_sva_probe_quiet)
{
   uint64_t q[SVA_QUIET_WORDS];

   // 1. Boolean invariant (ASSERT_KNOWN shape), no pass action:
   //    leaf0 == 1 is quiet, leaf0 == 0 fails (not quiet)
   {
      sva_t *s = sva_new(SVA_ASSERT, 0);
      int l0 = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      sva_set_root(s, l0);
      ck_assert_int_eq(sva_nleaves(s), 1);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_uint_eq(q[0] & 3u, 0x2u);   // bit 1 quiet, bit 0 fail
      verify_quiet_masks_sound(s, q, 1, false, false);
      sva_free(s);
   }

   // 2. Same-cycle implication (a |-> b), no pass action:
   //    quiet on {00, 10, 11}, fail only on 01 (a=1, b=0)
   {
      sva_t *s = sva_new(SVA_ASSERT, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int impl = sva_node(s, V_SVA_IMPL_OVER, la, lb, 0, 0, 0);
      sva_set_root(s, impl);
      ck_assert_int_eq(sva_nleaves(s), 2);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_uint_eq(q[0] & 0xfu, 0xdu);   // 0b1101
      verify_quiet_masks_sound(s, q, 2, false, false);
      sva_free(s);
   }

   // 3. Same-cycle implication WITH pass action (SVA_F_PASS):
   //    vacuous & non-vacuous passes run pass action -> NO mask is quiet
   {
      sva_t *s = sva_new(SVA_ASSERT, SVA_F_PASS);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int impl = sva_node(s, V_SVA_IMPL_OVER, la, lb, 0, 0, 0);
      sva_set_root(s, impl);
      ck_assert(!sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      sva_free(s);
   }

   // 4. Non-overlapping implication (a |=> b), no pass action:
   //    a=0 (00, 10) quiet; a=1 (01, 11) leaves pending attempt -> not quiet
   {
      sva_t *s = sva_new(SVA_ASSERT, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int impl = sva_node(s, V_SVA_IMPL_NON, la, lb, 0, 0, 0);
      sva_set_root(s, impl);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_uint_eq(q[0] & 0xfu, 0x5u);   // bits 0 and 2 (a=0)
      verify_quiet_masks_sound(s, q, 2, false, false);
      sva_free(s);
   }

   // 5. Multi-cycle sequence (a |-> ##1 b ##1 c), no pass action:
   //    a=0 (even masks 0,2,4,6) quiet; a=1 (odd masks 1,3,5,7) pending
   {
      sva_t *s = sva_new(SVA_ASSERT, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int lc = sva_node(s, SVA_LEAF, -1, -1, 2, 0, 0);
      int d1 = sva_node(s, V_SVA_DELAY, -1, lb, 0, 1, 1);
      int d2 = sva_node(s, V_SVA_DELAY, d1, lc, 0, 1, 1);
      int impl = sva_node(s, V_SVA_IMPL_OVER, la, d2, 0, 0, 0);
      sva_set_root(s, impl);
      ck_assert_int_eq(sva_nleaves(s), 3);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_uint_eq(q[0] & 0xffu, 0x55u);
      verify_quiet_masks_sound(s, q, 3, false, false);
      sva_free(s);
   }

   // 6. cover property (a |-> b): only (a=1, b=1) is a cover hit (not quiet)
   {
      sva_t *s = sva_new(SVA_COVER_PROPERTY, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int impl = sva_node(s, V_SVA_IMPL_OVER, la, lb, 0, 0, 0);
      sva_set_root(s, impl);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_uint_eq(q[0] & 0xfu, 0x7u);   // 00, 01, 10 quiet; 11 hit
      verify_quiet_masks_sound(s, q, 2, true, false);
      sva_free(s);
   }

   // 7. cover property (a ##1 b): a=0 quiet, a=1 pending
   {
      sva_t *s = sva_new(SVA_COVER_PROPERTY, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int seq = sva_node(s, V_SVA_DELAY, la, lb, 0, 1, 1);
      sva_set_root(s, seq);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_uint_eq(q[0] & 0xfu, 0x5u);
      verify_quiet_masks_sound(s, q, 2, true, false);
      sva_free(s);
   }

   // 8. assert property (a ##1 b): a=0 fails, a=1 pending -> no quiet masks
   {
      sva_t *s = sva_new(SVA_ASSERT, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int seq = sva_node(s, V_SVA_DELAY, la, lb, 0, 1, 1);
      sva_set_root(s, seq);
      ck_assert(!sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));
      sva_free(s);
   }

   // 9. Reject SVA_EXPECT, local-variable mode, and max_leaves overflow
   {
      sva_t *e = sva_new(SVA_EXPECT, 0);
      int l0 = sva_node(e, SVA_LEAF, -1, -1, 0, 0, 0);
      sva_set_root(e, l0);
      ck_assert(!sva_probe_quiet(e, q, SVA_QUIET_MAX_LEAVES));
      sva_free(e);

      sva_t *lm = sva_new(SVA_ASSERT, 0);
      int l1 = sva_node(lm, SVA_LEAF, -1, -1, 0, 0, 0);
      sva_config(lm, 1, 1, 0);
      sva_set_root(lm, l1);
      ck_assert(!sva_probe_quiet(lm, q, SVA_QUIET_MAX_LEAVES));
      sva_free(lm);

      sva_t *big = sva_new(SVA_ASSERT, 0);
      int a = sva_node(big, SVA_LEAF, -1, -1, 0, 0, 0);
      int b = sva_node(big, SVA_LEAF, -1, -1, 1, 0, 0);
      int c = sva_node(big, V_SVA_IMPL_OVER, a, b, 0, 0, 0);
      sva_set_root(big, c);
      ck_assert(!sva_probe_quiet(big, q, 1));   // 2 leaves > max_leaves=1
      sva_free(big);
   }
}
END_TEST

START_TEST(test_sva_set_notify)
{
   sva_t *s = sva_new(SVA_ASSERT, 0);
   int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
   int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
   int impl = sva_node(s, V_SVA_IMPL_NON, la, lb, 0, 0, 0);
   sva_set_root(s, impl);

   uint8_t armed = 99;
   sva_set_notify(s, &armed);
   ck_assert_uint_eq(armed, 0);

   // Idle -> vacuous -> still idle
   ck_assert_uint_eq(sva_tick(s, 0x0, 0), 0);
   ck_assert_uint_eq(armed, 0);

   // Idle -> pending attempt -> armed=1
   ck_assert_uint_eq(sva_tick(s, 0x1, 0), 0);
   ck_assert_uint_eq(armed, 1);

   // Pending -> resolved (pass) -> armed=0
   ck_assert_uint_eq(sva_tick(s, 0x2, 0), 0);
   ck_assert_uint_eq(armed, 0);

   // Pending -> aborted by disable=1 -> armed=0
   ck_assert_uint_eq(sva_tick(s, 0x1, 0), 0);
   ck_assert_uint_eq(armed, 1);
   ck_assert_uint_eq(sva_tick(s, 0x0, 1), 0);
   ck_assert_uint_eq(armed, 0);

   // Control state transitions: non-default sets armed=1, restoring sets armed=0
   sva_control(SVA_CTRL_OFF, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 1);
   sva_control(SVA_CTRL_ON, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 0);

   sva_control(SVA_CTRL_PASS_OFF, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 1);
   sva_control(SVA_CTRL_PASS_ON, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 0);

   sva_control(SVA_CTRL_FAIL_OFF, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 1);
   sva_control(SVA_CTRL_FAIL_ON, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 0);

   sva_control(SVA_CTRL_VACUOUS_OFF, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 1);
   sva_control(SVA_CTRL_PASS_ON, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 0);

   sva_control(SVA_CTRL_KILL, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 1);
   sva_control(SVA_CTRL_ON, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 0);

   sva_control(SVA_CTRL_LOCK, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 1);
   sva_control(SVA_CTRL_UNLOCK, SVA_ATYPE_CONCURRENT, SVA_DTYPE_ASSERT, 0, NULL);
   ck_assert_uint_eq(armed, 0);

   sva_free(s);
}
END_TEST

START_TEST(test_island_ccone_and_eval)
{
   // 1. Clean OpenTitan prim_assert-shaped module: all 4 assertions are C-cones
   //    with pure engine disable iff ((!rst_ni) !== '0), and all helpers are
   //    replaceable.
   const char *src_clean =
      "module ot_ccone_clean (\n"
      "  input  logic       clk_i,\n"
      "  input  logic       rst_ni,\n"
      "  input  logic       req_i,\n"
      "  input  logic       en_i,\n"
      "  input  logic [7:0] data_i,\n"
      "  output logic       gnt_o,\n"
      "  output logic       ack_o,\n"
      "  output logic [7:0] q_o\n"
      ");\n"
      "  always_ff @(posedge clk_i or negedge rst_ni) begin\n"
      "    if (!rst_ni) begin\n"
      "      gnt_o <= 1'b0;\n"
      "      ack_o <= 1'b0;\n"
      "      q_o   <= 8'h00;\n"
      "    end else begin\n"
      "      gnt_o <= req_i & en_i;\n"
      "      ack_o <= gnt_o;\n"
      "      q_o   <= data_i;\n"
      "    end\n"
      "  end\n"
      "  KnownQ_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)\n"
      "                             !$isunknown(q_o)) else $error(\"KnownQ\");\n"
      "  ImplOver_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)\n"
      "                               req_i |-> gnt_o) else $error(\"ImplOver\");\n"
      "  ImplNon_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)\n"
      "                              req_i |=> ack_o) else $error(\"ImplNon\");\n"
      "  RosePast_A: assert property (@(posedge clk_i) disable iff ((!rst_ni) !== '0)\n"
      "                               $rose(req_i) |-> ($past(data_i) == 8'h00 || en_i))\n"
      "              else $error(\"RosePast\");\n"
      "endmodule\n";

   vlog_node_t body = build_inst_body(src_clean);
   vlog_island_plan_t *plan = vlog_island_analyze(body, false);

   ck_assert_int_eq(plan->nislands, 1);
   ck_assert_int_eq(plan->nccones, 4);
   ck_assert_int_ge(plan->nsampled_decls, 5);

   const vlog_island_t *isl = plan->islands[0];
   ck_assert_int_eq(isl->nccones, 4);
   ck_assert_int_ge(isl->nsampled_decls, 5);

   // Every helper ($tick_sync, $disable_watch x4, $postponed_a x6) is replaceable
   uint32_t n_tick = 0, n_dis = 0, n_post = 0;
   for (uint32_t i = 0; i < plan->nccone_helpers; i++) {
      const island_ccone_helper_t *h = &(plan->ccone_helpers[i]);
      ck_assert(h->replaceable);
      ck_assert_uint_gt(h->proc_id, ENGINE_PROC_HELPER_BASE);
      if (h->kind == CCONE_HELPER_TICK_SYNC) n_tick++;
      else if (h->kind == CCONE_HELPER_DISABLE_WATCH) n_dis++;
      else if (h->kind == CCONE_HELPER_POSTPONED_SAMPLE) n_post++;
   }
   ck_assert_uint_eq(n_tick, 1);
   ck_assert_uint_eq(n_dis, 4);
   ck_assert_uint_ge(n_post, 5);

   // Check per-C-cone properties
   const island_ccone_t *c_known = NULL, *c_over = NULL, *c_past = NULL;
   for (uint32_t i = 0; i < isl->nccones; i++) {
      const island_ccone_t *c = &(isl->ccones[i]);
      ck_assert_uint_gt(c->proc_id, ENGINE_PROC_CCONE_BASE);
      ck_assert(c->clk_posedge);
      ck_assert_int_ge(c->clk_sig, 0);
      ck_assert(c->has_disable);
      ck_assert(c->disable_in_engine);
      ck_assert(!c->has_pass_action);
      const char *nm = istr(vlog_ident(c->stmt));
      if (strcmp(nm, "KnownQ_A") == 0) c_known = c;
      else if (strcmp(nm, "ImplOver_A") == 0) c_over = c;
      else if (strcmp(nm, "RosePast_A") == 0) c_past = c;
   }
   ck_assert_ptr_nonnull(c_known);
   ck_assert_ptr_nonnull(c_over);
   ck_assert_ptr_nonnull(c_past);
   ck_assert_uint_eq(c_known->nleaves, 1);
   ck_assert_uint_eq(c_over->nleaves, 2);
   ck_assert_uint_eq(c_past->nleaves, 2);
   ck_assert(c_past->has_history);
   ck_assert_uint_eq(c_past->nhists, 2);

   const island_sig_t *s_rst = find_sig(isl, "rst_ni");
   const island_sig_t *s_req = find_sig(isl, "req_i");
   const island_sig_t *s_en  = find_sig(isl, "en_i");
   const island_sig_t *s_dat = find_sig(isl, "data_i");
   const island_sig_t *s_gnt = find_sig(isl, "gnt_o");
   const island_sig_t *s_q   = find_sig(isl, "q_o");
   ck_assert(s_q->sampled);
   ck_assert(s_req->sampled);
   ck_assert(s_gnt->sampled);
   ck_assert(s_dat->sampled);
   ck_assert(s_en->sampled);

   // JIT-compile and run C-cone eval units (live_state != shadow_state!)
   jit_t *jit = get_jit();
   mir_context_t *mc = get_mir();
   const size_t stride = RT_ISLAND_STRIDE(isl->state_bytes);
   uint8_t *live = xcalloc(stride);
   uint8_t *shadow = xcalloc(stride);
   uint64_t out[3] = { 0, 0, 0 };

   // Test KnownQ_A: !$isunknown(q_o), disable iff ((!rst_ni) !== '0)
   {
      vlog_ccone_eval_cfg_t cfg = { .isl = isl, .ccone = c_known };
      ident_t sym = ident_new("WORK.OT_CCONE_CLEAN.$cc_known");
      mir_unit_t *mu = vlog_lower_island_ccone_eval_unit(
         mc, body, vlog_ident(body), sym, &cfg, true);
      mir_put_unit(mc, mu);
      jit_handle_t h = jit_compile(jit, sym);
      ck_assert_uint_ne(h, JIT_HANDLE_INVALID);

      // shadow q_o=8'h5a (known), live q_o=X, live rst_ni=1 (not disabled)
      set_sig_4s(shadow, s_q, 0x5a, 0x00);
      set_sig_4s(live, s_q, 0xff, 0xff);
      set_sig_4s(live, s_rst, 1, 0);
      set_sig_4s(shadow, s_rst, 0, 0);
      jit_scalar_t r = jit_call(jit, h, NULL, live, shadow, NULL, out);
      ck_assert_int_eq(r.integer, 1);
      ck_assert_uint_eq(out[0], 1);   // leaf0 = 1 (known in shadow!)
      ck_assert_uint_eq(out[2], 0);   // disable = 0 (rst_ni=1 in live!)

      // shadow q_o has X bit -> !$isunknown(q_o) == 0; live rst_ni=0 -> disable=1
      set_sig_4s(shadow, s_q, 0x01, 0x01);
      set_sig_4s(live, s_rst, 0, 0);
      r = jit_call(jit, h, NULL, live, shadow, NULL, out);
      ck_assert_int_eq(r.integer, 0);
      ck_assert_uint_eq(out[0], 0);
      ck_assert_uint_eq(out[2], 1);

      // live rst_ni = X -> (!X) !== '0 is 1 -> disabled!
      set_sig_4s(live, s_rst, 1, 1);
      (void)jit_call(jit, h, NULL, live, shadow, NULL, out);
      ck_assert_uint_eq(out[2], 1);
   }

   // Test ImplOver_A: req_i |-> gnt_o (2 leaves, including unk_mask check)
   {
      vlog_ccone_eval_cfg_t cfg = { .isl = isl, .ccone = c_over };
      ident_t sym = ident_new("WORK.OT_CCONE_CLEAN.$cc_over");
      mir_unit_t *mu = vlog_lower_island_ccone_eval_unit(
         mc, body, vlog_ident(body), sym, &cfg, true);
      mir_put_unit(mc, mu);
      jit_handle_t h = jit_compile(jit, sym);
      ck_assert_uint_ne(h, JIT_HANDLE_INVALID);

      set_sig_4s(live, s_rst, 1, 0);
      set_sig_4s(shadow, s_req, 1, 0);
      set_sig_4s(shadow, s_gnt, 0, 0);
      (void)jit_call(jit, h, NULL, live, shadow, NULL, out);
      ck_assert_uint_eq(out[0], 0x1);   // req=1, gnt=0
      ck_assert_uint_eq(out[1], 0x0);   // both known
      ck_assert_uint_eq(out[2], 0x0);

      set_sig_4s(shadow, s_req, 1, 1);   // req=X -> leaf0=0, unk bit0=1
      set_sig_4s(shadow, s_gnt, 1, 0);
      (void)jit_call(jit, h, NULL, live, shadow, NULL, out);
      ck_assert_uint_eq(out[0], 0x2);   // req=0(X), gnt=1
      ck_assert_uint_eq(out[1], 0x1);   // leaf0 was unknown!
   }

   // Test RosePast_A: $rose(req_i) |-> ($past(data_i) == 8'h00 || en_i)
   {
      uint32_t ha[2] = { 0, 16 };
      uint32_t hb[2] = { 8, 24 };
      uint8_t hist[64];
      memset(hist, 0, sizeof(hist));

      vlog_ccone_eval_cfg_t cfg = {
         .isl        = isl,
         .ccone      = c_past,
         .hist_a_off = ha,
         .hist_b_off = hb,
      };
      ident_t init_sym = ident_new("WORK.OT_CCONE_CLEAN.$cc_past_init");
      ident_t eval_sym = ident_new("WORK.OT_CCONE_CLEAN.$cc_past_eval");
      mir_put_unit(mc, vlog_lower_island_ccone_hist_init_unit(
                      mc, body, vlog_ident(body), init_sym, &cfg, true));
      mir_put_unit(mc, vlog_lower_island_ccone_eval_unit(
                      mc, body, vlog_ident(body), eval_sym, &cfg, true));
      jit_handle_t h_init = jit_compile(jit, init_sym);
      jit_handle_t h_eval = jit_compile(jit, eval_sym);

      // Initial state: req=0, data=8'h00, en=0
      set_sig_4s(live, s_rst, 1, 0);
      set_sig_4s(shadow, s_req, 0, 0);
      set_sig_4s(shadow, s_dat, 0x00, 0x00);
      set_sig_4s(shadow, s_en, 0, 0);
      (void)jit_call(jit, h_init, NULL, shadow, hist);

      // Tick 1: req rises 0->1, data becomes 0x42 (past(data)==0x00) -> both leaves 1!
      set_sig_4s(shadow, s_req, 1, 0);
      set_sig_4s(shadow, s_dat, 0x42, 0x00);
      (void)jit_call(jit, h_eval, NULL, live, shadow, hist, out);
      ck_assert_uint_eq(out[0], 0x3);   // $rose(req)=1, $past(data)==0 -> 1

      // Tick 2: req stays 1 ($rose=0), past(data)==0x42 (!=0), en=0 -> both leaves 0!
      (void)jit_call(jit, h_eval, NULL, live, shadow, hist, out);
      ck_assert_uint_eq(out[0], 0x0);

      // Tick 3: req=0 -> hist becomes 0; Tick 4: req=1 ($rose=1), past(data)==0x42, en=0 -> leaf0=1, leaf1=0!
      set_sig_4s(shadow, s_req, 0, 0);
      (void)jit_call(jit, h_eval, NULL, live, shadow, hist, out);
      set_sig_4s(shadow, s_req, 1, 0);
      (void)jit_call(jit, h_eval, NULL, live, shadow, hist, out);
      ck_assert_uint_eq(out[0], 0x1);
   }

   free(live);
   free(shadow);
   vlog_island_plan_free(plan);

   // 2. Mixed module: reconvergent comb disable iff + kernel $sampled in action
   const char *src_mixed =
      "module ot_ccone_mixed (\n"
      "  input  logic clk_i,\n"
      "  input  logic rst_ni,\n"
      "  input  logic a_i,\n"
      "  input  logic b_i,\n"
      "  output logic q_o\n"
      ");\n"
      "  logic dis_comb;\n"
      "  assign dis_comb = a_i ^ b_i;\n"
      "  always_ff @(posedge clk_i) q_o <= a_i & b_i;\n"
      "  // Eligible C-cone, but disable_in_engine must be false (reconvergent comb)\n"
      "  CombDis_A: assert property (@(posedge clk_i) disable iff (dis_comb)\n"
      "                              a_i |-> q_o);\n"
      "  // Not eligible C-cone ($sampled in action block): keeps $tick_sync and\n"
      "  // $postponed_a for a_i non-replaceable!\n"
      "  KernAct_A: assert property (@(posedge clk_i) a_i |-> b_i)\n"
      "             else $error(\"a=%b\", $sampled(a_i));\n"
      "endmodule\n";

   vlog_node_t body2 = build_inst_body(src_mixed);
   vlog_island_plan_t *plan2 = vlog_island_analyze(body2, false);
   ck_assert_int_eq(plan2->nccones, 1);
   ck_assert(plan2->ccones[0].has_disable);
   ck_assert(!plan2->ccones[0].disable_in_engine);

   bool saw_tick = false, saw_dis = false, saw_post_a = false, saw_post_q = false;
   for (uint32_t i = 0; i < plan2->nccone_helpers; i++) {
      const island_ccone_helper_t *h = &(plan2->ccone_helpers[i]);
      if (h->kind == CCONE_HELPER_TICK_SYNC) {
         saw_tick = true;
         ck_assert(!h->replaceable);   // Shared with KernAct_A
      }
      else if (h->kind == CCONE_HELPER_DISABLE_WATCH) {
         saw_dis = true;
         ck_assert(!h->replaceable);   // disable_in_engine == false
      }
      else if (h->kind == CCONE_HELPER_POSTPONED_SAMPLE && h->source_decl != NULL) {
         const char *sn = istr(vlog_ident(h->source_decl));
         if (strcmp(sn, "a_i") == 0) {
            saw_post_a = true;
            ck_assert(!h->replaceable);   // Used by KernAct_A
         }
         else if (strcmp(sn, "q_o") == 0) {
            saw_post_q = true;
            ck_assert(h->replaceable);    // Only used by CombDis_A!
         }
      }
   }
   ck_assert(saw_tick && saw_dis && saw_post_a && saw_post_q);
   vlog_island_plan_free(plan2);
}
END_TEST

START_TEST(test_sva_cov_quiet_and_flush)
{
   uint64_t q[SVA_QUIET_WORDS];

   // 1. Overlapping implication a |-> b: quiet vacuity & non-vacuous outcome
   {
      sva_t *s = sva_new(SVA_ASSERT, 0);
      int la = sva_node(s, SVA_LEAF, -1, -1, 0, 0, 0);
      int lb = sva_node(s, SVA_LEAF, -1, -1, 1, 0, 0);
      int impl = sva_node(s, V_SVA_IMPL_OVER, la, lb, 0, 0, 0);
      sva_set_root(s, impl);
      ck_assert(sva_probe_quiet(s, q, SVA_QUIET_MAX_LEAVES));

      // disable == 1 always classifies SVA_Q_DISABLED unless off
      ck_assert_int_eq(sva_quiet_outcome(s, 0x0, 1), SVA_Q_DISABLED);
      ck_assert_int_eq(sva_quiet_outcome(s, 0x0, 0), SVA_Q_VACUOUS);
      ck_assert_int_eq(sva_quiet_outcome(s, 0x2, 0), SVA_Q_VACUOUS);
      ck_assert_int_eq(sva_quiet_outcome(s, 0x3, 0), SVA_Q_PASS_NV);

      int32_t counters[5] = { 0, 0, 0, 0, 0 };
      sva_set_cover(s, counters, 0, SVA_COV_ASSERTION);

      // Account 3 vacuous, 2 non-vacuous, 4 disabled via O(1) outcome
      sva_account_outcome(s, SVA_Q_VACUOUS, 3);
      sva_account_outcome(s, SVA_Q_PASS_NV, 2);
      sva_account_outcome(s, SVA_Q_DISABLED, 4);
      // Plus regular sva_tick: 1 fail (0x1) and 1 disable (dis=2 with no live)
      ck_assert_uint_eq(sva_tick(s, 0x1, 0), 1);
      ck_assert_uint_eq(sva_tick(s, 0x0, 2), 0);

      sva_flush_cover();
      // attempts = 3 + 2 + 4 + 1 + 1 = 11
      ck_assert_int_eq(counters[0], 11);
      ck_assert_int_eq(counters[1], 2);
      ck_assert_int_eq(counters[2], 4);   // 3 parked + 1 from dis=2 vacuous
      ck_assert_int_eq(counters[3], 1);
      ck_assert_int_eq(counters[4], 4);

      // Repeated flush must not double-count
      sva_flush_cover();
      ck_assert_int_eq(counters[0], 11);
      ck_assert_int_eq(counters[1], 2);
      ck_assert_int_eq(counters[2], 4);
      ck_assert_int_eq(counters[3], 1);
      ck_assert_int_eq(counters[4], 4);

      // Pending strong sequence at sva_finish increments cov_failures on flush
      sva_t *st = sva_new(SVA_ASSERT, 0);
      int sb = sva_node(st, SVA_LEAF, -1, -1, 0, 0, 0);
      int d1 = sva_node(st, V_SVA_DELAY, sb, -1, 0, 1, 1);
      int strong_d1 = sva_node(st, V_SVA_STRONG, d1, -1, 0, 0, 0);
      int impl2 = sva_node(st, V_SVA_IMPL_OVER, sb, strong_d1, 0, 0, 0);
      sva_set_root(st, impl2);
      int32_t st_cnt[5] = { 0, 0, 0, 0, 0 };
      sva_set_cover(st, st_cnt, 0, SVA_COV_ASSERTION);
      ck_assert_uint_eq(sva_tick(st, 0x1, 0), 0);
      ck_assert_uint_eq(sva_finish(st), 1);
      sva_flush_cover();
      ck_assert_int_eq(st_cnt[0], 1);
      ck_assert_int_eq(st_cnt[1], 0);
      ck_assert_int_eq(st_cnt[3], 1);

      sva_free(st);
      sva_free(s);
   }

   // 2. Cover property quiet miss and hit flushing into 1 functional counter
   {
      sva_t *c = sva_new(SVA_COVER_PROPERTY, 0);
      int l0 = sva_node(c, SVA_LEAF, -1, -1, 0, 0, 0);
      sva_set_root(c, l0);
      ck_assert(sva_probe_quiet(c, q, SVA_QUIET_MAX_LEAVES));
      ck_assert_int_eq(sva_quiet_outcome(c, 0x0, 0), SVA_Q_COVER_NOHIT);
      ck_assert_int_eq(sva_quiet_outcome(c, 0x0, 1), SVA_Q_DISABLED);

      int32_t fcnt = 0;
      sva_set_cover(c, &fcnt, 0, SVA_COV_FUNCTIONAL);
      sva_account_outcome(c, SVA_Q_COVER_NOHIT, 5);
      ck_assert_uint_eq(sva_tick(c, 0x1, 0), 0);
      ck_assert_uint_eq(sva_tick(c, 0x1, 0), 0);
      sva_flush_cover();
      ck_assert_int_eq(fcnt, 2);
      sva_flush_cover();
      ck_assert_int_eq(fcnt, 2);

      sva_free(c);
   }
}
END_TEST

Suite *get_island_tests(void)
{
   Suite *s = suite_create("island");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_island_pure_rtl);
   tcase_add_test(tc, test_island_mixed_ejections);
   tcase_add_test(tc, test_island_comb_cycle);
   tcase_add_test(tc, test_island_mixed_vhdl_and_func);
   tcase_add_test(tc, test_island_spec_pack);
   tcase_add_test(tc, test_island_spec_pack_widths);
   tcase_add_test(tc, test_island_report_and_dry_pred);
   tcase_add_test(tc, test_sva_probe_quiet);
   tcase_add_test(tc, test_sva_set_notify);
   tcase_add_test(tc, test_island_ccone_and_eval);
   tcase_add_test(tc, test_sva_cov_quiet_and_flush);
   suite_add_tcase(s, tc);

   return s;
}
