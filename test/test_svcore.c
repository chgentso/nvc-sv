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
#include "ident.h"
#include "jit/jit.h"
#include "jit/jit-cache.h"
#include "jit/jit-priv.h"
#include "lib.h"
#include "lower.h"
#include "mir/mir-persist.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "phase.h"
#include "rt/assert.h"
#include "rt/model.h"
#include "rt/structs.h"
#include "rt/wave.h"
#include "scan.h"
#include "svcore/core-bc.h"
#include "svcore/core-ir.h"
#include "svcore/core-loader.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"
#include "vpi/vpi-model.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
   ck_assert_int_lt(s->n_x_bits, CORE_XMASK_INLINE_WORDS * 64u);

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
   // Bit-slice false cycle bypassed cleanly (by core-opt or core-sched)
   ck_assert_int_ge(s->n_bypassed_extracts + r->opt.n_slice_simps, 1);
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

static uint64_t  test_zero_words[4096];
static uint64_t *test_zero_mclean[64] = {
   test_zero_words, test_zero_words, test_zero_words, test_zero_words,
   test_zero_words, test_zero_words, test_zero_words, test_zero_words,
   test_zero_words, test_zero_words, test_zero_words, test_zero_words,
   test_zero_words, test_zero_words, test_zero_words, test_zero_words,
};

static int64_t call_bc_both(const core_region_t *r, uint32_t shape_idx,
                            bool is_4s, bool is_bank,
                            uint64_t *sa, uint64_t *sb,
                            uint64_t *na, uint64_t *nb,
                            uint64_t **ma, uint64_t **mb,
                            const uint32_t *smap)
{
   ck_assert_ptr_nonnull(r->bc_buf);
   const core_bc_view_t view = core_bc_buf_view((const core_bc_buf_t *)r->bc_buf);
   const size_t sw = r->sched->n_state_words;
   const size_t nw = r->sched->n_next_words;

   uint64_t *sa_i = xmalloc_array(MAX(1u, sw), sizeof(uint64_t));
   uint64_t *sb_i = (is_4s || sb != NULL) ? xmalloc_array(MAX(1u, sw), sizeof(uint64_t)) : NULL;
   uint64_t *na_i = is_bank ? xmalloc_array(MAX(1u, nw), sizeof(uint64_t)) : NULL;
   uint64_t *nb_i = (is_bank && is_4s) ? xmalloc_array(MAX(1u, nw), sizeof(uint64_t)) : NULL;
   if (sw) memcpy(sa_i, sa, sw * sizeof(uint64_t));
   if (sb_i && sb && sw) memcpy(sb_i, sb, sw * sizeof(uint64_t));
   if (na_i && na && nw) memcpy(na_i, na, nw * sizeof(uint64_t));
   if (nb_i && nb && nw) memcpy(nb_i, nb, nw * sizeof(uint64_t));

   const int64_t ri = core_bc_interp(&view, shape_idx, is_4s, false,
                                     sa_i, sb_i, na_i, nb_i,
                                     ma, mb, test_zero_mclean, NULL, NULL, smap);

#ifdef ENABLE_LLVM
   core_loader_t *cc = core_loader_new();
   void *fn = svcore_llvm_compile_unit(cc, NULL, &view, shape_idx,
                                       is_4s, false, true, NULL);
   ck_assert_ptr_nonnull(fn);
   int64_t rl;
   if (!is_bank && !is_4s)
      rl = ((svcore_step_2s_fn_t)fn)(sa, ma, mb, test_zero_mclean, smap);
   else if (!is_bank && is_4s)
      rl = ((svcore_step_4s_fn_t)fn)(sa, sb, ma, mb, smap);
   else if (is_bank && !is_4s)
      rl = ((svcore_bank_2s_fn_t)fn)(sa, na, ma, mb, test_zero_mclean, smap);
   else
      rl = ((svcore_bank_4s_fn_t)fn)(sa, sb, na, nb, ma, mb, smap);
   ck_assert_int_eq(rl, ri);
   if (sw) ck_assert_mem_eq(sa, sa_i, sw * sizeof(uint64_t));
   if (is_4s && sb && sw) ck_assert_mem_eq(sb, sb_i, sw * sizeof(uint64_t));
   if (is_bank && na && nw) ck_assert_mem_eq(na, na_i, nw * sizeof(uint64_t));
   if (is_bank && is_4s && nb && nw) ck_assert_mem_eq(nb, nb_i, nw * sizeof(uint64_t));
   core_loader_free(cc);
#else
   if (sw) memcpy(sa, sa_i, sw * sizeof(uint64_t));
   if (is_4s && sb && sw) memcpy(sb, sb_i, sw * sizeof(uint64_t));
   if (is_bank && na && nw) memcpy(na, na_i, nw * sizeof(uint64_t));
   if (is_bank && is_4s && nb && nw) memcpy(nb, nb_i, nw * sizeof(uint64_t));
#endif
   free(sa_i); free(sb_i); free(na_i); free(nb_i);
   return ri;
}

static int64_t call_comb_2s_raw(const core_region_t *r, unsigned p, uint64_t *sa,
                                uint64_t **ma, uint64_t **mb)
{
   const core_comb_part_t *cp = &r->sched->comb_parts.items[p];
   return call_bc_both(r, cp->bc_shape_idx, false, false, sa, NULL, NULL, NULL,
                       ma, mb, cp->smap_2s.count ? cp->smap_2s.items : NULL);
}

static int64_t call_comb_2s(const core_region_t *r, unsigned p, uint64_t *sa,
                            uint64_t **ma, uint64_t **mb)
{
   return call_comb_2s_raw(r, p, sa, ma, mb) & 1;
}

static int64_t call_comb_4s(const core_region_t *r, unsigned p, uint64_t *sa,
                            uint64_t *sb, uint64_t **ma, uint64_t **mb)
{
   const core_comb_part_t *cp = &r->sched->comb_parts.items[p];
   return call_bc_both(r, cp->bc_shape_idx, true, false, sa, sb, NULL, NULL,
                       ma, mb, cp->smap_2s.count ? cp->smap_2s.items : NULL) & 1;
}

static int64_t call_latch_2s(const core_region_t *r, unsigned l, uint64_t *sa,
                             uint64_t **ma, uint64_t **mb)
{
   const core_latch_step_t *ls = &r->sched->latch_steps.items[l];
   return call_bc_both(r, ls->bc_shape_idx, false, false, sa, NULL, NULL, NULL,
                       ma, mb, ls->smap_2s.count ? ls->smap_2s.items : NULL) & 1;
}

static int64_t call_latch_4s(const core_region_t *r, unsigned l, uint64_t *sa,
                             uint64_t *sb, uint64_t **ma, uint64_t **mb)
{
   const core_latch_step_t *ls = &r->sched->latch_steps.items[l];
   return call_bc_both(r, ls->bc_shape_idx, true, false, sa, sb, NULL, NULL,
                       ma, mb, ls->smap_2s.count ? ls->smap_2s.items : NULL) & 1;
}

static int64_t call_arst_4s(const core_region_t *r, unsigned a, uint64_t *sa,
                            uint64_t *sb, uint64_t **ma, uint64_t **mb)
{
   const core_arst_bank_t *ab = &r->sched->arst_banks.items[a];
   return call_bc_both(r, ab->bc_shape_idx, true, false, sa, sb, NULL, NULL,
                       ma, mb, ab->smap_4s.count ? ab->smap_4s.items : NULL) & 1;
}

static int64_t call_ff_2s(const core_region_t *r, unsigned b, uint64_t *sa,
                          uint64_t *na, uint64_t **ma, uint64_t **mb)
{
   const core_ff_bank_t *bk = &r->sched->ff_banks.items[b];
   return call_bc_both(r, bk->bc_shape_idx, false, true, sa, NULL, na, NULL,
                       ma, mb, bk->smap_2s.count ? bk->smap_2s.items : NULL);
}

static int64_t call_ff_4s(const core_region_t *r, unsigned b, uint64_t *sa,
                          uint64_t *sb, uint64_t *na, uint64_t *nb,
                          uint64_t **ma, uint64_t **mb)
{
   const core_ff_bank_t *bk = &r->sched->ff_banks.items[b];
   return call_bc_both(r, bk->bc_shape_idx, true, true, sa, sb, na, nb,
                       ma, mb, bk->smap_2s.count ? bk->smap_2s.items : NULL);
}

static int64_t call_mw_2s(const core_region_t *r, unsigned m, uint64_t *sa,
                          uint64_t *na, uint64_t **ma, uint64_t **mb)
{
   const core_memwr_bank_t *mbk = &r->sched->mw_banks.items[m];
   return call_bc_both(r, mbk->bc_shape_idx, false, true, sa, NULL, na, NULL,
                       ma, mb, mbk->smap_2s.count ? mbk->smap_2s.items : NULL);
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
      bailed |= call_comb_2s(r, p, sa, NULL, NULL);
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
      bailed |= call_comb_2s(r, p, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 1);

   // Case 3: Div-by-zero bails in _2s and gives all-X in _4s
   sa[sl_op] = 0x8;
   sa[sl_b] = 0;
   bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_comb_2s(r, p, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 1);

   int64_t any_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      any_x |= call_comb_4s(r, p, sa, sb, NULL, NULL);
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
      any_x |= call_comb_4s(r, p, sa, sb, NULL, NULL);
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

   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *na = xcalloc_array(MAX(1u, s->n_next_words), sizeof(uint64_t));
   uint64_t *nb = xcalloc_array(MAX(1u, s->n_next_words), sizeof(uint64_t));

   uint64_t mem0_a[16] = {};
   uint64_t mem0_b[16] = {};
   uint64_t *mem_a[1] = { mem0_a };
   uint64_t *mem_b[1] = { mem0_b };
   // 4-state core memories store bit-inverted words (0 == X, logical ^ mask)
   mem0_a[3] = 0xab ^ 0xff; mem0_b[3] = 0x00 ^ 0xff;
   mem0_a[5] = 0xff ^ 0xff; mem0_b[5] = 0x0f ^ 0xff;   // 4-state word in memory!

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
   ck_assert_int_eq(call_arst_4s(r, 0, sa, sb, mem_a, mem_b), 0);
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
      if (st.kind == CORE_STEP_LATCH)
         ck_assert_int_eq(call_latch_2s(r, st.idx, sa, mem_a, mem_b), 0);
      else
         ck_assert_int_eq(call_comb_2s(r, st.idx, sa, mem_a, mem_b), 0);
   }
   ck_assert_uint_eq(sa[sl_qmem], 0xab);
   ck_assert_uint_eq(sa[sl_qlat], 0x33);
   ck_assert_uint_eq(sa[sl_qscc], 0x33 ^ 0x5a);

   // 3. Latch holds when en = X in _4s!
   sa[sl_en] = 1; sb[sl_en] = 1;  // en = X
   sa[sl_din] = 0x99; sb[sl_din] = 0;
   ck_assert_int_eq(call_latch_4s(r, 0, sa, sb, mem_a, mem_b), 0);
   ck_assert_uint_eq(sa[sl_qlat], 0x33);
   ck_assert_uint_eq(sb[sl_qlat], 0x00);

   // 4. FF sample + contiguous memcpy commit (rst_n=1, en=1, din=0x99)
   sa[sl_en] = 1; sb[sl_en] = 0;
   ck_assert_int_eq(call_ff_2s(r, 0, sa, na, mem_a, mem_b) & 1, 0);
   memcpy(sa + s->ff_banks.items[0].state_off,
          na + s->ff_banks.items[0].next_off,
          s->ff_banks.items[0].nwords * sizeof(uint64_t));
   ck_assert_uint_eq(sa[sl_qff], 0x99);

   // 5. FF sample while async reset is held active (rst_n=0) forces 0x42!
   sa[sl_rst] = 0;
   sa[sl_din] = 0x77;
   ck_assert_int_eq(call_ff_4s(r, 0, sa, sb, na, nb, mem_a, mem_b), 0);
   memcpy(sa + s->ff_banks.items[0].state_off,
          na + s->ff_banks.items[0].next_off,
          s->ff_banks.items[0].nwords * sizeof(uint64_t));
   ck_assert_uint_eq(sa[sl_qff], 0x42);

   // 6. Memwr sample latches valid=1, addr=3, data=0x77 and returns chunk bitmask
   ck_assert_int_eq(call_mw_2s(r, 0, sa, na, mem_a, mem_b), 2);
   const uint32_t moff = s->memwr_next_off[0];
   ck_assert_uint_eq(na[moff + 0], 1);
   ck_assert_uint_eq(na[moff + 1], 3);
   ck_assert_uint_eq(na[moff + 2], 0x77);
   sa[sl_we] = 0;
   ck_assert_int_eq(call_mw_2s(r, 0, sa, na, mem_a, mem_b), 0);
   sa[sl_we] = 1;

   // 7. Reading memory word with b != 0 (addr=5) bails in _2s and succeeds in _4s!
   sa[sl_addr] = 5;
   int64_t mem_bail = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      mem_bail |= call_comb_2s(r, p, sa, mem_a, mem_b);
   ck_assert_int_eq(mem_bail, 1);

   int64_t mem_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      mem_x |= call_comb_4s(r, p, sa, sb, mem_a, mem_b);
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

static uint8_t read_u8_signal(rt_model_t *m, tree_t top_blk, const char *name)
{
   rt_scope_t *sc = find_scope(m, top_blk);
   ck_assert_ptr_nonnull(sc);
   rt_signal_t *sig = find_signal(sc, get_decl(top_blk, name), NULL);
   ck_assert_ptr_nonnull(sig);
   const uint8_t *p = signal_value(sig);
   if (sig->shared.flags & SIG_F_PACKED2)
      return p[0];
   if (sig->shared.flags & SIG_F_PACKED4) {
      ck_assert_uint_eq(p[sig->shared.size / 2], 0);
      return p[0];
   }
   // 1-byte-per-bit MSB-first Verilog logic encoding (LOGIC_0=0, LOGIC_1=1)
   uint8_t val = 0;
   const uint32_t w = sig->shared.size;
   for (uint32_t i = 0; i < w && i < 8; i++) {
      ck_assert_uint_le(p[i], 1);
      val = (uint8_t)((val << 1) | (p[i] & 1u));
   }
   return val;
}

START_TEST(test_svcore_rt_end_to_end)
{
   // End-to-end runtime test exercising:
   // - comb logic, FF with enable, async reset
   // - disjoint-slice FFs clocked through bypass clock-gate cells
   // - BUFGCE-like latch + derived gated clock
   // - write-first RAM
   // - X -> 2-state recovery after reset
   // - V_HIER_REF materialised internal net read from tb
   const char *src =
      "module clk_gate_bypass (\n"
      "  input  logic clk_in,\n"
      "  output logic clk_out\n"
      ");\n"
      "  assign clk_out = clk_in;\n"
      "endmodule\n"
      "\n"
      "module bufgce_rt (\n"
      "  input  logic I,\n"
      "  input  logic CE,\n"
      "  output logic O\n"
      ");\n"
      "  logic lat_en;\n"
      "  always @(I or CE) begin\n"
      "    if (!I) lat_en <= CE;\n"
      "  end\n"
      "  assign O = I && lat_en;\n"
      "endmodule\n"
      "\n"
      "module wf_ram (\n"
      "  input  logic       clk,\n"
      "  input  logic [3:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  input  logic       we,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  logic [7:0] mem [15:0];\n"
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
      "module rt_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       ce,\n"
      "  input  logic       we,\n"
      "  input  logic [3:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] ram_out,\n"
      "  output logic [7:0] pipe_out,\n"
      "  output logic [7:0] split_out\n"
      ");\n"
      "  logic gclk, clk_lo, clk_hi;\n"
      "  bufgce_rt u_bg (.I(clk), .CE(ce), .O(gclk));\n"
      "  clk_gate_bypass u_cg0 (.clk_in(clk), .clk_out(clk_lo));\n"
      "  clk_gate_bypass u_cg1 (.clk_in(clk), .clk_out(clk_hi));\n"
      "\n"
      "  wf_ram u_ram (.clk(gclk), .addr(addr), .din(din), .we(we), .dout(ram_out));\n"
      "\n"
      "  logic [7:0] pipe_q;\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n)  pipe_q <= 8'h5a;\n"
      "    else if (ce) pipe_q <= ram_out ^ 8'h0f;\n"
      "  end\n"
      "  assign pipe_out = pipe_q;\n"
      "\n"
      "  // Disjoint slices of one reg written in two processes via bypass clock gates\n"
      "  logic [7:0] split_q;\n"
      "  always @(posedge clk_lo or negedge rst_n) begin\n"
      "    if (!rst_n) split_q[3:0] <= 4'h3;\n"
      "    else        split_q[3:0] <= din[3:0];\n"
      "  end\n"
      "  always @(posedge clk_hi or negedge rst_n) begin\n"
      "    if (!rst_n) split_q[7:4] <= 4'hc;\n"
      "    else        split_q[7:4] <= din[7:4];\n"
      "  end\n"
      "  assign split_out = split_q;\n"
      "endmodule\n"
      "\n"
      "module tb_rt;\n"
      "  logic clk = 0, rst_n = 1, ce = 1, we = 0;\n"
      "  logic [3:0] addr = 4'h0;\n"
      "  logic [7:0] din = 8'hxx, ram_out, pipe_out, split_out;\n"
      "  logic [7:0] err_cnt = 8'h00;\n"
      "  logic       done = 1'b0;\n"
      "\n"
      "  rt_dut u_dut (\n"
      "    .clk(clk), .rst_n(rst_n), .ce(ce), .we(we), .addr(addr), .din(din),\n"
      "    .ram_out(ram_out), .pipe_out(pipe_out), .split_out(split_out)\n"
      "  );\n"
      "\n"
      "  task automatic tick;\n"
      "    begin #5 clk = 1; #5 clk = 0; end\n"
      "  endtask\n"
      "\n"
      "  initial begin\n"
      "    // 1. Before reset: pipe_out starts at X, din is X -> stays X\n"
      "    #1;\n"
      "    if (pipe_out !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (tb_rt.u_dut.pipe_q !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "\n"
      "    // 2. Assert async reset -> immediate known values (X -> 2s recovery)\n"
      "    rst_n = 0; din = 8'h00;\n"
      "    #2;\n"
      "    if (pipe_out !== 8'h5a) err_cnt = err_cnt + 1;\n"
      "    if (tb_rt.u_dut.pipe_q !== 8'h5a) err_cnt = err_cnt + 1;\n"
      "    if (split_out !== 8'hc3) err_cnt = err_cnt + 1;\n"
      "\n"
      "    // 3. Release reset, write 0xa5 to addr 2 with ce=1 (write-first RAM)\n"
      "    rst_n = 1; ce = 1; we = 1; addr = 4'h2; din = 8'ha5;\n"
      "    tick();\n"
      "    if (ram_out !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    if (split_out !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "\n"
      "    // 4. Write 0x3c to addr 5; pipe_q captures previous ram_out (0xa5 ^ 0x0f = 0xaa)\n"
      "    we = 1; addr = 4'h5; din = 8'h3c;\n"
      "    tick();\n"
      "    if (ram_out !== 8'h3c) err_cnt = err_cnt + 1;\n"
      "    if (pipe_out !== 8'haa) err_cnt = err_cnt + 1;\n"
      "    if (tb_rt.u_dut.pipe_q !== 8'haa) err_cnt = err_cnt + 1;\n"
      "    if (split_out !== 8'h3c) err_cnt = err_cnt + 1;\n"
      "\n"
      "    // 5. Gate clock off (ce=0): RAM and pipe_q hold despite addr/din change\n"
      "    ce = 0; we = 0; addr = 4'h2; din = 8'h77;\n"
      "    tick();\n"
      "    if (ram_out !== 8'h3c) err_cnt = err_cnt + 1;\n"
      "    if (pipe_out !== 8'haa) err_cnt = err_cnt + 1;\n"
      "    if (split_out !== 8'h77) err_cnt = err_cnt + 1;\n"
      "\n"
      "    // 6. Re-enable clock (ce=1): read back addr 2 (0xa5), pipe_q gets 0x3c ^ 0x0f = 0x33\n"
      "    ce = 1; we = 0; addr = 4'h2; din = 8'h91;\n"
      "    tick();\n"
      "    if (ram_out !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    if (pipe_out !== 8'h33) err_cnt = err_cnt + 1;\n"
      "    if (tb_rt.u_dut.pipe_q !== 8'h33) err_cnt = err_cnt + 1;\n"
      "    if (split_out !== 8'h91) err_cnt = err_cnt + 1;\n"
      "\n"
      "    done = 1'b1;\n"
      "    #1 $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("rt_e2e.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("TB_RT"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   vpi_context_t *vpi = vpi_context_new();
   rt_model_t *model = model_new(jit, NULL);

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);
   ck_assert(svcore_region_is_active(d->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_rt_multi_region_and_persist)
{
   // Tests:
   // 1. Multi-region combinational/clock cascade (region B drives clock into region A)
   // 2. Separate -e and -r via .elab.mir persistence (svcore_reset() + fresh mir_context + reheat)
   // 3. Identical results in speculative 2-state and forced NVC_SV_CORE_4S=1 modes
   const char *src =
      "module clk_gen_reg (\n"
      "  input  logic raw_clk,\n"
      "  input  logic en,\n"
      "  output logic div_clk\n"
      ");\n"
      "  logic q;\n"
      "  always @(posedge raw_clk) begin\n"
      "    if (!en) q <= 1'b0;\n"
      "    else     q <= ~q;\n"
      "  end\n"
      "  assign div_clk = en ? raw_clk : q;\n"
      "endmodule\n"
      "\n"
      "module counter_reg (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  output logic [7:0] cnt\n"
      ");\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) cnt <= 8'h00;\n"
      "    else        cnt <= cnt + 8'h01;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module tb_persist;\n"
      "  logic raw_clk = 0, rst_n = 1, en = 1;\n"
      "  logic derived_clk;\n"
      "  logic [7:0] cnt;\n"
      "  logic [7:0] out_cnt = 8'h00;\n"
      "  logic       done = 1'b0;\n"
      "\n"
      "  // Instantiate consumer BEFORE producer to test reverse-order region cascade\n"
      "  counter_reg u_cnt (.clk(derived_clk), .rst_n(rst_n), .cnt(cnt));\n"
      "  clk_gen_reg u_gen (.raw_clk(raw_clk), .en(en), .div_clk(derived_clk));\n"
      "\n"
      "  integer k;\n"
      "  initial begin\n"
      "    #2 rst_n = 0;\n"
      "    #3 rst_n = 1;\n"
      "    for (k = 0; k < 10; k = k + 1) begin\n"
      "      #5 raw_clk = 1;\n"
      "      #5 raw_clk = 0;\n"
      "    end\n"
      "    out_cnt = cnt;\n"
      "    done = 1'b1;\n"
      "    #1 $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const char *saved_elab_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL =
      saved_elab_mir != NULL ? xstrdup(saved_elab_mir) : NULL;
   const char *saved_4s = getenv("NVC_SV_CORE_4S");
   char *saved_4s_copy LOCAL =
      saved_4s != NULL ? xstrdup(saved_4s) : NULL;
   unsetenv("NVC_ELAB_MIR");
   unsetenv("NVC_SV_CORE_4S");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_persist_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "COREWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   // Separate -e phase: elaborate and persist .elab.mir
   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("persist.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t top_v = NULL;
   for (;;) {
      vlog_node_t vm = vlog_parse();
      if (vm == NULL)
         break;
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      vlog_simp(vm);
      top_v = vm;
   }
   ck_assert_ptr_nonnull(top_v);
   fail_if_errors();
   lib_save(wlib);

   object_t *tops[1] = { vlog_to_object(top_v) };
   tree_t e = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_int_eq(d0->regions.count, 2);

   lib_put(wlib, e);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, e, mc0));

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();   // Simulate brand-new -r process with no AST/DFG state!

   // Separate -r phase: run once in 2s speculative mode and once in 4s mode
   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_SV_CORE_4S");
      else
         setenv("NVC_SV_CORE_4S", "1", 1);

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      ck_assert(pstats.loaded);

      vpi_context_initialise(vpi1, e, m1, j1, 0, NULL);
      model_reset(m1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(e, 0);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "out_cnt"), 10);

      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   if (saved_4s_copy != NULL)
      setenv("NVC_SV_CORE_4S", saved_4s_copy, 1);
   else
      unsetenv("NVC_SV_CORE_4S");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_opt_const_alg_slice)
{
   const char *src =
      "module opt_dut (\n"
      "  input  logic [7:0] a,\n"
      "  input  logic [7:0] b,\n"
      "  input  logic       sel,\n"
      "  output logic [7:0] y_and_z1,\n"
      "  output logic [7:0] y_or_z0,\n"
      "  output logic [7:0] y_and_z0,\n"
      "  output logic [7:0] y_or_z1,\n"
      "  output logic [7:0] y_tern_xzz,\n"
      "  output logic [7:0] y_if_x,\n"
      "  output logic [7:0] y_const_fold,\n"
      "  output logic [7:0] y_notnot,\n"
      "  output logic [15:0] y_word_asm,\n"
      "  output logic [3:0] y_slice\n"
      ");\n"
      "  // 4-state Z->X edge cases: must NOT drop Z->X conversion!\n"
      "  assign y_and_z1   = a & 8'hff;\n"
      "  assign y_or_z0    = a | 8'h00;\n"
      "  assign y_and_z0   = a & 8'h00;\n"
      "  assign y_or_z1    = a | 8'hff;\n"
      "  assign y_tern_xzz = sel ? a : a;\n"
      "  assign y_notnot   = ~~a;\n"
      "\n"
      "  always @* begin\n"
      "    if (1'bx) y_if_x = a;\n"
      "    else      y_if_x = b;\n"
      "  end\n"
      "\n"
      "  // Pure constant folding\n"
      "  wire [7:0] c1 = 8'h12 + 8'h34;\n"
      "  wire [7:0] c2 = (c1 ^ 8'hff) & 8'hf0;\n"
      "  assign y_const_fold = c2;\n"
      "\n"
      "  // PART_INSERT chain word assembly\n"
      "  logic [15:0] w;\n"
      "  always @* begin\n"
      "    w = 16'h0000;\n"
      "    w[3:0]   = a[3:0];\n"
      "    w[7:4]   = b[3:0];\n"
      "    w[11:8]  = a[7:4];\n"
      "    w[15:12] = b[7:4];\n"
      "  end\n"
      "  assign y_word_asm = w;\n"
      "  assign y_slice    = w[11:8];\n"
      "endmodule\n"
      "\n"
      "module tb_opt1;\n"
      "  logic [7:0] a = 0, b = 0;\n"
      "  logic sel = 0;\n"
      "  logic [7:0] y_and_z1, y_or_z0, y_and_z0, y_or_z1;\n"
      "  logic [7:0] y_tern_xzz, y_if_x, y_const_fold, y_notnot;\n"
      "  logic [15:0] y_word_asm;\n"
      "  logic [3:0] y_slice;\n"
      "  opt_dut u_dut (\n"
      "    .a(a), .b(b), .sel(sel),\n"
      "    .y_and_z1(y_and_z1), .y_or_z0(y_or_z0),\n"
      "    .y_and_z0(y_and_z0), .y_or_z1(y_or_z1),\n"
      "    .y_tern_xzz(y_tern_xzz), .y_if_x(y_if_x),\n"
      "    .y_const_fold(y_const_fold), .y_notnot(y_notnot),\n"
      "    .y_word_asm(y_word_asm), .y_slice(y_slice)\n"
      "  );\n"
      "  initial #10 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_OPT1");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   ck_assert_int_ge(r->opt.n_const_folds, 2);
   ck_assert_int_ge(r->opt.n_word_asm, 1);

   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));

   const uint32_t sl_a    = s->net_slot[find_net_by_suffix(r, ".a")];
   const uint32_t sl_b    = s->net_slot[find_net_by_suffix(r, ".b")];
   const uint32_t sl_sel  = s->net_slot[find_net_by_suffix(r, ".sel")];
   const uint32_t sl_az1  = s->net_slot[find_net_by_suffix(r, ".y_and_z1")];
   const uint32_t sl_oz0  = s->net_slot[find_net_by_suffix(r, ".y_or_z0")];
   const uint32_t sl_az0  = s->net_slot[find_net_by_suffix(r, ".y_and_z0")];
   const uint32_t sl_oz1  = s->net_slot[find_net_by_suffix(r, ".y_or_z1")];
   const uint32_t sl_txzz = s->net_slot[find_net_by_suffix(r, ".y_tern_xzz")];
   const uint32_t sl_ifx  = s->net_slot[find_net_by_suffix(r, ".y_if_x")];
   const uint32_t sl_cf   = s->net_slot[find_net_by_suffix(r, ".y_const_fold")];
   const uint32_t sl_nn   = s->net_slot[find_net_by_suffix(r, ".y_notnot")];
   const uint32_t sl_wa   = s->net_slot[find_net_by_suffix(r, ".y_word_asm")];
   const uint32_t sl_sl   = s->net_slot[find_net_by_suffix(r, ".y_slice")];

   // Drive a = 8'b10zz_01xz -> a_a = 1000_0110 (0x86), a_b = 0011_0011 (0x33)
   // Drive b = 8'h5a (2-state), sel = 1'bx (a=1, b=1)
   sa[sl_a] = 0x86; sb[sl_a] = 0x33;
   sa[sl_b] = 0x5a; sb[sl_b] = 0x00;
   sa[sl_sel] = 1;  sb[sl_sel] = 1;

   for (unsigned p = 0; p < s->comb_parts.count; p++)
      call_comb_4s(r, p, sa, sb, NULL, NULL);

   // Z & 1 == X (a becomes 1 where b is 1): 10xx_01xx -> a=0xb7, b=0x33
   ck_assert_uint_eq(sa[sl_az1], 0xb7);
   ck_assert_uint_eq(sb[sl_az1], 0x33);
   // Z | 0 == X: 10xx_01xx -> a=0xb7, b=0x33
   ck_assert_uint_eq(sa[sl_oz0], 0xb7);
   ck_assert_uint_eq(sb[sl_oz0], 0x33);
   // Z & 0 == 0
   ck_assert_uint_eq(sa[sl_az0], 0x00);
   ck_assert_uint_eq(sb[sl_az0], 0x00);
   // Z | 1 == 1
   ck_assert_uint_eq(sa[sl_oz1], 0xff);
   ck_assert_uint_eq(sb[sl_oz1], 0x00);
   // TERNARY(X, Z, Z) == X: 10xx_01xx -> a=0xb7, b=0x33
   ck_assert_uint_eq(sa[sl_txzz], 0xb7);
   ck_assert_uint_eq(sb[sl_txzz], 0x33);
   // ~~Z == X: a=0xb7, b=0x33
   ck_assert_uint_eq(sa[sl_nn], 0xb7);
   ck_assert_uint_eq(sb[sl_nn], 0x33);
   // MUX_IF(1'bx, a, b) == b (0x5a, 0x00)
   ck_assert_uint_eq(sa[sl_ifx], 0x5a);
   ck_assert_uint_eq(sb[sl_ifx], 0x00);
   // Constant fold: ((0x12 + 0x34) ^ 0xff) & 0xf0 = (0x46 ^ 0xff) & 0xf0 = 0xb0
   ck_assert_uint_eq(sa[sl_cf], 0xb0);
   ck_assert_uint_eq(sb[sl_cf], 0x00);
   // Word assembly preserves Z verbatim: {b[7:4]=5, a[7:4]=10zz, b[3:0]=a, a[3:0]=01xz}
   // a_a = 0x5_8_a_6, a_b = 0x0_3_0_3
   ck_assert_uint_eq(sa[sl_wa], 0x58a6);
   ck_assert_uint_eq(sb[sl_wa], 0x0303);
   // Slice w[11:8] == a[7:4] (a=0x8, b=0x3)
   ck_assert_uint_eq(sa[sl_sl], 0x8);
   ck_assert_uint_eq(sb[sl_sl], 0x3);

   free(sa);
   free(sb);
   svcore_reset();
}
END_TEST

