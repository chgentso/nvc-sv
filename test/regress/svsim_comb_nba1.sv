primitive comb_nba_udp_dff (q, clk, d, clr);
   output reg q;
   input clk, d, clr;
   initial q = 1'b1;
   table
      // clk  d  clr : q : q+
         ?    ?   1  : ? : 0 ;
         ?    ?  (10): ? : - ;
        (01)  0   0  : ? : 0 ;
        (01)  1   0  : ? : 1 ;
        (1?)  ?   0  : ? : - ;
         ?   (??) 0  : ? : - ;
   endtable
endprimitive

module comb_nba_dut (
   input  logic       clk,
   input  logic       clr,
   input  logic       d,
   input  logic       a,
   input  logic [3:0] din,
   output logic       q_dly,
   output logic       b_out,
   output logic       c_out,
   output logic       ff_sample,
   output logic [3:0] sum_dly,
   output logic [3:0] xor_dly
);
   wire q_tmp;
   comb_nba_udp_dff u_dff (q_tmp, clk, d, clr);

   reg q_tmp_dly;
   always @(q_tmp)
      q_tmp_dly <= q_tmp;
   assign q_dly = q_tmp_dly;

   // Active-vs-NBA ordering + chaining
   reg b_reg, c_reg;
   always @(a)
      b_reg <= a;
   always @(b_reg)
      c_reg <= ~b_reg;

   assign b_out = b_reg;
   assign c_out = c_reg;

   // FF sampling b_reg on same clock edge as a changes: must see OLD b_reg
   reg ff_r;
   always @(posedge clk)
      ff_r <= b_reg;
   assign ff_sample = ff_r;

   // Multi-statement comb always with local temp + multiple NBAs
   reg [3:0] s_r, x_r;
   always @(din) begin
      logic [3:0] t;
      t = din + 4'd1;
      s_r <= t;
      x_r <= t ^ 4'hA;
   end
   assign sum_dly = s_r;
   assign xor_dly = x_r;
endmodule

module svsim_comb_nba1;
   logic       clk, clr, d, a;
   logic [3:0] din;
   logic       q_dly, b_out, c_out, ff_sample;
   logic [3:0] sum_dly, xor_dly;

   comb_nba_dut u_dut (
      .clk(clk), .clr(clr), .d(d), .a(a), .din(din),
      .q_dly(q_dly), .b_out(b_out), .c_out(c_out),
      .ff_sample(ff_sample), .sum_dly(sum_dly), .xor_dly(xor_dly)
   );

   initial begin
      clk = 0; clr = 0; d = 0; a = 0; din = 4'd0;
      #1 $display("t1: q_dly=%b b=%b c=%b ff=%b sum=%h xor=%h",
                  q_dly, b_out, c_out, ff_sample, sum_dly, xor_dly);

      // Simultaneous posedge clk and a=1: ff_sample must see old b=0, b becomes 1
      clk = 1; a = 1; din = 4'd5;
      #1 $display("t2: q_dly=%b b=%b c=%b ff=%b sum=%h xor=%h",
                  q_dly, b_out, c_out, ff_sample, sum_dly, xor_dly);

      clk = 0; d = 1;
      #1 $display("t3: q_dly=%b b=%b c=%b ff=%b sum=%h xor=%h",
                  q_dly, b_out, c_out, ff_sample, sum_dly, xor_dly);

      // Simultaneous posedge clk and a=0: ff_sample must see old b=1, b becomes 0
      clk = 1; a = 0; din = 4'd12;
      #1 $display("t4: q_dly=%b b=%b c=%b ff=%b sum=%h xor=%h",
                  q_dly, b_out, c_out, ff_sample, sum_dly, xor_dly);

      // Async clear on UDP -> q_tmp=0 -> q_dly=0
      clk = 0; clr = 1;
      #1 $display("t5: q_dly=%b b=%b c=%b ff=%b sum=%h xor=%h",
                  q_dly, b_out, c_out, ff_sample, sum_dly, xor_dly);

      clr = 0; d = 1; clk = 1;
      #1 $display("t6: q_dly=%b b=%b c=%b ff=%b sum=%h xor=%h",
                  q_dly, b_out, c_out, ff_sample, sum_dly, xor_dly);
      $finish;
   end
endmodule
