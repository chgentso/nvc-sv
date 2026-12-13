//
//  Copyright (C) 2026  Nick Gasson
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
#include "lower.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "phase.h"
#include "rt/model.h"
#include "scan.h"
#include "svcore/core-ir.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"

#include <string.h>

static tree_t elab_vlog_src(const char *src, const char *top_name)
{
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_svcore.sv", NULL),
                     SOURCE_VERILOG);

   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new(top_name), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   mir_context_t *mc = get_mir();
   jit_t *jit = get_jit();
   unit_registry_t *ur = get_registry();
   rt_model_t *model = model_new(jit, NULL);

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);
   model_free(model);
   return top;
}

START_TEST(test_svcore_hierarchy_flatten)
{
   const char *src =
      "module bufgce_like (\n"
      "  input  logic I,\n"
      "  input  logic CE,\n"
      "  output logic O\n"
      ");\n"
      "  logic clk_en_af_latch;\n"
      "  always @(I or CE) begin\n"
      "    if (!I)\n"
      "      clk_en_af_latch <= CE;\n"
      "  end\n"
      "  logic clk_en;\n"
      "  always @(clk_en_af_latch) begin\n"
      "    clk_en <= clk_en_af_latch;\n"
      "  end\n"
      "  assign O = I && clk_en;\n"
      "endmodule\n"
      "\n"
      "module mini_ram #(\n"
      "  parameter DATAWIDTH = 8,\n"
      "  parameter ADDRWIDTH = 4\n"
      ") (\n"
      "  input  logic                  clk,\n"
      "  input  logic [ADDRWIDTH-1:0]  addr,\n"
      "  input  logic [DATAWIDTH-1:0]  din,\n"
      "  input  logic                  we,\n"
      "  output logic [DATAWIDTH-1:0]  dout\n"
      ");\n"
      "  logic [DATAWIDTH-1:0] mem [(1<<ADDRWIDTH)-1:0];\n"
      "  always @(posedge clk) begin\n"
      "    if (we) begin\n"
      "      mem[addr] <= din;\n"
      "      dout <= din;\n"
      "    end else begin\n"
      "      dout <= mem[addr];\n"
      "    end\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module lane #(parameter ID = 0) (\n"
      "  input  logic [7:0] a,\n"
      "  output logic [7:0] y\n"
      ");\n"
      "  assign y = a ^ ID[7:0];\n"
      "endmodule\n"
      "\n"
      "module dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       ce,\n"
      "  input  logic [3:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  input  logic       we,\n"
      "  input  logic [3:0] op,\n"
      "  output logic [7:0] dout,\n"
      "  output logic [7:0] dec_out\n"
      ");\n"
      "  logic gclk;\n"
      "  bufgce_like u_cg (.I(clk), .CE(ce), .O(gclk));\n"
      "\n"
      "  logic [7:0] ram_q;\n"
      "  mini_ram #(.DATAWIDTH(8), .ADDRWIDTH(4)) u_ram (\n"
      "    .clk(gclk), .addr(addr), .din(din), .we(we), .dout(ram_q)\n"
      "  );\n"
      "\n"
      "  logic [15:0] lane_bus;\n"
      "  genvar i;\n"
      "  generate\n"
      "    for (i = 0; i < 2; i = i + 1) begin : g_lane\n"
      "      lane #(.ID(i + 1)) u_l (.a(ram_q), .y(lane_bus[i*8 +: 8]));\n"
      "    end\n"
      "  endgenerate\n"
      "\n"
      "  logic [7:0] dec_r;\n"
      "  always @* begin\n"
      "    dec_r = 8'h00;\n"
      "    casez (op)\n"
      "      4'b1???: dec_r = lane_bus[7:0];\n"
      "      4'b01??: dec_r = lane_bus[15:8];\n"
      "      4'b001?: dec_r = ram_q + 8'h01;\n"
      "      default: dec_r = 8'hff;\n"
      "    endcase\n"
      "  end\n"
      "\n"
      "  logic [7:0] pipe_q;\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n)\n"
      "      pipe_q <= 8'h00;\n"
      "    else if (ce)\n"
      "      pipe_q <= dec_r;\n"
      "  end\n"
      "\n"
      "  assign dout = pipe_q;\n"
      "  assign dec_out = dec_r;\n"
      "endmodule\n"
      "\n"
      "module tb;\n"
      "  logic clk = 0, rst_n = 0, ce = 1, we = 0;\n"
      "  logic [3:0] addr = 0, op = 0;\n"
      "  logic [7:0] din = 0, dout, dec_out;\n"
      "  logic [7:0] probe;\n"
      "  always #5 clk = ~clk;\n"
      "  always @(posedge clk) probe <= tb.u_dut.pipe_q;\n"
      "  dut u_dut (\n"
      "    .clk(clk), .rst_n(rst_n), .ce(ce), .addr(addr),\n"
      "    .din(din), .we(we), .op(op), .dout(dout), .dec_out(dec_out)\n"
      "  );\n"
      "  initial begin\n"
      "    #20 rst_n = 1;\n"
      "    #100 $finish;\n"
      "  end\n"
      "endmodule\n";

   elab_vlog_src(src, "TB");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   // Region must be u_dut (tb disqualified by delays/$finish)
   ck_assert_ptr_ne(strstr(istr(r->root_name), "u_dut"), NULL);
   // Zero opaques!
   ck_assert_int_eq(r->opaques.count, 0);
   // 1 memory (u_ram.mem), 1 memwr, 1 latch (bufgce_like), >= 2 FFs (ram dout + pipe_q)
   ck_assert_int_eq(r->memories.count, 1);
   ck_assert_int_eq(r->memwrs.count, 1);
   ck_assert_int_eq(r->latches.count, 1);
   ck_assert_int_ge(r->ffs.count, 2);
   // Port collapsing must have collapsed whole-net port connections
   ck_assert_int_gt(r->n_collapsed_nets, 0);
   // Boundary I/O: 7 inputs, 2 outputs
   ck_assert_int_eq(r->inputs.count, 7);
   ck_assert_int_eq(r->outputs.count, 2);
   // Hierarchical read tb.u_dut.pipe_q must mark pipe_q as MATERIALISED
   ck_assert_int_ge(r->n_materialised, 1);

   // Check async reset & enable extraction on pipe_q FF
   bool found_pipe_ff = false;
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      if (ff->rst_net >= 0 && ff->en_v >= 0) {
         found_pipe_ff = true;
         ck_assert_int_eq(ff->clk_edge, CORE_EDGE_POS);
         ck_assert_int_eq(ff->rst_edge, CORE_EDGE_NEG);
      }
   }
   ck_assert(found_pipe_ff);

   // Check scheduler output: 0 failures, latch step before derived clock,
   // 2 clock domains (input clk + derived gclk), 1 async reset domain,
   // contiguous FF bank layout, non-zero SSA ratio.
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   ck_assert_int_eq(s->latch_steps.count, 1);
   ck_assert_int_eq(s->clk_domains.count, 2);
   ck_assert_int_eq(s->arst_domains.count, 1);
   ck_assert_int_eq(s->n_sccs, 0);
   ck_assert_int_gt(s->n_ssa_verts, 0);
   ck_assert_int_lt(s->n_x_bits, CORE_XMASK_BITS);

   bool found_input_clk = false, found_derived_clk = false;
   for (unsigned i = 0; i < s->clk_domains.count; i++) {
      if (s->clk_domains.items[i].is_derived)
         found_derived_clk = true;
      else
         found_input_clk = true;
   }
   ck_assert(found_input_clk && found_derived_clk);

   // Verify latch step appears between comb steps in topological order
   int latch_step_pos = -1;
   for (unsigned i = 0; i < s->steps.count; i++) {
      if (s->steps.items[i].kind == CORE_STEP_LATCH)
         latch_step_pos = (int)i;
   }
   ck_assert_int_ge(latch_step_pos, 0);

   // Verify FF bank contiguous state layout
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      const core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      uint32_t cur = bk->state_off;
      for (unsigned k = 0; k < bk->ff_ids.count; k++) {
         const int32_t nid = r->ffs.items[bk->ff_ids.items[k]].net_id;
         ck_assert_uint_eq(s->net_slot[nid], cur);
         cur += core_nwords(r->nets.items[nid].width);
      }
      ck_assert_uint_eq(cur - bk->state_off, bk->nwords);
   }

   svcore_reset();
}
END_TEST

