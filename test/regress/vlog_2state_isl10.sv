// --2state=islands: the processes of a module whose outputs feed the input
// ports of a child instance are two-state in every engine, also when the
// run reads the elaborated design from the library
module v2i10_ch (input logic clk, input logic [3:0] i0,
                 output logic [3:0] o0);
  logic [3:0] r;
  always_ff @(posedge clk) r <= i0;
  assign o0 = r;
endmodule

module v2i10_m (input logic clk, input logic [3:0] i0,
                output logic [3:0] o0, output logic [3:0] o1,
                output logic [3:0] o2, output logic [3:0] o3);
  logic [3:0] u;      // Never written: 0
  logic [3:0] s, t, v;
  always_comb s = u + 1;
  assign t = 4'bxxxx ^ i0;
  v2i10_ch c0 (.clk(clk), .i0(s), .o0(o0));
  v2i10_ch c1 (.clk(clk), .i0(t), .o0(o1));
  for (genvar k = 0; k < 1; k++) begin : g
    logic [3:0] w;
    always_ff @(posedge clk) w <= 4'bx1x0;
    v2i10_ch c2 (.clk(clk), .i0(w), .o0(o2));
  end
  assign v = s;
  assign o3 = v;
endmodule

module vlog_2state_isl10;
  logic clk = 0;
  logic [3:0] i0 = 4'b1010;
  wire [3:0] o0, o1, o2, o3;
  v2i10_m m (.clk(clk), .i0(i0), .o0(o0), .o1(o1), .o2(o2), .o3(o3));
  initial begin
    #1 clk = 1;
    #1 clk = 0;
    #1 clk = 1;
    #1 $display("o0=%b o1=%b o2=%b o3=%b", o0, o1, o2, o3);
    if (o0 !== 4'b0001 || o1 !== 4'b1010 || o2 !== 4'b0100
        || o3 !== 4'b0001)
      $display("FAILED");
    else
      $display("PASSED");
    $finish;
  end
endmodule