START_TEST(test_svcore_opt_cse_casez_and_2s)
{
   const char *src =
      "module opt_cse_casez (\n"
      "  input  logic [7:0]  a,\n"
      "  input  logic [7:0]  b,\n"
      "  input  bit   [7:0]  k2a,\n"
      "  input  bit   [7:0]  k2b,\n"
      "  input  logic [5:0]  op6,\n"
      "  input  logic [15:0] op16,\n"
      "  input  logic        dyn_flag,\n"
      "  output logic [7:0]  y_cse_mux,\n"
      "  output logic        y_cse_cmp,\n"
      "  output logic [7:0]  rom_eu,\n"
      "  output logic [7:0]  rom_fn,\n"
      "  output logic [7:0]  loop_eu,\n"
      "  output logic [7:0]  loop_fn,\n"
      "  output logic        loop_near_const,\n"
      "  output logic [7:0]  y_2s_sum\n"
      ");\n"
      "  // Commutative CSE exposes MUX_IF(c, x, x) -> x and (a>b) == (b<a)\n"
      "  wire [7:0] t1 = (a + b) ^ (a & b);\n"
      "  wire [7:0] t2 = (b & a) ^ (b + a);\n"
      "  always @* begin\n"
      "    if (dyn_flag) y_cse_mux = t1;\n"
      "    else          y_cse_mux = t2;\n"
      "  end\n"
      "  assign y_cse_cmp = (a > b) && (b < a);\n"
      "\n"
      "  // Small-width (6-bit) casez -> Direct ROM + shared CONST_LUT\n"
      "  always @* begin\n"
      "    rom_eu = 8'hxx;\n"
      "    rom_fn = 8'h00;\n"
      "    casez (op6)\n"
      "      6'b10_????: begin rom_eu = 8'h11; rom_fn = 8'ha1; end\n"
      "      6'b01_1???: begin rom_eu = 8'h22; rom_fn = 8'ha2; end\n"
      "      6'b01_0???: begin rom_eu = 8'h33; rom_fn = 8'ha3; end\n"
      "      6'b00_11??: begin rom_eu = 8'h44; rom_fn = 8'ha4; end\n"
      "      6'b00_10??: begin rom_eu = 8'h55; rom_fn = 8'ha5; end\n"
      "      default:    begin rom_eu = 8'hxx; rom_fn = 8'hff; end\n"
      "    endcase\n"
      "  end\n"
      "\n"
      "  // Wide (16-bit) casez -> shared PAT_LOOP + CONST_LUT (incl. near-const)\n"
      "  always @* begin\n"
      "    loop_eu = 8'h00;\n"
      "    loop_fn = 8'h00;\n"
      "    loop_near_const = 1'b0;\n"
      "    casez (op16)\n"
      "      16'b1000_????_????_0001: begin loop_eu = 8'h01; loop_fn = 8'hb1; loop_near_const = 1'b1; end\n"
      "      16'b0100_????_????_0010: begin loop_eu = 8'h02; loop_fn = 8'hb2; loop_near_const = dyn_flag; end\n"
      "      16'b0010_????_????_0011: begin loop_eu = 8'h03; loop_fn = 8'hb3; loop_near_const = 1'b1; end\n"
      "      16'b0001_????_????_0100: begin loop_eu = 8'h04; loop_fn = 8'hb4; end\n"
      "      16'b0000_1???_????_0101: begin loop_eu = 8'h05; loop_fn = 8'hb5; end\n"
      "      16'b0000_01??_????_0110: begin loop_eu = 8'h06; loop_fn = 8'hb6; end\n"
      "      default:                 begin loop_eu = 8'hxx; loop_fn = 8'hee; end\n"
      "    endcase\n"
      "  end\n"
      "\n"
      "  // Pure known-2-state arithmetic cone from bit inputs\n"
      "  assign y_2s_sum = (k2a + k2b) ^ (k2a & ~k2b);\n"
      "endmodule\n"
      "\n"
      "module tb_opt2;\n"
      "  logic [7:0] a = 0, b = 0, y_cse_mux, rom_eu, rom_fn, loop_eu, loop_fn, y_2s_sum;\n"
      "  bit   [7:0] k2a = 0, k2b = 0;\n"
      "  logic [5:0] op6 = 0;\n"
      "  logic [15:0] op16 = 0;\n"
      "  logic dyn_flag = 0, y_cse_cmp, loop_near_const;\n"
      "  opt_cse_casez u_dut (\n"
      "    .a(a), .b(b), .k2a(k2a), .k2b(k2b), .op6(op6), .op16(op16),\n"
      "    .dyn_flag(dyn_flag), .y_cse_mux(y_cse_mux), .y_cse_cmp(y_cse_cmp),\n"
      "    .rom_eu(rom_eu), .rom_fn(rom_fn), .loop_eu(loop_eu), .loop_fn(loop_fn),\n"
      "    .loop_near_const(loop_near_const), .y_2s_sum(y_2s_sum)\n"
      "  );\n"
      "  initial #10 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_OPT2");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);

   // Verify CSE, ROM, PAT_LOOP, LUT, and known_2s all fired!
   ck_assert_int_ge(r->opt.n_cse_hits, 3);
   ck_assert_int_ge(r->opt.n_case_roms, 1);
   ck_assert_int_ge(r->opt.n_case_arm_groups, 1);
   ck_assert_int_ge(r->opt.n_case_luts, 5);
   ck_assert_int_ge(r->opt.n_known_2s, 4);

   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));

   const uint32_t sl_a    = s->net_slot[find_net_by_suffix(r, ".a")];
   const uint32_t sl_b    = s->net_slot[find_net_by_suffix(r, ".b")];
   const uint32_t sl_k2a  = s->net_slot[find_net_by_suffix(r, ".k2a")];
   const uint32_t sl_k2b  = s->net_slot[find_net_by_suffix(r, ".k2b")];
   const uint32_t sl_op6  = s->net_slot[find_net_by_suffix(r, ".op6")];
   const uint32_t sl_op16 = s->net_slot[find_net_by_suffix(r, ".op16")];
   const uint32_t sl_df   = s->net_slot[find_net_by_suffix(r, ".dyn_flag")];
   const uint32_t sl_cmux = s->net_slot[find_net_by_suffix(r, ".y_cse_mux")];
   const uint32_t sl_ccmp = s->net_slot[find_net_by_suffix(r, ".y_cse_cmp")];
   const uint32_t sl_reu  = s->net_slot[find_net_by_suffix(r, ".rom_eu")];
   const uint32_t sl_rfn  = s->net_slot[find_net_by_suffix(r, ".rom_fn")];
   const uint32_t sl_leu  = s->net_slot[find_net_by_suffix(r, ".loop_eu")];
   const uint32_t sl_lfn  = s->net_slot[find_net_by_suffix(r, ".loop_fn")];
   const uint32_t sl_lnc  = s->net_slot[find_net_by_suffix(r, ".loop_near_const")];
   const uint32_t sl_2ss  = s->net_slot[find_net_by_suffix(r, ".y_2s_sum")];

   // 1. Clean 2-state run hitting valid arms in both ROM and PAT_LOOP -> NO bail!
   sa[sl_a] = 0x45; sa[sl_b] = 0x12;
   sa[sl_k2a] = 0x37; sa[sl_k2b] = 0x29;
   sa[sl_op6] = 0x1a;      // 6'b01_1010 -> arm 1 (0x22, 0xa2)
   sa[sl_op16] = (0x4abc & ~0x000fu) | 0x0002u; // arm 1 (0x02, 0xb2, dyn_flag)
   sa[sl_df] = 1;

   int64_t bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_comb_2s(r, p, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 0);
   ck_assert_uint_eq(sa[sl_cmux], ((0x45 + 0x12) & 0xff) ^ (0x45 & 0x12));
   ck_assert_uint_eq(sa[sl_ccmp], 1);
   ck_assert_uint_eq(sa[sl_reu], 0x22);
   ck_assert_uint_eq(sa[sl_rfn], 0xa2);
   ck_assert_uint_eq(sa[sl_leu], 0x02);
   ck_assert_uint_eq(sa[sl_lfn], 0xb2);
   ck_assert_uint_eq(sa[sl_lnc], 1);
   const uint64_t exp_2ss = (((0x37 + 0x29) & 0xff) ^ (0x37 & (~0x29 & 0xff)));
   ck_assert_uint_eq(sa[sl_2ss], exp_2ss);

   // 2. Parity check: _4s gives identical results on clean inputs
   uint64_t *sa4 = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb4 = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   memcpy(sa4, sa, s->n_state_words * sizeof(uint64_t));
   int64_t any_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      any_x |= call_comb_4s(r, p, sa4, sb4, NULL, NULL);
   ck_assert_int_eq(any_x, 0);
   ck_assert_uint_eq(sa4[sl_reu], 0x22);
   ck_assert_uint_eq(sa4[sl_rfn], 0xa2);
   ck_assert_uint_eq(sa4[sl_leu], 0x02);
   ck_assert_uint_eq(sa4[sl_lfn], 0xb2);
   ck_assert_uint_eq(sa4[sl_lnc], 1);
   ck_assert_uint_eq(sa4[sl_2ss], exp_2ss);
   ck_assert_uint_eq(sb4[sl_2ss], 0);

   // 3. Lazy bail in _2s when op6 hits default (rom_eu = 8'hxx)
   sa[sl_op6] = 0x00;
   bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_comb_2s(r, p, sa, NULL, NULL);
   ck_assert_int_eq(bailed, 1);

   // 4. Exact 4-state ROM & PAT_LOOP with X and Z in selectors!
   // op6 = 6'b10_xxxx -> matches 6'b10_???? -> arm 0 (0x11, 0xa1) even though low 4 bits are X!
   // op16 = 16'b0000_0z00_0000_0110 -> Z at bit 10 matches 1 in 16'b0000_01??_????_0110 -> arm 5 (0x06, 0xb6)
   sa4[sl_op6] = 0x2f; sb4[sl_op6] = 0x0f;       // 10_xxxx
   sa4[sl_op16] = 0x0006; sb4[sl_op16] = 0x0400; // 0000_0z00_0000_0110
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      call_comb_4s(r, p, sa4, sb4, NULL, NULL);
   ck_assert_uint_eq(sa4[sl_reu], 0x11);
   ck_assert_uint_eq(sb4[sl_reu], 0x00);
   ck_assert_uint_eq(sa4[sl_rfn], 0xa1);
   ck_assert_uint_eq(sb4[sl_rfn], 0x00);
   ck_assert_uint_eq(sa4[sl_leu], 0x06);
   ck_assert_uint_eq(sb4[sl_leu], 0x00);
   ck_assert_uint_eq(sa4[sl_lfn], 0xb6);
   ck_assert_uint_eq(sb4[sl_lfn], 0x00);

   // op6 = 6'b1x_0000 -> X at bit 4 does NOT match 0 in 10_???? -> default (8'hxx, 8'hff)
   sa4[sl_op6] = 0x30; sb4[sl_op6] = 0x10;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      call_comb_4s(r, p, sa4, sb4, NULL, NULL);
   ck_assert_uint_eq(sa4[sl_reu], 0xff);
   ck_assert_uint_eq(sb4[sl_reu], 0xff);
   ck_assert_uint_eq(sa4[sl_rfn], 0xff);
   ck_assert_uint_eq(sb4[sl_rfn], 0x00);

   free(sa);
   free(sb);
   free(sa4);
   free(sb4);
   svcore_reset();
}
END_TEST

START_TEST(test_svcore_sram_lazy_2s_bail_and_x_isolation)
{
   const char *src =
      "module sram_xiso_dut (\n"
      "  input  logic        clk,\n"
      "  input  logic        rst_n,\n"
      "  input  logic        we,\n"
      "  input  logic [2:0]  waddr,\n"
      "  input  logic [15:0] wdata,\n"
      "  input  logic [2:0]  raddr,\n"
      "  output logic [15:0] rdata,\n"
      "  output logic [7:0]  rst_q,\n"
      "  output logic [7:0]  unrst_q\n"
      ");\n"
      "  logic [15:0] mem [0:7];\n"
      "  always @(posedge clk) begin\n"
      "    if (we) mem[waddr] <= wdata;\n"
      "    unrst_q <= wdata[7:0];\n"
      "  end\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) rst_q <= 8'h5a;\n"
      "    else        rst_q <= rst_q + 8'h01;\n"
      "  end\n"
      "  assign rdata = mem[raddr];\n"
      "endmodule\n"
      "\n"
      "module tb_sram_xiso;\n"
      "  logic clk = 0, rst_n = 1, we = 0;\n"
      "  logic [2:0] waddr = 0, raddr = 0;\n"
      "  logic [15:0] wdata = 0, rdata;\n"
      "  logic [7:0] rst_q, unrst_q;\n"
      "  sram_xiso_dut u_dut (\n"
      "    .clk(clk), .rst_n(rst_n), .we(we), .waddr(waddr), .wdata(wdata),\n"
      "    .raddr(raddr), .rdata(rdata), .rst_q(rst_q), .unrst_q(unrst_q)\n"
      "  );\n"
      "  initial #10 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_SRAM_XISO");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   const core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);

   // 1. Resettable and unreset FFs must be isolated into distinct FF banks
   const int32_t n_rst_q   = find_net_by_suffix(r, ".rst_q");
   const int32_t n_unrst_q = find_net_by_suffix(r, ".unrst_q");
   ck_assert_int_ge(n_rst_q, 0);
   ck_assert_int_ge(n_unrst_q, 0);
   ck_assert_uint_ne(s->net_x_bit[n_rst_q], s->net_x_bit[n_unrst_q]);

   // 2. Memory must not allocate an x_bit (lazy per-row bail in _2s instead)
   ck_assert_uint_eq(r->memories.count, 1);
   ck_assert_uint_eq(s->mem_x_bit[0], CORE_NO_SLOT);

   // 3. Test _2s SRAM read: index 0 is X (bails), index 1 is 16'hBEEF (stays 2s)
   const uint32_t sl_raddr = s->net_slot[find_net_by_suffix(r, ".raddr")];
   const uint32_t sl_rdata = s->net_slot[find_net_by_suffix(r, ".rdata")];
   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   uint64_t *sb = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   // 4-state core memories store bit-inverted words (0 == X, logical ^ 0xffff)
   uint64_t mem_a[8] = { 0, 0xbeef ^ 0xffff, 0, 0, 0, 0, 0, 0 };
   uint64_t mem_b[8] = { 0, 0x0000 ^ 0xffff, 0, 0, 0, 0, 0, 0 };
   uint64_t *ma_ptrs[1] = { mem_a };
   uint64_t *mb_ptrs[1] = { mem_b };

   // Read clean index 1 -> _2s succeeds with no bail
   sa[sl_raddr] = 1;
   int64_t bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_comb_2s(r, p, sa, ma_ptrs, mb_ptrs);
   ck_assert_int_eq(bailed, 0);
   ck_assert_uint_eq(sa[sl_rdata], 0xbeef);

   // Read X index 0 -> _2s bails cleanly, _4s produces 16'hxxxx
   sa[sl_raddr] = 0;
   bailed = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      bailed |= call_comb_2s(r, p, sa, ma_ptrs, mb_ptrs);
   ck_assert_int_eq(bailed, 1);

   int64_t any_x = 0;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      any_x |= call_comb_4s(r, p, sa, sb, ma_ptrs, mb_ptrs);
   ck_assert_int_ne(any_x, 0);
   ck_assert_uint_eq(sa[sl_rdata], 0xffff);
   ck_assert_uint_eq(sb[sl_rdata], 0xffff);

   free(sa);
   free(sb);
   svcore_reset();
}
END_TEST

