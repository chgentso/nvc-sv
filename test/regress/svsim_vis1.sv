// Nets that --access=auto hides get no kernel signal (see svsim_vis1.sh):
// values and reports per time step are those of --rtl-islands=off

`timescale 1ns/1ns

module svsim_vis1_leaf (input logic clk, rst, input logic [7:0] a,
                        output logic [7:0] q, output logic [7:0] dbg);
   logic [7:0] t1, t2, acc;
   wire  [7:0] w;
   wire  [3:0] und;            // Never driven: z
   logic [3:0] dead_r;
   logic [1:0] sel;
   assign t1 = a + 8'd1;
   assign w = t1 ^ 8'h5a;
   always_comb t2 = w + {4'd0, sel, 2'd0};
   always_comb
      casez (w[1:0])           // Reads w before its first value at time 0
        2'b1?:   sel = 2'd1;
        2'b?1:   sel = 2'd2;
        default: sel = 2'd3;
      endcase
   always_ff @(posedge clk or posedge rst)
      if (rst) acc <= 8'd0;
      else     acc <= acc + t2;
   always_ff @(posedge clk) q <= acc ^ {7'd0, und === 4'bzzzz};
   // Dead: feeds only a register and an output nobody connects
   always_ff @(posedge clk) dead_r <= dead_r + t1[3:0];
   assign dbg = {dead_r, dead_r} + t2;
endmodule

module svsim_vis1_mid (input logic clk, rst, input logic [7:0] a,
                       output logic [7:0] y);
   logic [7:0] w0, f;
   svsim_vis1_leaf u0 (.clk, .rst, .a(a), .q(w0), .dbg());
   svsim_vis1_leaf u1 (.clk, .rst, .a(f), .q(y), .dbg());
   assign f = w0 + 8'd3;     // Forced by the testbench: visible
endmodule

module svsim_vis1;
   logic clk = 0, rst = 1;
   logic [7:0] a = 0, y;
   svsim_vis1_mid dut (.clk, .rst, .a, .y);
   always #5 clk = ~clk;
   always @(negedge clk)
      $display("%0t y=%h t2=%h", $time, y, dut.u1.t2);
   initial begin
      #32 rst = 0;
      repeat (4) @(negedge clk) a = a + 7;
      force dut.f = 8'h44;
      #40 $finish;
   end
endmodule
