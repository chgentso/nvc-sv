// A z bit read by a variable bit or part select stays z (IEEE 1800-2017
// 11.5.1); only out of range bits are x
module leafcell(output o, output [1:0] p, input wclk, we, d, input [4:0] a);
  reg [31:0] mem = 32'h5;
  assign o = mem[a];
  assign p = mem[a+:2];
  always @(posedge wclk) if (we === 1'b1) mem[a] <= #0.1 d;
endmodule

module vlog_zsel1;
  reg clk = 0, we = 0, d;
  reg [4:0] a;
  wire o;
  wire [1:0] p;
  reg [31:0] r;
  reg [3:0] zr = 4'bz1zx;
  leafcell c(o, p, clk, we, d, a);
  initial begin
    a = 3; d = 1'bz; we = 1;
    #1 clk = 1;
    #1 $display("o=%b p=%b", o, p);
    clk = 0; a = 0;
    #1 $display("o=%b p=%b", o, p);
    a = 3;
    #1 $display("o=%b p=%b", o, p);
    a = 2;
    #1 $display("o=%b p=%b", o, p);
    a = 31; d = 1'bx;
    #1 clk = 1;
    #1 $display("o=%b p=%b", o, p);
    // Constant out of range part select: z stays z, outside bits are x
    $display("q=%b", zr[4:2]);
    $finish;
  end
endmodule