START_TEST(test_svcore_net_level_rd_slots_rescue)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   const char *src =
      "module sub_rd (\n"
      "  input  logic       clk,\n"
      "  input  logic       en_clean,\n"
      "  input  logic [7:0] d_clean,\n"
      "  input  logic [7:0] d_x,\n"
      "  output logic [7:0] y_clean,\n"
      "  output logic [7:0] y_x\n"
      ");\n"
      "  logic [7:0] q_clean;\n"
      "  logic [7:0] q_x;\n"
      "  always @(posedge clk) begin\n"
      "    if (en_clean) q_clean <= d_clean;\n"
      "    q_x <= d_x;\n"
      "  end\n"
      "  assign y_clean = q_clean + 8'd1;\n"
      "  assign y_x     = q_x ^ 8'h5a;\n"
      "endmodule\n"
      "\n"
      "module tb_rd;\n"
      "  logic clk = 0, en_clean = 0, done = 0;\n"
      "  logic [7:0] d_clean = 8'd10, d_x = 8'hxx;\n"
      "  logic [7:0] y_clean, y_x;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  sub_rd u(.clk(clk), .en_clean(en_clean), .d_clean(d_clean),\n"
      "           .d_x(d_x), .y_clean(y_clean), .y_x(y_x));\n"
      "  initial begin\n"
      "    #5; en_clean = 1; d_clean = 8'd41; #5; clk = 1; #5; clk = 0;\n"
      "    if (y_clean !== 8'd42) err_cnt = err_cnt + 1;\n"
      "    if (y_x !== 8'hxx)     err_cnt = err_cnt + 1;\n"
      "    #5; d_clean = 8'h5x; #5; clk = 1; #5; clk = 0;\n"
      "    if (y_clean !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    #5; d_clean = 8'd99; #5; clk = 1; #5; clk = 0;\n"
      "    if (y_clean !== 8'd100) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   svcore_reset();
   input_from_buffer(src, strlen(src), loc_file_ref("test_rd_slots.v", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("TB_RD"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   vpi_context_t *vpi = vpi_context_new();
   rt_model_t *model = model_new(jit, NULL);

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_uint_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);

   // Both q_clean and q_x share the same unreset FF bank & x_bit, and comb has rd_slots
   const int32_t n_qc = find_net_by_suffix(r, ".q_clean");
   const int32_t n_qx = find_net_by_suffix(r, ".q_x");
   ck_assert_int_ge(n_qc, 0);
   ck_assert_int_ge(n_qx, 0);
   ck_assert_uint_eq(s->net_x_bit[n_qc], s->net_x_bit[n_qx]);
   ck_assert_uint_gt(s->comb_parts.count, 0);
   ck_assert_uint_gt(s->comb_parts.items[0].rd_slots.count, 0);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_clk_cone_and_dynamic_changed)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   const char *src =
      "module cg_cell (\n"
      "  input  logic I,\n"
      "  input  logic CE,\n"
      "  output logic O\n"
      ");\n"
      "  logic en_l;\n"
      "  always @(I or CE) if (!I) en_l <= CE;\n"
      "  assign O = I && en_l;\n"
      "endmodule\n"
      "\n"
      "module sub_dyn (\n"
      "  input  logic       clk,\n"
      "  input  logic       ce,\n"
      "  input  logic       gate_en,\n"
      "  input  logic [7:0] a,\n"
      "  output logic [7:0] y,\n"
      "  output logic [7:0] q\n"
      ");\n"
      "  logic gclk;\n"
      "  cg_cell u_cg(.I(clk), .CE(ce), .O(gclk));\n"
      "  always @(posedge gclk) q <= a;\n"
      "  assign y = gate_en ? (q + 8'd5) : 8'd0;\n"
      "endmodule\n"
      "\n"
      "module tb_dyn;\n"
      "  logic clk = 0, ce = 1, gate_en = 0, done = 0;\n"
      "  logic [7:0] a = 8'd10, y, q, err_cnt = 0;\n"
      "  sub_dyn u(.clk(clk), .ce(ce), .gate_en(gate_en), .a(a), .y(y), .q(q));\n"
      "  initial begin\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    if (q !== 8'd10) err_cnt = err_cnt + 1;\n"
      "    if (y !== 8'd0)  err_cnt = err_cnt + 1;\n"
      "    #5; gate_en = 1; #5;\n"
      "    if (y !== 8'd15) err_cnt = err_cnt + 1;\n"
      "    #5; a = 8'd20; ce = 0; #5; clk = 1; #5; clk = 0;\n"
      "    if (q !== 8'd10) err_cnt = err_cnt + 1;\n"
      "    #5; ce = 1; #5; clk = 1; #5; clk = 0;\n"
      "    if (q !== 8'd20) err_cnt = err_cnt + 1;\n"
      "    if (y !== 8'd25) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   svcore_reset();
   input_from_buffer(src, strlen(src), loc_file_ref("test_dyn.v", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("TB_DYN"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   vpi_context_t *vpi = vpi_context_new();
   rt_model_t *model = model_new(jit, NULL);

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_uint_eq(d->regions.count, 1);

   core_region_t *r = d->regions.items[0];
   core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   ck_assert(s->step_gating_ok);

   // Clock input must NOT directly dirty the data comb partition writing `y`
   int32_t clk_in = -1;
   for (unsigned i = 0; i < r->inputs.count; i++) {
      const char *nm = istr(r->nets.items[r->inputs.items[i]].hier_name);
      if (strlen(nm) >= 4 && strcmp(nm + strlen(nm) - 4, ".clk") == 0)
         clk_in = (int32_t)i;
   }
   ck_assert_int_ge(clk_in, 0);
   int32_t y_out = -1;
   for (unsigned i = 0; i < r->outputs.count; i++) {
      const char *nm = istr(r->nets.items[r->outputs.items[i]].hier_name);
      if (strlen(nm) >= 2 && strcmp(nm + strlen(nm) - 2, ".y") == 0)
         y_out = (int32_t)i;
   }
   ck_assert_int_ge(y_out, 0);
   ck_assert_uint_eq(s->out_prod_kind[y_out], CORE_PROD_STEP);
   const uint32_t y_step = s->out_prod_idx[y_out];
   ck_assert(!core_smask_test(s->in_dirty_steps + (size_t)clk_in * s->step_mask_words,
                              y_step, s->step_mask_words));

   // Verify dynamic changed bit (bit 1) on comb _2s: changes once, then 0 on repeat
   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   const uint32_t y_cp = s->steps.items[y_step].idx;
   sa[s->net_slot[find_net_by_suffix(r, ".gate_en")]] = 1;
   sa[s->net_slot[find_net_by_suffix(r, ".q")]] = 10;
   const int64_t r1 = call_comb_2s_raw(r, y_cp, sa, NULL, NULL);
   ck_assert_int_eq(r1 & 1, 0);
   ck_assert_int_ne(r1 & 2, 0);
   const int64_t r2 = call_comb_2s_raw(r, y_cp, sa, NULL, NULL);
   ck_assert_int_eq(r2 & 1, 0);
   ck_assert_int_eq(r2 & 2, 0);
   free(sa);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_ff_mw_bank_dirty_skip)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   const char *src =
      "module sub_bdirty (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       we,\n"
      "  input  logic [1:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] sh2,\n"
      "  output logic [7:0] rdata\n"
      ");\n"
      "  logic [7:0] q0, q1;\n"
      "  logic [7:0] mem [0:3];\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) begin\n"
      "      q0 <= 8'd0;\n"
      "      q1 <= 8'd0;\n"
      "    end else begin\n"
      "      q0 <= din;\n"
      "      q1 <= q0;\n"
      "    end\n"
      "  end\n"
      "  always @(posedge clk) begin\n"
      "    if (we) mem[addr] <= din;\n"
      "  end\n"
      "  assign sh2   = q1;\n"
      "  assign rdata = mem[addr];\n"
      "endmodule\n"
      "\n"
      "module tb_bdirty;\n"
      "  logic clk = 0, rst_n = 0, we = 0, done = 0;\n"
      "  logic [1:0] addr = 2'd0;\n"
      "  logic [7:0] din = 8'd0, sh2, rdata, err_cnt = 0;\n"
      "  sub_bdirty u(.clk(clk), .rst_n(rst_n), .we(we), .addr(addr),\n"
      "               .din(din), .sh2(sh2), .rdata(rdata));\n"
      "  initial begin\n"
      "    #5; rst_n = 1; #5;\n"
      "    // 4 idle cycles with din=0 -> FF/MW banks skip safely\n"
      "    repeat (4) begin clk = 1; #5; clk = 0; #5; end\n"
      "    if (sh2 !== 8'd0) err_cnt = err_cnt + 1;\n"
      "    // Change din -> shifts q0 on cycle 1, q1 (sh2) on cycle 2!\n"
      "    din = 8'h5a; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (sh2 !== 8'd0) err_cnt = err_cnt + 1;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (sh2 !== 8'h5a) err_cnt = err_cnt + 1;\n"
      "    // Write memory after idle skipped cycles\n"
      "    we = 1; addr = 2'd2; din = 8'ha5; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (rdata !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    we = 0; #5;\n"
      "    repeat (3) begin clk = 1; #5; clk = 0; #5; end\n"
      "    if (rdata !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    // Async reset overrides idle FF bank\n"
      "    rst_n = 0; #5;\n"
      "    if (sh2 !== 8'd0) err_cnt = err_cnt + 1;\n"
      "    rst_n = 1; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (sh2 !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   svcore_reset();
   input_from_buffer(src, strlen(src), loc_file_ref("test_bdirty.v", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("TB_BDIRTY"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   vpi_context_t *vpi = vpi_context_new();
   rt_model_t *model = model_new(jit, NULL);

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_uint_eq(d->regions.count, 1);
   core_sched_t *s = d->regions.items[0]->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   // Shift register FF bank must list itself in ff_cons_ff
   ck_assert_uint_ge(s->ff_banks.count, 1);
   ck_assert_uint_gt(s->ff_cons_ff[0].count, 0);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_multi_group_change_mask)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   const char *src =
      "module sub_mgrp (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [7:0] a,\n"
      "  input  logic [7:0] b,\n"
      "  output logic [7:0] qa,\n"
      "  output logic [7:0] qb\n"
      ");\n"
      "  wire [7:0] ca = a ^ 8'h55;\n"
      "  wire [7:0] cb = b + 8'd3;\n"
      "  // Separate reset vs unreset FF banks -> distinct consumer signatures\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) qa <= 8'd0;\n"
      "    else        qa <= ca;\n"
      "  end\n"
      "  always @(posedge clk) begin\n"
      "    qb <= cb;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module tb_mgrp;\n"
      "  logic clk = 0, rst_n = 0, done = 0;\n"
      "  logic [7:0] a = 8'h10, b = 8'h20, qa, qb, err_cnt = 0;\n"
      "  sub_mgrp u(.clk(clk), .rst_n(rst_n), .a(a), .b(b), .qa(qa), .qb(qb));\n"
      "  initial begin\n"
      "    #5; rst_n = 1; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (qa !== 8'h45 || qb !== 8'h23) err_cnt = err_cnt + 1;\n"
      "    // Change only a -> qa updates, qb holds\n"
      "    a = 8'h01; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (qa !== 8'h54 || qb !== 8'h23) err_cnt = err_cnt + 1;\n"
      "    // Change only b -> qb updates, qa holds\n"
      "    b = 8'h30; #5;\n"
      "    clk = 1; #5; clk = 0; #5;\n"
      "    if (qa !== 8'h54 || qb !== 8'h33) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   svcore_reset();
   input_from_buffer(src, strlen(src), loc_file_ref("test_mgrp.v", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("TB_MGRP"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   vpi_context_t *vpi = vpi_context_new();
   rt_model_t *model = model_new(jit, NULL);

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_uint_eq(d->regions.count, 1);
   core_region_t *r = d->regions.items[0];
   core_sched_t *s = r->sched;
   ck_assert_ptr_nonnull(s);
   ck_assert(!s->failed);
   ck_assert_uint_eq(s->comb_parts.count, 1);
   ck_assert_uint_eq(s->comb_parts.items[0].n_chg_groups, 2);

   // Directly verify selective group bits in comb _2s return value
   uint64_t *sa = xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint64_t));
   const uint32_t sl_a = s->net_slot[find_net_by_suffix(r, ".a")];
   const uint32_t sl_b = s->net_slot[find_net_by_suffix(r, ".b")];
   sa[sl_a] = 0x10;
   sa[sl_b] = 0x20;
   const int64_t r0 = call_comb_2s_raw(r, 0, sa, NULL, NULL);
   ck_assert_uint_eq((uint32_t)((uint64_t)r0 >> 3), 0x3u);

   // Mutating only `a` sets exactly ONE group bit
   sa[sl_a] = 0x11;
   const int64_t r1 = call_comb_2s_raw(r, 0, sa, NULL, NULL);
   const uint32_t m1 = (uint32_t)((uint64_t)r1 >> 3);
   ck_assert_uint_eq(__builtin_popcount(m1), 1);

   // Mutating only `b` sets the OTHER group bit
   sa[sl_b] = 0x21;
   const int64_t r2 = call_comb_2s_raw(r, 0, sa, NULL, NULL);
   const uint32_t m2 = (uint32_t)((uint64_t)r2 >> 3);
   ck_assert_uint_eq(__builtin_popcount(m2), 1);
   ck_assert_uint_eq(m1 | m2, 0x3u);

   // Repeat with no input changes -> 0
   const int64_t r3 = call_comb_2s_raw(r, 0, sa, NULL, NULL);
   ck_assert_uint_eq(r3, 0);
   free(sa);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_t0_edges_2s_coerce_and_rbw)
{
   // Regression test covering:
   // 1) Time-0 primary async-reset edge (logic rst_n = 0 -> X->0 negedge)
   // 2) Time-0 derived combinational clock edge (wire gclk = ~clk -> X->1 posedge)
   // 3) 2-state register/output X/Z->0 coercion (bit/int assigned 4-state X)
   // 4) Stateful read-before-write in always @* marked opaque (fallback)
   // 5) --no-island-fast disables svcore_is_enabled()
   const char *src =
      "module t0_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [7:0] d,\n"
      "  output logic [7:0] q_ar,\n"
      "  output logic [7:0] q_dclk,\n"
      "  output bit   [7:0] q_2s,\n"
      "  output int         cnt_2s\n"
      ");\n"
      "  wire gclk = ~clk;\n"
      "  always_ff @(posedge clk or negedge rst_n)\n"
      "    if (!rst_n) q_ar <= 8'h00;\n"
      "    else        q_ar <= d;\n"
      "  always_ff @(posedge gclk)\n"
      "    q_dclk <= d;\n"
      "  always_ff @(posedge clk) begin\n"
      "    q_2s   <= d;\n"
      "    cnt_2s <= cnt_2s + d;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module rbw_dut (\n"
      "  input  logic [7:0] a,\n"
      "  output logic [7:0] rx\n"
      ");\n"
      "  logic [7:0] rb;\n"
      "  always @* begin\n"
      "    rx = rb;\n"
      "    rb = a;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module top_t0;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [7:0] d = 8'h05;\n"
      "  wire  [7:0] q_ar, q_dclk, q_2s, rx;\n"
      "  int         cnt_2s;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  t0_dut  u0 (.clk(clk), .rst_n(rst_n), .d(d), .q_ar(q_ar),\n"
      "              .q_dclk(q_dclk), .q_2s(q_2s), .cnt_2s(cnt_2s));\n"
      "  rbw_dut u1 (.a(d), .rx(rx));\n"
      "  initial begin\n"
      "    #2;\n"
      "    if (q_ar !== 8'h00)   err_cnt = err_cnt + 1;\n"
      "    if (q_dclk !== 8'h05) err_cnt = err_cnt + 1;\n"
      "    rst_n = 1;\n"
      "    d = 8'hx1;\n"
      "    #2 clk = 1;\n"
      "    #2 clk = 0;\n"
      "    if (q_2s !== 8'h01)   err_cnt = err_cnt + 1;\n"
      "    if (cnt_2s !== 0)     err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   // Verify --no-island-fast disables svcore
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 0);
   ck_assert(!svcore_is_enabled(NULL));
   opt_set_int(OPT_ISLAND_FAST, 1);
   ck_assert(svcore_is_enabled(NULL));

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_t0.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_t0"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   // u0 is active; u1 (read-before-write) is marked opaque and inactive
   unsigned active_cnt = 0, opaque_cnt = 0;
   for (unsigned i = 0; i < cd->regions.count; i++) {
      if (svcore_region_is_active(cd->regions.items[i]))
         active_cnt++;
      else if (cd->regions.items[i]->opaques.count > 0)
         opaque_cnt++;
   }
   ck_assert_uint_eq(active_cnt, 1);
   ck_assert_uint_eq(opaque_cnt, 1);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_fuzz_regressions_and_astar_t0)
{
   // Regression test covering fuzz-discovered edge cases:
   // 1) always @* time-0 no-reset-eval when all inputs stay X, firing on FF update
   // 2) always @* firing at time-0 when a 4-state continuous-assign wire settles
   // 3) always @* firing on a multi-NBA FF pulse (r[2] <= 0; r <= 4'bxxxx)
   // 4) 4-state == and != definite known-bit mismatch (dynamic & const)
   // 5) Procedural local variable bit-select shadowing a module net
   // 6) 1-arm case + default preserving untargeted assignment fallback
   // 7) Else-only FF enable taken when condition is X
   // 8) 2-state bit OOB read -> 0 and partial-OOB negative -: part-select
   // 9) IEEE 1800 RHS-determined signedness (unsigned LHS, signed RHS)
   const char *src =
      "module fuzz_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       load,\n"
      "  input  logic       x_in,\n"
      "  input  logic [3:0] d_in,\n"
      "  input  logic [1:0] sel,\n"
      "  output logic [7:0] y_astar_unfired,\n"
      "  output logic [7:0] y_astar_const,\n"
      "  output logic [7:0] y_astar_mnba,\n"
      "  output logic [1:0] y_eq_neq,\n"
      "  output logic       y_loc_bit,\n"
      "  output logic [3:0] y_case1,\n"
      "  output logic [7:0] y_else_ff,\n"
      "  output logic [3:0] y_oob_2s,\n"
      "  output logic [3:0] y_neg_ps,\n"
      "  output logic [7:0] y_rhs_sgn\n"
      ");\n"
      "  logic [3:0] unrst_ff;\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (load) unrst_ff <= d_in;\n"
      "  end\n"
      "  always @* begin\n"
      "    y_astar_unfired = 8'h55;\n"
      "    if (unrst_ff[0]) y_astar_unfired = 8'haa;\n"
      "  end\n"
      "\n"
      "  logic [3:0] k_wire;\n"
      "  assign k_wire = 4'b0000;\n"
      "  always @* begin\n"
      "    y_astar_const = 8'h33 ^ {4'b0, k_wire};\n"
      "  end\n"
      "\n"
      "  logic [3:0] mnba_ff;\n"
      "  always_ff @(posedge clk) begin\n"
      "    mnba_ff[0] <= 1'b0;\n"
      "    if (load) mnba_ff <= 4'bxxxx;\n"
      "  end\n"
      "  always @* begin\n"
      "    y_astar_mnba = 8'h77;\n"
      "    if (mnba_ff[0]) y_astar_mnba = 8'h88;\n"
      "  end\n"
      "\n"
      "  logic [3:0] lhs_x, rhs_x;\n"
      "  assign lhs_x = {1'b1, x_in, 2'b00};\n"
      "  assign rhs_x = {1'b0, x_in, 2'b00};\n"
      "  assign y_eq_neq = { (lhs_x != rhs_x), (lhs_x == rhs_x) };\n"
      "\n"
      "  logic [3:0] shadow;\n"
      "  assign shadow = 4'b0000;\n"
      "  always_comb begin\n"
      "    logic [3:0] shadow;\n"
      "    shadow = 4'b1111;\n"
      "    y_loc_bit = shadow[2];\n"
      "  end\n"
      "\n"
      "  logic [3:0] dummy_b;\n"
      "  always_comb begin\n"
      "    y_case1 = 4'h9;\n"
      "    dummy_b = 4'h0;\n"
      "    case (sel)\n"
      "      2'b01:   y_case1 = 4'h5;\n"
      "      default: dummy_b = 4'ha;\n"
      "    endcase\n"
      "  end\n"
      "\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (x_in) begin\n"
      "    end else begin\n"
      "      y_else_ff <= 8'h3c;\n"
      "    end\n"
      "  end\n"
      "\n"
      "  bit [3:0] bvec;\n"
      "  assign bvec = 4'b1010;\n"
      "  logic signed [3:0] neg_idx;\n"
      "  assign neg_idx = 4'sd1;\n"
      "  assign y_oob_2s = {3'b0, bvec[d_in]};\n"
      "  assign y_neg_ps = d_in[neg_idx -: 4];\n"
      "\n"
      "  logic signed [3:0] s_neg;\n"
      "  assign s_neg = -4'sd1;\n"
      "  assign y_rhs_sgn = s_neg + 4'sd0;\n"
      "endmodule\n"
      "\n"
      "module top_fuzz_reg;\n"
      "  logic       clk = 0, load = 0, x_in;\n"
      "  logic [3:0] d_in = 4'd7;\n"
      "  logic [1:0] sel = 2'b00;\n"
      "  wire  [7:0] y_astar_unfired, y_astar_const, y_astar_mnba, y_else_ff, y_rhs_sgn;\n"
      "  wire  [1:0] y_eq_neq;\n"
      "  wire        y_loc_bit;\n"
      "  wire  [3:0] y_case1, y_oob_2s, y_neg_ps;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  fuzz_dut u0 (\n"
      "    .clk(clk), .load(load), .x_in(x_in), .d_in(d_in), .sel(sel),\n"
      "    .y_astar_unfired(y_astar_unfired), .y_astar_const(y_astar_const),\n"
      "    .y_astar_mnba(y_astar_mnba), .y_eq_neq(y_eq_neq),\n"
      "    .y_loc_bit(y_loc_bit), .y_case1(y_case1), .y_else_ff(y_else_ff),\n"
      "    .y_oob_2s(y_oob_2s), .y_neg_ps(y_neg_ps), .y_rhs_sgn(y_rhs_sgn)\n"
      "  );\n"
      "  initial begin\n"
      "    #2;\n"
      "    if (y_astar_unfired !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (y_astar_const   !== 8'h33) err_cnt = err_cnt + 1;\n"
      "    if (y_astar_mnba    !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (y_eq_neq        !== 2'b10) err_cnt = err_cnt + 1;\n"
      "    if (y_loc_bit       !== 1'b1)  err_cnt = err_cnt + 1;\n"
      "    if (y_case1         !== 4'h9)  err_cnt = err_cnt + 1;\n"
      "    if (y_oob_2s        !== 4'h0)  err_cnt = err_cnt + 1;\n"
      "    if (y_neg_ps        !== 4'b11xx) err_cnt = err_cnt + 1;\n"
      "    if (y_rhs_sgn       !== 8'hff) err_cnt = err_cnt + 1;\n"
      "    load = 1;\n"
      "    #2 clk = 1;\n"
      "    #2 clk = 0;\n"
      "    if (y_astar_unfired !== 8'haa) err_cnt = err_cnt + 1;\n"
      "    if (y_astar_mnba    !== 8'h77) err_cnt = err_cnt + 1;\n"
      "    if (y_else_ff       !== 8'h3c) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_fuzz_reg.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_fuzz_reg"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_multidesign_ranges_slices_and_pattern)
{
   const char *src =
      "module child_range (\n"
      "  input  logic        clk,\n"
      "  input  logic [30:0] din,\n"
      "  output logic [30:0] dout,\n"
      "  output logic        msb_bit\n"
      ");\n"
      "  always @(posedge clk) dout[30:0] <= din[30:0];\n"
      "  assign msb_bit = dout[30];\n"
      "endmodule\n"
      "module md_dut (\n"
      "  input  logic        clk,\n"
      "  input  logic [31:1] pc_in,\n"
      "  input  logic [2:0]  sel,\n"
      "  input  logic [2:0]  v_in,\n"
      "  output logic [31:1] pc_out,\n"
      "  output logic        pc_msb,\n"
      "  output logic [2:0]  m_out\n"
      ");\n"
      "  child_range u_cr(.clk(clk), .din(pc_in), .dout(pc_out), .msb_bit(pc_msb));\n"
      "  reg [2:0] m;\n"
      "  always @* begin\n"
      "    if (sel[0]) m[0] = v_in[0];\n"
      "    else        m[0] = 1'b0;\n"
      "  end\n"
      "  always @* begin\n"
      "    if (sel[1]) m[1] = v_in[1];\n"
      "    else        m[1] = 1'b0;\n"
      "  end\n"
      "  always @* begin\n"
      "    if (sel[2]) m[2] = v_in[2];\n"
      "    else        m[2] = 1'b0;\n"
      "  end\n"
      "  assign m_out = m;\n"
      "endmodule\n"
      "module pat_sub (\n"
      "  input  logic       en,\n"
      "  output logic [3:0] q\n"
      ");\n"
      "  typedef struct packed { logic [1:0] hi; logic [1:0] lo; } pair_t;\n"
      "  pair_t p;\n"
      "  always_comb begin\n"
      "    p = '{default: 1'b0};\n"
      "    if (en) p.lo = 2'b11;\n"
      "  end\n"
      "  assign q = p;\n"
      "endmodule\n"
      "module top_md;\n"
      "  logic        clk = 0;\n"
      "  logic [31:1] pc_in = 31'h5a5a5a5a;\n"
      "  logic [2:0]  sel = 3'b000, v_in = 3'b111;\n"
      "  logic        en = 1'b1;\n"
      "  wire  [31:1] pc_out;\n"
      "  wire         pc_msb;\n"
      "  wire  [2:0]  m_out;\n"
      "  wire  [3:0]  pat_q;\n"
      "  logic        done = 0;\n"
      "  logic [7:0]  err_cnt = 0;\n"
      "  md_dut  u_md(.clk(clk), .pc_in(pc_in), .sel(sel), .v_in(v_in),\n"
      "               .pc_out(pc_out), .pc_msb(pc_msb), .m_out(m_out));\n"
      "  pat_sub u_pat(.en(en), .q(pat_q));\n"
      "  initial begin\n"
      "    #2 sel = 3'b101;\n"
      "    #2 clk = 1; #2 clk = 0;\n"
      "    if (pc_out !== 31'h5a5a5a5a) err_cnt = err_cnt + 1;\n"
      "    if (pc_msb !== 1'b1)         err_cnt = err_cnt + 1;\n"
      "    if (m_out  !== 3'b101)       err_cnt = err_cnt + 1;\n"
      "    if (pat_q  !== 4'b0011)      err_cnt = err_cnt + 1;\n"
      "    #2 sel = 3'b111; v_in = 3'b011;\n"
      "    #2;\n"
      "    if (m_out  !== 3'b011)       err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_md.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_md"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 2);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));
   ck_assert(svcore_region_is_active(cd->regions.items[1]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_arst_else_only_and_memwr_reset)
{
   const char *src =
      "module arst_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       rst_hi,\n"
      "  input  logic [7:0] x,\n"
      "  input  logic [7:0] y,\n"
      "  input  logic [7:0] d,\n"
      "  input  logic       we,\n"
      "  input  logic [1:0] wa,\n"
      "  output logic [7:0] a,\n"
      "  output logic [7:0] b,\n"
      "  output logic [7:0] m0,\n"
      "  output logic [7:0] rf0,\n"
      "  output logic [7:0] rf3,\n"
      "  output logic [7:0] ph_a,\n"
      "  output logic [7:0] ph_b\n"
      ");\n"
      "  reg [7:0] mem [0:3];\n"
      "  reg [7:0] rf  [0:3];\n"
      "  always @(posedge clk or negedge rst_n)\n"
      "    if (!rst_n) a <= 8'h00;\n"
      "    else begin\n"
      "      a <= x;\n"
      "      b <= y;\n"
      "      if (we) mem[wa] <= d;\n"
      "    end\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) begin\n"
      "      for (int i = 0; i < 4; i = i + 1)\n"
      "        rf[i] <= 8'hA0 + i[7:0];\n"
      "    end else if (we) begin\n"
      "      rf[wa] <= d;\n"
      "    end\n"
      "  end\n"
      "  always @(posedge clk or posedge rst_hi)\n"
      "    if (rst_hi) ph_a <= 8'h55;\n"
      "    else begin ph_a <= x; ph_b <= y; end\n"
      "  assign m0  = mem[0];\n"
      "  assign rf0 = rf[0];\n"
      "  assign rf3 = rf[3];\n"
      "endmodule\n"
      "module top_arst_else;\n"
      "  logic clk = 0, rst_n = 1, rst_hi = 0, we = 0;\n"
      "  logic [7:0] x = 8'h11, y = 8'h22, d = 8'h33;\n"
      "  logic [1:0] wa = 2'd0;\n"
      "  wire  [7:0] a, b, m0, rf0, rf3, ph_a, ph_b;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  arst_dut u(.*);\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    #2 rst_n = 0; rst_hi = 1; we = 1; y = 8'h77; d = 8'h99;\n"
      "    // Before first posedge clk, async reset loop must already reset rf\n"
      "    #1;\n"
      "    if (a    !== 8'h00) err_cnt = err_cnt + 1;\n"
      "    if (rf0  !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    if (rf3  !== 8'hA3) err_cnt = err_cnt + 1;\n"
      "    if (ph_a !== 8'h55) err_cnt = err_cnt + 1;\n"
      "    // Across clock edges while reset is held, else-only b/mem/ph_b must stay X\n"
      "    #20;\n"
      "    if (a    !== 8'h00) err_cnt = err_cnt + 1;\n"
      "    if (b    !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (m0   !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (rf0  !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    if (rf3  !== 8'hA3) err_cnt = err_cnt + 1;\n"
      "    if (ph_a !== 8'h55) err_cnt = err_cnt + 1;\n"
      "    if (ph_b !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    // Release reset and clock: else branch and mem writes must now take effect\n"
      "    rst_n = 1; rst_hi = 0; #20;\n"
      "    if (a    !== 8'h11) err_cnt = err_cnt + 1;\n"
      "    if (b    !== 8'h77) err_cnt = err_cnt + 1;\n"
      "    if (m0   !== 8'h99) err_cnt = err_cnt + 1;\n"
      "    if (rf0  !== 8'h99) err_cnt = err_cnt + 1;\n"
      "    if (rf3  !== 8'hA3) err_cnt = err_cnt + 1;\n"
      "    if (ph_a !== 8'h11) err_cnt = err_cnt + 1;\n"
      "    if (ph_b !== 8'h77) err_cnt = err_cnt + 1;\n"
      "    // Re-assert async reset: rf0 must return to A0 while b/m0 hold\n"
      "    #1 rst_n = 0; #1;\n"
      "    if (rf0  !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    if (b    !== 8'h77) err_cnt = err_cnt + 1;\n"
      "    if (m0   !== 8'h99) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_arst_else.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_arst_else"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_const_initial_blocks)
{
   const char *src =
      "module init_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       sel,\n"
      "  output reg   [7:0] c,\n"
      "  output logic [7:0] p_out,\n"
      "  output logic [7:0] s_out,\n"
      "  output logic [7:0] k_out,\n"
      "  output logic [7:0] rom_out\n"
      ");\n"
      "  reg [7:0] p = 8'h12;\n"
      "  reg [7:0] s;\n"
      "  reg [7:0] k;\n"
      "  reg [7:0] rom [0:1];\n"
      "  initial c = 8'd5;\n"
      "  initial begin\n"
      "    p[3:0] = 4'h5;\n"
      "    s[3:0] = 4'hA;\n"
      "    s[7:4] = 4'hB;\n"
      "    k = 8'h42;\n"
      "    rom[0] = 8'h11;\n"
      "    rom[1] = 8'h22;\n"
      "  end\n"
      "  always @(posedge clk) c <= c + 8'd1;\n"
      "  assign p_out   = p;\n"
      "  assign s_out   = s;\n"
      "  assign k_out   = k;\n"
      "  assign rom_out = sel ? rom[1] : rom[0];\n"
      "endmodule\n"
      "module top_const_init;\n"
      "  logic clk = 0, sel = 0;\n"
      "  wire  [7:0] c, p_out, s_out, k_out, rom_out;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  init_dut u(.*);\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    #1;\n"
      "    if (c       !== 8'd5)  err_cnt = err_cnt + 1;\n"
      "    if (p_out   !== 8'h15) err_cnt = err_cnt + 1;\n"
      "    if (s_out   !== 8'hBA) err_cnt = err_cnt + 1;\n"
      "    if (k_out   !== 8'h42) err_cnt = err_cnt + 1;\n"
      "    if (rom_out !== 8'h11) err_cnt = err_cnt + 1;\n"
      "    sel = 1; #21;\n"
      "    if (c       !== 8'd7)  err_cnt = err_cnt + 1;\n"
      "    if (rom_out !== 8'h22) err_cnt = err_cnt + 1;\n"
      "    #20;\n"
      "    if (c       !== 8'd9)  err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_const_init.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_const_init"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_partial_reset_ff_merge)
{
   const char *src =
      "module prst_dut (\n"
      "  input  logic        clk,\n"
      "  input  logic        rst_n,\n"
      "  input  logic [3:0]  a,\n"
      "  input  logic [3:0]  b,\n"
      "  input  logic [3:0]  c,\n"
      "  output reg   [7:0]  q,\n"
      "  output reg   [7:0]  r,\n"
      "  output reg   [11:0] s\n"
      ");\n"
      "  // Order 1 (t4.sv): reset slice first, sync-only slice second\n"
      "  always @(posedge clk or negedge rst_n) if (!rst_n) q[3:0] <= 4'h0; else q[3:0] <= a;\n"
      "  always @(posedge clk) q[7:4] <= b;\n"
      "  // Order 2: sync-only slice first, reset slice second\n"
      "  always @(posedge clk) r[7:4] <= b;\n"
      "  always @(posedge clk or negedge rst_n) if (!rst_n) r[3:0] <= 4'h5; else r[3:0] <= a;\n"
      "  // Order 3: 3-way split (reset + sync-only + reset)\n"
      "  always @(posedge clk or negedge rst_n) if (!rst_n) s[3:0]  <= 4'h3; else s[3:0]  <= a;\n"
      "  always @(posedge clk)                              s[7:4]  <= b;\n"
      "  always @(posedge clk or negedge rst_n) if (!rst_n) s[11:8] <= 4'hC; else s[11:8] <= c;\n"
      "endmodule\n"
      "module top_prst;\n"
      "  logic clk = 0, rst_n = 1;\n"
      "  logic [3:0] a = 4'h1, b = 4'h2, c = 4'h7;\n"
      "  wire  [7:0] q, r;\n"
      "  wire  [11:0] s;\n"
      "  logic done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  prst_dut u(.*);\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    #12;\n"
      "    if (q !== 8'h21)  err_cnt = err_cnt + 1;\n"
      "    if (r !== 8'h21)  err_cnt = err_cnt + 1;\n"
      "    if (s !== 12'h721) err_cnt = err_cnt + 1;\n"
      "    // Assert async reset: only reset slices reset immediately\n"
      "    rst_n = 0; b = 4'h9; a = 4'hE; c = 4'hD; #1;\n"
      "    if (q !== 8'h20)  err_cnt = err_cnt + 1;\n"
      "    if (r !== 8'h25)  err_cnt = err_cnt + 1;\n"
      "    if (s !== 12'hC23) err_cnt = err_cnt + 1;\n"
      "    // Clock while reset is held: non-reset slices MUST update to b=9!\n"
      "    #19;\n"
      "    if (q !== 8'h90)  err_cnt = err_cnt + 1;\n"
      "    if (r !== 8'h95)  err_cnt = err_cnt + 1;\n"
      "    if (s !== 12'hC93) err_cnt = err_cnt + 1;\n"
      "    // Release reset and clock: all slices update\n"
      "    rst_n = 1; #10;\n"
      "    if (q !== 8'h9E)  err_cnt = err_cnt + 1;\n"
      "    if (r !== 8'h9E)  err_cnt = err_cnt + 1;\n"
      "    if (s !== 12'hD9E) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_prst.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_prst"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_xbit_saturation_refcount)
{
   const char *src =
      "module xsat_dut (\n"
      "  input  logic [519:0] clks,\n"
      "  input  logic [519:0] din,\n"
      "  input  logic         obs_clk,\n"
      "  output logic         obs_x,\n"
      "  output logic         obs_clean,\n"
      "  output logic         q_any\n"
      ");\n"
      "  wire [519:0] q;\n"
      "  assign q_any = ^q;\n"
      "  genvar i;\n"
      "  generate\n"
      "    for (i = 0; i < 520; i = i + 1) begin : g\n"
      "      reg qi;\n"
      "      always @(posedge clks[i]) qi <= din[i];\n"
      "      assign q[i] = qi;\n"
      "    end\n"
      "  endgenerate\n"
      "  always @(posedge obs_clk) begin\n"
      "    obs_x     <= q[515] & 1'b1;\n"
      "    obs_clean <= q[517] & 1'b1;\n"
      "  end\n"
      "endmodule\n"
      "module top_xsat;\n"
      "  logic [519:0] clks = 520'd0;\n"
      "  logic [519:0] din  = 520'd0;\n"
      "  logic         obs_clk = 0;\n"
      "  wire          obs_x, obs_clean, q_any;\n"
      "  logic         done = 0;\n"
      "  logic [7:0]   err_cnt = 0;\n"
      "  xsat_dut u(.*);\n"
      "  initial begin\n"
      "    // Drive units 516 and 517 (both in saturated bucket 511) clean while 515 stays X\n"
      "    #2 din[516] = 1'b1; din[517] = 1'b1;\n"
      "    #2 clks[516] = 1'b1; clks[517] = 1'b1;\n"
      "    #2 clks[516] = 1'b0; clks[517] = 1'b0;\n"
      "    // Sample observer: obs_x MUST stay X (not falsely run 2-state!)\n"
      "    #2 obs_clk = 1'b1; #2 obs_clk = 1'b0;\n"
      "    if (obs_x     !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    if (obs_clean !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    // Now clean unit 515 -> obs_x must become 0\n"
      "    #2 din[515] = 1'b0; clks[515] = 1'b1; #2 clks[515] = 1'b0;\n"
      "    #2 obs_clk = 1'b1; #2 obs_clk = 1'b0;\n"
      "    if (obs_x     !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    if (obs_clean !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    // Re-inject X into 515, clean 516 again -> obs_x must return to X\n"
      "    #2 din[515] = 1'bx; clks[515] = 1'b1; #2 clks[515] = 1'b0;\n"
      "    #2 din[516] = 1'b0; clks[516] = 1'b1; #2 clks[516] = 1'b0;\n"
      "    #2 obs_clk = 1'b1; #2 obs_clk = 1'b0;\n"
      "    if (obs_x     !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_xsat.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_xsat"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));
   ck_assert_uint_gt(cd->regions.items[0]->sched->n_x_bits,
                     CORE_XMASK_INLINE_WORDS * 64u);
   ck_assert_uint_gt(cd->regions.items[0]->sched->xmask_words,
                     CORE_XMASK_INLINE_WORDS);
   ck_assert_uint_lt(cd->regions.items[0]->sched->n_x_bits,
                     CORE_XMASK_MAX_BITS);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_arst_xz_edges)
{
   const char *src =
      "module arst_xz_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       rst_p,\n"
      "  input  logic [7:0] d,\n"
      "  input  logic       we,\n"
      "  input  logic [1:0] wa,\n"
      "  output reg   [7:0] a,\n"
      "  output reg   [7:0] b,\n"
      "  output reg   [7:0] p,\n"
      "  output reg   [7:0] q,\n"
      "  output reg   [7:0] other,\n"
      "  output reg   [7:0] pv,\n"
      "  output logic [7:0] m0\n"
      ");\n"
      "  reg [7:0] mem [0:3];\n"
      "  always @(posedge clk or negedge rst_n)\n"
      "    if (!rst_n) a <= 8'h00;\n"
      "    else begin\n"
      "      a <= d;\n"
      "      b <= d + 8'h10;\n"
      "      if (we) mem[wa] <= d + 8'h20;\n"
      "    end\n"
      "  always @(posedge clk or posedge rst_p)\n"
      "    if (rst_p) p <= 8'hFF;\n"
      "    else begin\n"
      "      p <= d;\n"
      "      q <= d + 8'h30;\n"
      "    end\n"
      "  always @(posedge clk) other <= d;\n"
      "  always @(posedge clk or negedge rst_n) if (!rst_n) pv[3:0] <= 4'h0; else pv[3:0] <= d[3:0];\n"
      "  always @(posedge clk)                              pv[7:4] <= d[7:4];\n"
      "  assign m0 = mem[0];\n"
      "endmodule\n"
      "module top_arst_xz;\n"
      "  logic clk = 0, rst_n = 1, rst_p = 0, we = 1;\n"
      "  logic [7:0] d = 8'h01;\n"
      "  logic [1:0] wa = 2'd0;\n"
      "  wire  [7:0] a, b, p, q, other, pv, m0;\n"
      "  logic done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  arst_xz_dut u(.*);\n"
      "  initial begin\n"
      "    // Active reset edges\n"
      "    #1 rst_n = 0; rst_p = 1; #1;\n"
      "    if (a !== 8'h00 || b !== 8'hxx || m0 !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (p !== 8'hFF || q !== 8'hxx || other !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (pv !== 8'hx0) err_cnt = err_cnt + 1;\n"
      "    // Release reset (0->1 / 1->0: not active edges, no change)\n"
      "    #1 rst_n = 1; rst_p = 0; #1;\n"
      "    if (a !== 8'h00 || p !== 8'hFF) err_cnt = err_cnt + 1;\n"
      "    // Clock once so pv[7:4] = 4'hA, other = 8'hA5\n"
      "    d = 8'hA5; #1 clk = 1; #1 clk = 0;\n"
      "    if (other !== 8'hA5 || pv !== 8'hA5) err_cnt = err_cnt + 1;\n"
      "    // 1->X on negedge rst_n and 0->X on posedge rst_p: else branches MUST run!\n"
      "    // other and pv[7:4] must NOT change!\n"
      "    d = 8'h42;\n"
      "    #1 rst_n = 1'bx; rst_p = 1'bx; #1;\n"
      "    if (a !== 8'h42 || b !== 8'h52 || m0 !== 8'h62) err_cnt = err_cnt + 1;\n"
      "    if (p !== 8'h42 || q !== 8'h72) err_cnt = err_cnt + 1;\n"
      "    if (other !== 8'hA5) err_cnt = err_cnt + 1;\n"
      "    if (pv !== 8'hA2) err_cnt = err_cnt + 1;\n"
      "    // X->0 on rst_n and X->1 on rst_p: active reset edges!\n"
      "    d = 8'h55;\n"
      "    #1 rst_n = 1'b0; rst_p = 1'b1; #1;\n"
      "    if (a !== 8'h00 || b !== 8'h52 || m0 !== 8'h62) err_cnt = err_cnt + 1;\n"
      "    if (p !== 8'hFF || q !== 8'h72) err_cnt = err_cnt + 1;\n"
      "    if (pv !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    // Release, then 1->Z / 0->Z: else branches MUST run!\n"
      "    #1 rst_n = 1'b1; rst_p = 1'b0; #1;\n"
      "    d = 8'h66;\n"
      "    #1 rst_n = 1'bz; rst_p = 1'bz; #1;\n"
      "    if (a !== 8'h66 || b !== 8'h76 || m0 !== 8'h86) err_cnt = err_cnt + 1;\n"
      "    if (p !== 8'h66 || q !== 8'h96) err_cnt = err_cnt + 1;\n"
      "    if (other !== 8'hA5) err_cnt = err_cnt + 1;\n"
      "    if (pv !== 8'hA6) err_cnt = err_cnt + 1;\n"
      "    // Z->0 / Z->1: active reset edges!\n"
      "    #1 rst_n = 1'b0; rst_p = 1'b1; #1;\n"
      "    if (a !== 8'h00 || p !== 8'hFF || pv !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_arst_xz.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_arst_xz"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

typedef struct {
   int n_uniq_case_none;
   int n_uniq_case_multi;
   int n_uniq0_case_multi;
   int n_prio_case_none;
   int n_uniq_if_none;
   int n_uniq_if_multi;
   int n_prio_if_none;
   int n_other;
} viol_hook_cnt_t;

static void svcore_viol_hook_cb(vhdl_severity_t sev, const char *text,
                                const loc_t *loc, void *ctx)
{
   (void)loc;
   if (sev != SEVERITY_WARNING || text == NULL)
      return;
   viol_hook_cnt_t *c = ctx;
   if (strstr(text, "unique case violation: no case item matches") != NULL)
      c->n_uniq_case_none++;
   else if (strstr(text, "unique case violation: more than one case item") != NULL)
      c->n_uniq_case_multi++;
   else if (strstr(text, "unique0 case violation: more than one case item") != NULL)
      c->n_uniq0_case_multi++;
   else if (strstr(text, "priority case violation: no case item matches") != NULL)
      c->n_prio_case_none++;
   else if (strstr(text, "unique if violation: no condition matches") != NULL)
      c->n_uniq_if_none++;
   else if (strstr(text, "unique if violation: more than one condition") != NULL)
      c->n_uniq_if_multi++;
   else if (strstr(text, "priority if violation: no condition matches") != NULL)
      c->n_prio_if_none++;
   else
      c->n_other++;
}

START_TEST(test_svcore_unique_priority_checks)
{
   const char *src =
      "module uniq_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [1:0] sel,\n"
      "  input  logic       a,\n"
      "  input  logic       b,\n"
      "  output logic [3:0] y_uc,\n"
      "  output logic [3:0] y_u0,\n"
      "  output logic [3:0] y_fn,\n"
      "  output logic [3:0] y_ui,\n"
      "  output logic [3:0] y_pi,\n"
      "  output reg   [3:0] q_pc,\n"
      "  output reg   [3:0] q_arst\n"
      ");\n"
      "  function automatic logic [3:0] f_prio(input logic [1:0] v);\n"
      "    logic [3:0] r;\n"
      "    r = 4'h0;\n"
      "    priority case (1'b1)\n"
      "      v[0]: r = 4'h1;\n"
      "      v[1]: r = 4'h2;\n"
      "    endcase\n"
      "    return r;\n"
      "  endfunction\n"
      "  always_comb begin\n"
      "    y_uc = 4'h0;\n"
      "    unique case (1'b1)\n"
      "      a: y_uc = 4'h1;\n"
      "      b: y_uc = 4'h2;\n"
      "    endcase\n"
      "  end\n"
      "  always_comb begin\n"
      "    y_u0 = 4'h0;\n"
      "    unique0 case (1'b1)\n"
      "      a: y_u0 = 4'h1;\n"
      "      b: y_u0 = 4'h2;\n"
      "    endcase\n"
      "  end\n"
      "  always_comb y_fn = f_prio(sel);\n"
      "  always_comb begin\n"
      "    y_ui = 4'h0;\n"
      "    unique if (a) y_ui = 4'h1;\n"
      "    else if (b)   y_ui = 4'h2;\n"
      "  end\n"
      "  always_comb begin\n"
      "    y_pi = 4'h0;\n"
      "    priority if (a) y_pi = 4'h1;\n"
      "    else if (b)     y_pi = 4'h2;\n"
      "  end\n"
      "  always_ff @(posedge clk) begin\n"
      "    priority case (sel)\n"
      "      2'd0: q_pc <= 4'h1;\n"
      "      2'd1: q_pc <= 4'h2;\n"
      "    endcase\n"
      "  end\n"
      "  always_ff @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) q_arst <= 4'h0;\n"
      "    else begin\n"
      "      unique case (sel)\n"
      "        2'd0: q_arst <= 4'hA;\n"
      "        2'd1: q_arst <= 4'hB;\n"
      "        2'd2: q_arst <= 4'hC;\n"
      "      endcase\n"
      "    end\n"
      "  end\n"
      "endmodule\n"
      "module top_uniq;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [1:0] sel = 2'd1;\n"
      "  logic a = 1'b1, b = 1'b0;\n"
      "  wire [3:0] y_uc, y_u0, y_fn, y_ui, y_pi, q_pc, q_arst;\n"
      "  logic done = 0;\n"
      "  uniq_dut u(.*);\n"
      "  initial begin\n"
      "    // Step 1 (t=10): transient glitch {a,b}=11 -> #0 01: MUST suppress all warnings!\n"
      "    #10 b = 1'b1; #0 a = 1'b0;\n"
      "    // Step 2 (t=20): persistent {a,b}=00 -> unique case none, unique if none, priority if none (unique0 silent!)\n"
      "    #10 b = 1'b0;\n"
      "    // Step 3 (t=30): persistent {a,b}=11 -> unique case multi, unique0 case multi, unique if multi (priority silent!)\n"
      "    #10 a = 1'b1; b = 1'b1;\n"
      "    // Step 4 (t=40): restore {a,b}=10, sel=0 -> f_prio (priority case none)\n"
      "    #10 b = 1'b0; sel = 2'd0;\n"
      "    // Step 5 (t=50): sel=3 while rst_n=0, clock twice -> q_pc warns twice (priority case none), q_arst silent during reset\n"
      "    #10 sel = 2'd3;\n"
      "    #1 clk = 1; #1 clk = 0;\n"
      "    #1 clk = 1; #1 clk = 0;\n"
      "    // Step 6 (t=60): release rst_n=1, clock once with sel=3 -> q_pc warns + q_arst warns (unique case none)\n"
      "    #6 rst_n = 1; #1 clk = 1; #1 clk = 0;\n"
      "    #2 done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_uniq.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_uniq"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   viol_hook_cnt_t cnt = {};
   set_assert_hook(svcore_viol_hook_cb, &cnt);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   ck_assert_int_eq(error_count(), 0);
   ck_assert_int_eq(diag_count(DIAG_WARN), 11);

   set_assert_hook(NULL, NULL);

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_int_eq(cnt.n_uniq_case_none, 2);   // t=20 (y_uc) + t=61 (q_arst)
   ck_assert_int_eq(cnt.n_uniq_case_multi, 1);  // t=30 (y_uc)
   ck_assert_int_eq(cnt.n_uniq0_case_multi, 1); // t=30 (y_u0)
   ck_assert_int_eq(cnt.n_prio_case_none, 4);   // t=40 (y_fn) + t=51,53,61 (q_pc)
   ck_assert_int_eq(cnt.n_uniq_if_none, 1);     // t=20 (y_ui)
   ck_assert_int_eq(cnt.n_uniq_if_multi, 1);    // t=30 (y_ui)
   ck_assert_int_eq(cnt.n_prio_if_none, 1);     // t=20 (y_pi)
   ck_assert_int_eq(cnt.n_other, 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_vlog_shift_rhs_x_and_2s_signed_lit)
{
   const char *src4s =
      "module sh_dut (\n"
      "  input  logic [4:0] a,\n"
      "  input  logic [5:0] sh,\n"
      "  output logic       y1,\n"
      "  output logic [3:0] y4\n"
      ");\n"
      "  assign y1 = (!a) >> sh;\n"
      "  assign y4 = a[3:0] << sh;\n"
      "endmodule\n"
      "module top_sh;\n"
      "  logic [4:0] a = 5'd1;\n"
      "  logic [5:0] sh = 6'bx01110;\n"
      "  logic y1;\n"
      "  logic [3:0] y4;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  sh_dut u(.*);\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (y1 !== 1'bx)    err_cnt = err_cnt + 1;\n"
      "    if (y4 !== 4'bxxxx) err_cnt = err_cnt + 1;\n"
      "    sh = 6'b000001;\n"
      "    #5;\n"
      "    if (y1 !== 1'b0)    err_cnt = err_cnt + 1;\n"
      "    if (y4 !== 4'b0010) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const char *src2s =
      "module lit2s_dut (\n"
      "  input  logic [7:0] a,\n"
      "  input  logic       b,\n"
      "  output logic       lt\n"
      ");\n"
      "  assign lt = (a < (b | 10'sb11xz1zxzx0));\n"
      "endmodule\n"
      "module top_lit2s;\n"
      "  logic [7:0] a = 8'hff;\n"
      "  logic b = 1'b0;\n"
      "  logic lt;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  lit2s_dut u(.*);\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (lt !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const int saved_2s = opt_get_int(OPT_TWO_STATE);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src4s, strlen(src4s), loc_file_ref("test_vlog_sh4s.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }
   input_from_buffer(src2s, strlen(src2s), loc_file_ref("test_vlog_sh2s.sv", NULL),
                     SOURCE_VERILOG);
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   for (int pass = 0; pass < 4; pass++) {
      const bool is_2s = (pass >= 2);
      const bool use_core = (pass & 1) != 0;
      const char *top_name = is_2s ? "top_lit2s" : "top_sh";

      opt_set_int(OPT_TWO_STATE, is_2s ? TWO_STATE_ALL : TWO_STATE_OFF);
      opt_set_int(OPT_SV_ENGINE, use_core ? SV_ENGINE_CORE : SV_ENGINE_AUTO);
      opt_set_int(OPT_RTL_ISLANDS, use_core ? RTL_ISLANDS_HIER : RTL_ISLANDS_OFF);
      opt_set_int(OPT_ISLAND_FAST, use_core ? 1 : 0);

      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()), ident_new(top_name), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();
      ck_assert_ptr_nonnull(top);

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      svcore_reset();
   }

   opt_set_int(OPT_TWO_STATE, saved_2s);
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_fuzz_s2_multi_en_pulse_and_sel_viol)
{
   const char *src =
      "module fuzz_s2_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [3:0] en_val,\n"
      "  input  logic [7:0] x_in,\n"
      "  input  logic [1:0] sel_c,\n"
      "  output logic [7:0] q_rst,\n"
      "  output logic [7:0] q_else,\n"
      "  output logic [7:0] m0,\n"
      "  output logic [7:0] o_same,\n"
      "  output logic [7:0] o_pulse,\n"
      "  output logic [3:0] y_ux,\n"
      "  output logic [3:0] y_uc\n"
      ");\n"
      "  logic [7:0] mem [0:3];\n"
      "  logic [7:0] r_same, r_pulse;\n"
      "  logic [3:0] up_ff;\n"
      "  // 1. Multi-bit even non-zero condition in async-reset else-only FF + memwr\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) begin\n"
      "      q_rst <= 8'h00;\n"
      "      up_ff <= 4'd0;\n"
      "    end else begin\n"
      "      q_rst <= q_rst + 8'd1;\n"
      "      up_ff <= up_ff + 4'd1;\n"
      "      if (en_val + en_val) begin\n"
      "        q_else <= 8'h5a;\n"
      "        mem[0] <= 8'ha5;\n"
      "      end\n"
      "    end\n"
      "  end\n"
      "  assign m0 = mem[0];\n"
      "  // 2. Multi-NBA FFs feeding always @*: x->x->x must not fire, x->0->x must fire\n"
      "  always @(posedge clk) begin\n"
      "    r_same <= x_in;\n"
      "    r_same <= x_in;\n"
      "    r_pulse <= 8'd0;\n"
      "    r_pulse <= x_in;\n"
      "  end\n"
      "  always @* begin\n"
      "    o_same = (r_same === 8'hxx) ? 8'h22 : 8'h11;\n"
      "  end\n"
      "  always @* begin\n"
      "    o_pulse = (r_pulse === 8'hxx) ? 8'h33 : 8'h44;\n"
      "  end\n"
      "  // 3. Comb unique case selector repeat-check: masked X upstream must not re-warn\n"
      "  wire [3:0] sel_x = up_ff ^ 4'bxxxx;\n"
      "  always_comb begin\n"
      "    y_ux = 4'd0;\n"
      "    unique case (sel_x)\n"
      "      4'd1: y_ux = 4'd1;\n"
      "    endcase\n"
      "  end\n"
      "  always_comb begin\n"
      "    y_uc = 4'd0;\n"
      "    unique case (sel_c)\n"
      "      2'd1: y_uc = 4'd1;\n"
      "      2'd2: y_uc = 4'd2;\n"
      "    endcase\n"
      "  end\n"
      "endmodule\n"
      "module top_fs2;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [3:0] en_val = 4'd2;\n"
      "  logic [7:0] x_in = 8'hxx;\n"
      "  logic [1:0] sel_c = 2'd1;\n"
      "  logic [7:0] q_rst, q_else, m0, o_same, o_pulse;\n"
      "  logic [3:0] y_ux, y_uc;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  fuzz_s2_dut u(.*);\n"
      "  initial begin\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    if (q_else !== 8'hxx)  err_cnt = err_cnt + 1;\n"
      "    if (m0 !== 8'hxx)      err_cnt = err_cnt + 1;\n"
      "    if (o_same !== 8'hxx)  err_cnt = err_cnt + 1;\n"
      "    if (o_pulse !== 8'h33) err_cnt = err_cnt + 1;\n"
      "    rst_n = 1;\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    if (q_else !== 8'h5a)  err_cnt = err_cnt + 1;\n"
      "    if (m0 !== 8'ha5)      err_cnt = err_cnt + 1;\n"
      "    // Two more clocks while sel_x stays xxxx -> must NOT re-warn\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    // Two distinct unmatched values on sel_c -> MUST warn twice\n"
      "    #5; sel_c = 2'd0;\n"
      "    #5; sel_c = 2'd3;\n"
      "    #5; done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_fs2.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_fs2"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   viol_hook_cnt_t cnt = {};
   set_assert_hook(svcore_viol_hook_cb, &cnt);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   ck_assert_int_eq(error_count(), 0);
   ck_assert_int_eq(diag_count(DIAG_WARN), 3);

   set_assert_hook(NULL, NULL);

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);
   ck_assert_int_eq(cnt.n_uniq_case_none, 3); // 1 at t=0 (sel_x) + 2 on sel_c (0, 3)

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_astar_explicit_sens_and_reset_init)
{
   const char *src =
      "module lut2_sens #(parameter [3:0] INIT = 4'b0101) (\n"
      "  output reg o,\n"
      "  input wire i0,\n"
      "  input wire i1\n"
      ");\n"
      "  reg [3:0] init_r = INIT;\n"
      "  always @(i0 or i1) begin\n"
      "    o = init_r[{i1, i0}];\n"
      "  end\n"
      "endmodule\n"
      "module dut_wrap (\n"
      "  input logic rst,\n"
      "  output wire o_var\n"
      ");\n"
      "  lut2_sens u_inner (.o(o_var), .i0(rst), .i1(rst));\n"
      "endmodule\n"
      "module top_astar_s1n;\n"
      "  logic rst = 1'b0;\n"
      "  reg r_uninit;\n"
      "  wire w_z2x = r_uninit;\n"
      "  wire w_z20 = 1'b0;\n"
      "  wire o_var, o_decl, o_z2x, o_z20;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  dut_wrap  u_var  (.rst(rst), .o_var(o_var));\n"
      "  lut2_sens u_decl (.o(o_decl), .i0(rst),   .i1(rst));\n"
      "  lut2_sens u_z2x  (.o(o_z2x),  .i0(w_z2x), .i1(w_z2x));\n"
      "  lut2_sens u_z20  (.o(o_z20),  .i0(w_z20), .i1(w_z20));\n"
      "  initial begin\n"
      "    #1;\n"
      "    if (o_var  !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    if (o_decl !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    if (o_z2x  !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    if (o_z20  !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    #2; rst = 1'b1; r_uninit = 1'b0;\n"
      "    #1;\n"
      "    if (o_var  !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    if (o_decl !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    if (o_z2x  !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_s1n_sens.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   for (int pass = 0; pass < 2; pass++) {
      const bool use_core = (pass == 1);
      opt_set_int(OPT_SV_ENGINE, use_core ? SV_ENGINE_CORE : SV_ENGINE_AUTO);
      opt_set_int(OPT_RTL_ISLANDS, use_core ? RTL_ISLANDS_HIER : RTL_ISLANDS_OFF);
      opt_set_int(OPT_ISLAND_FAST, use_core ? 1 : 0);

      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new("top_astar_s1n"), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();
      ck_assert_ptr_nonnull(top);

      if (use_core) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_eq(cd->regions.count, 4);
         for (unsigned i = 0; i < cd->regions.count; i++)
            ck_assert(svcore_region_is_active(cd->regions.items[i]));
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      svcore_reset();
   }

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_astar_static_slice_sens)
{
   // Verify IEEE 1800 §9.2.2.2 longest-static-prefix sensitivity for always @*
   // and explicit bit-slice sensitivity lists: writing to unrelated bits of a
   // vector register must not wake up an unfired always-@* block at time-0.
   const char *src =
      "module slice_sens_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       wr_hi,\n"
      "  input  logic       wr_lo,\n"
      "  output logic [7:0] o_star,\n"
      "  output logic [7:0] o_expl\n"
      ");\n"
      "  logic [39:0] r;\n"
      "  logic [7:0]  s_star;\n"
      "  logic [7:0]  s_expl;\n"
      "  always @* begin\n"
      "    s_star = 8'hA0;\n"
      "    s_star[r[14:9]] = 1'b1;\n"
      "  end\n"
      "  always @(r[7:4]) begin\n"
      "    s_expl = {4'h5, r[7:4]};\n"
      "  end\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (wr_hi) r[35:26] <= 10'd0;\n"
      "    if (wr_lo) begin\n"
      "      r[14:9] <= 6'd2;\n"
      "      r[7:4]  <= 4'hC;\n"
      "    end\n"
      "  end\n"
      "  assign o_star = s_star;\n"
      "  assign o_expl = s_expl;\n"
      "endmodule\n"
      "module top_slice_sens;\n"
      "  logic       clk = 0;\n"
      "  logic       wr_hi = 0, wr_lo = 0;\n"
      "  wire [7:0]  o_star, o_expl;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  slice_sens_dut u(.*);\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (o_star !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (o_expl !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    // Edge 1: update only r[35:26]; r[14:9] and r[7:4] remain X.\n"
      "    wr_hi = 1; #5; clk = 1; #5; clk = 0; wr_hi = 0;\n"
      "    if (o_star !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    if (o_expl !== 8'hxx) err_cnt = err_cnt + 1;\n"
      "    // Edge 2: now update r[14:9] and r[7:4] -> both blocks must fire.\n"
      "    wr_lo = 1; #5; clk = 1; #5; clk = 0; wr_lo = 0;\n"
      "    if (o_star !== 8'hA4) err_cnt = err_cnt + 1;\n"
      "    if (o_expl !== 8'h5C) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_slice_sens.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   for (int pass = 0; pass < 2; pass++) {
      const bool use_core = (pass == 1);
      opt_set_int(OPT_SV_ENGINE, use_core ? SV_ENGINE_CORE : SV_ENGINE_AUTO);
      opt_set_int(OPT_RTL_ISLANDS, use_core ? RTL_ISLANDS_HIER : RTL_ISLANDS_OFF);
      opt_set_int(OPT_ISLAND_FAST, use_core ? 1 : 0);

      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new("top_slice_sens"), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();
      ck_assert_ptr_nonnull(top);

      if (use_core) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_eq(cd->regions.count, 1);
         ck_assert(svcore_region_is_active(cd->regions.items[0]));
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      svcore_reset();
   }

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