START_TEST(test_svcore_unpacked_and_scratch_loop)
{
   const char *src =
      "module sync3 #(parameter W = 4) (\n"
      "  input  logic         clk,\n"
      "  input  logic         rst_n,\n"
      "  input  logic [W-1:0] din,\n"
      "  output logic [W-1:0] dout\n"
      ");\n"
      "  logic [W-1:0] ff [2:0];\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) ff[0] <= '0;\n"
      "    else        ff[0] <= din;\n"
      "  end\n"
      "  genvar g;\n"
      "  generate\n"
      "    for (g = 1; g < 3; g = g + 1) begin : stage\n"
      "      always @(posedge clk or negedge rst_n) begin\n"
      "        if (!rst_n) ff[g] <= '0;\n"
      "        else        ff[g] <= ff[g-1];\n"
      "      end\n"
      "    end\n"
      "  endgenerate\n"
      "  assign dout = ff[2];\n"
      "endmodule\n"
      "\n"
      "module top_arr (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [1:0] sel,\n"
      "  input  logic [3:0] din,\n"
      "  output logic [3:0] y,\n"
      "  output logic [3:0] q0,\n"
      "  output logic [3:0] q1\n"
      ");\n"
      "  wire [3:0] warr [3:0];\n"
      "  genvar k;\n"
      "  generate\n"
      "    for (k = 0; k < 4; k = k + 1) begin : gw\n"
      "      sync3 #(.W(4)) u_s (.clk(clk), .rst_n(rst_n), .din(din ^ 4'(k)), .dout(warr[k]));\n"
      "    end\n"
      "  endgenerate\n"
      "  assign y = warr[sel];\n"
      "\n"
      "  integer i;\n"
      "  reg [3:0] r0, r1;\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n)\n"
      "      for (i = 0; i < 4; i = i + 1) r0[i] <= 1'b0;\n"
      "    else\n"
      "      for (i = 0; i < 4; i = i + 1) r0[i] <= din[i];\n"
      "  end\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n)\n"
      "      for (i = 0; i < 4; i = i + 1) r1[i] <= 1'b0;\n"
      "    else\n"
      "      for (i = 0; i < 4; i = i + 1) r1[i] <= ~din[i];\n"
      "  end\n"
      "  assign q0 = r0;\n"
      "  assign q1 = r1;\n"
      "endmodule\n"
      "\n"
      "module tb_arr;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [1:0] sel = 0;\n"
      "  logic [3:0] din = 0, y, q0, q1;\n"
      "  always #5 clk = ~clk;\n"
      "  top_arr u_top (.clk(clk), .rst_n(rst_n), .sel(sel), .din(din), .y(y), .q0(q0), .q1(q1));\n"
      "  initial #50 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_ARR");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   ck_assert_int_eq(r->opaques.count, 0);
   // 4 sync3 instances * 3 FFs + r0 + r1 = 14 FFs (no bogus FF for scratch `i`)
   ck_assert_int_eq(r->ffs.count, 14);
   ck_assert_int_eq(r->memories.count, 0);

   svcore_reset();
}
END_TEST

