// --2state=all: every value is two-state, also a net a kernel process reads
// and an unknown literal a continuous assignment drives
module vlog_2state_all1;
  reg clk = 0;
  reg sel = 0;
  reg [7:0] a = 8'h5a;
  wire [7:0] w1 = sel ? a : 8'bx;
  wire [7:0] w2;
  assign w2 = sel ? a : 8'bx;
  wire u;                       // Undriven
  wire y = u & 1'b1;
  wire [7:0] s = w2 + 8'd1;
  reg [7:0] r;
  always @(posedge clk) r <= a;
  initial begin
    #1 $display("w1=%b w2=%b y=%b s=%b r=%b", w1, w2, y, s, r);
    $finish;
  end
endmodule
