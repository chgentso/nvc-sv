// Modules that differ only in packed data parameters (never used in types,
// dimensions, generate constructs, conditions, delays, or port connections)
// share a single compiled body across instances while preserving exact
// per-instance values in svsim, islands, and kernel execution.

module svsim_ps_lut4 #(parameter [15:0] INIT = 16'h0000)
  (output o, input [3:0] a);
  reg [15:0] init_r = INIT;
  reg o_r;
  assign o = o_r;

  always @(a)
    if (^a === 1'b0 || ^a === 1'b1)
      o_r = init_r[a];
    else if (~|init_r || &init_r)
      o_r = init_r[0];
    else
      o_r = 1'bx;
endmodule

module svsim_ps_ff #(parameter [0:0] INIT = 1'b0,
                     parameter [0:0] NEG_CLK = 1'b0)
  (output q, input clk, input rst, input d);
  reg q_r = INIT;
  assign q = q_r;

  generate
    if (NEG_CLK == 1'b0) begin : g_pos
      always @(posedge clk)
        if (rst) q_r <= INIT;
        else     q_r <= d;
    end
    else begin : g_neg
      always @(negedge clk)
        if (rst) q_r <= INIT;
        else     q_r <= d;
    end
  endgenerate
endmodule

module svsim_paramshare1;
  reg clk = 0;
  reg rst = 1;
  reg [3:0] a = 4'h0;
  wire o0, o1, o2, o3;
  wire q0, q1, q2, q3;
  integer i;

  // Four distinct INIT values (including default) -> one shared body
  svsim_ps_lut4                u_def (o0, a);
  svsim_ps_lut4 #(16'h6996)    u_xor (o1, a);
  svsim_ps_lut4 #(16'hffff)    u_one (o2, a);
  svsim_ps_lut4 #(16'h8000)    u_and (o3, a);

  // Two structural NEG_CLK variants x two INIT values -> two shared bodies
  svsim_ps_ff #(.INIT(1'b0), .NEG_CLK(1'b0)) f0 (q0, clk, rst, o1);
  svsim_ps_ff #(.INIT(1'b1), .NEG_CLK(1'b0)) f1 (q1, clk, rst, o1);
  svsim_ps_ff #(.INIT(1'b0), .NEG_CLK(1'b1)) f2 (q2, clk, rst, o3);
  svsim_ps_ff #(.INIT(1'b1), .NEG_CLK(1'b1)) f3 (q3, clk, rst, o3);

  localparam [15:0] CHECK_XOR = u_xor.INIT;
  localparam [15:0] CHECK_DEF = u_def.INIT;

  always #5 clk = ~clk;

  initial begin
    $display("params xor=%h def=%h", CHECK_XOR, CHECK_DEF);
    #8;
    $display("%0t rst=%b q=%b%b%b%b", $time, rst, q0, q1, q2, q3);
    #4 rst = 0;
    for (i = 0; i < 16; i = i + 1) begin
      a = i[3:0];
      #10;
      $display("%0t a=%h o=%b%b%b%b q=%b%b%b%b",
               $time, a, o0, o1, o2, o3, q0, q1, q2, q3);
    end
    a = 4'b10x1;
    #10;
    $display("%0t a=%b o=%b%b%b%b q=%b%b%b%b",
             $time, a, o0, o1, o2, o3, q0, q1, q2, q3);
    $finish;
  end
endmodule