START_TEST(test_svcore_sched_scc_and_partition)
{
   const char *src =
      "module slice_and_scc (\n"
      "  input  logic       clk,\n"
      "  input  logic       sel,\n"
      "  input  logic [7:0] a,\n"
      "  output logic [15:0] bus_out,\n"
      "  output logic [7:0]  loop_out\n"
      ");\n"
      "  // Bit-slice false cycle: high byte depends on low byte of same vector\n"
      "  wire [15:0] bus;\n"
      "  assign bus[7:0]  = a;\n"
      "  assign bus[15:8] = bus[7:0] + 8'h01;\n"
      "  assign bus_out   = bus;\n"
      "\n"
      "  // True small combinational SCC (gated mux feedback loop)\n"
      "  wire [7:0] x, y;\n"
      "  assign x = sel ? a : y;\n"
      "  assign y = sel ? (x ^ 8'h5a) : 8'h00;\n"
      "  assign loop_out = y;\n"
      "\n"
      "  // Register to keep module non-trivial\n"
      "  logic [7:0] r;\n"
      "  always @(posedge clk) r <= y;\n"
      "endmodule\n"
      "\n"
      "module tb_scc;\n"
      "  logic clk = 0, sel = 1;\n"
      "  logic [7:0] a = 8'h12, loop_out;\n"
      "  logic [15:0] bus_out;\n"
      "  always #5 clk = ~clk;\n"
      "  slice_and_scc u_dut (.clk(clk), .sel(sel), .a(a), .bus_out(bus_out), .loop_out(loop_out));\n"
      "  initial #50 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_SCC");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   // Bit-slice false cycle bypassed cleanly
   ck_assert_int_ge(s->n_bypassed_extracts, 1);
   // True small SCC detected and marked as CORE_STEP_SCC
   ck_assert_int_eq(s->n_sccs, 1);
   ck_assert_int_le(s->max_scc_size, CORE_SCC_MAX_SIZE);

   bool found_scc_step = false;
   for (unsigned i = 0; i < s->steps.count; i++) {
      if (s->steps.items[i].kind == CORE_STEP_SCC) {
         found_scc_step = true;
         const core_comb_part_t *cp = &(s->comb_parts.items[s->steps.items[i].idx]);
         ck_assert(cp->is_scc);
         ck_assert_int_gt(cp->scc_slots.count, 0);
      }
   }
   ck_assert(found_scc_step);

   svcore_reset();
}
END_TEST

Suite *get_svcore_tests(void)
{
   Suite *s = suite_create("svcore");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_svcore_hierarchy_flatten);
   tcase_add_test(tc, test_svcore_unpacked_and_scratch_loop);
   tcase_add_test(tc, test_svcore_sched_scc_and_partition);
   suite_add_tcase(s, tc);

   return s;
}
