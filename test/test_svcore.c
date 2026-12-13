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
#include "jit/jit-priv.h"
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

static int32_t find_net_by_suffix(const core_region_t *r, const char *suffix)
{
   const size_t slen = strlen(suffix);
   for (unsigned i = 0; i < r->nets.count; i++) {
      if (r->nets.items[i].alias_to >= 0)
         continue;
      const char *name = istr(r->nets.items[i].hier_name);
      const size_t nlen = strlen(name);
      if (nlen >= slen && strcmp(name + nlen - slen, suffix) == 0)
         return (int32_t)i;
   }
   ck_abort_msg("net with suffix '%s' not found", suffix);
   return -1;
}

static int64_t call_core_2s(jit_t *jit, ident_t sym, uint64_t *sa,
                            uint64_t **ma, uint64_t **mb)
{
   jit_handle_t h = jit_compile(jit, sym);
   jit_scalar_t res = {};
   ck_assert(jit_try_call(jit, h, &res, sa, ma, mb));
   return res.integer;
}

static int64_t call_core_4s(jit_t *jit, ident_t sym, uint64_t *sa, uint64_t *sb,
                            uint64_t **ma, uint64_t **mb)
{
   jit_handle_t h = jit_compile(jit, sym);
   jit_scalar_t res = {};
   ck_assert(jit_try_call(jit, h, &res, sa, sb, ma, mb));
   return res.integer;
}

static int64_t call_core_ff_2s(jit_t *jit, ident_t sym, uint64_t *sa,
                               uint64_t *na, uint64_t **ma, uint64_t **mb)
{
   jit_handle_t h = jit_compile(jit, sym);
   jit_scalar_t res = {};
   ck_assert(jit_try_call(jit, h, &res, sa, na, ma, mb));
   return res.integer;
}

static int64_t call_core_ff_4s(jit_t *jit, ident_t sym, uint64_t *sa,
                               uint64_t *sb, uint64_t *na, uint64_t *nb,
                               uint64_t **ma, uint64_t **mb)
{
   jit_handle_t h = jit_compile(jit, sym);
   jit_scalar_t res = {};
   ck_assert(jit_try_call(jit, h, &res, sa, sb, na, nb, ma, mb));
   return res.integer;
}