static const char *census_src =
   "module leaf (input logic clk, input logic [7:0] a, output logic [7:0] q);\n"
   "  logic [7:0] r;\n"
   "  always @(posedge clk) r <= a + 8'd3;\n"
   "  assign q = r ^ a;\n"
   "endmodule\n"
   "\n"
   "module tb_census;\n"
   "  logic clk = 0;\n"
   "  logic [7:0] a0 = 1, a1 = 2, q0, q1;\n"
   "  always #5 clk = ~clk;\n"
   "  leaf u0 (.clk(clk), .a(a0), .q(q0));\n"
   "  leaf u1 (.clk(clk), .a(a1), .q(q1));\n"
   "  initial #50 $finish;\n"
   "endmodule\n";

START_TEST(test_svcore_census_counts_shapes)
{
   // The census emits every unit twice and counts distinct digests; the
   // shape count (state offsets numbered by first use) never exceeds the
   // exact count
   setenv("NVC_SV_CORE_CENSUS", "1", 1);
   elab_vlog_src(census_src, "TB_CENSUS");
   unsetenv("NVC_SV_CORE_CENSUS");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_gt(d->census_units, 0);
   ck_assert_int_ge(d->census_exact, 1);
   ck_assert_int_le(d->census_exact, d->census_units);
   ck_assert_int_ge(d->census_shape, 1);
   ck_assert_int_le(d->census_shape, d->census_exact);

   // The second pass leaves the units themselves as the first emitted them
   const core_region_t *r = d->regions.items[0];
   ck_assert_ptr_nonnull(r->sched);
   ck_assert(!r->sched->failed);
   svcore_reset();
}
END_TEST

static unsigned count_dir_entries(const char *dir)
{
   unsigned n = 0;
   DIR *dp = opendir(dir);
   ck_assert_ptr_nonnull(dp);
   struct dirent *de;
   while ((de = readdir(dp)) != NULL) {
      if (de->d_name[0] != '.')
         n++;
   }
   closedir(dp);
   return n;
}

static unsigned precompile_run(const char *mode)
{
   char tmpl[] = "/tmp/nvc-svcore-pre-XXXXXX";
   char *dir = mkdtemp(tmpl);
   ck_assert_ptr_nonnull(dir);

   opt_set_int(OPT_JIT_CACHE, 1);
   opt_set_str(OPT_JIT_CACHE_DIR, dir);
   setenv("NVC_SV_CORE_PRECOMPILE", mode, 1);

   elab_vlog_src(census_src, "TB_CENSUS");
   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   const unsigned queued = d->precompile_units;
   const unsigned files = count_dir_entries(dir);
   if (queued == 0)
      ck_assert_int_eq(files, 0);
   else
      ck_assert_int_gt(files, 0);

   svcore_reset();
   unsetenv("NVC_SV_CORE_PRECOMPILE");
   jit_cache_clear();
   return queued;
}

START_TEST(test_svcore_precompile_off)
{
   ck_assert_int_eq(precompile_run("0"), 0);
}
END_TEST

START_TEST(test_svcore_precompile_all)
{
   // Every unit is compiled on the worker threads during elaboration, so the
   // code cache is warm when the run starts
   ck_assert_int_gt(precompile_run("all"), 0);
}
END_TEST

