module vlog_island_gen_cmp1_dut #(
   parameter [63:0] MODE = "OFF",
   parameter [63:0] BIG = 64'd0,
   parameter [127:0] HUGE = 128'd0,
   parameter signed [3:0] NEG = 4'sd0,
   parameter [3:0] ONE = 4'd1
) (
   input clk,
   input d_in,
   output [3:0] q_out,
   output [3:0] k_out
);
   wire w_mode = d_in;
   wire w_big  = d_in;
   wire w_huge = d_in;
   wire w_mix  = d_in;

   reg r0 = 0, r1 = 0, r2 = 0, r3 = 0;

   genvar g;
   generate
      for (g = 0; g < 1; g = g + 1) begin : g_loop
         if ((g == 0) && (MODE == "ON")) begin : g_mode_on
            assign #1 k_out[g] = w_mode;
         end else begin : g_mode_off
            assign k_out[g] = 1'b0;
         end

         if ((g == 0) && (BIG > 64'd0)) begin : g_big_gt
            assign #1 k_out[g + 1] = w_big;
         end else begin : g_big_le
            assign k_out[g + 1] = 1'b0;
         end

         if ((g == 0) && (HUGE == 64'h7fff_ffff_ffff_ffff)) begin : g_huge_eq
            assign k_out[g + 2] = 1'b0;
         end else begin : g_huge_ne
            assign #1 k_out[g + 2] = w_huge;
         end

         if ((g == 0) && (NEG < ONE)) begin : g_mix_lt
            assign k_out[g + 3] = 1'b0;
         end else begin : g_mix_ge
            assign #1 k_out[g + 3] = w_mix;
         end
      end
   endgenerate

   always @(posedge clk) begin
      r0 <= ~d_in;
      r1 <= ~d_in;
      r2 <= ~d_in;
      r3 <= ~d_in;
   end

   assign q_out = {r3, r2, r1, r0};
endmodule

module vlog_island_gen_cmp1;
   reg clk = 0;
   reg d_in = 1;
   wire [3:0] q, k;

   vlog_island_gen_cmp1_dut #(
      .MODE(64'h4f4e),
      .BIG(64'h8000_0000_0000_0000),
      .HUGE(128'h1_0000_0000_0000_0000),
      .NEG(-4'sd1),
      .ONE(4'd1)
   ) dut(.clk(clk), .d_in(d_in), .q_out(q), .k_out(k));

   initial begin
      #2;
      if (k !== 4'b1111) $fatal(1, "k expected 1111 got %b", k);
      clk = 1; #1; clk = 0;
      if (q !== 4'b0000) $fatal(1, "q expected 0000 got %b", q);
      d_in = 0; #2;
      if (k !== 4'b0000) $fatal(1, "k2 expected 0000 got %b", k);
      $display("PASSED");
      $finish;
   end
endmodule
