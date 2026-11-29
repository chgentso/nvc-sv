// Ports of instances run by svsim below a parent run by svsim: an output
// left unconnected has no reader and is not published; an output
// connected through an expression, to a slice of a wider net, or read by
// hierarchical name stays current (see svsim_unconn1.sh)

`timescale 1ns/1ns

module svsim_unconn1_leaf (input logic clk, input logic [7:0] a,
                           output logic [7:0] q, output logic [7:0] dbg,
                           output logic [7:0] y, output logic [3:0] n);
   logic [7:0] t;
   assign t = a + 8'd1;
   assign dbg = t ^ 8'h55;
   assign y = ~t;
   assign n = t[7:4] + t[3:0];
   always_ff @(posedge clk) q <= t;
endmodule

module svsim_unconn1_mid (input logic clk, input logic [7:0] a,
                          output logic [7:0] q2, output logic [7:0] hl,
                          output logic [7:0] w);
   logic [7:0] q1;
   logic [3:0] lo, hi;
   // dbg and n unconnected; y through a concatenation
   svsim_unconn1_leaf u0 (.clk, .a(a), .q(q1), .dbg(), .y({hi, lo}), .n());
   // Everything but q unconnected, n onto a slice of w
   svsim_unconn1_leaf u1 (.clk, .a(q1), .q(q2), .dbg(), .y(), .n(w[5:2]));
   assign hl = {lo, hi};
   assign {w[7:6], w[1:0]} = 4'b1001;
endmodule

module svsim_unconn1;
   logic clk = 0;
   logic [7:0] a = 0, q2, hl, w;
   svsim_unconn1_mid m (.clk, .a, .q2, .hl, .w);
   always #5 clk = ~clk;
   initial begin
      repeat (6) begin
         @(negedge clk);
         a = a + 3;
         $display("%t q2=%0d hl=%h w=%h dbg=%h", $time, q2, hl, w, m.u1.dbg);
      end
      $finish;
   end
endmodule