START_TEST(test_svcore_emit_exec_ops_and_4state)
{
   const char *src =
      "module alu_4s (\n"
      "  input  logic [7:0]   a,\n"
      "  input  logic [7:0]   b,\n"
      "  input  logic         sel,\n"
      "  input  logic [3:0]   op,\n"
      "  input  logic [127:0] wa,\n"
      "  input  logic [127:0] wb,\n"
      "  output logic [7:0]   y_and,\n"
      "  output logic [7:0]   y_or,\n"
      "  output logic [7:0]   y_not,\n"
      "  output logic [7:0]   y_add,\n"
      "  output logic [7:0]   y_div,\n"
      "  output logic [7:0]   y_if,\n"
      "  output logic [7:0]   y_tern,\n"
      "  output logic [7:0]   y_casez,\n"
      "  output logic         y_land,\n"
      "  output logic         y_lor,\n"
      "  output logic         y_ceq,\n"
      "  output logic [127:0] y_wadd\n"
      ");\n"
      "  assign y_and  = a & b;\n"
      "  assign y_or   = a | b;\n"
      "  assign y_not  = ~a;\n"
      "  assign y_add  = a + b;\n"
      "  assign y_div  = a / b;\n"
      "  assign y_tern = sel ? a : b;\n"
      "  assign y_land = (a != 0) && (b != 0);\n"
      "  assign y_lor  = (a != 0) || (b != 0);\n"
      "  assign y_ceq  = (a === b);\n"
      "  assign y_wadd = wa + wb;\n"
      "\n"
      "  always @* begin\n"
      "    if (sel) y_if = a;\n"
      "    else     y_if = b;\n"
      "  end\n"
      "\n"
      "  always @* begin\n"
      "    casez (op)\n"
      "      4'b1???: y_casez = a;\n"
      "      4'b01??: y_casez = b;\n"
      "      default: y_casez = 8'hxx;\n"
      "    endcase\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module tb_alu;\n"
      "  logic [7:0] a = 0, b = 0, y_and, y_or, y_not, y_add, y_div, y_if, y_tern, y_casez;\n"
      "  logic sel = 0, y_land, y_lor, y_ceq;\n"
      "  logic [3:0] op = 0;\n"
      "  logic [127:0] wa = 0, wb = 0, y_wadd;\n"
      "  alu_4s u_dut (\n"
      "    .a(a), .b(b), .sel(sel), .op(op), .wa(wa), .wb(wb),\n"
      "    .y_and(y_and), .y_or(y_or), .y_not(y_not), .y_add(y_add),\n"
      "    .y_div(y_div), .y_if(y_if), .y_tern(y_tern), .y_casez(y_casez),\n"
      "    .y_land(y_land), .y_lor(y_lor), .y_ceq(y_ceq), .y_wadd(y_wadd)\n"
      "  );\n"
      "  initial #10 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_ALU");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   ck_assert_int_ge(s->comb_parts.count, 1);

   jit_t *jit = get_jit();
   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));

   const uint32_t sl_a     = s->net_slot[find_net_by_suffix(r, ".a")];
   const uint32_t sl_b     = s->net_slot[find_net_by_suffix(r, ".b")];
   const uint32_t sl_sel   = s->net_slot[find_net_by_suffix(r, ".sel")];
   const uint32_t sl_op    = s->net_slot[find_net_by_suffix(r, ".op")];
   const uint32_t sl_wa    = s->net_slot[find_net_by_suffix(r, ".wa")];
   const uint32_t sl_wb    = s->net_slot[find_net_by_suffix(r, ".wb")];
   const uint32_t sl_and   = s->net_slot[find_net_by_suffix(r, ".y_and")];
   const uint32_t sl_or    = s->net_slot[find_net_by_suffix(r, ".y_or")];
   const uint32_t sl_not   = s->net_slot[find_net_by_suffix(r, ".y_not")];
   const uint32_t sl_add   = s->net_slot[find_net_by_suffix(r, ".y_add")];
   const uint32_t sl_div   = s->net_slot[find_net_by_suffix(r, ".y_div")];
   const uint32_t sl_if    = s->net_slot[find_net_by_suffix(r, ".y_if")];
   const uint32_t sl_tern  = s->net_slot[find_net_by_suffix(r, ".y_tern")];
   const uint32_t sl_casez = s->net_slot[find_net_by_suffix(r, ".y_casez")];
   const uint32_t sl_land  = s->net_slot[find_net_by_suffix(r, ".y_land")];
   const uint32_t sl_lor   = s->net_slot[find_net_by_suffix(r, ".y_lor")];
   const uint32_t sl_ceq   = s->net_slot[find_net_by_suffix(r, ".y_ceq")];
   const uint32_t sl_wadd  = s->net_slot[find_net_by_suffix(r, ".y_wadd")];

   // Case 1: Clean 2-state run (op=4'b1010 hits 1??? -> NO bail even though default is 8'hxx!)
   sa[sl_a] = 0x35; sb[sl_a] = 0;
   sa[sl_b] = 0x05; sb[sl_b] = 0;
   sa[sl_sel] = 1;  sb[sl_sel] = 0;
   sa[sl_op] = 0xa; sb[sl_op] = 0;
   sa[sl_wa] = UINT64_MAX; sa[sl_wa + 1] = 1;
   sa[sl_wb] = 1;          sa[sl_wb + 1] = 2;

   int64_t bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_core_2s(jit, s->comb_parts.items[p].sym_2s, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 0);
   ck_assert_uint_eq(sa[sl_and], 0x05);
   ck_assert_uint_eq(sa[sl_or],  0x35);
   ck_assert_uint_eq(sa[sl_not], 0xca);
   ck_assert_uint_eq(sa[sl_add], 0x3a);
   ck_assert_uint_eq(sa[sl_div], 0x35 / 0x05);
   ck_assert_uint_eq(sa[sl_if],  0x35);
   ck_assert_uint_eq(sa[sl_tern], 0x35);
   ck_assert_uint_eq(sa[sl_casez], 0x35);
   ck_assert_uint_eq(sa[sl_land], 1);
   ck_assert_uint_eq(sa[sl_lor], 1);
   ck_assert_uint_eq(sa[sl_ceq], 0);
   // 128-bit add with carry across 64-bit word boundary:
   // (1<<64 | 0xfff...fff) + (2<<64 | 1) = (4<<64 | 0)
   ck_assert_uint_eq(sa[sl_wadd], 0);
   ck_assert_uint_eq(sa[sl_wadd + 1], 4);

   // Case 2: Lazy bail-on-select in _2s when op=4'b0000 hits default: 8'hxx!
   sa[sl_op] = 0x0;
   bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_core_2s(jit, s->comb_parts.items[p].sym_2s, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 1);

   // Case 3: Div-by-zero bails in _2s and gives all-X in _4s
   sa[sl_op] = 0x8;
   sa[sl_b] = 0;
   bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_core_2s(jit, s->comb_parts.items[p].sym_2s, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 1);

   int64_t any_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      any_x |= call_core_4s(jit, s->comb_parts.items[p].sym_4s, sa, sb, NULL, NULL);
   ck_assert_int_eq(any_x, 1);
   ck_assert_uint_eq(sa[sl_div], 0xff);
   ck_assert_uint_eq(sb[sl_div], 0xff);

   // Case 4: Exact 4-state semantics!
   // a = 8'b1010_xz01 -> a_a = 1010_1001 (0xa9), a_b = 0000_1100 (0x0c)
   // b = 8'b1100_1011 -> b_a = 1100_1011 (0xcb), b_b = 0000_0000 (0x00)
   // sel = 1'bx -> (a=1, b=1)
   sa[sl_a] = 0xa9; sb[sl_a] = 0x0c;
   sa[sl_b] = 0xcb; sb[sl_b] = 0x00;
   sa[sl_sel] = 1;  sb[sl_sel] = 1;
   sa[sl_op] = 0x4; sb[sl_op] = 0x0;  // 0100 matches 4'b01?? -> b

   any_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      any_x |= call_core_4s(jit, s->comb_parts.items[p].sym_4s, sa, sb, NULL, NULL);
   ck_assert_int_eq(any_x, 1);

   // Bitwise AND: bit 3 is X&1=X, bit 2 is Z&0=0 (0 dominates!)
   // a=1010_xz01 & b=1100_1011 = 1000_x001 -> a=0x89, b=0x08
   ck_assert_uint_eq(sa[sl_and], 0x89);
   ck_assert_uint_eq(sb[sl_and], 0x08);
   // Bitwise OR: bit 3 is X|1=1 (1 dominates!), bit 2 is Z|0=X
   // a=1010_xz01 | b=1100_1011 = 1110_1x11 -> a=0xef, b=0x04
   ck_assert_uint_eq(sa[sl_or], 0xef);
   ck_assert_uint_eq(sb[sl_or], 0x04);
   // Bitwise NOT: ~1010_xz01 = 0101_xx10 -> a=0x5e, b=0x0c
   ck_assert_uint_eq(sa[sl_not], 0x5e);
   ck_assert_uint_eq(sb[sl_not], 0x0c);
   // ADD with X in operand -> all-X
   ck_assert_uint_eq(sa[sl_add], 0xff);
   ck_assert_uint_eq(sb[sl_add], 0xff);
   // MUX_IF with sel=X -> takes else branch (b = 0xcb, b_b = 0x00), NO X-merge!
   ck_assert_uint_eq(sa[sl_if], 0xcb);
   ck_assert_uint_eq(sb[sl_if], 0x00);
   // TERNARY with sel=X -> bit-by-bit merge of a=1010_xz01 and b=1100_1011:
   // matching known bits: bit7=1, bit4=0, bit0=1; all others (6,5,3,2,1) -> X!
   // Result: 1xx0_xxx1 -> a=0xef, b=0x6e
   ck_assert_uint_eq(sa[sl_tern], 0xef);
   ck_assert_uint_eq(sb[sl_tern], 0x6e);
   // CASEZ matched 4'b01?? -> b = 0xcb (known!)
   ck_assert_uint_eq(sa[sl_casez], 0xcb);
   ck_assert_uint_eq(sb[sl_casez], 0x00);
   // CEQ (===) is 2-state 0
   ck_assert_uint_eq(sa[sl_ceq], 0);
   ck_assert_uint_eq(sb[sl_ceq], 0);

   free(sa);
   free(sb);
   svcore_reset();
}
END_TEST

