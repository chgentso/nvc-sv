// Small netlist-shaped leaf cells for the vlog_nl* regression tests.
// Written for these tests: table lookups with an INIT parameter copied
// into a variable that is never written again, flops whose output is a
// continuous assignment with a constant delay, a global reset read
// through a hierarchical reference into a port-less top module, and
// X/Z pessimism with === guards.

`timescale 1ns/1ps

// Port-less global reset module, elaborated as a second top
module nl_gsr;
  wire GSR;
  reg  gsr_r;
  assign (strong1, weak0) GSR = gsr_r;
  initial begin
    gsr_r = 1'b1;
    #25 gsr_r = 1'b0;
  end
endmodule

`celldefine
module nl_lut2 #(parameter [3:0] INIT = 4'h0) (output O, input I0, I1);
  reg [3:0] init_r = INIT;
  reg o_r;
  assign O = o_r;
  always @(I0 or I1)
    if ((I0 ^ I1) === 1'b0 || (I0 ^ I1) === 1'b1)
      o_r = init_r[{I1, I0}];
    else if (~(|init_r) || &init_r)
      o_r = init_r[0];
    else if ((I0 === 1'b0 || I0 === 1'b1) && init_r[{1'b0, I0}] === init_r[{1'b1, I0}])
      o_r = init_r[{1'b0, I0}];
    else if ((I1 === 1'b0 || I1 === 1'b1) && init_r[{I1, 1'b0}] === init_r[{I1, 1'b1}])
      o_r = init_r[{I1, 1'b0}];
    else
      o_r = 1'bx;
endmodule
`endcelldefine

`celldefine
module nl_lut4 #(parameter [15:0] INIT = 16'h0000) (output O, input I0, I1, I2, I3);
  reg [15:0] init_r = INIT;
  reg o_r;
  assign O = o_r;

  // Select between two table halves with an unknown select: equal
  // values pass through, different values give X
  function [7:0] half8(input [15:0] d, input s);
    integer i;
    begin
      for (i = 0; i < 8; i = i + 1)
        if (s === 1'b0)
          half8[i] = d[2*i];
        else if (s === 1'b1)
          half8[i] = d[2*i+1];
        else if (d[2*i] === d[2*i+1])
          half8[i] = d[2*i];
        else
          half8[i] = 1'bx;
    end
  endfunction

  function [3:0] half4(input [7:0] d, input s);
    reg [15:0] t;
    begin
      t = {8'h00, d};
      half4 = half8(t, s);
    end
  endfunction

  function [1:0] half2(input [3:0] d, input s);
    reg [15:0] t;
    begin
      t = {12'h000, d};
      half2 = half8(t, s);
    end
  endfunction

  function half1(input [1:0] d, input s);
    reg [15:0] t;
    begin
      t = {14'h0000, d};
      half1 = half8(t, s);
    end
  endfunction

  always @(I0 or I1 or I2 or I3)
    if ((I0 ^ I1 ^ I2 ^ I3) === 1'b0 || (I0 ^ I1 ^ I2 ^ I3) === 1'b1)
      o_r = init_r[{I3, I2, I1, I0}];
    else if (~(|init_r) || &init_r)
      o_r = init_r[0];
    else
      o_r = half1(half2(half4(half8(init_r, I0), I1), I2), I3);
endmodule
`endcelldefine

`celldefine
module nl_dff_rce #(parameter [0:0] INIT = 1'b0,
                    parameter [0:0] IS_C_INV = 1'b0,
                    parameter [0:0] IS_D_INV = 1'b0,
                    parameter [0:0] IS_R_INV = 1'b0)
  (output Q, input C, CE, D, R);
  reg [0:0] d_inv_r = IS_D_INV;
  reg [0:0] r_inv_r = IS_R_INV;
  reg q_r;
  tri0 gsr = nl_gsr.GSR;

  assign #0.1 Q = q_r;

  always @(gsr)
    if (gsr)
      assign q_r = INIT;
    else
      deassign q_r;

  generate
    if (IS_C_INV == 1'b0) begin : g_pos
      always @(posedge C)
        if (((R ^ r_inv_r) && (R !== 1'bz)) || (R === 1'bx && q_r == 1'b0))
          q_r <= 1'b0;
        else if (CE || (CE === 1'bz) || ((CE === 1'bx) && (q_r == (D ^ d_inv_r))))
          q_r <= D ^ d_inv_r;
    end
    else begin : g_neg
      always @(negedge C)
        if (((R ^ r_inv_r) && (R !== 1'bz)) || (R === 1'bx && q_r == 1'b0))
          q_r <= 1'b0;
        else if (CE || (CE === 1'bz) || ((CE === 1'bx) && (q_r == (D ^ d_inv_r))))
          q_r <= D ^ d_inv_r;
    end
  endgenerate
endmodule
`endcelldefine

`celldefine
module nl_dff_sce #(parameter [0:0] INIT = 1'b1) (output Q, input C, CE, D, S);
  reg q_r;
  tri0 gsr = nl_gsr.GSR;

  assign #0.1 Q = q_r;

  always @(gsr)
    if (gsr)
      assign q_r = INIT;
    else
      deassign q_r;

  always @(posedge C)
    if ((S && (S !== 1'bz)) || (S === 1'bx && q_r == 1'b1))
      q_r <= 1'b1;
    else if (CE || (CE === 1'bz) || ((CE === 1'bx) && (q_r == D)))
      q_r <= D;
endmodule
`endcelldefine

`celldefine
module nl_carry4 (output [3:0] CO, output [3:0] O,
                  input CI, input [3:0] DI, input [3:0] S);
  tri0 gsr = nl_gsr.GSR;
  wire [3:0] ci = {CO[2:0], CI};
  assign O = S ^ ci;
  assign CO[0] = S[0] ? ci[0] : DI[0];
  assign CO[1] = S[1] ? ci[1] : DI[1];
  assign CO[2] = S[2] ? ci[2] : DI[2];
  assign CO[3] = S[3] ? ci[3] : DI[3];
endmodule
`endcelldefine

`celldefine
module nl_ram64 #(parameter [63:0] INIT = 64'h0) (output O, input WCLK, WE, D, input [5:0] A);
  reg [63:0] mem = INIT;
  assign O = mem[A];
  always @(posedge WCLK)
    if (WE === 1'b1)
      mem[A] <= #0.1 D;
endmodule
`endcelldefine

// Quad-port 64x1 RAM: three read ports and one read/write port, contents
// set by an initial block, writes through an inverted-clock option and a
// write enable that treats z as 1
`celldefine
module nl_ram64q #(parameter [63:0] INIT_A = 64'h0, INIT_B = 64'h0,
                   INIT_C = 64'h0, INIT_D = 64'h0,
                   parameter [0:0] IS_WCLK_INV = 1'b0)
  (output OA, OB, OC, OD, input [5:0] AA, AB, AC, AD,
   input DA, DB, DC, DD, input WCLK, WE);
  reg [63:0] mem_a, mem_b, mem_c, mem_d;
  wire wclk_in = WCLK ^ IS_WCLK_INV;
  wire we_in = (WE === 1'bz) || WE;
  initial begin
    mem_a = INIT_A;
    mem_b = INIT_B;
    mem_c = INIT_C;
    mem_d = INIT_D;
  end
  always @(posedge wclk_in)
    if (we_in) begin
      mem_a[AD] <= #0.1 DA;
      mem_b[AD] <= #0.1 DB;
      mem_c[AD] <= #0.1 DC;
      mem_d[AD] <= #0.1 DD;
    end
  assign OA = mem_a[AA];
  assign OB = mem_b[AB];
  assign OC = mem_c[AC];
  assign OD = mem_d[AD];
endmodule
`endcelldefine
