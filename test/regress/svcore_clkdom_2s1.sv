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
   input  logic [1:0]  clk_bus,
   input  logic        clk_b,
   input  logic [1:0]  rst_bus_n,
   input  logic        en_div,
   input  logic [15:0] din,
   output logic [15:0] qa,
   output logic [15:0] qb,
   output logic [15:0] qc,
   output logic [15:0] qd,
   output logic [15:0] qe
);
   logic [15:0] a_reg, b_reg, c_reg, d_reg;
   logic [15:0] comb_a, comb_b;
   logic        div_clk;

   assign comb_a = (din ^ a_reg) + 16'h0013;
   assign comb_b = (comb_a + b_reg) ^ {b_reg[7:0], b_reg[15:8]};

   // Primary clock A (clk_bus[0]) + primary async reset A (rst_bus_n[0])
   always_ff @(posedge clk_bus[0] or negedge rst_bus_n[0]) begin
      if (!rst_bus_n[0]) begin
         a_reg   <= 16'h0;
         div_clk <= 1'b0;
      end else begin
         a_reg <= comb_a;
         if (en_div)
            div_clk <= ~div_clk;
      end
   end

   // Primary clock B (negedge) + primary async reset B (rst_bus_n[1])
   always_ff @(negedge clk_b or negedge rst_bus_n[1]) begin
      if (!rst_bus_n[1])
         b_reg <= 16'h0001;
      else
         b_reg <= comb_b;
   end

   // Primary clock C (posedge clk_bus[1]) + primary async reset A (rst_bus_n[0])
   always_ff @(posedge clk_bus[1] or negedge rst_bus_n[0]) begin
      if (!rst_bus_n[0])
         c_reg <= 16'h0002;
      else
         c_reg <= c_reg ^ a_reg ^ b_reg;
   end

   // Derived clock driven by FF inside same region
   always_ff @(posedge div_clk or negedge rst_bus_n[0]) begin
      if (!rst_bus_n[0])
         d_reg <= 16'h0004;
      else
         d_reg <= d_reg + c_reg + din;
   end

   // Generate array of independent derived clock domains, clocked FF stages,
   // and comb slices (B >= 16) so SVCORE-MT genuinely activates and exercises
   // concurrent lazy _4s handle resolution and smap-shared bailouts.
   localparam int NST = 16;
   logic [15:0]    st_r [NST];
   logic [15:0]    st_c [NST];
   genvar g;
   generate
      for (g = 0; g < NST; g++) begin : gen_st
         localparam logic [15:0] K = 16'h0101 * (g + 1);
         logic gen_div_clk;
         assign st_c[g] = ((din ^ st_r[g]) + K) ^ {st_r[g][11:0], st_r[g][15:12]};
         if ((g % 3) == 0) begin : dom_a
            always_ff @(posedge clk_bus[0] or negedge rst_bus_n[0]) begin
               if (!rst_bus_n[0])
                  gen_div_clk <= 1'b0;
               else if (en_div)
                  gen_div_clk <= ~gen_div_clk;
            end
            always_ff @(posedge gen_div_clk or negedge rst_bus_n[0]) begin
               if (!rst_bus_n[0])
                  st_r[g] <= K;
               else
                  st_r[g] <= st_c[g] ^ a_reg;
            end
         end else if ((g % 3) == 1) begin : dom_b
            always_ff @(negedge clk_b or negedge rst_bus_n[1]) begin
               if (!rst_bus_n[1])
                  gen_div_clk <= 1'b0;
               else if (en_div)
                  gen_div_clk <= ~gen_div_clk;
            end
            always_ff @(posedge gen_div_clk or negedge rst_bus_n[1]) begin
               if (!rst_bus_n[1])
                  st_r[g] <= K;
               else
                  st_r[g] <= st_c[g] ^ b_reg;
            end
         end else begin : dom_c
            always_ff @(posedge clk_bus[1] or negedge rst_bus_n[0]) begin
               if (!rst_bus_n[0])
                  gen_div_clk <= 1'b0;
               else if (en_div)
                  gen_div_clk <= ~gen_div_clk;
            end
            always_ff @(posedge gen_div_clk or negedge rst_bus_n[0]) begin
               if (!rst_bus_n[0])
                  st_r[g] <= K;
               else
                  st_r[g] <= st_c[g] ^ c_reg;
            end
         end
      end
   endgenerate

   always_comb begin
      qe = 16'h0;
      for (int k = 0; k < NST; k++)
         qe ^= st_r[k];
   end

   assign qa = a_reg;
   assign qb = b_reg;
   assign qc = c_reg;
   assign qd = d_reg;
endmodule

module svcore_clkdom_2s1;
   logic [1:0]  clk_bus;
   logic        clk_b;
   logic [1:0]  rst_bus_n;
   logic        en_div;
   logic [15:0] din;
   logic [15:0] qa, qb, qc, qd, qe;
   int          i;

   dut u_dut (
      .clk_bus(clk_bus), .clk_b(clk_b),
      .rst_bus_n(rst_bus_n), .en_div(en_div),
      .din(din), .qa(qa), .qb(qb), .qc(qc), .qd(qd), .qe(qe)
   );

   initial begin
      clk_bus   = 2'b00; clk_b = 0;
      rst_bus_n = 2'b00; en_div = 1;
      din       = 16'h0000;
      #5;
      rst_bus_n = 2'b11;

      for (i = 0; i < 40; i++) begin
         din = i * 16'h0107 + 16'h0005;
         // Pulse only one clock at a time on some iterations to exercise
         // dirty-input primary clock filtering.
         if ((i % 3) == 0) begin
            clk_bus[0] = 1; #2; clk_bus[0] = 0; #2;
         end else if ((i % 3) == 1) begin
            clk_b = 1; #2; clk_b = 0; #2;
         end else begin
            clk_bus[1] = 1; #2; clk_bus[1] = 0; #2;
         end
      end

      $display("PRE_RST %04h %04h %04h %04h %04h", qa, qb, qc, qd, qe);

      // Assert only rst_bus_n[1] (leave rst_bus_n[0] deasserted)
      rst_bus_n[1] = 0; #2; rst_bus_n[1] = 1; #2;
      $display("AFTER_RSTB %04h %04h %04h %04h %04h", qa, qb, qc, qd, qe);

      // Assert only rst_bus_n[0]
      rst_bus_n[0] = 0; #2; rst_bus_n[0] = 1; #2;
      $display("AFTER_RSTA %04h %04h %04h %04h %04h", qa, qb, qc, qd, qe);

      // Drive X into din in 4-state mode to exercise lazy _4s bailout
      din = 16'h00xx;
      clk_bus[0] = 1; #2; clk_bus[0] = 0; #2;
      clk_b = 1; #2; clk_b = 0; #2;
      clk_bus[1] = 1; #2; clk_bus[1] = 0; #2;
      $display("AFTER_X %04h %04h %04h %04h %04h", qa, qb, qc, qd, qe);

      // Recover from X via async reset and resume clean 2-state operation
      rst_bus_n = 2'b00; din = 16'h000a; #2;
      rst_bus_n = 2'b11; #2;
      clk_bus[0] = 1; #2; clk_bus[0] = 0; #2;
      $display("RECOVER %04h %04h %04h %04h %04h", qa, qb, qc, qd, qe);
      $display("DONE");
      $finish;
   end
endmodule