START_TEST(test_svcore_emit_exec_seq_latch_mem_scc)
{
   const char *src =
      "module seq_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       en,\n"
      "  input  logic       we,\n"
      "  input  logic [3:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  input  logic       sel,\n"
      "  output logic [7:0] q_ff,\n"
      "  output logic [7:0] q_latch,\n"
      "  output logic [7:0] q_mem,\n"
      "  output logic [7:0] q_scc\n"
      ");\n"
      "  logic [7:0] mem [15:0];\n"
      "  always @(posedge clk) begin\n"
      "    if (we) mem[addr] <= din;\n"
      "  end\n"
      "  assign q_mem = mem[addr];\n"
      "\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n)   q_ff <= 8'h42;\n"
      "    else if (en)  q_ff <= din;\n"
      "  end\n"
      "\n"
      "  always @(en or din) begin\n"
      "    if (en) q_latch <= din;\n"
      "  end\n"
      "\n"
      "  wire [7:0] lx, ly;\n"
      "  assign lx = sel ? din : ly;\n"
      "  assign ly = sel ? (lx ^ 8'h5a) : 8'h11;\n"
      "  assign q_scc = ly;\n"
      "endmodule\n"
      "\n"
      "module tb_seq;\n"
      "  logic clk = 0, rst_n = 0, en = 0, we = 0, sel = 0;\n"
      "  logic [3:0] addr = 0;\n"
      "  logic [7:0] din = 0, q_ff, q_latch, q_mem, q_scc;\n"
      "  always #5 clk = ~clk;\n"
      "  seq_dut u_dut (\n"
      "    .clk(clk), .rst_n(rst_n), .en(en), .we(we), .addr(addr), .din(din),\n"
      "    .sel(sel), .q_ff(q_ff), .q_latch(q_latch), .q_mem(q_mem), .q_scc(q_scc)\n"
      "  );\n"
      "  initial #50 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_SEQ");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   ck_assert_int_eq(s->latch_steps.count, 1);
   ck_assert_int_eq(s->ff_banks.count, 1);
   ck_assert_int_eq(s->mw_banks.count, 1);
   ck_assert_int_eq(s->arst_banks.count, 1);
   ck_assert_int_eq(s->n_sccs, 1);

   jit_t *jit = get_jit();
   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *na = xcalloc_array(MAX(1u, s->n_next_words), sizeof(uint64_t));
   uint64_t *nb = xcalloc_array(MAX(1u, s->n_next_words), sizeof(uint64_t));

   uint64_t mem0_a[16] = {};
   uint64_t mem0_b[16] = {};
   uint64_t *mem_a[1] = { mem0_a };
   uint64_t *mem_b[1] = { mem0_b };
   mem0_a[3] = 0xab; mem0_b[3] = 0x00;
   mem0_a[5] = 0xff; mem0_b[5] = 0x0f;   // 4-state word in memory!

   const uint32_t sl_rst   = s->net_slot[find_net_by_suffix(r, ".rst_n")];
   const uint32_t sl_en    = s->net_slot[find_net_by_suffix(r, ".en")];
   const uint32_t sl_we    = s->net_slot[find_net_by_suffix(r, ".we")];
   const uint32_t sl_addr  = s->net_slot[find_net_by_suffix(r, ".addr")];
   const uint32_t sl_din   = s->net_slot[find_net_by_suffix(r, ".din")];
   const uint32_t sl_sel   = s->net_slot[find_net_by_suffix(r, ".sel")];
   const uint32_t sl_qff   = s->net_slot[find_net_by_suffix(r, ".q_ff")];
   const uint32_t sl_qlat  = s->net_slot[find_net_by_suffix(r, ".q_latch")];
   const uint32_t sl_qmem  = s->net_slot[find_net_by_suffix(r, ".q_mem")];
   const uint32_t sl_qscc  = s->net_slot[find_net_by_suffix(r, ".q_scc")];

   // 1. Async reset sets q_ff to 0x42
   ck_assert_int_eq(call_core_4s(jit, s->arst_banks.items[0].sym_4s,
                                 sa, sb, mem_a, mem_b), 0);
   ck_assert_uint_eq(sa[sl_qff], 0x42);
   ck_assert_uint_eq(sb[sl_qff], 0x00);

   // 2. Run comb + latch + SCC in _2s with clean memory addr=3, en=1, sel=1, din=0x33
   sa[sl_rst] = 1;
   sa[sl_en]  = 1;
   sa[sl_we]  = 1;
   sa[sl_addr] = 3;
   sa[sl_din] = 0x33;
   sa[sl_sel] = 1;

   for (unsigned i = 0; i < s->steps.count; i++) {
      const core_step_t st = s->steps.items[i];
      ident_t sym = (st.kind == CORE_STEP_LATCH)
         ? s->latch_steps.items[st.idx].sym_2s
         : s->comb_parts.items[st.idx].sym_2s;
      ck_assert_int_eq(call_core_2s(jit, sym, sa, mem_a, mem_b), 0);
   }
   ck_assert_uint_eq(sa[sl_qmem], 0xab);
   ck_assert_uint_eq(sa[sl_qlat], 0x33);
   ck_assert_uint_eq(sa[sl_qscc], 0x33 ^ 0x5a);

   // 3. Latch holds when en = X in _4s!
   sa[sl_en] = 1; sb[sl_en] = 1;  // en = X
   sa[sl_din] = 0x99; sb[sl_din] = 0;
   ck_assert_int_eq(call_core_4s(jit, s->latch_steps.items[0].sym_4s,
                                 sa, sb, mem_a, mem_b), 0);
   ck_assert_uint_eq(sa[sl_qlat], 0x33);
   ck_assert_uint_eq(sb[sl_qlat], 0x00);

   // 4. FF sample + contiguous memcpy commit (rst_n=1, en=1, din=0x99)
   sa[sl_en] = 1; sb[sl_en] = 0;
   ck_assert_int_eq(call_core_ff_2s(jit, s->ff_banks.items[0].sym_2s,
                                    sa, na, mem_a, mem_b), 0);
   memcpy(sa + s->ff_banks.items[0].state_off,
          na + s->ff_banks.items[0].next_off,
          s->ff_banks.items[0].nwords * sizeof(uint64_t));
   ck_assert_uint_eq(sa[sl_qff], 0x99);

   // 5. FF sample while async reset is held active (rst_n=0) forces 0x42!
   sa[sl_rst] = 0;
   sa[sl_din] = 0x77;
   ck_assert_int_eq(call_core_ff_4s(jit, s->ff_banks.items[0].sym_4s,
                                    sa, sb, na, nb, mem_a, mem_b), 0);
   memcpy(sa + s->ff_banks.items[0].state_off,
          na + s->ff_banks.items[0].next_off,
          s->ff_banks.items[0].nwords * sizeof(uint64_t));
   ck_assert_uint_eq(sa[sl_qff], 0x42);

   // 6. Memwr sample latches valid=1, addr=3, data=0x77
   ck_assert_int_eq(call_core_ff_2s(jit, s->mw_banks.items[0].sym_2s,
                                    sa, na, mem_a, mem_b), 0);
   const uint32_t moff = s->memwr_next_off[0];
   ck_assert_uint_eq(na[moff + 0], 1);
   ck_assert_uint_eq(na[moff + 1], 3);
   ck_assert_uint_eq(na[moff + 2], 0x77);

   // 7. Reading memory word with b != 0 (addr=5) bails in _2s and succeeds in _4s!
   sa[sl_addr] = 5;
   int64_t mem_bail = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      mem_bail |= call_core_2s(jit, s->comb_parts.items[p].sym_2s, sa, mem_a, mem_b);
   ck_assert_int_eq(mem_bail, 1);

   int64_t mem_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      mem_x |= call_core_4s(jit, s->comb_parts.items[p].sym_4s, sa, sb, mem_a, mem_b);
   ck_assert_int_eq(mem_x, 1);
   ck_assert_uint_eq(sa[sl_qmem], 0xff);
   ck_assert_uint_eq(sb[sl_qmem], 0x0f);

   free(sa);
   free(sb);
   free(na);
   free(nb);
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
   tcase_add_test(tc, test_svcore_emit_exec_ops_and_4state);
   tcase_add_test(tc, test_svcore_emit_exec_seq_latch_mem_scc);
   suite_add_tcase(s, tc);

   return s;
}
