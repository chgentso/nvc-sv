// Signal visibility plan (--access-report): which signals --access=auto
// keeps visible and why, with the access options and the run options
// that imply visibility (see vis_access1.sh)

`timescale 1ns/1ns

interface vis_access1_if;
   logic [3:0] data;
endinterface

module vis_access1_leaf (input logic clk, input logic [7:0] a,
                     output logic [7:0] q, inout wire io);
   logic [7:0] t1, t2;
   assign t1 = a + 8'd1;
   always_comb t2 = t1 ^ 8'h0f;
   always_ff @(posedge clk) q <= t2;
endmodule

module vis_access1_mid (input logic clk, input logic [7:0] a,
                    output logic [7:0] y);
   logic [7:0] w;
   wire        io0, io1;
   vis_access1_leaf u0 (.clk, .a(a), .q(w), .io(io0));
   vis_access1_leaf u1 (.clk, .a(w), .q(y), .io(io1));
   for (genvar i = 0; i < 2; i++) begin : g
      logic [7:0] gw;
      assign gw = w + i;
   end
endmodule

module vis_access1 (input logic [1:0] sel, output logic [7:0] out);
   logic       clk = 0;
   logic [7:0] din = 0, dout, forced, comb;
   logic [7:0] mem [0:3];
   tri         bus;
   wire        md;
   real        r;
   vis_access1_if  bif ();

   vis_access1_mid dut (.clk, .a(din), .y(dout));

   assign forced = dout;
   assign comb = dout + 1;
   assign out = comb;
   assign md = sel[0];
   assign md = sel[1];
   assign bif.data = dout[3:0];

   always #5 clk = ~clk;

   task show;
      $display("dout=%0d", dout);
   endtask

   initial begin
      $readmemh("vis_access1.hex", mem);
      #20 $display("u1.t1=%0d", dut.u1.t1);
      force forced = 8'h55;
      #10 release forced;
      din = 3;
      #40 show;
      $finish;
   end
endmodule

module vis_access1_dv;
   logic a = 0, b;
   assign b = ~a;
   initial $dumpvars;
endmodule
