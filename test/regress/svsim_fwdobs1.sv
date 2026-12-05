// Clock copies that only flip-flops and other copies look at (quiet
// copies that share the storage of their source, svsim_build_edge_fwd):
// the test bench reads one of them by a hierarchical name, which attaches
// an observer when its process first runs.  That copy alone stops being
// quiet (svsim_fwdq_unquiet): it takes back storage and edge groups of its
// own, its own quiet copies share its storage, and the others stay quiet

module svsim_fwdobs1_buf(input clk_in, input en, output clk_out,
                         output en_out);
   assign clk_out = clk_in;
   assign en_out = en;
endmodule

module svsim_fwdobs1_reg(input clk, input [7:0] d, output reg [7:0] q = 0);
   always @(posedge clk) q <= d;
endmodule

module svsim_fwdobs1_dut(input clk, input en, input [7:0] d,
                         output [7:0] s);
   wire g1, g2, g3, g4, e1, e2, e3, e4;
   wire [7:0] q1, q2, q3, q4;

   svsim_fwdobs1_buf u1(.clk_in(clk), .en(en), .clk_out(g1), .en_out(e1));
   svsim_fwdobs1_buf u2(.clk_in(g1), .en(e1), .clk_out(g2), .en_out(e2));
   svsim_fwdobs1_buf u3(.clk_in(g2), .en(e2), .clk_out(g3), .en_out(e3));
   svsim_fwdobs1_buf u4(.clk_in(g1), .en(e1), .clk_out(g4), .en_out(e4));
   svsim_fwdobs1_reg r1(.clk(g1), .d(d), .q(q1));
   svsim_fwdobs1_reg r2(.clk(g3), .d(q1 + {7'b0, e3}), .q(q2));
   svsim_fwdobs1_reg r3(.clk(g2), .d(q2 ^ q1), .q(q3));
   svsim_fwdobs1_reg r4(.clk(g4), .d(q3 - {7'b0, e4}), .q(q4));

   assign s = q1 ^ q3 ^ q4;   // A cone: the copies connect inside svsim
endmodule

module svsim_fwdobs1;
   reg clk = 0, en = 0;
   reg [7:0] d = 8'h01;
   wire [7:0] s;
   integer i, n2 = 0, n3 = 0;

   svsim_fwdobs1_dut dut(.clk(clk), .en(en), .d(d), .s(s));

   always #5 clk = ~clk;

   initial begin
      #47;
      // Observers attach to the copies here, in the middle of the run
      forever begin
         @(posedge dut.u2.clk_out);
         n2 = n2 + 1;
         if (dut.u3.clk_out !== 1'b1)
            $display("%0t u3.clk_out=%b", $time, dut.u3.clk_out);
         n3 = n3 + dut.g3;
      end
   end

   initial begin
      for (i = 0; i < 30; i = i + 1) begin
         @(negedge clk);
         d = d * 8'd3 + 8'd1;
         if (i % 5 == 2)
            en = ~en;
         $display("%0t d=%h s=%h q2=%h n2=%0d n3=%0d", $time, d, s,
                  dut.q2, n2, n3);
      end
      $finish;
   end
endmodule
