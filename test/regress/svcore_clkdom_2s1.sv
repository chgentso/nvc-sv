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
// Tests multi-clock primary/derived domains, async resets, --2state=all,
// lazy 4-state X-bailout, and SVCORE-MT (--threads=4) equivalence.

module dut (
   input  logic        clk_a,
   input  logic        clk_b,
   input  logic        clk_c,
   input  logic        rst_an,
   input  logic        rst_bn,
   input  logic        en_div,
   input  logic [15:0] din,
   output logic [15:0] qa,
   output logic [15:0] qb,
   output logic [15:0] qc,
   output logic [15:0] qd
);
   logic [15:0] a_reg, b_reg, c_reg, d_reg;
   logic [15:0] comb_a, comb_b;
   logic        div_clk;

   assign comb_a = (din ^ a_reg) + 16'h0013;
   assign comb_b = (comb_a + b_reg) ^ {b_reg[7:0], b_reg[15:8]};

   // Primary clock A + primary async reset A
   always_ff @(posedge clk_a or negedge rst_an) begin
      if (!rst_an) begin
         a_reg   <= 16'h0;
         div_clk <= 1'b0;
      end else begin
         a_reg <= comb_a;
         if (en_div)
            div_clk <= ~div_clk;
      end
   end

   // Primary clock B (negedge) + primary async reset B
   always_ff @(negedge clk_b or negedge rst_bn) begin
      if (!rst_bn)
         b_reg <= 16'h0001;
      else
         b_reg <= comb_b;
   end

   // Primary clock C (posedge) + primary async reset A
   always_ff @(posedge clk_c or negedge rst_an) begin
      if (!rst_an)
         c_reg <= 16'h0002;
      else
         c_reg <= c_reg ^ a_reg ^ b_reg;
   end

   // Derived clock driven by FF inside same region
   always_ff @(posedge div_clk or negedge rst_an) begin
      if (!rst_an)
         d_reg <= 16'h0004;
      else
         d_reg <= d_reg + c_reg + din;
   end

   assign qa = a_reg;
   assign qb = b_reg;
   assign qc = c_reg;
   assign qd = d_reg;
endmodule

module svcore_clkdom_2s1;
   logic        clk_a, clk_b, clk_c;
   logic        rst_an, rst_bn, en_div;
   logic [15:0] din;
   logic [15:0] qa, qb, qc, qd;
   int          i;

   dut u_dut (
      .clk_a(clk_a), .clk_b(clk_b), .clk_c(clk_c),
      .rst_an(rst_an), .rst_bn(rst_bn), .en_div(en_div),
      .din(din), .qa(qa), .qb(qb), .qc(qc), .qd(qd)
   );

   initial begin
      clk_a  = 0; clk_b  = 0; clk_c  = 0;
      rst_an = 0; rst_bn = 0; en_div = 1;
      din    = 16'h0000;
      #5;
      rst_an = 1; rst_bn = 1;

      for (i = 0; i < 40; i++) begin
         din = i * 16'h0107 + 16'h0005;
         // Pulse only one clock at a time on some iterations to exercise
         // dirty-input primary clock filtering.
         if ((i % 3) == 0) begin
            clk_a = 1; #2; clk_a = 0; #2;
         end else if ((i % 3) == 1) begin
            clk_b = 1; #2; clk_b = 0; #2;
         end else begin
            clk_c = 1; #2; clk_c = 0; #2;
         end
      end

      $display("PRE_RST %04h %04h %04h %04h", qa, qb, qc, qd);

      // Assert only rst_bn (leave rst_an deasserted)
      rst_bn = 0; #2; rst_bn = 1; #2;
      $display("AFTER_RSTB %04h %04h %04h %04h", qa, qb, qc, qd);

      // Assert only rst_an
      rst_an = 0; #2; rst_an = 1; #2;
      $display("AFTER_RSTA %04h %04h %04h %04h", qa, qb, qc, qd);

      // Drive X into din in 4-state mode to exercise lazy _4s bailout
      din = 16'h00xx;
      clk_a = 1; #2; clk_a = 0; #2;
      clk_b = 1; #2; clk_b = 0; #2;
      $display("AFTER_X %04h %04h %04h %04h", qa, qb, qc, qd);

      // Recover from X via async reset and resume clean 2-state operation
      rst_an = 0; rst_bn = 0; din = 16'h000a; #2;
      rst_an = 1; rst_bn = 1; #2;
      clk_a = 1; #2; clk_a = 0; #2;
      $display("RECOVER %04h %04h %04h %04h", qa, qb, qc, qd);
      $display("DONE");
      $finish;
   end
endmodule
