// Clock copies that only flip-flops and other copies look at (quiet
// copies that share the storage of their source, svsim_build_edge_fwd):
// a force of one of them in the middle of the run turns edge forwarding
// off (svsim_edge_fwd_off), after which every copy has storage and edge
// groups of its own, the source only its own groups

module svsim_fwdoff1_icg(input clk_in, input en, output clk_out,
                         output en_out);
   assign clk_out = clk_in;
   assign en_out = en;
endmodule

module svsim_fwdoff1_reg(input clk, input [7:0] d, output reg [7:0] q = 0);
   always @(posedge clk) q <= d;
endmodule

module svsim_fwdoff1;
   reg clk = 0, en = 0;
   reg [7:0] d = 8'h01;
   wire g1, g2, g3, e1, e2, e3;
   wire [7:0] q1, q2, q3, s;

   svsim_fwdoff1_icg u1(.clk_in(clk), .en(en), .clk_out(g1), .en_out(e1));
   svsim_fwdoff1_icg u2(.clk_in(g1), .en(e1), .clk_out(g2), .en_out(e2));
   svsim_fwdoff1_icg u3(.clk_in(g2), .en(e2), .clk_out(g3), .en_out(e3));
   svsim_fwdoff1_reg r1(.clk(g1), .d(d), .q(q1));
   svsim_fwdoff1_reg r2(.clk(g3), .d(q1 + {7'b0, e3}), .q(q2));
   svsim_fwdoff1_reg r3(.clk(g2), .d(q2 ^ q1), .q(q3));

   assign s = q1 ^ q3;   // A cone: the copies connect inside svsim

   always #5 clk = ~clk;

   integer i;
   initial begin
      for (i = 0; i < 30; i = i + 1) begin
         @(negedge clk);
         d = d * 8'd3 + 8'd1;
         if (i % 5 == 2)
            en = ~en;
         $display("%0t d=%h q1=%h q2=%h q3=%h s=%h", $time, d, q1, q2, q3, s);
         if (i == 6)
            force u2.clk_out = 1'b0;
         if (i == 10)
            release u2.clk_out;
         if (i == 14) begin
            #7 force u1.clk_out = 1'b1;
         end
         if (i == 18) begin
            #6 release u1.clk_out;
         end
      end
      $finish;
   end
endmodule