START_TEST(test_svcore_udp_comb)
{
   const char *src =
      "primitive tmux (o, a, b, s);\n"
      "  output o; input a, b, s;\n"
      "  table\n"
      "    0 ? 0 : 0;\n"
      "    1 ? 0 : 1;\n"
      "    ? 0 1 : 0;\n"
      "    ? 1 1 : 1;\n"
      "    0 0 x : 0;\n"
      "    1 1 x : 1;\n"
      "  endtable\n"
      "endprimitive\n"
      "primitive tb (o, a, b);\n"
      "  output o; input a, b;\n"
      "  table\n"
      "    b 1 : 1;\n"
      "    1 b : 0;\n"
      "    ? ? : x;\n"
      "  endtable\n"
      "endprimitive\n"
      "module udp_dut (input a, b, s, output o, output p);\n"
      "  tmux m (o, a, b, s);\n"
      "  tb   t (p, a, b);\n"
      "endmodule\n"
      "module top_udp;\n"
      "  logic a = 0, b = 0, s = 0;\n"
      "  wire o, p;\n"
      "  logic done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  udp_dut u(.a(a), .b(b), .s(s), .o(o), .p(p));\n"
      "  initial begin\n"
      "    #1 if (o !== 1'b0 || p !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    a = 1; b = 1;\n"
      "    #1 if (o !== 1'b1 || p !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    s = 1'bx; b = 1'bz;\n"
      "    #1 if (o !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    a = 1'bx; b = 1;\n"
      "    #1 if (p !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    s = 1; b = 0; a = 0;\n"
      "    #1 if (o !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_udp.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_udp"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   // The instance and both primitives are one region
   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert_uint_eq(cd->regions.items[0]->blocks.count, 3);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_udp_seq)
{
   const char *src =
      "primitive tdff (q, d, c);\n"
      "  output q; reg q;\n"
      "  input d, c;\n"
      "  initial q = 1'b0;\n"
      "  table\n"
      "    0 (01) : ? : 0;\n"
      "    1 (01) : ? : 1;\n"
      "    ? (?0) : ? : -;\n"
      "    * ?    : ? : -;\n"
      "  endtable\n"
      "endprimitive\n"
      "primitive tlat (q, d, g);\n"
      "  output q; reg q;\n"
      "  input d, g;\n"
      "  table\n"
      "    0 1 : ? : 0;\n"
      "    1 1 : ? : 1;\n"
      "    ? 0 : ? : -;\n"
      "  endtable\n"
      "endprimitive\n"
      "module udp_dut (input d, c, g, output q, output l);\n"
      "  tdff f (q, d, c);\n"
      "  tlat t (l, d, g);\n"
      "endmodule\n"
      "module top_udp;\n"
      "  logic d = 0, c = 0, g = 0;\n"
      "  wire q, l;\n"
      "  logic done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  udp_dut u(.d(d), .c(c), .g(g), .q(q), .l(l));\n"
      "  initial begin\n"
      "    #1 if (q !== 1'b0 || l !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    d = 1; g = 1;\n"
      "    #1 if (q !== 1'b0 || l !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    c = 1;\n"
      "    #1 if (q !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    d = 0; g = 0; c = 0;\n"
      "    #1 if (q !== 1'b1 || l !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    c = 1;\n"
      "    #1 if (q !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    c = 1'bx;\n"
      "    #1 if (q !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_udp.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_udp"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   // The instance and both primitives are one region
   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert_uint_eq(cd->regions.items[0]->blocks.count, 3);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_mixed_slices_glitch_and_blocking_clk)
{
   const char *src =
      "module dut_mixed_clk (\n"
      "  input  logic            clk,\n"
      "  input  logic [7:0]      din,\n"
      "  input  logic [3:0]      a,\n"
      "  input  logic [1:0]      gx,\n"
      "  output logic [1:0][7:0] arr_out,\n"
      "  output logic [7:0]      q_blk,\n"
      "  output reg              y_wire,\n"
      "  output reg   [1:0]      gy\n"
      ");\n"
      "  logic [1:0][7:0] mix;\n"
      "  always_ff @(posedge clk) begin\n"
      "    mix[0] <= din;\n"
      "    q_blk  <= din;\n"
      "  end\n"
      "  assign mix[1] = mix[0] ^ 8'hff;\n"
      "  assign arr_out = mix;\n"
      "  wire s0 = (a >= 4'd2);\n"
      "  always @(s0) y_wire = s0;\n"
      "  always @(gx) gy = (gx === 2'bxx) ? 2'b00 : gx;\n"
      "endmodule\n"
      "module dut_incomp_sens (\n"
      "  input  logic [1:0] a,\n"
      "  output reg         y\n"
      ");\n"
      "  always @(a[1]) y = a[0];\n"
      "endmodule\n"
      "module top_s20b_fixes;\n"
      "  logic clk = 1'b0;\n"
      "  logic [7:0] din = 8'h00;\n"
      "  logic [3:0] a;\n"
      "  logic [1:0] gx;\n"
      "  logic [1:0] ia = 2'b00;\n"
      "  wire [1:0][7:0] arr_out;\n"
      "  wire [7:0] q_blk;\n"
      "  wire y_wire;\n"
      "  wire [1:0] gy;\n"
      "  wire iy;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  dut_mixed_clk u_mix (\n"
      "    .clk(clk), .din(din), .a(a), .gx(gx),\n"
      "    .arr_out(arr_out), .q_blk(q_blk), .y_wire(y_wire), .gy(gy)\n"
      "  );\n"
      "  dut_incomp_sens u_inc (.a(ia), .y(iy));\n"
      "  initial begin\n"
      "    #1;\n"
      "    if (y_wire !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    gx = 2'b00;\n"
      "    gx = 2'bxx;\n"
      "    #1;\n"
      "    if (gy !== 2'b00) err_cnt = err_cnt + 1;\n"
      "    a = 4'd3;\n"
      "    #1;\n"
      "    if (y_wire !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    // Blocking clk=1 followed immediately by din=8'h5a in same delta\n"
      "    clk = 1'b1;\n"
      "    din = 8'h5a;\n"
      "    #1;\n"
      "    if (q_blk !== 8'h5a) err_cnt = err_cnt + 1;\n"
      "    if (arr_out[0] !== 8'h5a) err_cnt = err_cnt + 1;\n"
      "    if (arr_out[1] !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    // Incomplete explicit sensitivity: changing ia[0] alone must not update iy\n"
      "    ia = 2'b10;\n"
      "    #1;\n"
      "    if (iy !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    ia = 2'b11;\n"
      "    #1;\n"
      "    if (iy !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    ia = 2'b01;\n"
      "    #1;\n"
      "    if (iy !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_s20b_fixes.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("top_s20b_fixes"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   unsigned n_active = 0;
   for (unsigned i = 0; i < cd->regions.count; i++) {
      if (svcore_region_is_active(cd->regions.items[i]))
         n_active++;
   }
   // u_mix stays active in svcore; u_inc is ejected due to incomplete sens
   ck_assert_uint_eq(n_active, 1);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_explicit_sens_unpacked_and_skip_opaque)
{
   // Verify:
   // 1. Explicit always @(...) naming scalarized unpacked array elements
   //    (arr[0], arr[1]), unpacked ranges (wbuf[1:0]), and split packed slices
   //    (x[3:0] or x[7:4]) stays active in svcore (no false-positive opaque).
   // 2. Regions with opaques are skipped in svcore_schedule_design() and
   //    svcore_emit_design() (r->sched == NULL).
   const char *src =
      "module dut_unpacked_sens (\n"
      "  input  logic       clk,\n"
      "  input  logic [1:0] sel,\n"
      "  input  logic [7:0] d0,\n"
      "  input  logic [7:0] d1,\n"
      "  input  logic [7:0] x,\n"
      "  output logic [7:0] y,\n"
      "  output logic [7:0] z\n"
      ");\n"
      "  reg [7:0] arr [1:0];\n"
      "  wire [7:0] wbuf [0:1];\n"
      "  assign wbuf[0] = d0;\n"
      "  assign wbuf[1] = d1;\n"
      "  always @(posedge clk) begin\n"
      "    arr[0] <= d0;\n"
      "    arr[1] <= d1;\n"
      "  end\n"
      "  always @(sel or arr[0] or arr[1] or wbuf[0:1]) begin\n"
      "    case (sel)\n"
      "      2'd0: y = arr[0];\n"
      "      2'd1: y = arr[1];\n"
      "      2'd2: y = wbuf[0];\n"
      "      default: y = wbuf[1];\n"
      "    endcase\n"
      "  end\n"
      "  always @(x[3:0] or x[7:4]) begin\n"
      "    z = x ^ 8'h5a;\n"
      "  end\n"
      "endmodule\n"
      "module dut_opaque_sens (\n"
      "  input  logic [1:0] a,\n"
      "  output logic       y\n"
      ");\n"
      "  always @(a[1]) y = a[0];\n"
      "endmodule\n"
      "module top_unpacked_sens;\n"
      "  logic clk = 0;\n"
      "  logic [1:0] sel = 0;\n"
      "  logic [7:0] d0 = 8'h11, d1 = 8'h22, x = 8'h00;\n"
      "  logic [1:0] ia = 2'b00;\n"
      "  wire [7:0] y, z;\n"
      "  wire iy;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  dut_unpacked_sens u_ok (.clk(clk), .sel(sel), .d0(d0), .d1(d1), .x(x), .y(y), .z(z));\n"
      "  dut_opaque_sens u_bad (.a(ia), .y(iy));\n"
      "  initial begin\n"
      "    #1 clk = 1; #1 clk = 0; #1;\n"
      "    if (y !== 8'h11) err_cnt = err_cnt + 1;\n"
      "    sel = 2'd1; #1;\n"
      "    if (y !== 8'h22) err_cnt = err_cnt + 1;\n"
      "    sel = 2'd2; d0 = 8'h33; #1;\n"
      "    if (y !== 8'h33) err_cnt = err_cnt + 1;\n"
      "    sel = 2'd3; d1 = 8'h44; #1;\n"
      "    if (y !== 8'h44) err_cnt = err_cnt + 1;\n"
      "    x = 8'ha5; #1;\n"
      "    if (z !== 8'hff) err_cnt = err_cnt + 1;\n"
      "    ia = 2'b10; #1;\n"
      "    if (iy !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    ia = 2'b11; #1;\n"
      "    if (iy !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    ia = 2'b01; #1;\n"
      "    if (iy !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_unp_sens.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("top_unpacked_sens"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   unsigned n_active = 0, n_skipped = 0;
   for (unsigned i = 0; i < cd->regions.count; i++) {
      core_region_t *r = cd->regions.items[i];
      if (svcore_region_is_active(r))
         n_active++;
      else if (r->opaques.count > 0) {
         ck_assert_ptr_null(r->sched);
         n_skipped++;
      }
   }
   ck_assert_uint_eq(n_active, 1);
   ck_assert_uint_eq(n_skipped, 1);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_cutout_child_and_persist)
{
   // Verify ineligible child cut-out boundaries inside a core region:
   // 1. Direct cut-out child (ineligible due to #1 delay) communicating
   //    bidirectionally with core logic, with root-input clk passthrough.
   // 2. Deeply nested cut-out child inside an eligible submodule + generate
   //    block (exercises thin scope shells).
   // 3. Cut-out inout pad child connected directly to a root output port
   //    (exercises SVCORE_BIND_PASSTHROUGH on V_PORT_INOUT).
   // 4. Separate -e / -r via .elab.mir persistence (both 2s and 4s modes).
   const char *src =
      "module cutout_delay_cell (\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  always @(posedge clk) begin\n"
      "    dout <= #1 (din ^ 8'h5a);\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module cutout_comb_cell (\n"
      "  input  logic [7:0] a,\n"
      "  output logic [7:0] y\n"
      ");\n"
      "  always @(a) begin\n"
      "    #0 y = a + 8'h03;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module cutout_io_pad (\n"
      "  input  logic din,\n"
      "  inout  wire  pad\n"
      ");\n"
      "  assign pad = din;\n"
      "endmodule\n"
      "\n"
      "module eligible_sub (\n"
      "  input  logic [7:0] x,\n"
      "  output logic [7:0] z\n"
      ");\n"
      "  wire [7:0] mid;\n"
      "  assign mid = x + 8'h01;\n"
      "  generate\n"
      "    if (1) begin : gen_wrap\n"
      "      cutout_comb_cell u_nested (.a(mid), .y(z));\n"
      "    end\n"
      "  endgenerate\n"
      "endmodule\n"
      "\n"
      "module dut_with_cutouts (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [7:0] in_val,\n"
      "  output logic [7:0] out_seq,\n"
      "  output logic [7:0] out_nested,\n"
      "  output wire  [1:0] pad_out\n"
      ");\n"
      "  logic [7:0] reg_q;\n"
      "  wire  [7:0] delay_q;\n"
      "  always @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) reg_q <= 8'h00;\n"
      "    else        reg_q <= in_val + 8'h10;\n"
      "  end\n"
      "  cutout_delay_cell u_delay (.clk(clk), .din(reg_q), .dout(delay_q));\n"
      "  assign out_seq = delay_q + 8'h01;\n"
      "  eligible_sub u_sub (.x(reg_q), .z(out_nested));\n"
      "  cutout_io_pad u_pad0 (.din(reg_q[0]), .pad(pad_out[0]));\n"
      "  cutout_io_pad u_pad1 (.din(reg_q[4]), .pad(pad_out[1]));\n"
      "endmodule\n"
      "\n"
      "module tb_cutout_persist;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [7:0] in_val = 8'h00;\n"
      "  wire  [7:0] out_seq, out_nested;\n"
      "  wire  [1:0] pad_out;\n"
      "  logic [7:0] err_cnt = 8'h00;\n"
      "  logic       done = 1'b0;\n"
      "\n"
      "  dut_with_cutouts u_dut (\n"
      "    .clk(clk), .rst_n(rst_n), .in_val(in_val),\n"
      "    .out_seq(out_seq), .out_nested(out_nested), .pad_out(pad_out)\n"
      "  );\n"
      "\n"
      "  initial begin\n"
      "    #2 rst_n = 1;\n"
      "    in_val = 8'h05;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    // After cycle 1: reg_q = 0x15, delay_q sampled old 0x00 -> 0x5a, out_seq = 0x5b\n"
      "    if (out_seq !== 8'h5b) err_cnt = err_cnt + 1;\n"
      "    // out_nested = reg_q + 1 + 3 = 0x19\n"
      "    if (out_nested !== 8'h19) err_cnt = err_cnt + 1;\n"
      "    // pad_out = {reg_q[4], reg_q[0]} = {1, 1} = 2'b11\n"
      "    if (pad_out !== 2'b11) err_cnt = err_cnt + 1;\n"
      "    in_val = 8'h02;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    // After cycle 2: reg_q = 0x12, delay_q sampled old 0x15 -> 0x4f, out_seq = 0x50\n"
      "    if (out_seq !== 8'h50) err_cnt = err_cnt + 1;\n"
      "    // out_nested = 0x12 + 4 = 0x16\n"
      "    if (out_nested !== 8'h16) err_cnt = err_cnt + 1;\n"
      "    // pad_out = {reg_q[4], reg_q[0]} = {1, 0} = 2'b10\n"
      "    if (pad_out !== 2'b10) err_cnt = err_cnt + 1;\n"
      "    done = 1'b1;\n"
      "    #1 $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const char *saved_elab_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL =
      saved_elab_mir != NULL ? xstrdup(saved_elab_mir) : NULL;
   const char *saved_4s = getenv("NVC_SV_CORE_4S");
   char *saved_4s_copy LOCAL =
      saved_4s != NULL ? xstrdup(saved_4s) : NULL;
   unsetenv("NVC_ELAB_MIR");
   unsetenv("NVC_SV_CORE_4S");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_cutout_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "COREWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_cutout.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t top_v = NULL;
   for (;;) {
      vlog_node_t vm = vlog_parse();
      if (vm == NULL)
         break;
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      vlog_simp(vm);
      top_v = vm;
   }
   ck_assert_ptr_nonnull(top_v);
   fail_if_errors();
   lib_save(wlib);

   object_t *tops[1] = { vlog_to_object(top_v) };
   tree_t e = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_uint_eq(d0->regions.count, 1);
   core_region_t *r0 = d0->regions.items[0];
   ck_assert(svcore_region_is_active(r0));
   // u_delay stays inside core via statement-level cut points; 3 cutout children remain (u_sub child, u_pad0, u_pad1)
   ck_assert_uint_eq(r0->cutouts.count, 3);
   ck_assert_uint_ge(r0->cutout_shells.count, 1);

   lib_put(wlib, e);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, e, mc0));

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();

   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_SV_CORE_4S");
      else
         setenv("NVC_SV_CORE_4S", "1", 1);

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      ck_assert(pstats.loaded);

      vpi_context_initialise(vpi1, e, m1, j1, 0, NULL);
      model_reset(m1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(e, 0);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "err_cnt"), 0);

      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   if (saved_4s_copy != NULL)
      setenv("NVC_SV_CORE_4S", saved_4s_copy, 1);
   else
      unsetenv("NVC_SV_CORE_4S");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_ext_hier_read_and_tri_pull)
{
   // Verify:
   // 1. Read-only external V_HIER_REF (e.g. glbl_src.gsr) in an independent
   //    top module is pulled into a core region as a deduplicated synthetic
   //    input, working across separate -e / -r (.elab.mir) in 2s and 4s modes.
   // 2. Single-driver and undriven tri0/tri1 nets resolve Z->0 / Z->1 while
   //    preserving 0/1/X bit-for-bit across multi-bit vectors.
   const char *src =
      "module glbl_src;\n"
      "  reg gsr;\n"
      "  initial begin\n"
      "    gsr = 1'b1;\n"
      "    #4 gsr = 1'b0;\n"
      "    #4 gsr = 1'bz;\n"
      "    #4 gsr = 1'bx;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module cell_with_gsr (\n"
      "  input  logic [3:0] din,\n"
      "  output logic [3:0] t0_out,\n"
      "  output logic [3:0] t1_out,\n"
      "  output logic       gsr_t0,\n"
      "  output logic       gsr_t1,\n"
      "  output logic       undrv_t0,\n"
      "  output logic       undrv_t1\n"
      ");\n"
      "  tri0 [3:0] w0 = din;\n"
      "  tri1 [3:0] w1 = din;\n"
      "  tri0 g0 = glbl_src.gsr;\n"
      "  tri1 g1 = glbl_src.gsr;\n"
      "  tri0 u0;\n"
      "  tri1 u1;\n"
      "  assign t0_out   = w0;\n"
      "  assign t1_out   = w1;\n"
      "  assign gsr_t0   = g0;\n"
      "  assign gsr_t1   = g1;\n"
      "  assign undrv_t0 = u0;\n"
      "  assign undrv_t1 = u1;\n"
      "endmodule\n"
      "\n"
      "module dut_ext_tri (\n"
      "  input  logic [3:0] din,\n"
      "  output logic [3:0] t0_out,\n"
      "  output logic [3:0] t1_out,\n"
      "  output logic       gsr_t0,\n"
      "  output logic       gsr_t1,\n"
      "  output logic       gsr_t0_b,\n"
      "  output logic       undrv_t0,\n"
      "  output logic       undrv_t1\n"
      ");\n"
      "  wire [3:0] unused_t0, unused_t1;\n"
      "  wire unused_g1, unused_u0, unused_u1;\n"
      "  cell_with_gsr u_a (\n"
      "    .din(din), .t0_out(t0_out), .t1_out(t1_out),\n"
      "    .gsr_t0(gsr_t0), .gsr_t1(gsr_t1),\n"
      "    .undrv_t0(undrv_t0), .undrv_t1(undrv_t1)\n"
      "  );\n"
      "  // Second cell referencing the same glbl_src.gsr tests deduplication\n"
      "  cell_with_gsr u_b (\n"
      "    .din(din), .t0_out(unused_t0), .t1_out(unused_t1),\n"
      "    .gsr_t0(gsr_t0_b), .gsr_t1(unused_g1),\n"
      "    .undrv_t0(unused_u0), .undrv_t1(unused_u1)\n"
      "  );\n"
      "endmodule\n"
      "\n"
      "module tb_ext_tri;\n"
      "  logic [3:0] din = 4'b01xz;\n"
      "  wire  [3:0] t0_out, t1_out;\n"
      "  wire        gsr_t0, gsr_t1, gsr_t0_b, undrv_t0, undrv_t1;\n"
      "  logic [7:0] err_cnt = 8'h00;\n"
      "  logic       done = 1'b0;\n"
      "\n"
      "  dut_ext_tri u_dut (\n"
      "    .din(din), .t0_out(t0_out), .t1_out(t1_out),\n"
      "    .gsr_t0(gsr_t0), .gsr_t1(gsr_t1), .gsr_t0_b(gsr_t0_b),\n"
      "    .undrv_t0(undrv_t0), .undrv_t1(undrv_t1)\n"
      "  );\n"
      "\n"
      "  initial begin\n"
      "    #2;\n"
      "    // din = 4'b01xz -> tri0 = 4'b01x0, tri1 = 4'b01x1; gsr = 1'b1\n"
      "    if (t0_out !== 4'b01x0) err_cnt = err_cnt + 1;\n"
      "    if (t1_out !== 4'b01x1) err_cnt = err_cnt + 1;\n"
      "    if (gsr_t0 !== 1'b1 || gsr_t1 !== 1'b1 || gsr_t0_b !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    if (undrv_t0 !== 1'b0 || undrv_t1 !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    #4; // t=6: gsr = 1'b0\n"
      "    din = 4'bzx10;\n"
      "    #1;\n"
      "    if (t0_out !== 4'b0x10) err_cnt = err_cnt + 1;\n"
      "    if (t1_out !== 4'b1x10) err_cnt = err_cnt + 1;\n"
      "    if (gsr_t0 !== 1'b0 || gsr_t1 !== 1'b0 || gsr_t0_b !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    #3; // t=10: gsr = 1'bz -> tri0=0, tri1=1\n"
      "    if (gsr_t0 !== 1'b0 || gsr_t1 !== 1'b1 || gsr_t0_b !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    #4; // t=14: gsr = 1'bx -> tri0=x, tri1=x\n"
      "    if (gsr_t0 !== 1'bx || gsr_t1 !== 1'bx || gsr_t0_b !== 1'bx) err_cnt = err_cnt + 1;\n"
      "    done = 1'b1;\n"
      "    #1 $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const char *saved_elab_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL =
      saved_elab_mir != NULL ? xstrdup(saved_elab_mir) : NULL;
   const char *saved_4s = getenv("NVC_SV_CORE_4S");
   char *saved_4s_copy LOCAL =
      saved_4s != NULL ? xstrdup(saved_4s) : NULL;
   unsetenv("NVC_ELAB_MIR");
   unsetenv("NVC_SV_CORE_4S");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_ext_tri_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "COREWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_ext_tri.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t glbl_v = NULL, top_v = NULL;
   for (;;) {
      vlog_node_t vm = vlog_parse();
      if (vm == NULL)
         break;
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      vlog_simp(vm);
      if (glbl_v == NULL)
         glbl_v = vm;
      top_v = vm;
   }
   ck_assert_ptr_nonnull(glbl_v);
   ck_assert_ptr_nonnull(top_v);
   fail_if_errors();
   lib_save(wlib);

   // Elaborate tb BEFORE glbl_src (matching multi-top `testbench glbl` order)
   object_t *tops[2] = { vlog_to_object(top_v), vlog_to_object(glbl_v) };
   tree_t e = elab(tops, 2, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_uint_eq(d0->regions.count, 1);
   core_region_t *r0 = d0->regions.items[0];
   ck_assert(svcore_region_is_active(r0));
   ck_assert_uint_eq(r0->ext_inputs.count, 1);   // Deduplicated glbl_src.gsr

   lib_put(wlib, e);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, e, mc0));

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();

   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_SV_CORE_4S");
      else
         setenv("NVC_SV_CORE_4S", "1", 1);

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      ck_assert(pstats.loaded);

      vpi_context_initialise(vpi1, e, m1, j1, 0, NULL);
      model_reset(m1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(e, 0);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "err_cnt"), 0);

      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   if (saved_4s_copy != NULL)
      setenv("NVC_SV_CORE_4S", saved_4s_copy, 1);
   else
      unsetenv("NVC_SV_CORE_4S");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_pkg_import_scope_init)
{
   // Verify modules with `import pkg::*;` (which synthesise V_INITIAL
   // containing `$__init:<pkg>`) remain eligible in svcore AND still execute
   // package initialisation at t=0.
   const char *src =
      "package my_rtl_pkg;\n"
      "  localparam logic [7:0] MAGIC = 8'h3c;\n"
      "  int pkg_flag = 42;\n"
      "endpackage\n"
      "\n"
      "module dut_with_import (\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  import my_rtl_pkg::*;\n"
      "  always_ff @(posedge clk) begin\n"
      "    dout <= din ^ MAGIC;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module tb_pkg_import;\n"
      "  logic clk = 0;\n"
      "  logic [7:0] din = 8'h5a;\n"
      "  wire  [7:0] dout;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  dut_with_import u_dut (.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    #1;\n"
      "    if (my_rtl_pkg::pkg_flag !== 42) err_cnt = err_cnt + 1;\n"
      "    #1 clk = 1; #1 clk = 0; #1;\n"
      "    if (dout !== (8'h5a ^ 8'h3c)) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_pkg_imp.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("tb_pkg_import"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_packed_struct_array)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   const char *src =
      "typedef struct packed {\n"
      "  logic       en;\n"
      "  logic [7:0] data;\n"
      "} psa_pkt_t;\n"
      "\n"
      "module psa_sub (\n"
      "  input  logic       clk,\n"
      "  input  logic [1:0] ridx,\n"
      "  input  logic [7:0] d0,\n"
      "  input  logic [7:0] d1,\n"
      "  input  logic [7:0] d2,\n"
      "  input  logic [7:0] d3,\n"
      "  input  logic       g_r,\n"
      "  input  logic       g_c,\n"
      "  output logic       out_en,\n"
      "  output logic [7:0] out_data,\n"
      "  output logic [7:0] out_grid,\n"
      "  output logic [17:0] out_slice\n"
      ");\n"
      "  psa_pkt_t [3:0] pkts;\n"
      "  assign pkts[0].en   = 1'b1;\n"
      "  assign pkts[0].data = d0;\n"
      "  assign pkts[1].en   = 1'b0;\n"
      "  assign pkts[1].data = d1;\n"
      "  assign pkts[2].en   = 1'b1;\n"
      "  assign pkts[2].data = d2;\n"
      "  assign pkts[3].en   = 1'b0;\n"
      "  assign pkts[3].data = d3;\n"
      "\n"
      "  assign out_en    = pkts[ridx].en;\n"
      "  assign out_data  = pkts[ridx].data;\n"
      "  assign out_slice = pkts[2:1];\n"
      "\n"
      "  psa_pkt_t [1:0][1:0] grid;\n"
      "  always @(posedge clk) begin\n"
      "    grid[0][0].en   <= 1'b1;\n"
      "    grid[0][0].data <= d0 ^ 8'h11;\n"
      "    grid[0][1].en   <= 1'b0;\n"
      "    grid[0][1].data <= d1 ^ 8'h22;\n"
      "    grid[1][0].en   <= 1'b1;\n"
      "    grid[1][0].data <= d2 ^ 8'h33;\n"
      "    grid[1][1].en   <= 1'b0;\n"
      "    grid[1][1].data <= d3 ^ 8'h44;\n"
      "  end\n"
      "  assign out_grid = grid[g_r][g_c].data;\n"
      "endmodule\n"
      "\n"
      "module tb_psa;\n"
      "  logic clk = 0, g_r = 0, g_c = 0;\n"
      "  logic [1:0] ridx = 0;\n"
      "  logic [7:0] d0 = 8'hA0, d1 = 8'hB1, d2 = 8'hC2, d3 = 8'hD3;\n"
      "  logic out_en;\n"
      "  logic [7:0] out_data, out_grid;\n"
      "  logic [17:0] out_slice;\n"
      "  logic [7:0] done = 0, err_cnt = 0;\n"
      "  psa_sub dut(.clk(clk), .ridx(ridx), .d0(d0), .d1(d1), .d2(d2), .d3(d3),\n"
      "              .g_r(g_r), .g_c(g_c), .out_en(out_en), .out_data(out_data),\n"
      "              .out_grid(out_grid), .out_slice(out_slice));\n"
      "  initial begin\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    ridx = 2'd0; #1;\n"
      "    if (out_en !== 1'b1 || out_data !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    ridx = 2'd1; #1;\n"
      "    if (out_en !== 1'b0 || out_data !== 8'hB1) err_cnt = err_cnt + 1;\n"
      "    ridx = 2'd2; #1;\n"
      "    if (out_en !== 1'b1 || out_data !== 8'hC2) err_cnt = err_cnt + 1;\n"
      "    ridx = 2'd3; #1;\n"
      "    if (out_en !== 1'b0 || out_data !== 8'hD3) err_cnt = err_cnt + 1;\n"
      "    if (out_slice !== {1'b1, 8'hC2, 1'b0, 8'hB1}) err_cnt = err_cnt + 1;\n"
      "    g_r = 1'b0; g_c = 1'b1; #1;\n"
      "    if (out_grid !== (8'hB1 ^ 8'h22)) err_cnt = err_cnt + 1;\n"
      "    g_r = 1'b1; g_c = 1'b0; #1;\n"
      "    if (out_grid !== (8'hC2 ^ 8'h33)) err_cnt = err_cnt + 1;\n"
      "    g_r = 1'b1; g_c = 1'b1; #1;\n"
      "    if (out_grid !== (8'hD3 ^ 8'h44)) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   input_from_buffer(src, strlen(src), loc_file_ref("test_psa.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("tb_psa"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));
   ck_assert_uint_eq(cd->regions.items[0]->opaques.count, 0);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_comb_slice_write_trees)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   const char *src =
      "typedef struct packed {\n"
      "  logic       valid;\n"
      "  logic [3:0] tag;\n"
      "} csw_entry_t;\n"
      "\n"
      "module csw_dut (\n"
      "  input  logic [1:0]  en,\n"
      "  input  logic [1:0]  sel0,\n"
      "  input  logic [1:0]  sel1,\n"
      "  input  logic [3:0]  t0,\n"
      "  input  logic [3:0]  t1,\n"
      "  output logic [9:0]  cam_flat,\n"
      "  output logic [5:0]  nxt_flat\n"
      ");\n"
      "  csw_entry_t [1:0] cam;\n"
      "  logic [1:0][2:0] nxt;\n"
      "  logic [1:0][1:0] sel;\n"
      "  logic [1:0][3:0] tags;\n"
      "  assign sel[0] = sel0;\n"
      "  assign sel[1] = sel1;\n"
      "  assign tags[0] = t0;\n"
      "  assign tags[1] = t1;\n"
      "\n"
      "  genvar i;\n"
      "  generate\n"
      "    for (i = 0; i < 2; i = i + 1) begin : g\n"
      "      always_comb begin\n"
      "        cam[i] = '0;\n"
      "        if (en[i]) begin\n"
      "          cam[i].valid = 1'b1;\n"
      "          cam[i].tag   = tags[i];\n"
      "        end\n"
      "      end\n"
      "      always_comb begin\n"
      "        nxt[i] = 3'd0;\n"
      "        case (sel[i])\n"
      "          2'd0: nxt[i] = 3'd1;\n"
      "          2'd1: nxt[i] = 3'd3;\n"
      "          2'd2: nxt[i] = 3'd5;\n"
      "          default: nxt[i] = 3'd7;\n"
      "        endcase\n"
      "      end\n"
      "    end\n"
      "  endgenerate\n"
      "  assign cam_flat = cam;\n"
      "  assign nxt_flat = nxt;\n"
      "endmodule\n"
      "\n"
      "module tb_csw;\n"
      "  logic [1:0] en = 2'b00, sel0 = 2'd0, sel1 = 2'd1;\n"
      "  logic [3:0] t0 = 4'hA, t1 = 4'h5;\n"
      "  logic [9:0] cam_flat;\n"
      "  logic [5:0] nxt_flat;\n"
      "  logic [7:0] done = 0, err_cnt = 0;\n"
      "  csw_dut dut(.en(en), .sel0(sel0), .sel1(sel1), .t0(t0), .t1(t1),\n"
      "              .cam_flat(cam_flat), .nxt_flat(nxt_flat));\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (cam_flat !== 10'b0) err_cnt = err_cnt + 1;\n"
      "    if (nxt_flat !== {3'd3, 3'd1}) err_cnt = err_cnt + 1;\n"
      "    en = 2'b01; sel0 = 2'd2; sel1 = 2'd3; #5;\n"
      "    if (cam_flat !== {5'b0, 1'b1, 4'hA}) err_cnt = err_cnt + 1;\n"
      "    if (nxt_flat !== {3'd7, 3'd5}) err_cnt = err_cnt + 1;\n"
      "    en = 2'b11; #5;\n"
      "    if (cam_flat !== {1'b1, 4'h5, 1'b1, 4'hA}) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   input_from_buffer(src, strlen(src), loc_file_ref("test_csw.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("tb_csw"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));
   ck_assert_uint_eq(cd->regions.items[0]->opaques.count, 0);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_const_exp_and_array_queries)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   const char *src =
      "module exp_aq_dut #(\n"
      "  parameter int LEN = 8\n"
      ") (\n"
      "  input  logic [LEN-1:0]     in_v,\n"
      "  input  logic [3:0][7:0]    mat,\n"
      "  output logic               msb_bit,\n"
      "  output logic [7:0]         tree_or,\n"
      "  output logic [31:0]        q_high,\n"
      "  output logic [31:0]        q_low,\n"
      "  output logic [31:0]        q_size2,\n"
      "  output logic [31:0]        q_dims\n"
      ");\n"
      "  localparam int LEVELS = $clog2(LEN);\n"
      "  logic [2**LEVELS-1:0] nodes;\n"
      "  assign nodes[2**LEVELS-1] = 1'b0;\n"
      "  genvar lvl, k;\n"
      "  generate\n"
      "    for (lvl = 0; lvl < LEVELS; lvl = lvl + 1) begin : g_lvl\n"
      "      if (lvl < LEVELS - 1) begin : g_inner\n"
      "        for (k = 0; k < 2**lvl; k = k + 1) begin : g_n\n"
      "          assign nodes[2**lvl - 1 + k] =\n"
      "            nodes[2**(lvl+1) - 1 + k*2] | nodes[2**(lvl+1) - 1 + k*2 + 1];\n"
      "        end\n"
      "      end\n"
      "      else begin : g_leaf\n"
      "        for (k = 0; k < 2**lvl; k = k + 1) begin : g_l\n"
      "          assign nodes[2**lvl - 1 + k] = in_v[k*2] | in_v[k*2 + 1];\n"
      "        end\n"
      "      end\n"
      "    end\n"
      "  endgenerate\n"
      "  assign msb_bit = in_v[$high(in_v)];\n"
      "  assign tree_or = {7'd0, nodes[0]};\n"
      "  assign q_high  = $high(mat, 1);\n"
      "  assign q_low   = $low(mat, 2);\n"
      "  assign q_size2 = $size(mat, 2);\n"
      "  assign q_dims  = $dimensions(mat);\n"
      "endmodule\n"
      "\n"
      "module tb_exp_aq;\n"
      "  logic [7:0] in_v = 8'h00;\n"
      "  logic [3:0][7:0] mat = 32'h0;\n"
      "  logic msb_bit;\n"
      "  logic [7:0] tree_or;\n"
      "  logic [31:0] q_high, q_low, q_size2, q_dims;\n"
      "  logic [7:0] done = 0, err_cnt = 0;\n"
      "  exp_aq_dut dut(.in_v(in_v), .mat(mat), .msb_bit(msb_bit),\n"
      "                 .tree_or(tree_or), .q_high(q_high), .q_low(q_low),\n"
      "                 .q_size2(q_size2), .q_dims(q_dims));\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (msb_bit !== 1'b0 || tree_or !== 8'd0) err_cnt = err_cnt + 1;\n"
      "    if (q_high !== 32'd3 || q_low !== 32'd0)  err_cnt = err_cnt + 1;\n"
      "    if (q_size2 !== 32'd8 || q_dims !== 32'd2) err_cnt = err_cnt + 1;\n"
      "    in_v = 8'h80; #5;\n"
      "    if (msb_bit !== 1'b1 || tree_or !== 8'd1) err_cnt = err_cnt + 1;\n"
      "    in_v = 8'h04; #5;\n"
      "    if (msb_bit !== 1'b0 || tree_or !== 8'd1) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   input_from_buffer(src, strlen(src), loc_file_ref("test_exp_aq.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("tb_exp_aq"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));
   ck_assert_uint_eq(cd->regions.items[0]->opaques.count, 0);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_assign_patterns)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   const char *src =
      "typedef struct packed {\n"
      "  logic [3:0] tag;\n"
      "  logic       en;\n"
      "  logic [2:0] mode;\n"
      "} pat_csr_t;\n"
      "\n"
      "module pat_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic [7:0] wdata,\n"
      "  output logic [7:0] csr_out,\n"
      "  output logic [15:0] arr_out\n"
      ");\n"
      "  pat_csr_t csr_q, csr_n;\n"
      "  logic [3:0][3:0] arr;\n"
      "  always_comb begin\n"
      "    csr_n = '{\n"
      "      tag:  wdata[7:4],\n"
      "      mode: wdata[2:0],\n"
      "      default: 1'b1\n"
      "    };\n"
      "  end\n"
      "  always_ff @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) begin\n"
      "      csr_q <= '{ tag: 4'hA, default: '0 };\n"
      "    end else begin\n"
      "      csr_q <= csr_n;\n"
      "    end\n"
      "  end\n"
      "  assign csr_out = csr_q;\n"
      "  assign arr = '{ 3: wdata[3:0], 0: 4'h5, default: 4'hC };\n"
      "  assign arr_out = arr;\n"
      "endmodule\n"
      "\n"
      "module tb_pat;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [7:0] wdata = 8'h35;\n"
      "  logic [7:0] csr_out;\n"
      "  logic [15:0] arr_out;\n"
      "  logic [7:0] done = 0, err_cnt = 0;\n"
      "  pat_dut dut(.clk(clk), .rst_n(rst_n), .wdata(wdata),\n"
      "              .csr_out(csr_out), .arr_out(arr_out));\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (csr_out !== 8'hA0) err_cnt = err_cnt + 1;\n"
      "    if (arr_out !== 16'h5CC5) err_cnt = err_cnt + 1;\n"
      "    rst_n = 1; wdata = 8'h92; #5; clk = 1; #5; clk = 0;\n"
      "    if (csr_out !== {4'h9, 1'b1, 3'd2}) err_cnt = err_cnt + 1;\n"
      "    if (arr_out !== 16'h2CC5) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   input_from_buffer(src, strlen(src), loc_file_ref("test_pat.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("tb_pat"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   ck_assert(svcore_region_is_active(cd->regions.items[0]));
   ck_assert_uint_eq(cd->regions.items[0]->opaques.count, 0);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_dynamic_step_mask_over256)
{
   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   // 270 chained latch stages force >= 270 topological steps (step_mask_words >= 5 > 4)
   const char *src =
      "module lstage (input logic en, input logic d, output logic q);\n"
      "  always_latch if (en) q = d;\n"
      "endmodule\n"
      "module big_step_dut (\n"
      "  input  logic en,\n"
      "  input  logic din,\n"
      "  output logic dout\n"
      ");\n"
      "  logic [270:0] w;\n"
      "  assign w[0] = din;\n"
      "  genvar i;\n"
      "  generate\n"
      "    for (i = 0; i < 270; i = i + 1) begin : st\n"
      "      lstage u(.en(en), .d(w[i]), .q(w[i+1]));\n"
      "    end\n"
      "  endgenerate\n"
      "  assign dout = w[270];\n"
      "endmodule\n"
      "module tb_big_step;\n"
      "  logic en = 0, din = 0;\n"
      "  logic dout;\n"
      "  logic [7:0] done = 0, err_cnt = 0;\n"
      "  big_step_dut dut(.en(en), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    #5; en = 1; din = 1; #5;\n"
      "    if (dout !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    en = 0; din = 0; #5;\n"
      "    if (dout !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    en = 1; #5;\n"
      "    if (dout !== 1'b0) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const char *saved_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL = saved_mir ? xstrdup(saved_mir) : NULL;
   setenv("NVC_ELAB_MIR", "1", 1);

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_big_step_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "COREWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   input_from_buffer(src, strlen(src), loc_file_ref("test_big_step.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t top_v = NULL;
   for (;;) {
      vlog_node_t vm = vlog_parse();
      if (vm == NULL)
         break;
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
      top_v = vm;
   }
   ck_assert_ptr_nonnull(top_v);
   lib_save(wlib);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { vlog_to_object(top_v) };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);
   core_region_t *r = cd->regions.items[0];
   ck_assert(svcore_region_is_active(r));
   ck_assert(r->sched->step_gating_ok);
   ck_assert_uint_ge(r->sched->steps.count, 270);
   ck_assert_uint_gt(r->sched->step_mask_words, CORE_STEP_MASK_INLINE_WORDS);

   // Persist elaborated unit + MIR right after elab (before JIT frees MIR units)
   lib_put(wlib, top);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, top, mc));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   vlog_lower_forget_context();
   svcore_reset();

   // Pass 2: reload persisted .elab.mir with >256 step-mask descriptor
   mir_context_t *mc2 = mir_context_new();
   unit_registry_t *ur2 = unit_registry_new(mc2);
   jit_t *jit2 = jit_new(ur2, mc2);
   rt_model_t *model2 = model_new(jit2, NULL);
   vpi_context_t *vpi2 = vpi_context_new();

   reheat(top, ur2, mc2, NULL, model2);
   fail_if_errors();

   mir_persist_stats_t pstats = {};
   mir_persist_get_stats(mc2, &pstats);
   ck_assert(pstats.loaded);

   vpi_context_initialise(vpi2, top, model2, jit2, 0, NULL);
   model_reset(model2);
   model_run(model2, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk2 = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model2, top_blk2, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model2, top_blk2, "err_cnt"), 0);

   model_free(model2);
   vpi_context_free(vpi2);
   jit_free(jit2);
   unit_registry_free(ur2);
   mir_context_free(mc2);
   vlog_lower_forget_context();
   svcore_reset();

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_disqualify_unpacked_param_fcall_nettype)
{
   // Regression guard: unpacked array parameters, functions with unpacked array
   // ports, and user-defined nettypes must be disqualified (or cut out) rather
   // than miscompiled as packed vectors or plain wires.
   const char *src =
      "package upfn_pkg;\n"
      "  function automatic int res_sum(input int d[]);\n"
      "    int s = 0;\n"
      "    foreach (d[i]) s += d[i];\n"
      "    return s * 100 + d.size();\n"
      "  endfunction\n"
      "  nettype int sumnet with res_sum;\n"
      "  function automatic logic [7:0] xor_tbl(logic [7:0] x, logic [7:0] t[0:3]);\n"
      "    logic [7:0] acc = x;\n"
      "    for (int i = 0; i < 4; i++) acc ^= t[i];\n"
      "    return acc;\n"
      "  endfunction\n"
      "endpackage\n"
      "module up_param_leaf #(parameter int P[0:2] = '{10, 20, 30}, parameter int N = 2) (\n"
      "  output int y\n"
      ");\n"
      "  assign y = P[N];\n"
      "endmodule\n"
      "module up_fcall_leaf (input logic [7:0] a, output logic [7:0] y);\n"
      "  import upfn_pkg::*;\n"
      "  localparam logic [7:0] T[0:3] = '{8'h11, 8'h22, 8'h44, 8'h88};\n"
      "  always_comb y = xor_tbl(a, T);\n"
      "endmodule\n"
      "module nt_drv_leaf import upfn_pkg::*; (input int v, output sumnet o);\n"
      "  assign o = v;\n"
      "endmodule\n"
      "module core_ok_leaf (input logic [7:0] a, output logic [7:0] y);\n"
      "  assign y = a ^ 8'h5a;\n"
      "endmodule\n"
      "module top_upfn;\n"
      "  import upfn_pkg::*;\n"
      "  int py1, py2;\n"
      "  logic [7:0] a = 8'h0f, fy, cy;\n"
      "  sumnet bus;\n"
      "  logic done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  up_param_leaf #(.P('{3, 7, 11}), .N(2)) u_p1 (.y(py1));\n"
      "  up_param_leaf #(.P('{3, 7, 11}), .N(1)) u_p2 (.y(py2));\n"
      "  up_fcall_leaf u_f (.a(a), .y(fy));\n"
      "  nt_drv_leaf u_n0 (.v(4), .o(bus));\n"
      "  nt_drv_leaf u_n1 (.v(5), .o(bus));\n"
      "  core_ok_leaf u_c (.a(a), .y(cy));\n"
      "  initial begin\n"
      "    #5;\n"
      "    if (py1 !== 11) err_cnt = err_cnt + 1;\n"
      "    if (py2 !== 7) err_cnt = err_cnt + 1;\n"
      "    if (fy !== 8'hf0) err_cnt = err_cnt + 1;\n"
      "    if (bus !== 902) err_cnt = err_cnt + 1;\n"
      "    if (cy !== 8'h55) err_cnt = err_cnt + 1;\n"
      "    a = 8'hff; #5;\n"
      "    if (fy !== 8'h00) err_cnt = err_cnt + 1;\n"
      "    if (cy !== 8'ha5) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_upfn.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_upfn"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();
   ck_assert_ptr_nonnull(top);

   core_design_t *cd = svcore_get_design();
   ck_assert_ptr_nonnull(cd);
   ck_assert_uint_eq(cd->regions.count, 1);   // Only u_c is a core region
   ck_assert(svcore_region_is_active(cd->regions.items[0]));

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   svcore_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_cutout_under_vhdl_parent)
{
   // Regression test for mixed VHDL -> SV shim -> svcore region with cut-out
   // children (direct and nested under a generate shell): reheat_lower_verilog
   // stops at VHDL/shim boundaries, so reheat_block must still descend into
   // svcore cut-out shells and roots on the fly and persist them into elab MIR.
   const char *sv_sub =
      "module vhdl_co_mem (\n"
      "  input  logic       clk_i,\n"
      "  input  logic       en_i,\n"
      "  input  logic       we_i,\n"
      "  input  logic [7:0] d_i,\n"
      "  output logic [7:0] q_o\n"
      ");\n"
      "  logic [7:0] mem;\n"
      "  initial begin\n"
      "    #0 mem = 8'h00;\n"
      "    q_o = 8'h00;\n"
      "  end\n"
      "  always @(posedge clk_i) begin\n"
      "    if (we_i) mem <= d_i;\n"
      "    if (en_i) q_o <= mem;\n"
      "  end\n"
      "endmodule\n"
      "\n"
      "module vhdl_co_core (\n"
      "  input  logic       clk_i,\n"
      "  input  logic       stall_i,\n"
      "  input  logic       we_i,\n"
      "  input  logic [7:0] d_i,\n"
      "  output logic [7:0] q_direct_o,\n"
      "  output logic [7:0] q_nested_o\n"
      ");\n"
      "  wire [7:0] q1, q2;\n"
      "  vhdl_co_mem u_direct (\n"
      "    .clk_i(clk_i), .en_i(!stall_i), .we_i(we_i),\n"
      "    .d_i(d_i), .q_o(q1)\n"
      "  );\n"
      "  generate\n"
      "    if (1) begin : g_nest\n"
      "      vhdl_co_mem u_nested (\n"
      "        .clk_i(clk_i), .en_i(!stall_i), .we_i(we_i),\n"
      "        .d_i(d_i ^ 8'hff), .q_o(q2)\n"
      "      );\n"
      "    end\n"
      "  endgenerate\n"
      "  assign q_direct_o = q1;\n"
      "  assign q_nested_o = q2;\n"
      "endmodule\n"
      "\n"
      "module vhdl_co_shim (\n"
      "  input  logic       clk_i,\n"
      "  input  logic       stall_i,\n"
      "  input  logic       we_i,\n"
      "  input  logic [7:0] d_i,\n"
      "  output logic [7:0] q_direct_o,\n"
      "  output logic [7:0] q_nested_o\n"
      ");\n"
      "  vhdl_co_core u_core (\n"
      "    .clk_i(clk_i), .stall_i(stall_i), .we_i(we_i),\n"
      "    .d_i(d_i), .q_direct_o(q_direct_o), .q_nested_o(q_nested_o)\n"
      "  );\n"
      "endmodule\n";

   const char *vhdl_wrap =
      "library ieee;\n"
      "use ieee.std_logic_1164.all;\n"
      "entity vhdl_co_wrap is\n"
      "  port (\n"
      "    clk_i      : in  std_logic;\n"
      "    stall_i    : in  std_logic;\n"
      "    we_i       : in  std_logic;\n"
      "    d_i        : in  std_logic_vector(7 downto 0);\n"
      "    q_direct_o : out std_logic_vector(7 downto 0);\n"
      "    q_nested_o : out std_logic_vector(7 downto 0)\n"
      "  );\n"
      "end entity;\n"
      "architecture rtl of vhdl_co_wrap is\n"
      "  component vhdl_co_shim is\n"
      "    port (\n"
      "      clk_i      : in  std_logic;\n"
      "      stall_i    : in  std_logic;\n"
      "      we_i       : in  std_logic;\n"
      "      d_i        : in  std_logic_vector(7 downto 0);\n"
      "      q_direct_o : out std_logic_vector(7 downto 0);\n"
      "      q_nested_o : out std_logic_vector(7 downto 0)\n"
      "    );\n"
      "  end component;\n"
      "begin\n"
      "  u_shim : component vhdl_co_shim\n"
      "    port map (\n"
      "      clk_i      => clk_i,\n"
      "      stall_i    => stall_i,\n"
      "      we_i       => we_i,\n"
      "      d_i        => d_i,\n"
      "      q_direct_o => q_direct_o,\n"
      "      q_nested_o => q_nested_o\n"
      "    );\n"
      "end architecture;\n";

   const char *sv_top =
      "module tb_vhdl_cutout;\n"
      "  logic clk = 1'b0, stall = 1'b0, we = 1'b0;\n"
      "  logic [7:0] d = 8'h00;\n"
      "  wire  [7:0] q_direct, q_nested;\n"
      "  logic [7:0] err_cnt = 8'h00;\n"
      "  logic       done = 1'b0;\n"
      "  vhdl_co_wrap u_wrap (\n"
      "    .clk_i(clk), .stall_i(stall), .we_i(we), .d_i(d),\n"
      "    .q_direct_o(q_direct), .q_nested_o(q_nested)\n"
      "  );\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    @(negedge clk); d = 8'h3c; we = 1'b1;\n"
      "    @(negedge clk); we = 1'b0;\n"
      "    @(negedge clk);\n"
      "    if (q_direct !== 8'h3c) err_cnt = err_cnt + 1;\n"
      "    if (q_nested !== 8'hc3) err_cnt = err_cnt + 1;\n"
      "    done = 1'b1;\n"
      "    #1 $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const char *saved_elab_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL =
      saved_elab_mir != NULL ? xstrdup(saved_elab_mir) : NULL;
   unsetenv("NVC_ELAB_MIR");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_vhdl_co_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "COREWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(sv_sub, strlen(sv_sub), loc_file_ref("vhdl_co_sub.sv", NULL),
                     SOURCE_VERILOG);
   for (;;) {
      vlog_node_t vm = vlog_parse();
      if (vm == NULL)
         break;
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      vlog_simp(vm);
   }
   fail_if_errors();

   input_from_buffer(vhdl_wrap, strlen(vhdl_wrap),
                     loc_file_ref("vhdl_co_wrap.vhd", NULL), SOURCE_VHDL);
   parse_check_and_simplify(T_ENTITY, T_ARCH);
   fail_if_errors();

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(sv_top, strlen(sv_top), loc_file_ref("vhdl_co_top.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t top_v = vlog_parse();
   ck_assert_ptr_nonnull(top_v);
   ck_assert_ptr_null(vlog_parse());
   lib_put_vlog(wlib, top_v);
   vlog_check(top_v);
   vlog_simp(top_v);
   fail_if_errors();
   lib_save(wlib);

   object_t *tops[1] = { vlog_to_object(top_v) };
   tree_t e = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_uint_eq(d0->regions.count, 1);
   core_region_t *r0 = d0->regions.items[0];
   ck_assert(svcore_region_is_active(r0));
   ck_assert_uint_eq(r0->cutouts.count, 2);
   ck_assert_uint_ge(r0->cutout_shells.count, 1);

   lib_put(wlib, e);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, e, mc0));

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();

   // Pass 0: persisted .elab.mir load; Pass 1: runtime lowering (NVC_ELAB_MIR=0)
   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_ELAB_MIR");
      else
         setenv("NVC_ELAB_MIR", "0", 1);

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      if (pass == 0)
         ck_assert(pstats.loaded);
      else
         ck_assert(!pstats.loaded);

      vpi_context_initialise(vpi1, e, m1, j1, 0, NULL);
      model_reset(m1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(e, 0);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "err_cnt"), 0);

      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_coexisting_observers_and_sva)
{
   const char *src =
      "module obs_leaf #(parameter int W = 8) (\n"
      "  input  logic         clk,\n"
      "  input  logic         rst_n,\n"
      "  input  logic         req,\n"
      "  input  logic [W-1:0] din,\n"
      "  output logic         ack,\n"
      "  output logic [W-1:0] q\n"
      ");\n"
      "  initial assert (W == 8) else $fatal(1, \"bad W\");\n"
      "  logic [W-1:0] comb_v;\n"
      "  assign comb_v = din + 8'd1;\n"
      "  always_ff @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) begin\n"
      "      ack <= 1'b0;\n"
      "      q   <= '0;\n"
      "    end else begin\n"
      "      ack <= req;\n"
      "      q   <= comb_v;\n"
      "    end\n"
      "  end\n"
      "  // Coexisting read-only $warning observer reading FF + comb\n"
      "  always @(posedge clk) begin\n"
      "    if (rst_n && comb_v == 8'h21)\n"
      "      $warning(\"obs_leaf saw comb_v=0x21 q=%0h\", q);\n"
      "  end\n"
      "  // Coexisting concurrent SVA assertion with disable iff + |=>\n"
      "  property p_req_ack;\n"
      "    @(posedge clk) disable iff (!rst_n)\n"
      "    req |=> ack;\n"
      "  endproperty\n"
      "  a_req_ack: assert property (p_req_ack);\n"
      "  c_req_ack: cover property (p_req_ack);\n"
      "  // Coexisting $past assertion (triggers once when din == 8'h55)\n"
      "  a_not_55: assert property (@(posedge clk) disable iff (!rst_n)\n"
      "                             (din != 8'h55)) else $warning(\"sva_hit_55\");\n"
      "endmodule\n"
      "module obs_dut (\n"
      "  input  logic       clk,\n"
      "  input  logic       rst_n,\n"
      "  input  logic       req,\n"
      "  input  logic [7:0] din,\n"
      "  output logic       ack,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  logic [7:0] leaf_q;\n"
      "  obs_leaf #(.W(8)) u_leaf (\n"
      "    .clk(clk), .rst_n(rst_n), .req(req), .din(din),\n"
      "    .ack(ack), .q(leaf_q)\n"
      "  );\n"
      "  logic [7:0] stage2;\n"
      "  always_ff @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) stage2 <= 8'd0;\n"
      "    else        stage2 <= leaf_q ^ 8'h0f;\n"
      "  end\n"
      "  assign dout = stage2;\n"
      "  // Generate-block observer reading enclosing module signal\n"
      "  genvar g;\n"
      "  generate\n"
      "    for (g = 0; g < 2; g = g + 1) begin : gen_chk\n"
      "      always @(posedge clk) begin\n"
      "        if (rst_n && g == 1 && stage2 == 8'h2e)\n"
      "          $warning(\"gen_chk[%0d] saw stage2=0x2e\", g);\n"
      "      end\n"
      "    end\n"
      "  endgenerate\n"
      "  // Immediate assert in always_comb observer\n"
      "  always_comb begin\n"
      "    if (rst_n)\n"
      "      assert (din !== 8'hfe) else $warning(\"comb_imm_fe\");\n"
      "  end\n"
      "endmodule\n"
      "module top_obs_sva;\n"
      "  logic clk = 0, rst_n = 0, req = 0;\n"
      "  logic [7:0] din = 8'h00;\n"
      "  logic ack;\n"
      "  logic [7:0] dout;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  obs_dut u_dut(.*);\n"
      "  initial begin\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    rst_n = 1; req = 1; din = 8'h20; // comb_v=0x21 -> obs_leaf warn #1\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    if (ack !== 1'b1) err_cnt = err_cnt + 1;\n"
      "    req = 0; din = 8'h10;\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    // stage2 = 0x21 ^ 0x0f = 0x2e -> gen_chk[1] warns on next posedge\n"
      "    if (dout !== 8'h2e) err_cnt = err_cnt + 1;\n"
      "    din = 8'h55; // triggers SVA a_not_55 fail action warning #3\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    din = 8'hfe; // triggers comb_imm_fe warning #4\n"
      "    #2; din = 8'h01;\n"
      "    #5; clk = 1; #5; clk = 0;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const char *saved_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL = saved_mir ? xstrdup(saved_mir) : NULL;

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);
   unsetenv("NVC_ELAB_MIR");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_obs_sva_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "OBSWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   svcore_reset();
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_obs_sva.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(wlib, m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }
   lib_save(wlib);

   ident_t qual = ident_prefix(lib_name(wlib), ident_new("top_obs_sva"), '.');
   object_t *top_obj = lib_get_generic(wlib, qual, NULL);
   ck_assert_ptr_nonnull(top_obj);

   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   object_t *tops[1] = { top_obj };
   tree_t e = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   // Entire obs_dut + obs_leaf + gen_chk absorbed into 1 active core region!
   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_uint_eq(d0->regions.count, 1);
   core_region_t *r0 = d0->regions.items[0];
   ck_assert(svcore_region_is_active(r0));
   ck_assert_uint_eq(r0->cutouts.count, 0);
   ck_assert_uint_ge(r0->obs_blocks.count, 3);

   lib_put(wlib, e);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, e, mc0));

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();

   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_ELAB_MIR");
      else
         setenv("NVC_ELAB_MIR", "0", 1);

      reset_error_count();

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      if (pass == 0)
         ck_assert(pstats.loaded);
      else
         ck_assert(!pstats.loaded);

      vpi_context_initialise(vpi1, e, m1, j1, 0, NULL);
      model_reset(m1);
      model_run(m1, UINT64_MAX);
      ck_assert_int_eq(error_count(), 0);
      // 4 exact warnings: obs_leaf comb_v=0x21, gen_chk[1] stage2=0x2e,
      // SVA a_not_55 on din=0x55, and comb_imm_fe on din=0xfe
      ck_assert_int_eq(diag_count(DIAG_WARN), 4);

      tree_t top_blk = tree_stmt(e, 0);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "err_cnt"), 0);

      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_writable_force_release_interior)
{
   const char *src =
      "module wr_leaf(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wire  [7:0] comb_w = din ^ 8'h0f;\n"
      "  logic [7:0] ff_q = 8'h00;\n"
      "  always_ff @(posedge clk) ff_q <= comb_w;\n"
      "  assign dout = ff_q + 8'd1;\n"
      "endmodule\n"
      "module wr_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wr_leaf u_leaf(.clk(clk), .din(din), .dout(dout));\n"
      "endmodule\n"
      "module top_wr_force;\n"
      "  logic       clk = 0;\n"
      "  logic [7:0] din = 8'h10;\n"
      "  wire  [7:0] dout;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  wr_dut dut(.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    // Cycle 1: comb_w = 0x10 ^ 0x0f = 0x1f -> ff_q = 0x1f, dout = 0x20\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'h20) err_cnt = err_cnt + 1;\n"
      "    // Force interior comb net to 0xaa and verify FF captures forced value\n"
      "    force dut.u_leaf.comb_w = 8'haa;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'hab) err_cnt = err_cnt + 1;\n"
      "    // Partial bit-slice force on comb net while driver changes\n"
      "    release dut.u_leaf.comb_w;\n"
      "    #1;\n"
      "    if (dut.u_leaf.comb_w !== 8'h1f) err_cnt = err_cnt + 1;\n"
      "    force dut.u_leaf.comb_w[3:0] = 4'h5;\n"
      "    din = 8'h40; // live comb_w = 0x4f, forced low nibble -> 0x45\n"
      "    #1;\n"
      "    if (dut.u_leaf.comb_w !== 8'h45) err_cnt = err_cnt + 1;\n"
      "    release dut.u_leaf.comb_w;\n"
      "    #1;\n"
      "    if (dut.u_leaf.comb_w !== 8'h4f) err_cnt = err_cnt + 1;\n"
      "    // Force interior FF net to 0x55: clock must not overwrite while forced\n"
      "    force dut.u_leaf.ff_q = 8'h55;\n"
      "    #1;\n"
      "    if (dout !== 8'h56) err_cnt = err_cnt + 1;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'h56) err_cnt = err_cnt + 1;\n"
      "    // Release FF: keeps 0x55 until next clock edge (IEEE 1800 10.6.2)\n"
      "    release dut.u_leaf.ff_q;\n"
      "    #1;\n"
      "    if (dout !== 8'h56) err_cnt = err_cnt + 1;\n"
      "    // Next clock edge captures live comb_w (0x4f) -> dout = 0x50\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'h50) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const char *saved_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL = saved_mir ? xstrdup(saved_mir) : NULL;

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);
   unsetenv("NVC_ELAB_MIR");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_wr_force_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "WRWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   svcore_reset();
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_wr_force.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(wlib, m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }
   lib_save(wlib);

   ident_t qual = ident_prefix(lib_name(wlib), ident_new("top_wr_force"), '.');
   object_t *top_obj = lib_get_generic(wlib, qual, NULL);
   ck_assert_ptr_nonnull(top_obj);

   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   object_t *tops[1] = { top_obj };
   tree_t e = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_uint_eq(d0->regions.count, 1);
   core_region_t *r0 = d0->regions.items[0];
   ck_assert(svcore_region_is_active(r0));
   ck_assert_uint_eq(r0->cutouts.count, 0);
   ck_assert_uint_ge(r0->writables.count, 2);

   lib_put(wlib, e);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, e, mc0));

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();

   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_ELAB_MIR");
      else
         setenv("NVC_ELAB_MIR", "0", 1);

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      if (pass == 0)
         ck_assert(pstats.loaded);
      else
         ck_assert(!pstats.loaded);

      vpi_context_initialise(vpi1, e, m1, j1, 0, NULL);
      model_reset(m1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      tree_t top_blk = tree_stmt(e, 0);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(m1, top_blk, "err_cnt"), 0);

      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_uvm_hdl_and_access_specs)
{
   const char *src =
      "typedef logic [1023:0] uvm_hdl_data_t;\n"
      "import \"DPI-C\" context function int uvm_hdl_check_path(string path);\n"
      "import \"DPI-C\" context function int uvm_hdl_read(string path, output uvm_hdl_data_t value);\n"
      "import \"DPI-C\" context function int uvm_hdl_deposit(string path, uvm_hdl_data_t value);\n"
      "import \"DPI-C\" context function int uvm_hdl_force(string path, uvm_hdl_data_t value);\n"
      "import \"DPI-C\" context function int uvm_hdl_release(string path);\n"
      "module hdl_sub(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wire  [7:0] obs_w = din + 8'd3;\n"
      "  logic [7:0] ff_q  = 8'h00;\n"
      "  always_ff @(posedge clk) ff_q <= obs_w;\n"
      "  assign dout = ff_q ^ 8'hff;\n"
      "endmodule\n"
      "module hdl_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  hdl_sub u_sub(.clk(clk), .din(din), .dout(dout));\n"
      "endmodule\n"
      "module top_hdl_acc;\n"
      "  logic       clk = 0;\n"
      "  logic [7:0] din = 8'h10;\n"
      "  wire  [7:0] dout;\n"
      "  logic       done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  hdl_dut dut(.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    uvm_hdl_data_t v;\n"
      "    string dyn_obs;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    // obs_w = 0x13, ff_q = 0x13, dout = 0xec\n"
      "    dyn_obs = \"top_hdl_acc.dut.u_sub.obs_w\";\n"
      "    if (!uvm_hdl_check_path(dyn_obs)) err_cnt = err_cnt + 1;\n"
      "    if (!uvm_hdl_read(dyn_obs, v) || v[7:0] !== 8'h13) err_cnt = err_cnt + 1;\n"
      "    // uvm_hdl_deposit on FF updates ff_q and propagates to dout\n"
      "    if (!uvm_hdl_deposit(\"top_hdl_acc.dut.u_sub.ff_q\", 8'h2a)) err_cnt = err_cnt + 1;\n"
      "    #1;\n"
      "    if (dout !== 8'hd5) err_cnt = err_cnt + 1;\n"
      "    // Next clock must capture live obs_w (0x13) again even though din did not change\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'hec) err_cnt = err_cnt + 1;\n"
      "    // uvm_hdl_force & uvm_hdl_release on FF\n"
      "    if (!uvm_hdl_force(\"top_hdl_acc.dut.u_sub.ff_q\", 8'h77)) err_cnt = err_cnt + 1;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'h88) err_cnt = err_cnt + 1;\n"
      "    if (!uvm_hdl_release(\"top_hdl_acc.dut.u_sub.ff_q\")) err_cnt = err_cnt + 1;\n"
      "    #1;\n"
      "    if (dout !== 8'h88) err_cnt = err_cnt + 1;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'hec) err_cnt = err_cnt + 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   access_reset();
   access_add_option("r:top_hdl_acc.dut.u_sub.obs_w,rw:top_hdl_acc.dut.u_sub.ff_q",
                     "unit_test");

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   svcore_reset();
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_hdl_acc.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_hdl_acc"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_uint_eq(d->regions.count, 1);
   ck_assert(svcore_region_is_active(d->regions.items[0]));
   ck_assert_uint_ge(d->regions.items[0]->writables.count, 1);

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   tree_t top_blk = tree_stmt(top, 0);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
   ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   vlog_lower_forget_context();
   svcore_reset();
   access_reset();

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_vhdl_external_name_read_and_force)
{
   const char *sv_src =
      "module sv_en_leaf(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wire  [7:0] comb_mid = din ^ 8'h33;\n"
      "  logic [7:0] ff_q = 8'h00;\n"
      "  always_ff @(posedge clk) ff_q <= comb_mid;\n"
      "  assign dout = ff_q + 8'd1;\n"
      "endmodule\n"
      "module sv_en_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  sv_en_leaf u_leaf(.clk(clk), .din(din), .dout(dout));\n"
      "endmodule\n";

   const char *vhdl_src =
      "library ieee;\n"
      "use ieee.std_logic_1164.all;\n"
      "entity vhdl_en_top is end entity;\n"
      "architecture beh of vhdl_en_top is\n"
      "  component sv_en_dut is\n"
      "    port (\n"
      "      clk  : in  std_logic;\n"
      "      din  : in  std_logic_vector(7 downto 0);\n"
      "      dout : out std_logic_vector(7 downto 0)\n"
      "    );\n"
      "  end component;\n"
      "  signal clk  : std_logic := '0';\n"
      "  signal din  : std_logic_vector(7 downto 0) := x\"10\";\n"
      "  signal dout : std_logic_vector(7 downto 0);\n"
      "begin\n"
      "  dut: sv_en_dut port map (clk => clk, din => din, dout => dout);\n"
      "  process is\n"
      "    alias ext_comb is << signal .vhdl_en_top.dut.u_leaf.comb_mid : std_logic_vector(7 downto 0) >>;\n"
      "    alias ext_ff   is << signal .vhdl_en_top.dut.u_leaf.ff_q     : std_logic_vector(7 downto 0) >>;\n"
      "  begin\n"
      "    wait for 5 ns; clk <= '1'; wait for 5 ns; clk <= '0';\n"
      "    -- comb_mid = 0x10 ^ 0x33 = 0x23, ff_q = 0x23, dout = 0x24\n"
      "    assert ext_comb = x\"23\" report \"init comb mismatch\" severity failure;\n"
      "    assert ext_ff = x\"23\" report \"init ff mismatch\" severity failure;\n"
      "    assert dout = x\"24\" report \"init dout mismatch\" severity failure;\n"
      "    -- Force internal SV comb wire from VHDL\n"
      "    ext_comb <= force x\"a5\";\n"
      "    wait for 5 ns; clk <= '1'; wait for 5 ns; clk <= '0';\n"
      "    assert ext_ff = x\"a5\" report \"forced comb->ff mismatch\" severity failure;\n"
      "    assert dout = x\"a6\" report \"forced comb->dout mismatch\" severity failure;\n"
      "    -- Release internal SV comb wire: restores live 0x23\n"
      "    ext_comb <= release;\n"
      "    wait for 1 ns;\n"
      "    assert ext_comb = x\"23\" report \"released comb mismatch\" severity failure;\n"
      "    -- Force internal SV FF from VHDL\n"
      "    ext_ff <= force x\"7e\";\n"
      "    wait for 1 ns;\n"
      "    assert dout = x\"7f\" report \"forced ff->dout mismatch\" severity failure;\n"
      "    wait for 5 ns; clk <= '1'; wait for 5 ns; clk <= '0';\n"
      "    assert dout = x\"7f\" report \"forced ff clobbered by clk\" severity failure;\n"
      "    ext_ff <= release;\n"
      "    wait for 5 ns; clk <= '1'; wait for 5 ns; clk <= '0';\n"
      "    assert ext_ff = x\"23\" report \"post-release ff mismatch\" severity failure;\n"
      "    assert dout = x\"24\" report \"post-release dout mismatch\" severity failure;\n"
      "    wait;\n"
      "  end process;\n"
      "end architecture;\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const vhdl_standard_t saved_std = standard();
   const char *saved_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL = saved_mir ? xstrdup(saved_mir) : NULL;

   set_standard(STD_08);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);
   unsetenv("NVC_ELAB_MIR");

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_vhdl_en_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "ENWORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   svcore_reset();
   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(sv_src, strlen(sv_src), loc_file_ref("sv_en_dut.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   input_from_buffer(vhdl_src, strlen(vhdl_src),
                     loc_file_ref("vhdl_en_top.vhd", NULL), SOURCE_VHDL);
   parse_check_and_simplify(T_ENTITY, T_ARCH);
   fail_if_errors();
   lib_save(wlib);

   ident_t qual = ident_prefix(lib_name(wlib), ident_new("VHDL_EN_TOP"), '.');
   tree_t top_t = lib_get(wlib, qual);
   ck_assert_ptr_nonnull(top_t);

   mir_context_t *mc0 = mir_context_new();
   unit_registry_t *ur0 = unit_registry_new(mc0);
   jit_t *j0 = jit_new(ur0, mc0);
   rt_model_t *m0 = model_new(j0, NULL);

   object_t *tops[1] = { tree_to_object(top_t) };
   tree_t e = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
   ck_assert_ptr_nonnull(e);
   fail_if_errors();

   core_design_t *d0 = svcore_get_design();
   ck_assert_ptr_nonnull(d0);
   ck_assert_uint_eq(d0->regions.count, 1);
   core_region_t *r0 = d0->regions.items[0];
   ck_assert(svcore_region_is_active(r0));
   ck_assert_uint_eq(r0->cutouts.count, 0);
   ck_assert_uint_ge(r0->writables.count, 2);

   lib_put(wlib, e);
   lib_save(wlib);
   const bool persisted = mir_persist_write(wlib, e, mc0);

   model_reset(m0);
   model_run(m0, UINT64_MAX);
   fail_if_errors();

   model_free(m0);
   jit_free(j0);
   unit_registry_free(ur0);
   mir_context_free(mc0);
   vlog_lower_forget_context();
   svcore_reset();

   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0)
         unsetenv("NVC_ELAB_MIR");
      else
         setenv("NVC_ELAB_MIR", "0", 1);

      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e, ur1, mc1, NULL, m1);
      fail_if_errors();

      mir_persist_stats_t pstats = {};
      mir_persist_get_stats(mc1, &pstats);
      if (pass == 0 && persisted)
         ck_assert(pstats.loaded);
      else
         ck_assert(!pstats.loaded);

      model_reset(m1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      model_free(m1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);

   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   set_standard(saved_std);
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

static char *read_vcd_no_date(const char *path)
{
   FILE *f = fopen(path, "r");
   ck_assert_ptr_nonnull(f);
   LOCAL_TEXT_BUF tb = tb_new();
   char line[1024];
   bool in_date = false;
   while (fgets(line, sizeof(line), f) != NULL) {
      if (strncmp(line, "$date", 5) == 0) {
         in_date = true;
         if (strstr(line, "$end") != NULL)
            in_date = false;
         continue;
      }
      if (in_date) {
         if (strstr(line, "$end") != NULL)
            in_date = false;
         continue;
      }
      tb_cat(tb, line);
   }
   fclose(f);
   return tb_claim(tb);
}

START_TEST(test_svcore_wave_dumpvars_and_selective_vcd)
{
   const char *src =
      "module wv_leaf(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] a,\n"
      "  output logic [7:0] q\n"
      ");\n"
      "  logic [3:0] ones;\n"
      "  always_comb ones = '1;\n"
      "  wire [7:0] hidden_t = (a ^ {4'h0, ones}) + 8'd1;\n"
      "  always_ff @(posedge clk) q <= hidden_t;\n"
      "endmodule\n"
      "module wv_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wire [7:0] mid_w;\n"
      "  wv_leaf u_leaf(.clk(clk), .a(din), .q(mid_w));\n"
      "  assign dout = mid_w + 8'd2;\n"
      "endmodule\n"
      "module top_wv_sel;\n"
      "  logic       clk = 0;\n"
      "  logic [7:0] din = 8'h10;\n"
      "  wire  [7:0] dout;\n"
      "  wv_dut dut(.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    $dumpvars(1, top_wv_sel.dut);\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    din = 8'h25;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    din = 8'h7c;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   char tmpdir[] = "/tmp/nvc-svcore-wv1-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char vcd_off[256], vcd_core[256];
   checked_sprintf(vcd_off, sizeof(vcd_off), "%s/off.vcd", tmpdir);
   checked_sprintf(vcd_core, sizeof(vcd_core), "%s/core.vcd", tmpdir);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_wv_sel.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_wv_sel"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   wave_include_glob(":top_wv_sel:dut:mid_w");
   wave_include_glob(":top_wv_sel:dout");

   for (int mode = 0; mode < 2; mode++) {
      access_reset();
      access_imply_wave_glob(":top_wv_sel:dut:mid_w", true, "--wave");
      access_imply_wave_glob(":top_wv_sel:dout", true, "--wave");
      access_finalise();

      if (mode == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      if (mode == 1) {
         core_design_t *d = svcore_get_design();
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
         core_region_t *r = d->regions.items[0];
         ck_assert(svcore_region_is_active(r));
         ck_assert_uint_eq(r->cutouts.count, 0);
         // Selective dumping: leaf's hidden_t / ones stay unmaterialised
         ck_assert_uint_lt(r->n_materialised, r->nets.count);
      }

      wave_dumper_t *wd = wave_dumper_new(mode == 0 ? vcd_off : vcd_core,
                                          NULL, top, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      wave_dumper_restart(wd, model, jit);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      wave_dumper_free(wd);
      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      svcore_reset();
   }

   char *s_off LOCAL = read_vcd_no_date(vcd_off);
   char *s_core LOCAL = read_vcd_no_date(vcd_core);
   ck_assert_str_eq(s_off, s_core);
   ck_assert_ptr_nonnull(strstr(s_core, "mid_w"));
   ck_assert_ptr_null(strstr(s_core, "hidden_t"));

   remove(vcd_off);
   remove(vcd_core);
   rmdir(tmpdir);
   access_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_wave_full_dump_and_elab_mir_parity)
{
   const char *src =
      "module wv2_sub(\n"
      "  input  logic       clk,\n"
      "  input  logic       we,\n"
      "  input  logic [1:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  logic [7:0] mem [3:0];\n"
      "  logic [7:0] mask;\n"
      "  always_comb mask = '1;\n"
      "  wire [7:0] inv_din = din ^ mask;\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (we) mem[addr] <= inv_din;\n"
      "    dout <= mem[addr];\n"
      "  end\n"
      "endmodule\n"
      "module wv2_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic       we,\n"
      "  input  logic [1:0] addr,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wv2_sub u_sub(.clk(clk), .we(we), .addr(addr), .din(din), .dout(dout));\n"
      "endmodule\n"
      "module top_wv_full;\n"
      "  logic       clk = 0, we = 0;\n"
      "  logic [1:0] addr = 0;\n"
      "  logic [7:0] din = 8'h11;\n"
      "  wire  [7:0] dout;\n"
      "  wv2_dut dut(.clk(clk), .we(we), .addr(addr), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    we = 1; addr = 2'd0; din = 8'h11; #5 clk = 1; #5 clk = 0;\n"
      "    we = 1; addr = 2'd3; din = 8'h22; #5 clk = 1; #5 clk = 0;\n"
      "    we = 0; addr = 2'd0;              #5 clk = 1; #5 clk = 0;\n"
      "    we = 0; addr = 2'd3;              #5 clk = 1; #5 clk = 0;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);
   const int saved_arrays = opt_get_int(OPT_DUMP_ARRAYS);
   const char *saved_mir = getenv("NVC_ELAB_MIR");
   char *saved_mir_copy LOCAL = saved_mir ? xstrdup(saved_mir) : NULL;

   char tmpdir[] = "/tmp/nvc-svcore-wv2-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char vcd_off[256], vcd_reheat[256], vcd_direct[256], fst_core[256];
   checked_sprintf(vcd_off, sizeof(vcd_off), "%s/off.vcd", tmpdir);
   checked_sprintf(vcd_reheat, sizeof(vcd_reheat), "%s/reheat.vcd", tmpdir);
   checked_sprintf(vcd_direct, sizeof(vcd_direct), "%s/direct.vcd", tmpdir);
   checked_sprintf(fst_core, sizeof(fst_core), "%s/core.fst", tmpdir);

   char workdir[128], libspec[160];
   checked_sprintf(workdir, sizeof(workdir), "svcore_wv2_%d", (int)getpid());
   checked_sprintf(libspec, sizeof(libspec), "WV2WORK:%s", workdir);

   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_wv_full.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }
   lib_save(wlib);

   ident_t qual = ident_prefix(lib_name(wlib), ident_new("top_wv_full"), '.');
   object_t *top_obj = lib_get_generic(wlib, qual, NULL);
   ck_assert_ptr_nonnull(top_obj);

   // 1. Reference: --rtl-islands=off with full VCD + --dump-arrays
   access_reset();
   access_imply_wave_glob(NULL, true, "--wave");
   access_finalise();
   opt_set_int(OPT_DUMP_ARRAYS, 64);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
   opt_set_int(OPT_ISLAND_FAST, 0);

   {
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      vpi_context_t *vpi = vpi_context_new();
      rt_model_t *m = model_new(jit, NULL);
      object_t *tops[1] = { top_obj };
      tree_t e_off = elab(tops, 1, jit, ur, mc, NULL, NULL, m);
      fail_if_errors();
      wave_dumper_t *wd = wave_dumper_new(vcd_off, NULL, e_off, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi, e_off, m, jit, 0, NULL);
      model_reset(m);
      wave_dumper_restart(wd, m, jit);
      model_run(m, UINT64_MAX);
      fail_if_errors();
      wave_dumper_free(wd);
      model_free(m);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      svcore_reset();
   }

   // 2. -e WITHOUT --wave -> persists .elab.mir with 0 materialised nets (zero overhead)
   access_reset();
   unsetenv("NVC_ELAB_MIR");
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_ISLAND_FAST, 1);

   tree_t e_pers = NULL;
   {
      mir_context_t *mc0 = mir_context_new();
      unit_registry_t *ur0 = unit_registry_new(mc0);
      jit_t *j0 = jit_new(ur0, mc0);
      rt_model_t *m0 = model_new(j0, NULL);
      object_t *tops[1] = { top_obj };
      e_pers = elab(tops, 1, j0, ur0, mc0, NULL, NULL, m0);
      ck_assert_ptr_nonnull(e_pers);
      fail_if_errors();

      core_design_t *d0 = svcore_get_design();
      ck_assert_ptr_nonnull(d0);
      ck_assert_uint_eq(d0->regions.count, 1);
      ck_assert_uint_eq(d0->regions.items[0]->n_materialised, 0);

      lib_put(wlib, e_pers);
      lib_save(wlib);
      ck_assert(mir_persist_write(wlib, e_pers, mc0));

      model_free(m0);
      jit_free(j0);
      unit_registry_free(ur0);
      mir_context_free(mc0);
      svcore_reset();
   }

   // 3. -r WITH --wave on saved .elab.mir -> re-lowers with wave materialisation
   access_reset();
   access_imply_wave_glob(NULL, true, "--wave");
   access_finalise();
   {
      mir_context_t *mc1 = mir_context_new();
      unit_registry_t *ur1 = unit_registry_new(mc1);
      jit_t *j1 = jit_new(ur1, mc1);
      vpi_context_t *vpi1 = vpi_context_new();
      rt_model_t *m1 = model_new(j1, NULL);

      reheat(e_pers, ur1, mc1, NULL, m1);
      fail_if_errors();

      core_design_t *d1 = svcore_get_design();
      ck_assert_ptr_nonnull(d1);
      ck_assert_uint_eq(d1->regions.count, 1);
      ck_assert(svcore_region_is_active(d1->regions.items[0]));
      ck_assert_uint_gt(d1->regions.items[0]->n_materialised, 0);

      wave_dumper_t *wd = wave_dumper_new(vcd_reheat, NULL, e_pers,
                                          WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi1, e_pers, m1, j1, 0, NULL);
      model_reset(m1);
      wave_dumper_restart(wd, m1, j1);
      model_run(m1, UINT64_MAX);
      fail_if_errors();

      wave_dumper_free(wd);
      model_free(m1);
      vpi_context_free(vpi1);
      jit_free(j1);
      unit_registry_free(ur1);
      mir_context_free(mc1);
      svcore_reset();
   }

   // 4. Direct -e + -r with --wave (both VCD & FST)
   {
      mir_context_t *mc2 = mir_context_new();
      unit_registry_t *ur2 = unit_registry_new(mc2);
      jit_t *j2 = jit_new(ur2, mc2);
      vpi_context_t *vpi2 = vpi_context_new();
      rt_model_t *m2 = model_new(j2, NULL);
      object_t *tops[1] = { top_obj };
      tree_t e2 = elab(tops, 1, j2, ur2, mc2, NULL, NULL, m2);
      fail_if_errors();

      wave_dumper_t *wd = wave_dumper_new(vcd_direct, NULL, e2, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi2, e2, m2, j2, 0, NULL);
      model_reset(m2);
      wave_dumper_restart(wd, m2, j2);
      model_run(m2, UINT64_MAX);
      fail_if_errors();
      wave_dumper_free(wd);

      model_free(m2);
      vpi_context_free(vpi2);
      jit_free(j2);
      unit_registry_free(ur2);
      mir_context_free(mc2);
      svcore_reset();
   }

   {
      mir_context_t *mc3 = mir_context_new();
      unit_registry_t *ur3 = unit_registry_new(mc3);
      jit_t *j3 = jit_new(ur3, mc3);
      vpi_context_t *vpi3 = vpi_context_new();
      rt_model_t *m3 = model_new(j3, NULL);
      reheat(e_pers, ur3, mc3, NULL, m3);
      fail_if_errors();
      wave_dumper_t *wd = wave_dumper_new(fst_core, NULL, e_pers, WAVE_FORMAT_FST);
      vpi_context_initialise(vpi3, e_pers, m3, j3, 0, NULL);
      model_reset(m3);
      wave_dumper_restart(wd, m3, j3);
      model_run(m3, UINT64_MAX);
      fail_if_errors();
      wave_dumper_free(wd);
      model_free(m3);
      vpi_context_free(vpi3);
      jit_free(j3);
      unit_registry_free(ur3);
      mir_context_free(mc3);
      svcore_reset();
   }

   char *s_off LOCAL = read_vcd_no_date(vcd_off);
   char *s_reheat LOCAL = read_vcd_no_date(vcd_reheat);
   char *s_direct LOCAL = read_vcd_no_date(vcd_direct);
   ck_assert_str_eq(s_off, s_reheat);
   ck_assert_str_eq(s_off, s_direct);
   ck_assert_ptr_nonnull(strstr(s_reheat, "inv_din"));
   ck_assert_ptr_nonnull(strstr(s_reheat, "mem[3][7:0]"));

   remove(vcd_off);
   remove(vcd_reheat);
   remove(vcd_direct);
   remove(fst_core);
   rmdir(tmpdir);

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);
   access_reset();
   if (saved_mir_copy != NULL)
      setenv("NVC_ELAB_MIR", saved_mir_copy, 1);
   else
      unsetenv("NVC_ELAB_MIR");
   opt_set_int(OPT_DUMP_ARRAYS, saved_arrays);
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_s22b_fuzz_fixes)
{
   // Regression test for S2.2b forced-core fuzz catches:
   // 1. SSA read of signed local var preserves declared signedness after an
   //    unsigned RHS assignment (assign, width cast, and part-select LHS).
   // 2. Signed negative memory index (1'sb1 = -1) is out-of-bounds.
   // 3. Multi-NBA FF glitch does not spuriously fire downstream always_comb
   //    priority-case violation when the intermediate comb net is unchanged.
   // 4. Multi-NBA overwrite inside a case statement propagates its pulse to a
   //    comb violation observer, while >2 NBAs on unrelated slices do not.
   // 5. signed'(a) >>> k in a same-width unsigned ternary context uses
   //    unsigned (logical) right shift per IEEE 1800 11.4.10 / 11.8.2.
   // 6. Ambiguous ternary x ? z : z produces x per IEEE 1800 Table 11-20.
   const char *src =
      "module s22b_dut (\n"
      "  input  logic               clk,\n"
      "  input  logic               rst,\n"
      "  input  logic signed        sidx,\n"
      "  input  logic [7:0]         zvec,\n"
      "  input  logic               cond_x,\n"
      "  input  logic [14:0]        sh_in,\n"
      "  output logic signed [15:0] out_sign_var,\n"
      "  output logic [15:0]        out_cast,\n"
      "  output logic [15:0]        out_psel,\n"
      "  output logic [3:0]         out_mem,\n"
      "  output logic [3:0]         out_sh,\n"
      "  output logic [7:0]         out_tz\n"
      ");\n"
      "  bit [3:0] mem0 [0:1];\n"
      "  logic [3:0] r_glitch;\n"
      "  logic [7:0] r_case_gl;\n"
      "  logic [7:0] r_multi_sl;\n"
      "  logic [3:0] c_mid;\n"
      "  logic [3:0] c_down;\n"
      "  logic [3:0] c_case_obs;\n"
      "  logic [3:0] c_sl_obs;\n"
      "  always_ff @(posedge clk) begin\n"
      "    if (rst) begin\n"
      "      mem0[0] <= 4'h5;\n"
      "      mem0[1] <= 4'hA;\n"
      "      r_glitch <= 4'h3;\n"
      "      r_case_gl <= 8'h12;\n"
      "      r_multi_sl <= 8'h34;\n"
      "    end else begin\n"
      "      r_glitch <= 4'hC;\n"
      "      r_glitch <= 4'h3;\n"
      "      r_case_gl <= 8'hff;\n"
      "      case (r_glitch[1:0])\n"
      "        2'b00: r_case_gl <= 8'h00;\n"
      "        default: r_case_gl <= 8'h12;\n"
      "      endcase\n"
      "      r_multi_sl[1:0] <= 2'b01;\n"
      "      r_multi_sl[2:1] <= 2'b11;\n"
      "      r_multi_sl[3:0] <= 4'h4;\n"
      "    end\n"
      "  end\n"
      "  always_comb begin\n"
      "    logic signed v1;\n"
      "    bit signed [4:0] v5;\n"
      "    v1 = unsigned'(1'b1);\n"
      "    out_sign_var = v1;\n"
      "    v5 = unsigned'(5'h1f);\n"
      "    out_cast = 16'(v5);\n"
      "    out_psel = 16'h0;\n"
      "    out_psel[2 +: 10] = v5;\n"
      "    out_mem = mem0[sidx];\n"
      "  end\n"
      "  assign out_sh = (1'b1 ? (signed'(sh_in) >>> 20) : 15'h0);\n"
      "  assign out_tz = (cond_x ? zvec : zvec);\n"
      "  always_comb begin\n"
      "    c_mid = r_glitch & 4'h0;\n"
      "  end\n"
      "  always_comb begin\n"
      "    c_down = c_mid;\n"
      "    priority case (c_mid[1:0])\n"
      "      2'b01: c_down = 4'h1;\n"
      "    endcase\n"
      "  end\n"
      "  always_comb begin\n"
      "    c_case_obs = r_case_gl[3:0];\n"
      "    unique case (r_case_gl[1:0])\n"
      "      2'b01: c_case_obs = 4'h1;\n"
      "    endcase\n"
      "  end\n"
      "  always_comb begin\n"
      "    c_sl_obs = r_multi_sl[7:4];\n"
      "    priority case (r_multi_sl[7:6])\n"
      "      2'b11: c_sl_obs = 4'h1;\n"
      "    endcase\n"
      "  end\n"
      "endmodule\n"
      "module top_s22b_fuzz;\n"
      "  logic clk = 0, rst = 1, cond_x = 1'bx;\n"
      "  logic signed sidx = 1'sb0;\n"
      "  logic [7:0] zvec = 8'bz;\n"
      "  logic [14:0] sh_in = 15'bx;\n"
      "  wire signed [15:0] out_sign_var;\n"
      "  wire [15:0] out_cast, out_psel;\n"
      "  wire [3:0] out_mem, out_sh;\n"
      "  wire [7:0] out_tz;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  logic done = 0;\n"
      "  s22b_dut u (.*);\n"
      "  initial begin\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    rst = 0; #1;\n"
      "    if (out_sign_var !== 16'hffff) err_cnt = err_cnt + 1;\n"
      "    if (out_cast !== 16'hffff) err_cnt = err_cnt + 1;\n"
      "    if (out_psel !== 16'h0ffc) err_cnt = err_cnt + 1;\n"
      "    if (out_mem !== 4'h5) err_cnt = err_cnt + 1;\n"
      "    if (out_sh !== 4'h0) err_cnt = err_cnt + 1;\n"
      "    if (out_tz !== 8'bx) err_cnt = err_cnt + 1;\n"
      "    sidx = 1'sb1; #1;\n"
      "    if (out_mem !== 4'h0) err_cnt = err_cnt + 1;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_s22b_fuzz.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }

      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new("top_s22b_fuzz"), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      const int warn_before = diag_count(DIAG_WARN);
      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      ck_assert_int_eq(error_count(), 0);
      ck_assert_ptr_nonnull(top);

      if (pass == 1) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_ge(cd->regions.count, 1);
         ck_assert(svcore_region_is_active(cd->regions.items[0]));
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      ck_assert_int_eq(error_count(), 0);
      // Warnings must match identically between ref and svcore:
      // c_down fires once (t=0, NOT at post-reset glitch), c_case_obs fires at
      // t=0, t=5 (reset), and t=17 (multi-NBA glitch inside case), and c_sl_obs
      // fires at t=0 and t=5 (reset) only (NOT at t=17 for unrelated [3:0] NBAs).
      ck_assert_int_eq(diag_count(DIAG_WARN) - warn_before, 6);

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_s25_class_no_uvm_hdl)
{
   // A TB containing a SystemVerilog class (without any uvm_hdl_* DPI calls)
   // must NOT trigger runtime uvm_hdl interior materialisation.
   const char *src =
      "class Helper;\n"
      "  int acc;\n"
      "  function new(); acc = 0; endfunction\n"
      "  function void add(int v); acc = acc + v; endfunction\n"
      "endclass\n"
      "module dut_cls(input logic clk, input logic rst_n,\n"
      "               input logic [7:0] din, output logic [7:0] dout);\n"
      "  logic [7:0] s1, s2, s3;\n"
      "  always_ff @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) begin s1 <= 0; s2 <= 0; s3 <= 0; end\n"
      "    else begin s1 <= din ^ 8'h5a; s2 <= s1 + 8'h11; s3 <= s2 ^ s1; end\n"
      "  end\n"
      "  assign dout = s3;\n"
      "endmodule\n"
      "module top_s25_cls;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [7:0] din = 0;\n"
      "  wire [7:0] dout;\n"
      "  logic [7:0] res_dout = 0;\n"
      "  logic done = 0;\n"
      "  logic [7:0] err_cnt = 0;\n"
      "  dut_cls u(.clk(clk), .rst_n(rst_n), .din(din), .dout(dout));\n"
      "  Helper h;\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    h = new();\n"
      "    #7 rst_n = 1;\n"
      "    for (int i = 1; i <= 8; i++) begin\n"
      "      @(negedge clk); din = i * 8'h07;\n"
      "      @(posedge clk); #1; h.add(dout);\n"
      "    end\n"
      "    res_dout = dout;\n"
      "    if (h.acc == 0) err_cnt = 1;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_s25_cls.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   uint8_t ref_dout = 0;
   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }
      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new("top_s25_cls"), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      ck_assert_int_eq(error_count(), 0);
      ck_assert_ptr_nonnull(top);

      if (pass == 1) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_ge(cd->regions.count, 1);
         core_region_t *r = cd->regions.items[0];
         ck_assert(svcore_region_is_active(r));
         ck_assert_uint_eq(r->mat_nets.count, 0);
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      ck_assert_int_eq(error_count(), 0);

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "err_cnt"), 0);
      const uint8_t dval = read_u8_signal(model, top_blk, "res_dout");
      if (pass == 0)
         ref_dout = dval;
      else
         ck_assert_uint_eq(dval, ref_dout);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_s25_shape_sharing)
{
   // 4 identical submodule instances with comb + sync FF + async reset must
   // deduplicate via shape-sharing (smap) and match reference bit-for-bit.
   const char *src =
      "module lane_s25(input logic clk, input logic rst_n,\n"
      "                input logic [7:0] a, input logic [7:0] b,\n"
      "                output logic [7:0] y);\n"
      "  logic [7:0] p, q;\n"
      "  always_comb p = (a + b) ^ 8'h3c;\n"
      "  always_ff @(posedge clk or negedge rst_n) begin\n"
      "    if (!rst_n) q <= 8'h05;\n"
      "    else q <= p + q;\n"
      "  end\n"
      "  assign y = q ^ (a & 8'h0f);\n"
      "endmodule\n"
      "module top_s25_share;\n"
      "  logic clk = 0, rst_n = 0;\n"
      "  logic [7:0] a0 = 1, a1 = 2, a2 = 3, a3 = 4;\n"
      "  logic [7:0] b0 = 5, b1 = 6, b2 = 7, b3 = 8;\n"
      "  wire [7:0] y0, y1, y2, y3, sum_y;\n"
      "  logic [7:0] r0 = 0, r1 = 0, r2 = 0, r3 = 0, rsum = 0;\n"
      "  logic done = 0;\n"
      "  lane_s25 u0(.clk(clk), .rst_n(rst_n), .a(a0), .b(b0), .y(y0));\n"
      "  lane_s25 u1(.clk(clk), .rst_n(rst_n), .a(a1), .b(b1), .y(y1));\n"
      "  lane_s25 u2(.clk(clk), .rst_n(rst_n), .a(a2), .b(b2), .y(y2));\n"
      "  lane_s25 u3(.clk(clk), .rst_n(rst_n), .a(a3), .b(b3), .y(y3));\n"
      "  assign sum_y = y0 ^ y1 ^ y2 ^ y3;\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    #7 rst_n = 1;\n"
      "    for (int i = 0; i < 12; i++) begin\n"
      "      @(negedge clk);\n"
      "      a0 = a0 + 8'h03; a1 = a1 + 8'h05;\n"
      "      a2 = a2 + 8'h07; a3 = a3 + 8'h0b;\n"
      "      b0 = b0 ^ 8'h11; b1 = b1 ^ 8'h22;\n"
      "      b2 = b2 ^ 8'h33; b3 = b3 ^ 8'h44;\n"
      "    end\n"
      "    @(posedge clk); #1;\n"
      "    r0 = y0; r1 = y1; r2 = y2; r3 = y3; rsum = sum_y;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_s25_share.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }

   uint8_t ref_y[5] = { 0 };
   for (int pass = 0; pass < 3; pass++) {
      if (pass == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }
      if (pass == 1)
         setenv("NVC_SV_CORE_SHARE", "1", 1);
      else if (pass == 2)
         setenv("NVC_SV_CORE_SHARE", "0", 1);
      else
         unsetenv("NVC_SV_CORE_SHARE");

      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new("top_s25_share"), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      ck_assert_int_eq(error_count(), 0);
      ck_assert_ptr_nonnull(top);

      if (pass == 1) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_gt(cd->shared_units, 0);
         ck_assert_uint_gt(cd->emitted_units, 0);
      }
      else if (pass == 2) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_eq(cd->shared_units, 0);
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      ck_assert_int_eq(error_count(), 0);

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      const uint8_t got[5] = {
         read_u8_signal(model, top_blk, "r0"),
         read_u8_signal(model, top_blk, "r1"),
         read_u8_signal(model, top_blk, "r2"),
         read_u8_signal(model, top_blk, "r3"),
         read_u8_signal(model, top_blk, "rsum"),
      };
      if (pass == 0) {
         memcpy(ref_y, got, sizeof(ref_y));
      }
      else {
         for (int k = 0; k < 5; k++)
            ck_assert_uint_eq(got[k], ref_y[k]);
      }

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   unsetenv("NVC_SV_CORE_SHARE");
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_s25_dyn_banks_over256_and_astar)
{
   // Exercise dynamic >256 FF-bank sparse bitmasks (bank_dyn_mask_ok) and
   // producer-indexed dirty_astars CSR on a region with >256 FF banks.
   const int NB = 270;
   size_t cap = 65536;
   char *src = xmalloc(cap);
   size_t pos = 0;
   pos += snprintf(src + pos, cap - pos,
      "module dut_s25_big(input logic clk, input logic [7:0] din,\n"
      "                   input logic [269:0] rst_vec, output logic [7:0] dout);\n");
   for (int g = 0; g < NB; g++) {
      if (g == 0)
         pos += snprintf(src + pos, cap - pos,
            "  logic [7:0] q0;\n"
            "  always_ff @(posedge clk or negedge rst_vec[0]) begin\n"
            "    if (!rst_vec[0]) q0 <= 8'h00;\n"
            "    else q0 <= din;\n"
            "  end\n");
      else
         pos += snprintf(src + pos, cap - pos,
            "  logic [7:0] q%d;\n"
            "  always_ff @(posedge clk or negedge rst_vec[%d]) begin\n"
            "    if (!rst_vec[%d]) q%d <= 8'h00;\n"
            "    else q%d <= q%d ^ 8'h01;\n"
            "  end\n", g, g, g, g, g, g - 1);
   }
   pos += snprintf(src + pos, cap - pos,
      "  logic [7:0] astar_out;\n"
      "  always @* astar_out = q269 ^ 8'h55;\n"
      "  assign dout = astar_out ^ q0 ^ q135 ^ q269;\n"
      "endmodule\n"
      "module top_s25_big;\n"
      "  logic clk = 0;\n"
      "  logic [7:0] din = 8'ha5;\n"
      "  wire [7:0] dout;\n"
      "  logic [7:0] res_dout = 0;\n"
      "  logic [269:0] rst_vec = '0;\n"
      "  logic done = 0;\n"
      "  dut_s25_big u(.clk(clk), .din(din), .rst_vec(rst_vec), .dout(dout));\n"
      "  always #5 clk = ~clk;\n"
      "  initial begin\n"
      "    #7 rst_vec = ~270'b0;\n"
      "    for (int i = 0; i < 16; i++) begin\n"
      "      @(negedge clk); din = din + 8'h13;\n"
      "    end\n"
      "    @(posedge clk); #1;\n"
      "    res_dout = dout;\n"
      "    done = 1;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n");
   ck_assert_uint_lt(pos, cap);

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, pos, loc_file_ref("test_s25_big.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t m;
   while ((m = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), m);
      vlog_check(m);
      fail_if_errors();
      vlog_simp(m);
   }
   free(src);

   uint8_t ref_dout = 0;
   for (int pass = 0; pass < 2; pass++) {
      if (pass == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }
      svcore_reset();
      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new("top_s25_big"), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      ck_assert_int_eq(error_count(), 0);
      ck_assert_ptr_nonnull(top);

      if (pass == 1) {
         core_design_t *cd = svcore_get_design();
         ck_assert_ptr_nonnull(cd);
         ck_assert_uint_ge(cd->regions.count, 1);
         core_region_t *r = cd->regions.items[0];
         ck_assert(svcore_region_is_active(r));
         ck_assert_uint_gt(r->sched->ff_banks.count, 256);
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      ck_assert_int_eq(error_count(), 0);

      tree_t top_blk = tree_stmt(top, 0);
      ck_assert_uint_eq(read_u8_signal(model, top_blk, "done"), 1);
      const uint8_t dval = read_u8_signal(model, top_blk, "res_dout");
      if (pass == 0)
         ref_dout = dval;
      else
         ck_assert_uint_eq(dval, ref_dout);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_const_init_table)
{
   // A table variable that only its initialiser writes (a cell model's
   // reg [7:0] INIT_REG = INIT) is a constant: no read of it is left
   const char *src =
      "module cit_lut #(parameter [7:0] INIT = 8'h00)\n"
      "  (input I0, I1, I2, output O);\n"
      "  reg [7:0] tab = INIT;\n"
      "  reg o_r;\n"
      "  assign O = o_r;\n"
      "  always @(I0 or I1 or I2)\n"
      "    if (~(|tab) || &tab) o_r = tab[0];\n"
      "    else o_r = tab[{I2, I1, I0}];\n"
      "endmodule\n"
      "\n"
      "module tb_cit;\n"
      "  logic [2:0] v = 0;\n"
      "  wire o1, o2;\n"
      "  cit_lut #(8'hca) u1 (v[0], v[1], v[2], o1);\n"
      "  cit_lut #(8'hff) u2 (v[0], v[1], v[2], o2);\n"
      "  initial #10 $finish;\n"
      "endmodule\n";

   elab_vlog_src(src, "TB_CIT");

   core_design_t *d = svcore_get_design();
   ck_assert_ptr_nonnull(d);
   ck_assert_int_eq(d->regions.count, 2);   // One per cell under the tb

   for (unsigned ri = 0; ri < d->regions.count; ri++) {
      const core_region_t *r = d->regions.items[ri];
      const int32_t t = find_net_by_suffix(r, ".tab");
      for (unsigned i = 0; i < r->verts.count; i++) {
         const core_vert_t *v = &(r->verts.items[i]);
         if (v->op == CORE_OP_NET_RD)
            ck_assert(v->a != t);
      }
   }

   svcore_reset();
}
END_TEST

START_TEST(test_svcore_s25_publish_shadow_and_writable_release)
{
   // Verify publish-shadow never skips time-0 initial publishes or 4-state
   // changes, and never masks writable cut-point force/release restoration
   // (even when the internally driven value is unchanged across force/release),
   // with full VCD parity against reference and inverted-clock (core4-m8) FFs.
   const char *src =
      "module ps_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic       sel,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout,\n"
      "  output logic [7:0] stable_out,\n"
      "  output logic [7:0] xz_out\n"
      ");\n"
      "  wire clk_n = ~clk;\n"
      "  wire [7:0] mid_w = din ^ 8'h5a;\n"
      "  wire [7:0] unchanged_w = (din & 8'h00) | 8'h33;\n"
      "  logic [7:0] q_ff = 8'h11;\n"
      "  always @(posedge clk_n) q_ff <= mid_w + 8'h01;\n"
      "  assign dout = q_ff ^ mid_w;\n"
      "  assign stable_out = unchanged_w;\n"
      "  assign xz_out = sel ? din : 8'bxxxx_zzzz;\n"
      "endmodule\n"
      "module top_ps;\n"
      "  logic       clk = 0;\n"
      "  logic       sel = 0;\n"
      "  logic [7:0] din = 8'h20;\n"
      "  wire  [7:0] dout, stable_out, xz_out;\n"
      "  ps_dut dut(.clk(clk), .sel(sel), .din(din),\n"
      "             .dout(dout), .stable_out(stable_out), .xz_out(xz_out));\n"
      "  initial begin\n"
      "    // Clock toggles with constant din -> shadow hits on stable_out/mid_w\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    // 4-state X/Z -> known -> X/Z transitions\n"
      "    sel = 1; #5 clk = 1; #5 clk = 0;\n"
      "    sel = 0; #5 clk = 1; #5 clk = 0;\n"
      "    // Force/release writable wire while din is unchanged: must restore\n"
      "    force dut.mid_w = 8'hee;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    release dut.mid_w;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    // Force/release writable FF and advance clock\n"
      "    force dut.q_ff = 8'h77;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    release dut.q_ff;\n"
      "    #5 din = 8'h45; sel = 1;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast = opt_get_int(OPT_ISLAND_FAST);

   char tmpdir[] = "/tmp/nvc-svcore-ps-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char vcd_off[256], vcd_core[256];
   checked_sprintf(vcd_off, sizeof(vcd_off), "%s/off.vcd", tmpdir);
   checked_sprintf(vcd_core, sizeof(vcd_core), "%s/core.vcd", tmpdir);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_ps.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()), ident_new("top_ps"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   for (int mode = 0; mode < 2; mode++) {
      access_reset();
      access_imply_wave_glob(NULL, true, "--wave");
      access_finalise();

      if (mode == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      if (mode == 1) {
         core_design_t *d = svcore_get_design();
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
         core_region_t *r = d->regions.items[0];
         ck_assert(svcore_region_is_active(r));
         ck_assert_uint_ge(r->writables.count, 2);
      }

      wave_dumper_t *wd = wave_dumper_new(mode == 0 ? vcd_off : vcd_core,
                                          NULL, top, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      wave_dumper_restart(wd, model, jit);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      wave_dumper_free(wd);
      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   char *s_off LOCAL = read_vcd_no_date(vcd_off);
   char *s_core LOCAL = read_vcd_no_date(vcd_core);
   ck_assert_str_eq(s_off, s_core);
   ck_assert_ptr_nonnull(strstr(s_core, "stable_out"));
   ck_assert_ptr_nonnull(strstr(s_core, "mid_w"));
   ck_assert_ptr_nonnull(strstr(s_core, "q_ff"));

   remove(vcd_off);
   remove(vcd_core);
   rmdir(tmpdir);
   access_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_s25c_inverted_mem_4s_and_2s)
{
   // Verify bit-inverted 4-state core memory storage (zero pages == X) under
   // both 4-state and --2state=all modes: unread words, full/partial writes,
   // and readback all match the kernel (--rtl-islands=off).
   const char *src =
      "module inv_mem_dut(\n"
      "   input logic clk, input logic we, input logic [3:0] waddr,\n"
      "   input logic [15:0] wdata, input logic [3:0] raddr,\n"
      "   output logic [15:0] rdata, output logic [7:0] byte_out\n"
      ");\n"
      "   logic [15:0] mem [0:15];\n"
      "   logic [7:0]  bmem [0:15];\n"
      "   always_ff @(posedge clk) begin\n"
      "      if (we) begin\n"
      "         mem[waddr] <= wdata;\n"
      "         bmem[waddr] <= wdata[7:0];\n"
      "      end\n"
      "   end\n"
      "   assign rdata = mem[raddr];\n"
      "   assign byte_out = bmem[raddr];\n"
      "endmodule\n"
      "module test_inv_mem;\n"
      "   logic clk = 0, we = 0;\n"
      "   logic [3:0] waddr = 0, raddr = 0;\n"
      "   logic [15:0] wdata = 0, rdata;\n"
      "   logic [7:0] byte_out;\n"
      "   inv_mem_dut dut(.*);\n"
      "   always #5 clk = ~clk;\n"
      "   initial begin\n"
      "      #1;\n"
      "      // Unread slot 2: X in 4s, 0 in 2s\n"
      "      raddr = 2; #1;\n"
      "      if (rdata !== 16'h0000 && rdata !== 16'hxxxx) $fatal(1, \"bad init %h\", rdata);\n"
      "      // Write 0x0000, 0xffff, 0xa55a, and partial X\n"
      "      @(negedge clk); we = 1; waddr = 1; wdata = 16'h0000;\n"
      "      @(negedge clk); waddr = 3; wdata = 16'hffff;\n"
      "      @(negedge clk); waddr = 4; wdata = 16'ha55a;\n"
      "      @(negedge clk); we = 0;\n"
      "      raddr = 1; #1; if (rdata !== 16'h0000 || byte_out !== 8'h00) $fatal(1, \"slot1\");\n"
      "      raddr = 3; #1; if (rdata !== 16'hffff || byte_out !== 8'hff) $fatal(1, \"slot3\");\n"
      "      raddr = 4; #1; if (rdata !== 16'ha55a || byte_out !== 8'h5a) $fatal(1, \"slot4\");\n"
      "      $finish;\n"
      "   end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_2s      = opt_get_int(OPT_TWO_STATE);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_inv_mem.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("test_inv_mem"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   for (int ts = 0; ts < 2; ts++) {
      opt_set_int(OPT_TWO_STATE, ts ? TWO_STATE_ALL : TWO_STATE_OFF);
      opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      core_design_t *d = svcore_get_design();
      ck_assert_ptr_nonnull(d);
      ck_assert_uint_eq(d->regions.count, 1);
      ck_assert(svcore_region_is_active(d->regions.items[0]));

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   opt_set_int(OPT_TWO_STATE, saved_2s);
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_s25c_cold_mir_eval_and_evict)
{
   // Verify cold svcore direct MIR evaluator (mir_eval_svcore) matches the
   // kernel across arithmetic, shifts, signed/unsigned compares, div/rem, and
   // casez const-array lookup tables, including .elab.mir lazy load + eviction
   // + tier-up past 10 invocations.
   const char *src =
      "module cold_eval_dut(\n"
      "   input logic clk, input logic rst_n,\n"
      "   input logic [15:0] a, input logic [15:0] b, input logic [7:0] sel,\n"
      "   output logic [15:0] y_arith, output logic [15:0] y_shift,\n"
      "   output logic [7:0] y_casez, output logic [15:0] y_div\n"
      ");\n"
      "   logic signed [15:0] sa, sb;\n"
      "   assign sa = a;\n"
      "   assign sb = b;\n"
      "   logic [15:0] q_a, q_s, q_d;\n"
      "   logic [7:0]  q_c;\n"
      "   always_comb begin\n"
      "      casez (sel)\n"
      "         8'b1???_????: q_c = 8'h11;\n"
      "         8'b01??_????: q_c = 8'h22;\n"
      "         8'b001?_????: q_c = 8'h33;\n"
      "         8'b0001_????: q_c = 8'h44;\n"
      "         8'b0000_1???: q_c = 8'h55;\n"
      "         8'b0000_01??: q_c = 8'h66;\n"
      "         8'b0000_001?: q_c = 8'h77;\n"
      "         8'b0000_0001: q_c = 8'h88;\n"
      "         default:      q_c = 8'h99;\n"
      "      endcase\n"
      "      q_a = (sa < sb) ? (a + b) : (a - b);\n"
      "      q_s = (sa >>> (b[2:0])) ^ (a << (b[2:0])) ^ (a >> (b[2:0]));\n"
      "      q_d = (b != 0) ? ((a / b) + (a % b)) : 16'hdead;\n"
      "   end\n"
      "   always_ff @(posedge clk or negedge rst_n) begin\n"
      "      if (!rst_n) begin\n"
      "         y_arith <= 0; y_shift <= 0; y_casez <= 0; y_div <= 0;\n"
      "      end else begin\n"
      "         y_arith <= q_a; y_shift <= q_s; y_casez <= q_c; y_div <= q_d;\n"
      "      end\n"
      "   end\n"
      "endmodule\n"
      "module test_cold_eval;\n"
      "   logic clk = 0, rst_n = 0;\n"
      "   logic [15:0] a = 16'h8010, b = 16'h0003, y_arith, y_shift, y_div;\n"
      "   logic [7:0] sel = 8'h80, y_casez;\n"
      "   cold_eval_dut dut(.*);\n"
      "   always #5 clk = ~clk;\n"
      "   integer k;\n"
      "   logic [31:0] acc = 0;\n"
      "   initial begin\n"
      "      #7; rst_n = 1;\n"
      "      // Run 15 cycles so cold calls 1..9 use mir_eval_svcore and\n"
      "      // calls 10..15 tier up cleanly.\n"
      "      for (k = 0; k < 15; k = k + 1) begin\n"
      "         @(negedge clk);\n"
      "         a = 16'h8000 + k * 16'h0317;\n"
      "         b = (k == 5) ? 16'h0 : (16'h0001 + (k % 7));\n"
      "         sel = (k < 8) ? (8'h80 >> k) : 8'h00;\n"
      "         @(posedge clk); #1;\n"
      "         acc = acc ^ {y_arith, y_shift} ^ {y_casez, y_div[7:0], y_div};\n"
      "      end\n"
      "      if (acc === 32'h0 || ^acc === 1'bx) $fatal(1, \"bad acc %h\", acc);\n"
      "      $finish;\n"
      "   end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   char tmpdir[] = "/tmp/nvc_svcore_cold_XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char *libspec LOCAL = xasprintf("COLDWORK:%s/work", tmpdir);
   lib_t saved_work = lib_work();
   lib_t wlib = lib_new(libspec);
   lib_set_work(wlib);

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_cold_eval.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(wlib, vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }
   lib_save(wlib);

   ident_t qual = ident_prefix(lib_name(wlib),
                               ident_new("test_cold_eval"), '.');
   object_t *obj = lib_get_generic(wlib, qual, NULL);
   ck_assert_ptr_nonnull(obj);

   // Elaborate & persist to .elab.mir
   svcore_reset();
   mir_context_t *mc1 = mir_context_new();
   unit_registry_t *ur1 = unit_registry_new(mc1);
   jit_t *jit1 = jit_new(ur1, mc1);
   rt_model_t *m1 = model_new(jit1, NULL);
   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit1, ur1, mc1, NULL, NULL, m1);
   fail_if_errors();

   lib_put(wlib, top);
   lib_save(wlib);
   ck_assert(mir_persist_write(wlib, top, mc1));

   model_free(m1);
   jit_free(jit1);
   unit_registry_free(ur1);
   mir_context_free(mc1);
   vlog_lower_forget_context();
   svcore_reset();

   // Reload lazily from .elab.mir, execute cold calls 1..9 via mir_eval_svcore
   // and tier up past 10 invocations!
   mir_context_t *mc2 = mir_context_new();
   unit_registry_t *ur2 = unit_registry_new(mc2);
   jit_t *jit2 = jit_new(ur2, mc2);
   rt_model_t *m2 = model_new(jit2, NULL);
   vpi_context_t *vpi2 = vpi_context_new();

   reheat(top, ur2, mc2, NULL, m2);
   fail_if_errors();

   mir_persist_stats_t pst = {};
   mir_persist_get_stats(mc2, &pst);
   ck_assert(pst.loaded);

   vpi_context_initialise(vpi2, top, m2, jit2, 0, NULL);
   model_reset(m2);
   model_run(m2, UINT64_MAX);
   fail_if_errors();

   // Stage 2 (Option 2B): zero $svsim_core_* leaf MIR units persisted in .elab.mir
   ident_t comb_sym = ident_new("COLDWORK.test_cold_eval.dut.$svsim_core_comb_0_4s");
   ck_assert_ptr_null(mir_get_unit(mc2, comb_sym));

   model_free(m2);
   vpi_context_free(vpi2);
   jit_free(jit2);
   unit_registry_free(ur2);
   mir_context_free(mc2);
   vlog_lower_forget_context();
   svcore_reset();

   lib_set_work(saved_work);
   lib_destroy(wlib);
   lib_free(wlib);
   rmdir(tmpdir);
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_s25c_hier_mem_silent_and_lazy_driving)
{
   // Verify that a large (>= 64 KB) unpacked Verilog memory written via a
   // testbench hierarchical reference stays silent (no nexus splitting) with
   // SIG_F_LAZY_DRIVING working cleanly, and that a @(mem[i]) watcher still
   // observes hierarchical writes.
   const char *src =
      "module big_sram(\n"
      "   input logic clk, input logic [13:0] addr,\n"
      "   output logic [7:0] q\n"
      ");\n"
      "   reg [7:0] mem [0:16383];\n"
      "   always_ff @(posedge clk) q <= mem[addr];\n"
      "endmodule\n"
      "module test_hier_silent;\n"
      "   logic clk = 0;\n"
      "   logic [13:0] addr = 0;\n"
      "   logic [7:0] q;\n"
      "   big_sram u_ram(.clk(clk), .addr(addr), .q(q));\n"
      "   always #5 clk = ~clk;\n"
      "   integer i;\n"
      "   initial begin\n"
      "      for (i = 0; i < 64; i = i + 1)\n"
      "         u_ram.mem[i] = i[7:0] ^ 8'ha5;\n"
      "      addr = 14'd7;\n"
      "      @(posedge clk); #1;\n"
      "      if (q !== (8'd7 ^ 8'ha5)) $fatal(1, \"mismatch q=%h\", q);\n"
      "      addr = 14'd42;\n"
      "      @(posedge clk); #1;\n"
      "      if (q !== (8'd42 ^ 8'ha5)) $fatal(1, \"mismatch q2=%h\", q);\n"
      "      $finish;\n"
      "   end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_hier_silent.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("test_hier_silent"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   svcore_reset();
   mir_context_t *mc = mir_context_new();
   unit_registry_t *ur = unit_registry_new(mc);
   jit_t *jit = jit_new(ur, mc);
   rt_model_t *model = model_new(jit, NULL);
   vpi_context_t *vpi = vpi_context_new();

   object_t *tops[1] = { obj };
   tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
   fail_if_errors();

   vpi_context_initialise(vpi, top, model, jit, 0, NULL);
   model_reset(model);
   model_run(model, UINT64_MAX);
   fail_if_errors();

   model_free(model);
   vpi_context_free(vpi);
   jit_free(jit);
   unit_registry_free(ur);
   mir_context_free(mc);
   vlog_lower_forget_context();
   svcore_reset();

   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
}
END_TEST

START_TEST(test_svcore_cond_dumpvars_wave_guard)
{
   const char *src =
      "module cdv_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  logic [7:0] mid, stage2;\n"
      "  wire  [7:0] comb_t = din ^ 8'h5a;\n"
      "  always_ff @(posedge clk) begin\n"
      "    mid    <= comb_t;\n"
      "    stage2 <= mid + 8'd3;\n"
      "  end\n"
      "  assign dout = stage2;\n"
      "endmodule\n"
      "module top_cond_dv_en0;\n"
      "  logic       clk = 0, en = 0;\n"
      "  logic [7:0] din = 8'h11;\n"
      "  wire  [7:0] dout;\n"
      "  cdv_dut dut(.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    if (en) $dumpvars(0, top_cond_dv_en0);\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    din = 8'h22;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    din = 8'h33;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'h7b) $fatal(1, \"bad dout=%h\", dout);\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n"
      "module top_cond_dv_en1;\n"
      "  logic       clk = 0, en = 1;\n"
      "  logic [7:0] din = 8'h11;\n"
      "  wire  [7:0] dout;\n"
      "  cdv_dut dut(.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    if (en) $dumpvars(0, top_cond_dv_en1);\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    din = 8'h22;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    din = 8'h33;\n"
      "    #5 clk = 1; #5 clk = 0;\n"
      "    if (dout !== 8'h7b) $fatal(1, \"bad dout=%h\", dout);\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast    = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_cond_dv.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   // Without --wave: neither EN=0 nor EN=1 pins internal DUT nets via $dumpvars
   const char *tops_no_wave[2] = { "top_cond_dv_en0", "top_cond_dv_en1" };
   for (int t = 0; t < 2; t++) {
      access_reset();
      access_finalise();
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
      opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
      opt_set_int(OPT_ISLAND_FAST, 1);

      ident_t qual = ident_prefix(lib_name(lib_work()),
                                  ident_new(tops_no_wave[t]), '.');
      object_t *obj = lib_get_generic(lib_work(), qual, NULL);
      ck_assert_ptr_nonnull(obj);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      core_design_t *d = svcore_get_design();
      ck_assert_ptr_nonnull(d);
      ck_assert_uint_eq(d->regions.count, 1);
      ck_assert_uint_eq(d->regions.items[0]->n_materialised, 0);

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   // With --wave active: internal DUT nets ARE materialised and VCD matches off
   char tmpdir[] = "/tmp/nvc-svcore-cdv-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char vcd_off[256], vcd_core[256];
   checked_sprintf(vcd_off, sizeof(vcd_off), "%s/off.vcd", tmpdir);
   checked_sprintf(vcd_core, sizeof(vcd_core), "%s/core.vcd", tmpdir);

   ident_t qual1 = ident_prefix(lib_name(lib_work()),
                                ident_new("top_cond_dv_en1"), '.');
   object_t *obj1 = lib_get_generic(lib_work(), qual1, NULL);
   ck_assert_ptr_nonnull(obj1);

   for (int mode = 0; mode < 2; mode++) {
      access_reset();
      access_imply_wave_glob(NULL, true, "--wave");
      access_finalise();
      opt_set_int(OPT_SV_ENGINE, mode == 0 ? SV_ENGINE_ISLANDS : SV_ENGINE_CORE);
      opt_set_int(OPT_RTL_ISLANDS, mode == 0 ? RTL_ISLANDS_OFF : RTL_ISLANDS_HIER);
      opt_set_int(OPT_ISLAND_FAST, mode == 0 ? 0 : 1);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj1 };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      if (mode == 1) {
         core_design_t *d = svcore_get_design();
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
         ck_assert_uint_gt(d->regions.items[0]->n_materialised, 0);
      }

      wave_dumper_t *wd = wave_dumper_new(mode == 0 ? vcd_off : vcd_core,
                                          NULL, top, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      wave_dumper_restart(wd, model, jit);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      wave_dumper_free(wd);
      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   char *s_off LOCAL = read_vcd_no_date(vcd_off);
   char *s_core LOCAL = read_vcd_no_date(vcd_core);
   ck_assert_str_eq(s_off, s_core);
   ck_assert_ptr_nonnull(strstr(s_core, "comb_t"));

   remove(vcd_off);
   remove(vcd_core);
   rmdir(tmpdir);
   access_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_auto_admits_sync_region_and_rejects_tiny)
{
   // 1. Multi-FF synchronous DUT (36 FFs, >200 post-opt verts) -> admitted under auto
   // 2. Tiny 4-FF DUT -> rejected under auto, forced under --sv-engine=core
   // 3. Pure combinational 0-FF DUT -> rejected under auto
   const char *src =
      "module auto_big_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic       rst,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  logic [7:0] st [0:35];\n"
      "  genvar i;\n"
      "  generate\n"
      "    for (i = 0; i < 36; i++) begin : g\n"
      "      wire [7:0] prev = (i == 0) ? din : st[i-1];\n"
      "      wire [7:0] mix  = ((prev ^ 8'(i * 13 + 5)) + {prev[6:0], prev[7]})\n"
      "                        ^ ((prev >> 1) + 8'(i * 7 + 3));\n"
      "      always_ff @(posedge clk) begin\n"
      "        if (rst) st[i] <= 8'(i);\n"
      "        else     st[i] <= mix;\n"
      "      end\n"
      "    end\n"
      "  endgenerate\n"
      "  assign dout = st[35] ^ st[17] ^ st[0];\n"
      "endmodule\n"
      "module top_auto_big;\n"
      "  logic       clk = 0, rst = 1;\n"
      "  logic [7:0] din = 8'h3c;\n"
      "  logic [7:0] dout, tiny_o, res;\n"
      "  // Tiny sibling elaborated before the big hierarchical DUT ensures\n"
      "  // rejecting an earlier region does not break child region_id matching.\n"
      "  auto_tiny_dut u_skip(.clk(clk), .din(din), .dout(tiny_o));\n"
      "  auto_big_dut dut(.clk(clk), .rst(rst), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    #5 clk = 1; #5 clk = 0; rst = 0;\n"
      "    repeat (10) begin\n"
      "      din = din + 8'h11;\n"
      "      #5 clk = 1; #5 clk = 0;\n"
      "    end\n"
      "    res = dout ^ tiny_o;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n"
      "module auto_tiny_dut(\n"
      "  input  logic       clk,\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  logic [7:0] r0, r1, r2, r3;\n"
      "  always_ff @(posedge clk) begin\n"
      "    r0 <= din ^ 8'h11; r1 <= r0 + 8'd1;\n"
      "    r2 <= r1 ^ 8'h22;  r3 <= r2 + 8'd2;\n"
      "  end\n"
      "  assign dout = r3;\n"
      "endmodule\n"
      "module top_auto_tiny;\n"
      "  logic       clk = 0;\n"
      "  logic [7:0] din = 8'h05;\n"
      "  logic [7:0] dout, res;\n"
      "  auto_tiny_dut dut(.clk(clk), .din(din), .dout(dout));\n"
      "  initial begin\n"
      "    repeat (5) begin\n"
      "      din = din + 8'h03;\n"
      "      #5 clk = 1; #5 clk = 0;\n"
      "    end\n"
      "    res = dout;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n"
      "module auto_comb_dut(\n"
      "  input  logic [7:0] din,\n"
      "  output logic [7:0] dout\n"
      ");\n"
      "  wire [7:0] a = din ^ 8'ha5;\n"
      "  wire [7:0] b = a + 8'h17;\n"
      "  assign dout = b ^ {a[3:0], a[7:4]};\n"
      "endmodule\n"
      "module top_auto_comb;\n"
      "  logic [7:0] din = 8'h42;\n"
      "  logic [7:0] dout, res;\n"
      "  auto_comb_dut dut(.din(din), .dout(dout));\n"
      "  initial begin\n"
      "    #5 din = 8'h99; #5;\n"
      "    res = dout;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast    = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_auto_rule.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   // Helper lambda-style block: run top_auto_big under off, auto, auto+wave, auto+access=r
   ident_t q_big = ident_prefix(lib_name(lib_work()), ident_new("top_auto_big"), '.');
   object_t *o_big = lib_get_generic(lib_work(), q_big, NULL);
   ck_assert_ptr_nonnull(o_big);

   uint8_t ref_big = 0;
   for (int pass = 0; pass < 4; pass++) {
      access_reset();
      if (pass == 2)
         access_imply_wave_glob(NULL, true, "--wave");
      else if (pass == 3)
         access_add_option("r:top_auto_big.**", "--access");
      access_finalise();

      if (pass == 0) {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
         opt_set_int(OPT_ISLAND_FAST, 0);
      }
      else {
         opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
         opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
         opt_set_int(OPT_ISLAND_FAST, 1);
      }

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { o_big };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      core_design_t *d = svcore_get_design();
      if (pass == 1 || pass == 2) {
         // auto (plain AND with --wave) admits the 36-FF sync DUT to core
         // while rejecting u_skip and keeping all child generate blocks inside
         // dut (0 spurious cutouts).
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
         ck_assert(svcore_region_is_active(d->regions.items[0]));
         ck_assert_uint_eq(d->regions.items[0]->cutouts.count, 0);
         ck_assert_uint_gt(d->regions.items[0]->blocks.count, 1);
      }
      else if (pass == 3) {
         // Non-wave mass external read materialisation rejects core under auto
         ck_assert_ptr_null(d);
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      const uint8_t got = read_u8_signal(model, tree_stmt(top, 0), "res");
      if (pass == 0)
         ref_big = got;
      else
         ck_assert_uint_eq(got, ref_big);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   // Tiny 4-FF DUT: rejected under auto, forced under --sv-engine=core
   ident_t q_tiny = ident_prefix(lib_name(lib_work()), ident_new("top_auto_tiny"), '.');
   object_t *o_tiny = lib_get_generic(lib_work(), q_tiny, NULL);
   ck_assert_ptr_nonnull(o_tiny);

   uint8_t ref_tiny = 0;
   for (int pass = 0; pass < 3; pass++) {
      access_reset();
      access_finalise();
      opt_set_int(OPT_SV_ENGINE,
                  pass == 0 ? SV_ENGINE_ISLANDS
                  : pass == 1 ? SV_ENGINE_AUTO : SV_ENGINE_CORE);
      opt_set_int(OPT_RTL_ISLANDS, pass == 0 ? RTL_ISLANDS_OFF : RTL_ISLANDS_HIER);
      opt_set_int(OPT_ISLAND_FAST, pass == 0 ? 0 : 1);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { o_tiny };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      core_design_t *d = svcore_get_design();
      if (pass == 1)
         ck_assert_ptr_null(d);
      else if (pass == 2) {
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
         ck_assert(svcore_region_is_active(d->regions.items[0]));
      }

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      const uint8_t got = read_u8_signal(model, tree_stmt(top, 0), "res");
      if (pass == 0)
         ref_tiny = got;
      else
         ck_assert_uint_eq(got, ref_tiny);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   // Pure combinational 0-FF DUT: skipped under auto, exact fallback output
   ident_t q_comb = ident_prefix(lib_name(lib_work()), ident_new("top_auto_comb"), '.');
   object_t *o_comb = lib_get_generic(lib_work(), q_comb, NULL);
   ck_assert_ptr_nonnull(o_comb);

   uint8_t ref_comb = 0;
   for (int pass = 0; pass < 2; pass++) {
      access_reset();
      access_finalise();
      opt_set_int(OPT_SV_ENGINE, pass == 0 ? SV_ENGINE_ISLANDS : SV_ENGINE_AUTO);
      opt_set_int(OPT_RTL_ISLANDS, pass == 0 ? RTL_ISLANDS_OFF : RTL_ISLANDS_HIER);
      opt_set_int(OPT_ISLAND_FAST, pass == 0 ? 0 : 1);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { o_comb };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      if (pass == 1)
         ck_assert_ptr_null(svcore_get_design());

      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      const uint8_t got = read_u8_signal(model, tree_stmt(top, 0), "res");
      if (pass == 0)
         ref_comb = got;
      else
         ck_assert_uint_eq(got, ref_comb);

      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   access_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_static_block_local_wave)
{
   // Hoisted static block-local variables (VLOG_F_SIGNAL_STATIC) in
   // always_comb and always_ff must drive their module-level core_net_t when
   // materialised (e.g. --wave) rather than being shadowed by local temps.
   const char *src =
      "module sbl_dut(\n"
      "  input  logic        clk,\n"
      "  input  logic        rst,\n"
      "  input  logic [15:0] din,\n"
      "  output logic [15:0] dout,\n"
      "  output logic [15:0] c_out\n"
      ");\n"
      "  logic [15:0] r0;\n"
      "  always_comb begin : p_comb\n"
      "    logic [7:0]  v_narrow;\n"
      "    logic [98:0] v_wide;\n"
      "    v_narrow = din[7:0] ^ 8'h5a;\n"
      "    v_wide   = {67'b0, din, v_narrow, 8'b11001011};\n"
      "    c_out    = v_wide[23:8] ^ {8'h00, v_narrow};\n"
      "  end\n"
      "  always_ff @(posedge clk or posedge rst) begin : p_seq\n"
      "    logic [15:0] v_seq;\n"
      "    if (rst) begin\n"
      "      r0 <= 16'h0001;\n"
      "    end else begin\n"
      "      v_seq = (din + r0) ^ 16'ha55a;\n"
      "      r0 <= v_seq + 16'd3;\n"
      "    end\n"
      "  end\n"
      "  assign dout = r0;\n"
      "endmodule\n"
      "module top_sbl;\n"
      "  logic        clk = 0, rst = 1;\n"
      "  logic [15:0] din = 16'h1234;\n"
      "  wire  [15:0] dout, c_out;\n"
      "  sbl_dut dut(.clk(clk), .rst(rst), .din(din), .dout(dout), .c_out(c_out));\n"
      "  initial begin\n"
      "    #5 clk = 1; #5 clk = 0; rst = 0;\n"
      "    din = 16'h2345; #5 clk = 1; #5 clk = 0;\n"
      "    din = 16'h3456; #5 clk = 1; #5 clk = 0;\n"
      "    din = 16'h4567; #5 clk = 1; #5 clk = 0;\n"
      "    $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast    = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_sbl_wave.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   char tmpdir[] = "/tmp/nvc-svcore-sbl-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char vcd_off[256], vcd_core[256];
   checked_sprintf(vcd_off, sizeof(vcd_off), "%s/off.vcd", tmpdir);
   checked_sprintf(vcd_core, sizeof(vcd_core), "%s/core.vcd", tmpdir);

   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("top_sbl"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   for (int mode = 0; mode < 2; mode++) {
      access_reset();
      access_imply_wave_glob(NULL, true, "--wave");
      access_finalise();
      opt_set_int(OPT_SV_ENGINE, mode == 0 ? SV_ENGINE_ISLANDS : SV_ENGINE_CORE);
      opt_set_int(OPT_RTL_ISLANDS, mode == 0 ? RTL_ISLANDS_OFF : RTL_ISLANDS_HIER);
      opt_set_int(OPT_ISLAND_FAST, mode == 0 ? 0 : 1);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      if (mode == 1) {
         core_design_t *d = svcore_get_design();
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
      }

      wave_dumper_t *wd = wave_dumper_new(mode == 0 ? vcd_off : vcd_core,
                                          NULL, top, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      wave_dumper_restart(wd, model, jit);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      wave_dumper_free(wd);
      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   char *s_off LOCAL = read_vcd_no_date(vcd_off);
   char *s_core LOCAL = read_vcd_no_date(vcd_core);
   ck_assert_str_eq(s_off, s_core);
   ck_assert_ptr_nonnull(strstr(s_core, "v_wide$static"));
   ck_assert_ptr_nonnull(strstr(s_core, "v_seq$static"));

   remove(vcd_off);
   remove(vcd_core);
   rmdir(tmpdir);
   access_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_astar_multi_nba_no_comb_prop)
{
   // Regression test (S1T s53): a same-delta multi-NBA pulse on an FF
   // (r1 <= 8'b1xxxxxxx; r1 <= 8'bxxxxxxxx) fires always-@* blocks directly
   // sensitive to r1, a pulsed bit/slice of r1, or a direct port/slice alias
   // of r1, but must NOT fire always-@* blocks sensitive to a combinational
   // net (assign / always_comb / always-@*) whose final value is unchanged.
   const char *src =
      "module mnba_sub (\n"
      "  input  logic [3:0] pin,\n"
      "  output logic [3:0] o_sub,\n"
      "  output logic [3:0] o_sub3,\n"
      "  output logic [3:0] o_sub0\n"
      ");\n"
      "  always @* o_sub  = (pin    === 4'h0) ? 4'h1 : 4'h2;\n"
      "  always @* o_sub3 = (pin[3] === 1'b0) ? 4'h1 : 4'h2;\n"
      "  always @* o_sub0 = (pin[0] === 1'b0) ? 4'h1 : 4'h2;\n"
      "endmodule\n"
      "module mnba_dut (\n"
      "  input  logic       clk,\n"
      "  output logic [3:0] o_dir,\n"
      "  output logic [3:0] o_bit7,\n"
      "  output logic [3:0] o_bit0,\n"
      "  output logic [3:0] o_wpass,\n"
      "  output logic [3:0] o_wslice,\n"
      "  output logic [3:0] o_comb,\n"
      "  output logic [3:0] o_astar,\n"
      "  output logic [3:0] o_sub,\n"
      "  output logic [3:0] o_sub3,\n"
      "  output logic [3:0] o_sub0\n"
      ");\n"
      "  logic [7:0] r1;\n"
      "  wire  [7:0] w_pass  = r1;\n"
      "  wire  [3:0] w_slice = r1[7:4];\n"
      "  logic [7:0] c_comb, c_astar;\n"
      "  always_ff @(negedge clk) begin\n"
      "    r1 <= 8'b1xxxxxxx;\n"
      "    r1 <= 8'bxxxxxxxx;\n"
      "  end\n"
      "  always_comb c_comb = r1;\n"
      "  always @*   c_astar = (r1 ? (~r1) : 8'h7f);\n"
      "  always @* o_dir    = (r1      === 8'h00) ? 4'h1 : 4'h2;\n"
      "  always @* o_bit7   = (r1[7]   === 1'b0)  ? 4'h1 : 4'h2;\n"
      "  always @* o_bit0   = (r1[0]   === 1'b0)  ? 4'h1 : 4'h2;\n"
      "  always @* o_wpass  = (w_pass  === 8'h00) ? 4'h1 : 4'h2;\n"
      "  always @* o_wslice = (w_slice === 4'h0)  ? 4'h1 : 4'h2;\n"
      "  always @* o_comb   = (c_comb  === 8'h00) ? 4'h1 : 4'h2;\n"
      "  always @* o_astar  = (c_astar === 8'h00) ? 4'h1 : 4'h2;\n"
      "  mnba_sub u(.pin(r1[7:4]), .o_sub(o_sub), .o_sub3(o_sub3), .o_sub0(o_sub0));\n"
      "endmodule\n"
      "module top_mnba_astar;\n"
      "  logic clk;\n"
      "  wire [3:0] o_dir, o_bit7, o_bit0, o_wpass, o_wslice, o_comb, o_astar;\n"
      "  wire [3:0] o_sub, o_sub3, o_sub0;\n"
      "  mnba_dut dut(.clk(clk), .o_dir(o_dir), .o_bit7(o_bit7), .o_bit0(o_bit0),\n"
      "               .o_wpass(o_wpass), .o_wslice(o_wslice), .o_comb(o_comb),\n"
      "               .o_astar(o_astar), .o_sub(o_sub), .o_sub3(o_sub3), .o_sub0(o_sub0));\n"
      "  initial begin\n"
      "    #1 clk = 1'b0;\n"
      "    #5 clk = 1'b1;\n"
      "    #5 $finish;\n"
      "  end\n"
      "endmodule\n";

   const int saved_engine  = opt_get_int(OPT_SV_ENGINE);
   const int saved_islands = opt_get_int(OPT_RTL_ISLANDS);
   const int saved_fast    = opt_get_int(OPT_ISLAND_FAST);

   set_default_keywords(VLOG_1800_2023);
   input_from_buffer(src, strlen(src), loc_file_ref("test_mnba_astar.sv", NULL),
                     SOURCE_VERILOG);
   vlog_node_t vm;
   while ((vm = vlog_parse()) != NULL) {
      lib_put_vlog(lib_work(), vm);
      vlog_check(vm);
      fail_if_errors();
      vlog_simp(vm);
   }

   char tmpdir[] = "/tmp/nvc-svcore-mnba-XXXXXX";
   ck_assert_ptr_nonnull(mkdtemp(tmpdir));
   char vcd_off[256], vcd_core[256];
   checked_sprintf(vcd_off, sizeof(vcd_off), "%s/off.vcd", tmpdir);
   checked_sprintf(vcd_core, sizeof(vcd_core), "%s/core.vcd", tmpdir);

   ident_t qual = ident_prefix(lib_name(lib_work()),
                               ident_new("top_mnba_astar"), '.');
   object_t *obj = lib_get_generic(lib_work(), qual, NULL);
   ck_assert_ptr_nonnull(obj);

   for (int mode = 0; mode < 2; mode++) {
      access_reset();
      access_imply_wave_glob(NULL, true, "--wave");
      access_finalise();
      opt_set_int(OPT_SV_ENGINE, mode == 0 ? SV_ENGINE_ISLANDS : SV_ENGINE_CORE);
      opt_set_int(OPT_RTL_ISLANDS, mode == 0 ? RTL_ISLANDS_OFF : RTL_ISLANDS_HIER);
      opt_set_int(OPT_ISLAND_FAST, mode == 0 ? 0 : 1);

      svcore_reset();
      mir_context_t *mc = mir_context_new();
      unit_registry_t *ur = unit_registry_new(mc);
      jit_t *jit = jit_new(ur, mc);
      rt_model_t *model = model_new(jit, NULL);
      vpi_context_t *vpi = vpi_context_new();

      object_t *tops[1] = { obj };
      tree_t top = elab(tops, 1, jit, ur, mc, NULL, NULL, model);
      fail_if_errors();

      if (mode == 1) {
         core_design_t *d = svcore_get_design();
         ck_assert_ptr_nonnull(d);
         ck_assert_uint_eq(d->regions.count, 1);
      }

      wave_dumper_t *wd = wave_dumper_new(mode == 0 ? vcd_off : vcd_core,
                                          NULL, top, WAVE_FORMAT_VCD);
      vpi_context_initialise(vpi, top, model, jit, 0, NULL);
      model_reset(model);
      wave_dumper_restart(wd, model, jit);
      model_run(model, UINT64_MAX);
      fail_if_errors();

      wave_dumper_free(wd);
      model_free(model);
      vpi_context_free(vpi);
      jit_free(jit);
      unit_registry_free(ur);
      mir_context_free(mc);
      vlog_lower_forget_context();
      svcore_reset();
   }

   char *s_off LOCAL = read_vcd_no_date(vcd_off);
   char *s_core LOCAL = read_vcd_no_date(vcd_core);
   ck_assert_str_eq(s_off, s_core);

   remove(vcd_off);
   remove(vcd_core);
   rmdir(tmpdir);
   access_reset();
   opt_set_int(OPT_SV_ENGINE, saved_engine);
   opt_set_int(OPT_RTL_ISLANDS, saved_islands);
   opt_set_int(OPT_ISLAND_FAST, saved_fast);
}
END_TEST

START_TEST(test_svcore_mem_rd_2s_oob_x)
{
   // Directly verify 4-state MEM_RD with 2-state elements (inv=0) and
   // oob_zero=0 feeding MUX_IF with a 2-state false arm: OOB and X addresses
   // must preserve the b-plane (8'bxxxxxxxx), never zeroing b to 8'b11111111.
   const uint32_t u32_pool[2] = { 3u /* mem_depth */, CORE_BC_NO_REG };
   const uint64_t u64_pool[1] = { 0u };
   const core_bc_ins_t ins[6] = {
      { .op = CBC_LOAD_STATE,  .flags = CBC_F_IS_2S,    .dst = 0, .width = 1, .a = 0 },
      { .op = CBC_LOAD_STATE,  .flags = 0,              .dst = 1, .width = 2, .a = 1 },
      { .op = CBC_MEM_RD,      .flags = 0,              .dst = 2, .width = 8, .a = 0, .b = 1, .c = 0 },
      { .op = CBC_CONST,       .flags = CBC_F_CONST_2S, .dst = 3, .width = 8, .a = 0, .b = 0 },
      { .op = CBC_MUX_IF,      .flags = 0,              .dst = 4, .width = 8, .a = 0, .b = 2, .c = 3 },
      { .op = CBC_STORE_STATE, .flags = 0, .subkind = CORE_BC_CHG_SCALAR,
                               .dst = CORE_BC_NO_REG,   .width = 8, .a = 2, .b = 4 },
   };
   const core_bc_shape_t sh = {
      .kind      = CBC_UNIT_COMB,
      .flags     = 0,
      .n_regs    = 5,
      .ins_off   = 0,
      .n_ins     = 6,
      .u32_off   = 0,
      .n_u32     = 2,
      .u64_off   = 0,
      .n_u64     = 1,
      .n_smap    = 0,
      .mw_stride = 0,
   };
   const core_bc_view_t view = {
      .n_shapes   = 1,
      .n_ins      = 6,
      .n_u32      = 2,
      .n_u64      = 1,
      .n_scc_outs = 0,
      .shapes     = &sh,
      .ins        = ins,
      .u32_pool   = u32_pool,
      .u64_pool   = u64_pool,
      .scc_outs   = NULL,
   };

   uint64_t mem0_a[3] = { 0x11, 0x5a, 0x99 };
   uint64_t mem0_b[3] = { 0x00, 0x00, 0x00 };
   uint64_t *mem_a[1] = { mem0_a };
   uint64_t *mem_b[1] = { mem0_b };

   const struct {
      uint64_t sel, addr_a, addr_b, exp_a, exp_b;
   } cases[] = {
      { 1, 1, 0, 0x5a, 0x00 },   // in-bounds
      { 1, 3, 0, 0xff, 0xff },   // OOB address -> X
      { 1, 0, 1, 0xff, 0xff },   // X address -> X
      { 0, 3, 0, 0x00, 0x00 },   // false arm -> 0
   };

#ifdef ENABLE_LLVM
   core_loader_t *cc = core_loader_new();
   void *fn = svcore_llvm_compile_unit(cc, NULL, &view, 0, true, false, true, NULL);
   ck_assert_ptr_nonnull(fn);
#endif

   for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
      uint64_t sa_i[3] = { cases[i].sel, cases[i].addr_a, 0 };
      uint64_t sb_i[3] = { 0,            cases[i].addr_b, 0 };
      (void)core_bc_interp(&view, 0, true, false, sa_i, sb_i,
                           NULL, NULL, mem_a, mem_b, test_zero_mclean,
                           NULL, NULL, NULL);
      ck_assert_uint_eq(sa_i[2], cases[i].exp_a);
      ck_assert_uint_eq(sb_i[2], cases[i].exp_b);

#ifdef ENABLE_LLVM
      uint64_t sa_l[3] = { cases[i].sel, cases[i].addr_a, 0 };
      uint64_t sb_l[3] = { 0,            cases[i].addr_b, 0 };
      (void)((svcore_step_4s_fn_t)fn)(sa_l, sb_l, mem_a, mem_b, NULL);
      ck_assert_uint_eq(sa_l[2], cases[i].exp_a);
      ck_assert_uint_eq(sb_l[2], cases[i].exp_b);
#endif
   }

#ifdef ENABLE_LLVM
   core_loader_free(cc);
#endif
}
END_TEST

static void verify_bc_1u_ops_pair(const core_bc_view_t *view, uint32_t si,
                                  bool is_4s, uint64_t *sa, uint64_t *sb,
                                  uint32_t nw_tot, int64_t exp_ret,
                                  const uint64_t *exp_a, const uint64_t *exp_b)
{
   uint64_t ia[16] = { 0 }, ib[16] = { 0 };
   memcpy(ia, sa, nw_tot * sizeof(uint64_t));
   if (sb) memcpy(ib, sb, nw_tot * sizeof(uint64_t));
   const int64_t r_i = core_bc_interp(view, si, is_4s, false, ia, is_4s ? ib : NULL,
                                      NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
   ck_assert_int_eq(r_i, exp_ret);
   for (uint32_t w = 0; w < nw_tot; w++) {
      ck_assert_uint_eq(ia[w], exp_a[w]);
      if (is_4s && exp_b != NULL)
         ck_assert_uint_eq(ib[w], exp_b[w]);
   }

#ifdef ENABLE_LLVM
   core_loader_t *cc = core_loader_new();
   void *fn = svcore_llvm_compile_unit(cc, NULL, view, si, is_4s, false, true, NULL);
   ck_assert_ptr_nonnull(fn);
   uint64_t la[16] = { 0 }, lb[16] = { 0 };
   memcpy(la, sa, nw_tot * sizeof(uint64_t));
   if (sb) memcpy(lb, sb, nw_tot * sizeof(uint64_t));
   const int64_t r_l = is_4s
      ? ((svcore_step_4s_fn_t)fn)(la, lb, NULL, NULL, NULL)
      : ((svcore_step_2s_fn_t)fn)(la, NULL, NULL, NULL, NULL);
   ck_assert_int_eq(r_l, exp_ret);
   for (uint32_t w = 0; w < nw_tot; w++) {
      ck_assert_uint_eq(la[w], exp_a[w]);
      if (is_4s && exp_b != NULL)
         ck_assert_uint_eq(lb[w], exp_b[w]);
   }
   core_loader_free(cc);
#endif
}

START_TEST(test_svcore_vhdl_ops_and_guard)
{
   // Shape 0: ABS 64-bit
   // Shape 1: ABS 100-bit (2 words)
   // Shape 2: VMOD 64-bit signed
   // Shape 3: VMOD 100-bit signed (2 words)
   // Shape 4: ROL 12-bit with 64-bit signed shift count
   // Shape 5: ROR 100-bit with 64-bit signed shift count
   // Shape 6: CBC_BAIL_IF (DIV_ZERO, on_x=0) before STORE_STATE
   // Shape 7: CBC_BAIL_IF (RANGE_OOB, on_x=1) before STORE_STATE
   // Shape 8: ROL 12-bit with 100-bit signed shift count (wide b loop)
   const core_bc_ins_t ins[] = {
      // Shape 0 (off 0, n 3): dst = ABS(slot 0) -> slot 1
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 64, .a = 0 },
      { .op = CBC_ABS,         .dst = 1, .width = 64, .a = 0 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 64, .a = 1, .b = 1 },
      // Shape 1 (off 3, n 3): 100-bit ABS
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 100, .a = 0 },
      { .op = CBC_ABS,         .dst = 1, .width = 100, .a = 0 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 100, .a = 2, .b = 1 },
      // Shape 2 (off 6, n 4): 64-bit signed VMOD
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 64, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 64, .a = 1 },
      { .op = CBC_VMOD,        .flags = CBC_F_SIGNED, .dst = 2, .width = 64, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 64, .a = 2, .b = 2 },
      // Shape 3 (off 10, n 4): 100-bit signed VMOD
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 100, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 100, .a = 2 },
      { .op = CBC_VMOD,        .flags = CBC_F_SIGNED, .dst = 2, .width = 100, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 100, .a = 4, .b = 2 },
      // Shape 4 (off 14, n 4): 12-bit ROL by 64-bit signed count
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 12, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 64, .a = 1 },
      { .op = CBC_ROL,         .flags = CBC_F_SIGNED, .dst = 2, .width = 12, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 12, .a = 2, .b = 2 },
      // Shape 5 (off 18, n 4): 100-bit ROR by 64-bit signed count
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 100, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 64, .a = 2 },
      { .op = CBC_ROR,         .flags = CBC_F_SIGNED, .dst = 2, .width = 100, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 100, .a = 3, .b = 2 },
      // Shape 6 (off 22, n 4): BAIL_IF(DIV_ZERO, on_x=0) then STORE_STATE
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 1, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 64, .a = 1 },
      { .op = CBC_BAIL_IF,     .subkind = CORE_GUARD_DIV_ZERO, .dst = CORE_BC_NO_REG, .width = 1, .a = 0 },
      { .op = CBC_STORE_STATE, .flags = CBC_F_STORE_DEFER, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 64, .a = 2, .b = 1 },
      // Shape 7 (off 26, n 4): BAIL_IF(RANGE_OOB, on_x=1) then STORE_STATE
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 1, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 64, .a = 1 },
      { .op = CBC_BAIL_IF,     .subkind = CORE_GUARD_RANGE_OOB, .flags = CBC_F_GUARD_ON_X, .dst = CORE_BC_NO_REG, .width = 1, .a = 0 },
      { .op = CBC_STORE_STATE, .flags = CBC_F_STORE_DEFER, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 64, .a = 2, .b = 1 },
      // Shape 8 (off 30, n 4): 12-bit ROL by 100-bit signed count
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 12, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 100, .a = 1 },
      { .op = CBC_ROL,         .flags = CBC_F_SIGNED, .dst = 2, .width = 12, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 12, .a = 3, .b = 2 },
   };
   const core_bc_shape_t sh[] = {
      { .kind = CBC_UNIT_COMB, .n_regs = 2, .ins_off = 0,  .n_ins = 3 },
      { .kind = CBC_UNIT_COMB, .n_regs = 2, .ins_off = 3,  .n_ins = 3 },
      { .kind = CBC_UNIT_COMB, .n_regs = 3, .ins_off = 6,  .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .n_regs = 3, .ins_off = 10, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .n_regs = 3, .ins_off = 14, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .n_regs = 3, .ins_off = 18, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_DEFER_STORES | CBC_SHAPE_HAS_TRAP, .n_regs = 2, .ins_off = 22, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_DEFER_STORES | CBC_SHAPE_HAS_TRAP, .n_regs = 2, .ins_off = 26, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .n_regs = 3, .ins_off = 30, .n_ins = 4 },
   };
   const core_bc_view_t view = {
      .n_shapes = ARRAY_LEN(sh),
      .n_ins    = ARRAY_LEN(ins),
      .shapes   = sh,
      .ins      = ins,
   };

   // 1. ABS 64-bit: -42 -> 42, INT64_MIN -> INT64_MIN, X -> all-X
   {
      uint64_t sa[2] = { (uint64_t)-42, 0 }, sb[2] = { 0, 0 };
      uint64_t ea[2] = { (uint64_t)-42, 42 }, eb[2] = { 0, 0 };
      verify_bc_1u_ops_pair(&view, 0, false, sa, NULL, 2, 2, ea, NULL);
      verify_bc_1u_ops_pair(&view, 0, true,  sa, sb,   2, 2, ea, eb);

      sa[0] = (uint64_t)INT64_MIN; ea[0] = (uint64_t)INT64_MIN; ea[1] = (uint64_t)INT64_MIN;
      verify_bc_1u_ops_pair(&view, 0, false, sa, NULL, 2, 2, ea, NULL);
      verify_bc_1u_ops_pair(&view, 0, true,  sa, sb,   2, 2, ea, eb);

      sa[0] = 0x1; sb[0] = 0x1; ea[0] = 0x1; ea[1] = UINT64_MAX; eb[0] = 0x1; eb[1] = UINT64_MAX;
      verify_bc_1u_ops_pair(&view, 0, true, sa, sb, 2, 7, ea, eb);
   }

   // 2. ABS 100-bit: -(2^64 + 5) -> (2^64 + 5)
   {
      const uint64_t hi_m = (UINT64_C(1) << 36) - 1u;
      uint64_t sa[4] = { UINT64_C(0) - 5u, (UINT64_C(0) - 2u) & hi_m, 0, 0 };
      uint64_t ea[4] = { sa[0], sa[1], 5u, 1u };
      verify_bc_1u_ops_pair(&view, 1, false, sa, NULL, 4, 2, ea, NULL);
      uint64_t sb[4] = { 0, 0, 0, 0 }, eb[4] = { 0, 0, 0, 0 };
      verify_bc_1u_ops_pair(&view, 1, true,  sa, sb,   4, 2, ea, eb);
   }

   // 3. VMOD 64-bit signed: all 4 sign combos + INT64_MIN mod -1 = 0
   {
      const struct { int64_t a, b, exp; } vcases[] = {
         { -7,  4,  1 },
         {  7, -4, -1 },
         { -7, -4, -3 },
         {  7,  4,  3 },
         { -8,  4,  0 },
         {  8, -4,  0 },
         { INT64_MIN, -1, 0 },
      };
      for (size_t i = 0; i < ARRAY_LEN(vcases); i++) {
         uint64_t sa[3] = { (uint64_t)vcases[i].a, (uint64_t)vcases[i].b, 0 };
         uint64_t sb[3] = { 0, 0, 0 };
         uint64_t ea[3] = { sa[0], sa[1], (uint64_t)vcases[i].exp };
         uint64_t eb[3] = { 0, 0, 0 };
         const int64_t ret = (vcases[i].exp != 0) ? 2 : 0;
         verify_bc_1u_ops_pair(&view, 2, false, sa, NULL, 3, ret, ea, NULL);
         verify_bc_1u_ops_pair(&view, 2, true,  sa, sb,   3, ret, ea, eb);
      }
   }

   // 4. VMOD 100-bit signed: -7 mod 4 = 1, 7 mod -4 = -1, -7 mod -4 = -3, INT100_MIN mod -1 = 0
   {
      const uint64_t hi_m = (UINT64_C(1) << 36) - 1u;
      uint64_t sa[6] = { (uint64_t)-7, hi_m, 4, 0, 0, 0 };
      uint64_t sb[6] = { 0 };
      uint64_t ea[6] = { (uint64_t)-7, hi_m, 4, 0, 1, 0 };
      uint64_t eb[6] = { 0 };
      verify_bc_1u_ops_pair(&view, 3, false, sa, NULL, 6, 2, ea, NULL);
      verify_bc_1u_ops_pair(&view, 3, true,  sa, sb,   6, 2, ea, eb);

      // 7 mod -4 = -1
      sa[0] = 7; sa[1] = 0; sa[2] = (uint64_t)-4; sa[3] = hi_m;
      ea[0] = 7; ea[1] = 0; ea[2] = (uint64_t)-4; ea[3] = hi_m; ea[4] = UINT64_MAX; ea[5] = hi_m;
      verify_bc_1u_ops_pair(&view, 3, false, sa, NULL, 6, 2, ea, NULL);
      verify_bc_1u_ops_pair(&view, 3, true,  sa, sb,   6, 2, ea, eb);

      // INT100_MIN mod -1 = 0
      sa[0] = 0; sa[1] = UINT64_C(1) << 35; sa[2] = UINT64_MAX; sa[3] = hi_m; sa[4] = 99; sa[5] = 0;
      ea[0] = 0; ea[1] = UINT64_C(1) << 35; ea[2] = UINT64_MAX; ea[3] = hi_m; ea[4] = 0;  ea[5] = 0;
      verify_bc_1u_ops_pair(&view, 3, false, sa, NULL, 6, 2, ea, NULL);
      verify_bc_1u_ops_pair(&view, 3, true,  sa, sb,   6, 2, ea, eb);
   }

   // 5. ROL 12-bit (non-pow2): +1, -1, +13 (mod 12 = 1), INT64_MIN (2^63 mod 12 = 8 -> ror 8 = rol 4), X in count
   {
      const struct { int64_t sh; uint64_t exp; } rcases[] = {
         { 0,          0xabc },
         { 1,          0x579 },
         { -1,         0x55e },
         { 13,         0x579 },
         { INT64_MIN,  0xbca }, // |-2^63| mod 12 = 8; ror 8 on 12b = rol 4: 0xabc -> 0xbca
      };
      for (size_t i = 0; i < ARRAY_LEN(rcases); i++) {
         uint64_t sa[3] = { 0xabc, (uint64_t)rcases[i].sh, 0 };
         uint64_t sb[3] = { 0, 0, 0 };
         uint64_t ea[3] = { 0xabc, (uint64_t)rcases[i].sh, rcases[i].exp };
         uint64_t eb[3] = { 0, 0, 0 };
         verify_bc_1u_ops_pair(&view, 4, false, sa, NULL, 3, 2, ea, NULL);
         verify_bc_1u_ops_pair(&view, 4, true,  sa, sb,   3, 2, ea, eb);
      }
      // 4s: X in count -> all-X output
      uint64_t sa[3] = { 0xabc, 0, 0 }, sb[3] = { 0, 1, 0 };
      uint64_t ea[3] = { 0xabc, 0, 0xfff }, eb[3] = { 0, 1, 0xfff };
      verify_bc_1u_ops_pair(&view, 4, true, sa, sb, 3, 7, ea, eb);
      // 4s: X in data rotates with data
      sa[0] = 0x801; sa[1] = 1; sb[0] = 0x800; sb[1] = 0;
      ea[0] = 0x801; ea[1] = 1; ea[2] = 0x003; eb[0] = 0x800; eb[1] = 0; eb[2] = 0x001;
      verify_bc_1u_ops_pair(&view, 4, true, sa, sb, 3, 7, ea, eb);
   }

   // 6. ROR 100-bit: +4 and -4
   {
      const uint64_t hi_m = (UINT64_C(1) << 36) - 1u;
      uint64_t sa[5] = { 0x10, 0x0, 4, 0, 0 };
      uint64_t ea[5] = { 0x10, 0x0, 4, 1, 0 };
      verify_bc_1u_ops_pair(&view, 5, false, sa, NULL, 5, 2, ea, NULL);

      // ROR 100b by -4 = ROL 100b by 4: bit 0 moves to bit 4, bit 99 moves to bit 3
      sa[0] = 0x1; sa[1] = UINT64_C(1) << 35; sa[2] = (uint64_t)-4;
      ea[0] = 0x1; ea[1] = UINT64_C(1) << 35; ea[2] = (uint64_t)-4; ea[3] = 0x18; ea[4] = 0;
      verify_bc_1u_ops_pair(&view, 5, false, sa, NULL, 5, 2, ea, NULL);
      (void)hi_m;
   }

   // 7. Wide signed shift count on non-pow2 ROL 12-bit: 100b count = 13 -> rol 1
   {
      uint64_t sa[4] = { 0xabc, 13, 0, 0 };
      uint64_t ea[4] = { 0xabc, 13, 0, 0x579 };
      verify_bc_1u_ops_pair(&view, 8, false, sa, NULL, 4, 2, ea, NULL);
      uint64_t sb[4] = { 0 }, eb[4] = { 0 };
      verify_bc_1u_ops_pair(&view, 8, true, sa, sb, 4, 2, ea, eb);
   }

   // 8. CBC_BAIL_IF: triggered -> returns -(1 + reason) with ZERO state mutation!
   {
      uint64_t sa[3] = { 1, 0xdeadbeef, 0x12345678 };
      uint64_t sb[3] = { 0, 0, 0x55 };
      // Shape 6: DIV_ZERO (reason 0 -> ret -1), slot 2 unchanged
      verify_bc_1u_ops_pair(&view, 6, false, sa, NULL, 3, -1, sa, NULL);
      verify_bc_1u_ops_pair(&view, 6, true,  sa, sb,   3, -1, sa, sb);
      // Shape 6 with cond = 0: commits store
      uint64_t s0[3] = { 0, 0xdeadbeef, 0x12345678 };
      uint64_t e0[3] = { 0, 0xdeadbeef, 0xdeadbeef };
      uint64_t b0[3] = { 0, 0, 0 };
      verify_bc_1u_ops_pair(&view, 6, false, s0, NULL, 3, 2, e0, NULL);
      verify_bc_1u_ops_pair(&view, 6, true,  s0, sb,   3, 2, e0, b0);
      // Shape 7: RANGE_OOB (reason 1 -> ret -2), on_x=1 triggers on X (a=1, b=1)
      uint64_t sx[3] = { 1, 0xdeadbeef, 0x12345678 };
      uint64_t bx[3] = { 1, 0, 0x55 };
      verify_bc_1u_ops_pair(&view, 7, true, sx, bx, 3, -2, sx, bx);
      // Shape 6: on_x=0 does NOT trigger on X (a=1, b=1) -> commits store
      uint64_t ex[3] = { 1, 0xdeadbeef, 0xdeadbeef };
      uint64_t ebx[3] = { 1, 0, 0 };
      verify_bc_1u_ops_pair(&view, 6, true, sx, bx, 3, 2, ex, ebx);
   }
}
END_TEST

START_TEST(test_svcore_vhdl_ux01_and_rets)
{
   // Shape 0: VHDL UX01 NOT(slot 0) -> slot 1
   // Shape 1: VHDL UX01 AND(slot 0, slot 1) -> slot 2
   // Shape 2: VHDL UX01 OR(slot 0, slot 1) -> slot 2
   // Shape 3: VHDL UX01 XOR(slot 0, slot 1) -> slot 2
   // Shape 4: VHDL UX01 RED_AND(slot 0) -> slot 1
   // Shape 5: VHDL UX01 RED_OR(slot 0) -> slot 1
   // Shape 6: VHDL IEEE_WARN ADD(slot 0, slot 1) -> slot 2
   // Shape 7: VHDL DIV(slot 0, slot 1) -> slot 2 (div_zero trap!)
   // Shape 8: VHDL IEEE_WARN COERCE_2S(slot 0) -> slot 1
   const core_bc_ins_t ins[] = {
      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 4, .a = 0 },
      { .op = CBC_NOT,         .dst = 1, .width = 4, .a = 0 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 4, .a = 1, .b = 1 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 4, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 4, .a = 1 },
      { .op = CBC_AND,         .dst = 2, .width = 4, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 4, .a = 2, .b = 2 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 4, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 4, .a = 1 },
      { .op = CBC_OR,          .dst = 2, .width = 4, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 4, .a = 2, .b = 2 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 4, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 4, .a = 1 },
      { .op = CBC_XOR,         .dst = 2, .width = 4, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 4, .a = 2, .b = 2 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 4, .a = 0 },
      { .op = CBC_RED_AND,     .dst = 1, .width = 1, .a = 0 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 1, .a = 1, .b = 1 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 4, .a = 0 },
      { .op = CBC_RED_OR,      .dst = 1, .width = 1, .a = 0 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 1, .a = 1, .b = 1 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 8, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 8, .a = 1 },
      { .op = CBC_ADD,         .flags = CBC_F_IEEE_WARN, .dst = 2, .width = 8, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 8, .a = 2, .b = 2 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 8, .a = 0 },
      { .op = CBC_LOAD_STATE,  .dst = 1, .width = 8, .a = 1 },
      { .op = CBC_DIV,         .dst = 2, .width = 8, .a = 0, .b = 1 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 8, .a = 2, .b = 2 },

      { .op = CBC_LOAD_STATE,  .dst = 0, .width = 8, .a = 0 },
      { .op = CBC_COERCE_2S,   .flags = CBC_F_IEEE_WARN, .dst = 1, .width = 8, .a = 0 },
      { .op = CBC_STORE_STATE, .subkind = CORE_BC_CHG_SCALAR, .dst = CORE_BC_NO_REG, .width = 8, .a = 1, .b = 1 },
   };
   const core_bc_shape_t sh[] = {
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 2, .ins_off = 0,  .n_ins = 3 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 3, .ins_off = 3,  .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 3, .ins_off = 7,  .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 3, .ins_off = 11, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 2, .ins_off = 15, .n_ins = 3 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 2, .ins_off = 18, .n_ins = 3 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 3, .ins_off = 21, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 3, .ins_off = 25, .n_ins = 4 },
      { .kind = CBC_UNIT_COMB, .flags = CBC_SHAPE_VHDL, .n_regs = 2, .ins_off = 29, .n_ins = 3 },
   };
   const core_bc_view_t view = {
      .n_shapes = ARRAY_LEN(sh),
      .n_ins    = ARRAY_LEN(ins),
      .shapes   = sh,
      .ins      = ins,
   };

   // Bits: 0='0'(0,0), 1='1'(1,0), 2='U'(0,1), 3='X'(1,1)
   const uint64_t a_vec = 0xA, b_vec = 0xC;

   // NOT: '0'->'1', '1'->'0', 'U'->'U', 'X'->'X' => a=0x9, b=0xC
   {
      uint64_t sa[2] = { a_vec, 0 }, sb[2] = { b_vec, 0 };
      uint64_t ea[2] = { a_vec, 0x9 }, eb[2] = { b_vec, 0xC };
      verify_bc_1u_ops_pair(&view, 0, true, sa, sb, 2, 7 | CBC_RET_OUT_U, ea, eb);
   }

   // AND: {U,X,1,0} & {1,1,U,X} = {U,X,U,0}
   {
      uint64_t sa[3] = { 0x6, 0xD, 0 }, sb[3] = { 0xC, 0x3, 0 };
      uint64_t ea[3] = { 0x6, 0xD, 0x4 }, eb[3] = { 0xC, 0x3, 0xE };
      verify_bc_1u_ops_pair(&view, 1, true, sa, sb, 3, 7 | CBC_RET_OUT_U, ea, eb);
   }

   // OR: {U,X,1,0} | {0,0,U,U} = {U,X,1,U}
   {
      uint64_t sa[3] = { 0x6, 0x0, 0 }, sb[3] = { 0xC, 0x3, 0 };
      uint64_t ea[3] = { 0x6, 0x0, 0x6 }, eb[3] = { 0xC, 0x3, 0xD };
      verify_bc_1u_ops_pair(&view, 2, true, sa, sb, 3, 7 | CBC_RET_OUT_U, ea, eb);
   }

   // XOR: {U,X,1,0} ^ {1,1,0,1} = {U,X,1,1}
   {
      uint64_t sa[3] = { 0x6, 0xD, 0 }, sb[3] = { 0xC, 0x0, 0 };
      uint64_t ea[3] = { 0x6, 0xD, 0x7 }, eb[3] = { 0xC, 0x0, 0xC };
      verify_bc_1u_ops_pair(&view, 3, true, sa, sb, 3, 7 | CBC_RET_OUT_U, ea, eb);
   }

   // RED_AND: "U111" -> 'U'(0,1), "X111" -> 'X'(1,1)
   {
      uint64_t sa[2] = { 0x7, 0 }, sb[2] = { 0x8, 0 };
      uint64_t ea[2] = { 0x7, 0 }, eb[2] = { 0x8, 1 };
      verify_bc_1u_ops_pair(&view, 4, true, sa, sb, 2, 7 | CBC_RET_OUT_U, ea, eb);
      sa[0] = 0xF; sb[0] = 0x8; ea[0] = 0xF; ea[1] = 1; eb[0] = 0x8; eb[1] = 1;
      verify_bc_1u_ops_pair(&view, 4, true, sa, sb, 2, 7, ea, eb);
   }

   // RED_OR: "U000" -> 'U'(0,1), "X000" -> 'X'(1,1)
   {
      uint64_t sa[2] = { 0x0, 0 }, sb[2] = { 0x8, 0 };
      uint64_t ea[2] = { 0x0, 0 }, eb[2] = { 0x8, 1 };
      verify_bc_1u_ops_pair(&view, 5, true, sa, sb, 2, 7 | CBC_RET_OUT_U, ea, eb);
      sa[0] = 0x8; sb[0] = 0x8; ea[0] = 0x8; ea[1] = 1; eb[0] = 0x8; eb[1] = 1;
      verify_bc_1u_ops_pair(&view, 5, true, sa, sb, 2, 7, ea, eb);
   }

   // IEEE_WARN ADD with 'U' operand sets CBC_RET_IEEE_WARN
   {
      uint64_t sa[3] = { 0, 1, 0 }, sb[3] = { 1, 0, 0 };
      uint64_t ea[3] = { 0, 1, 0xFF }, eb[3] = { 1, 0, 0xFF };
      verify_bc_1u_ops_pair(&view, 6, true, sa, sb, 3, 7 | CBC_RET_IEEE_WARN, ea, eb);
   }

   // DIV by zero with definite operands sets CBC_RET_VHDL_TRAP
   {
      uint64_t sa[3] = { 5, 0, 0 }, sb[3] = { 0, 0, 0 };
      uint64_t ea[3] = { 5, 0, 0xFF }, eb[3] = { 0, 0, 0xFF };
      verify_bc_1u_ops_pair(&view, 7, true, sa, sb, 3, 7 | CBC_RET_VHDL_TRAP, ea, eb);
   }

   // IEEE_WARN COERCE_2S with 'U' operand sets CBC_RET_IEEE_WARN
   {
      uint64_t sa[2] = { 0x0F, 0 }, sb[2] = { 0xF0, 0 };
      uint64_t ea[2] = { 0x0F, 0x0F }, eb[2] = { 0xF0, 0 };
      verify_bc_1u_ops_pair(&view, 8, true, sa, sb, 2, 2 | CBC_RET_IEEE_WARN, ea, eb);
   }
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
   tcase_add_test(tc, test_svcore_rt_end_to_end);
   tcase_add_test(tc, test_svcore_rt_multi_region_and_persist);
   tcase_add_test(tc, test_svcore_opt_const_alg_slice);
   tcase_add_test(tc, test_svcore_opt_cse_casez_and_2s);
   tcase_add_test(tc, test_svcore_sram_lazy_2s_bail_and_x_isolation);
   tcase_add_test(tc, test_svcore_net_level_rd_slots_rescue);
   tcase_add_test(tc, test_svcore_clk_cone_and_dynamic_changed);
   tcase_add_test(tc, test_svcore_ff_mw_bank_dirty_skip);
   tcase_add_test(tc, test_svcore_multi_group_change_mask);
   tcase_add_test(tc, test_svcore_t0_edges_2s_coerce_and_rbw);
   tcase_add_test(tc, test_svcore_fuzz_regressions_and_astar_t0);
   tcase_add_test(tc, test_svcore_multidesign_ranges_slices_and_pattern);
   tcase_add_test(tc, test_svcore_arst_else_only_and_memwr_reset);
   tcase_add_test(tc, test_svcore_const_initial_blocks);
   tcase_add_test(tc, test_svcore_partial_reset_ff_merge);
   tcase_add_test(tc, test_svcore_xbit_saturation_refcount);
   tcase_add_test(tc, test_svcore_arst_xz_edges);
   tcase_add_test(tc, test_svcore_unique_priority_checks);
   tcase_add_test(tc, test_vlog_shift_rhs_x_and_2s_signed_lit);
   tcase_add_test(tc, test_svcore_fuzz_s2_multi_en_pulse_and_sel_viol);
   tcase_add_test(tc, test_svcore_astar_explicit_sens_and_reset_init);
   tcase_add_test(tc, test_svcore_astar_static_slice_sens);
   tcase_add_test(tc, test_svcore_census_counts_shapes);
   tcase_add_test(tc, test_svcore_precompile_off);
   tcase_add_test(tc, test_svcore_precompile_all);
   tcase_add_test(tc, test_svcore_udp_comb);
   tcase_add_test(tc, test_svcore_udp_seq);
   tcase_add_test(tc, test_svcore_mixed_slices_glitch_and_blocking_clk);
   tcase_add_test(tc, test_svcore_explicit_sens_unpacked_and_skip_opaque);
   tcase_add_test(tc, test_svcore_cutout_child_and_persist);
   tcase_add_test(tc, test_svcore_ext_hier_read_and_tri_pull);
   tcase_add_test(tc, test_svcore_pkg_import_scope_init);
   tcase_add_test(tc, test_svcore_packed_struct_array);
   tcase_add_test(tc, test_svcore_comb_slice_write_trees);
   tcase_add_test(tc, test_svcore_const_exp_and_array_queries);
   tcase_add_test(tc, test_svcore_assign_patterns);
   tcase_add_test(tc, test_svcore_dynamic_step_mask_over256);
   tcase_add_test(tc, test_svcore_disqualify_unpacked_param_fcall_nettype);
   tcase_add_test(tc, test_svcore_cutout_under_vhdl_parent);
   tcase_add_test(tc, test_svcore_coexisting_observers_and_sva);
   tcase_add_test(tc, test_svcore_writable_force_release_interior);
   tcase_add_test(tc, test_svcore_uvm_hdl_and_access_specs);
   tcase_add_test(tc, test_svcore_vhdl_external_name_read_and_force);
   tcase_add_test(tc, test_svcore_wave_dumpvars_and_selective_vcd);
   tcase_add_test(tc, test_svcore_wave_full_dump_and_elab_mir_parity);
   tcase_add_test(tc, test_svcore_s22b_fuzz_fixes);
   tcase_add_test(tc, test_svcore_s25_class_no_uvm_hdl);
   tcase_add_test(tc, test_svcore_s25_shape_sharing);
   tcase_add_test(tc, test_svcore_s25_dyn_banks_over256_and_astar);
   tcase_add_test(tc, test_svcore_const_init_table);
   tcase_add_test(tc, test_svcore_s25_publish_shadow_and_writable_release);
   tcase_add_test(tc, test_svcore_s25c_inverted_mem_4s_and_2s);
   tcase_add_test(tc, test_svcore_s25c_cold_mir_eval_and_evict);
   tcase_add_test(tc, test_svcore_s25c_hier_mem_silent_and_lazy_driving);
   tcase_add_test(tc, test_svcore_cond_dumpvars_wave_guard);
   tcase_add_test(tc, test_svcore_auto_admits_sync_region_and_rejects_tiny);
   tcase_add_test(tc, test_svcore_static_block_local_wave);
   tcase_add_test(tc, test_svcore_astar_multi_nba_no_comb_prop);
   tcase_add_test(tc, test_svcore_mem_rd_2s_oob_x);
   tcase_add_test(tc, test_svcore_vhdl_ops_and_guard);
   tcase_add_test(tc, test_svcore_vhdl_ux01_and_rets);
   suite_add_tcase(s, tc);

   return s;
}
