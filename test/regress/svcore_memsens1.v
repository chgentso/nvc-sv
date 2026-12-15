`timescale 1ns/1ns
// An always @* that reads a memory word with a constant index is woken by
// a write to the memory, also when the write address is a variable and the
// memory is the only sensitivity (core engine left the block unfired).
module svcore_memsens1_dut(input clk, input [33:0] ia, input [7:0] d);
  reg [15:0] mem [0:7];
  reg [15:0] mem2 [0:7];
  reg [15:0] s0, s1, s2, s3;
  reg [15:0] t1;
  always @(posedge clk) begin
    mem[ia[4:2]] <= 16'h0;
    mem2[ia[4:2]] <= {d, d};
  end
  always @* s0 = mem[0];
  always @* s1 = mem2[0] ^ t1;
  always @* s2 = mem2[ia[1:0]];
  always @* s3 = mem2[3] + mem[0];
  always @* t1 = {d, 8'h1};
  always @(negedge clk) $display("%0t %b %b %b %b", $time, s0, s1, s2, s3);
endmodule

module svcore_memsens1;
  reg clk = 0;
  wire [33:0] ia;
  reg [33:0] ir = 0;
  reg [7:0] d = 8'h5a;
  assign ia = ir;
  svcore_memsens1_dut u0(clk, ia, d);
  always #5 clk = ~clk;
  initial begin
    #12 ir = 34'h0c; d = 8'h33;
    #10 ir = 34'h1;
    #10 ir = 34'h0;
    #20 $finish;
  end
endmodule
