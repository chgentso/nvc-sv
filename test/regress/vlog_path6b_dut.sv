`timescale 1ns/1ns
`timescale 1ns/1ps

module fz_gsr;
  wire GSR;
  reg gsr_r;
  assign (strong1, weak0) GSR = gsr_r;
  initial begin
    gsr_r = 1'b1;
    #(27) gsr_r = 1'b0;
  end
endmodule

module fz_lut2 #(parameter [3:0] init = 4'h0) (output o, input i0, i1);
  reg [3:0] init_r = init;
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    if ((i0 ^ i1) === 1'b0 || (i0 ^ i1) === 1'b1)
      o_r = init_r[{i1, i0}];
    else if (~(|init_r) || &init_r)
      o_r = init_r[0];
    else if ((i0 === 1'b0 || i0 === 1'b1)
             && init_r[{1'b0, i0}] === init_r[{1'b1, i0}])
      o_r = init_r[{1'b0, i0}];
    else if ((i1 === 1'b0 || i1 === 1'b1)
             && init_r[{i1, 1'b0}] === init_r[{i1, 1'b1}])
      o_r = init_r[{i1, 1'b0}];
    else
      o_r = 1'bx;
endmodule

module fz_lut4 #(parameter [15:0] init = 16'h0000)
  (output o, input i0, i1, i2, i3);
  reg [15:0] init_r = init;
  reg o_r;
  assign o = o_r;

  function mux4;
    input [3:0] d;
    input [1:0] s;
    begin
      if ((s[1] ^ s[0]) === 1'b1 || (s[1] ^ s[0]) === 1'b0)
        mux4 = d[s];
      else if (~(|d) || &d)
        mux4 = d[0];
      else if ((s[0] === 1'b1 || s[0] === 1'b0)
               && d[{1'b0, s[0]}] === d[{1'b1, s[0]}])
        mux4 = d[{1'b0, s[0]}];
      else if ((s[1] === 1'b1 || s[1] === 1'b0)
               && d[{s[1], 1'b0}] === d[{s[1], 1'b1}])
        mux4 = d[{s[1], 1'b0}];
      else
        mux4 = 1'bx;
    end
  endfunction

  always @(i0 or i1 or i2 or i3)
    if ((i0 ^ i1 ^ i2 ^ i3) === 1'b0 || (i0 ^ i1 ^ i2 ^ i3) === 1'b1)
      o_r = init_r[{i3, i2, i1, i0}];
    else if (~(|init_r) || &init_r)
      o_r = init_r[0];
    else
      o_r = mux4({mux4(init_r[15:12], {i1, i0}),
                  mux4(init_r[11:8], {i1, i0}),
                  mux4(init_r[7:4], {i1, i0}),
                  mux4(init_r[3:0], {i1, i0})}, {i3, i2});
endmodule

module fz_dff #(parameter [0:0] init = 1'b0,
                parameter [0:0] is_c_inv = 1'b0,
                parameter [0:0] is_d_inv = 1'b0,
                parameter integer dq = 100)
  (output q, input c, ce, d, r);
  reg [0:0] d_inv_r = is_d_inv;
  reg q_r;
  tri0 gsr = fz_gsr.GSR;

  assign #(dq * 0.001) q = q_r;

  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;

  generate
    if (is_c_inv == 1'b0) begin : g_pos
      always @(posedge c)
        if ((r && (r !== 1'bz)) || (r === 1'bx && q_r == 1'b0))
          q_r <= 1'b0;
        else if (ce || (ce === 1'bz)
                 || ((ce === 1'bx) && (q_r == (d ^ d_inv_r))))
          q_r <= d ^ d_inv_r;
    end
    else begin : g_neg
      always @(negedge c)
        if ((r && (r !== 1'bz)) || (r === 1'bx && q_r == 1'b0))
          q_r <= 1'b0;
        else if (ce || (ce === 1'bz)
                 || ((ce === 1'bx) && (q_r == (d ^ d_inv_r))))
          q_r <= d ^ d_inv_r;
    end
  endgenerate
endmodule

module fz_dffs #(parameter [0:0] init = 1'b1) (output q, input c, ce, d, s);
  reg q_r;
  tri0 gsr = fz_gsr.GSR;

  assign #0.1 q = q_r;

  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;

  always @(posedge c)
    if ((s && (s !== 1'bz)) || (s === 1'bx && q_r == 1'b1))
      q_r <= 1'b1;
    else if (ce || (ce === 1'bz) || ((ce === 1'bx) && (q_r == d)))
      q_r <= d;
endmodule

module fz_carry4 (output [3:0] co, output [3:0] o,
                  input ci, input [3:0] di, input [3:0] s);
  tri0 gsr = fz_gsr.GSR;
  wire [3:0] cy = {co[2:0], ci};
  assign o = s ^ cy;
  assign co[0] = s[0] ? cy[0] : di[0];
  assign co[1] = s[1] ? cy[1] : di[1];
  assign co[2] = s[2] ? cy[2] : di[2];
  assign co[3] = s[3] ? cy[3] : di[3];
endmodule

module fz_bufd #(parameter integer d = 1000) (output o, input i);
  assign #(d * 0.001) o = i;
endmodule

module fz_invd (output o, input i);
  assign #(1.5, 2.5) o = ~i;
endmodule

module fz_ram32 #(parameter [31:0] init = 32'h0)
  (output o, input wclk, we, d, input [4:0] a);
  reg [31:0] mem = init;
  assign o = mem[a];
  always @(posedge wclk)
    if (we === 1'b1)
      mem[a] <= #0.1 d;
endmodule
// Module paths (IEEE 1800-2017 30.4): parallel, full, state dependent with
// ifnone, edge sensitive
module fz_lut2p #(parameter [3:0] init = 4'h0) (output o, input i0, i1);
  reg [3:0] init_r = init;
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    if ((i0 ^ i1) === 1'b0 || (i0 ^ i1) === 1'b1)
      o_r = init_r[{i1, i0}];
    else
      o_r = 1'bx;
  specify
    if (i1) (i0 => o) = (0.05, 0.1);
    ifnone (i0 => o) = (0.2, 0.15);
    (i1 *> o) = 0.1;
  endspecify
endmodule

module fz_lut4p #(parameter [15:0] init = 16'h0000)
  (output o, input i0, i1, i2, i3);
  reg [15:0] init_r = init;
  reg o_r;
  assign o = o_r;
  always @(i0 or i1 or i2 or i3)
    if ((i0 ^ i1 ^ i2 ^ i3) === 1'b0 || (i0 ^ i1 ^ i2 ^ i3) === 1'b1)
      o_r = init_r[{i3, i2, i1, i0}];
    else
      o_r = 1'bx;
  specify
    (i0 => o) = (0.1, 0.05);
    (i1, i2 *> o) = (0.15, 0.2, 0.1);
    if (i0 == i1) (i3 => o) = 0.05;
    ifnone (i3 => o) = 0.2;
  endspecify
endmodule

module fz_dffp #(parameter [0:0] init = 1'b0) (output q, input c, ce, d, r);
  reg q_r;
  tri0 gsr = fz_gsr.GSR;
  assign #0.05 q = q_r;
  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;
  always @(posedge c)
    if (r && (r !== 1'bz))
      q_r <= 1'b0;
    else if (ce || (ce === 1'bz))
      q_r <= d;
  specify
    (posedge c => (q : d)) = (0.3, 0.2);
  endspecify
endmodule

`timescale 1ns/1ns





















module m0 (
  input logic clk,
  input logic rst,
  input logic in0,
  input logic in1,
  output logic out0,
  output logic out1,
  output logic out2,
  output logic out3);
  wire q1;
  wire q3;
  wire q5;
  wire l7;
  wire l9;
  wire [3:0] cd11;
  wire [3:0] cs12;
  wire [3:0] co13;
  wire [3:0] cx14;
  wire cb16;
  wire cb17;
  wire cb18;
  wire cb19;
  wire cb20;
  wire cb21;
  wire cb22;
  wire cb23;
  wire [3:0] cd24;
  wire [3:0] cs25;
  wire [3:0] co26;
  wire [3:0] cx27;
  wire cb29;
  wire cb30;
  wire cb31;
  wire cb32;
  wire cb33;
  wire cb34;
  wire cb35;
  wire cb36;
  wire l37;
  wire q39;
  wire l41;
  wire l43;
  wire l45;
  wire q47;
  wire l49;
  wire q51;
  wire b53;
  wire l55;
  wire l57;
  wire l59;
  wire l61;
  wire l63;
  wire l65;
  wire q67;
  wire q69;
  wire l71;
  wire l73;
  wire l75;
  wire l77;
  wire q79;
  wire l81;
  wire [4:0] ra83;
  wire rm84;
  wire l86;
  wire l88;
  wire q90;
  wire l92;
  wire l94;
  wire q96;
  wire [3:0] cd98;
  wire [3:0] cs99;
  wire [3:0] co100;
  wire [3:0] cx101;
  wire cb103;
  wire cb104;
  wire cb105;
  wire cb106;
  wire cb107;
  wire cb108;
  wire cb109;
  wire cb110;
  wire l111;
  wire [4:0] ra113;
  wire rm114;
  wire l116;
  wire q118;
  wire l120;
  wire l122;
  wire l124;
  wire l126;
  wire q128;
  wire q130;
  wire q132;
  fz_dffp #(.init(0)) u2_dffp (
      .q(q1),
      .c(clk),
      .ce(in0),
      .d(rst),
      .r(rst));
  fz_dffp #(.init(0)) u4_dffp (
      .q(q3),
      .c(clk),
      .ce(in0),
      .d(in0),
      .r(rst));
  fz_dffs #(.init(0)) u6_dffs (
      .q(q5),
      .c(clk),
      .ce(in0),
      .d(in1),
      .s(rst));
  fz_lut2 #(.init(11)) u8_lut2 (
      .o(l7),
      .i0(q1),
      .i1(in0));
  fz_lut2p #(.init(3)) u10_lut2p (
      .o(l9),
      .i0(in1),
      .i1(q3));
  assign cd11 = {in0, l9, q1, in0};
  assign cs12 = {in1, l7, l9, rst};
  fz_carry4 u15_carry4 (
      .co(co13),
      .o(cx14),
      .ci(q5),
      .di(cd11),
      .s(cs12));
  assign cb16 = co13[0];
  assign cb17 = cx14[0];
  assign cb18 = co13[1];
  assign cb19 = cx14[1];
  assign cb20 = co13[2];
  assign cb21 = cx14[2];
  assign cb22 = co13[3];
  assign cb23 = cx14[3];
  assign cd24 = {cb23, cb18, cb21, cb18};
  assign cs25 = {q3, cb20, cb19, cb23};
  fz_carry4 u28_carry4 (
      .co(co26),
      .o(cx27),
      .ci(q5),
      .di(cd24),
      .s(cs25));
  assign cb29 = co26[0];
  assign cb30 = cx27[0];
  assign cb31 = co26[1];
  assign cb32 = cx27[1];
  assign cb33 = co26[2];
  assign cb34 = cx27[2];
  assign cb35 = co26[3];
  assign cb36 = cx27[3];
  fz_lut2p #(.init(6)) u38_lut2p (
      .o(l37),
      .i0(cb32),
      .i1(cb31));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(1), .dq(500)) u40_dff (
      .q(q39),
      .c(clk),
      .ce(in0),
      .d(l37),
      .r(rst));
  fz_lut4p #(.init(1517)) u42_lut4p (
      .o(l41),
      .i0(q1),
      .i1(cb19),
      .i2(cb36),
      .i3(cb31));
  fz_lut4p #(.init(4362)) u44_lut4p (
      .o(l43),
      .i0(l41),
      .i1(cb20),
      .i2(cb36),
      .i3(cb30));
  fz_lut4p #(.init(52505)) u46_lut4p (
      .o(l45),
      .i0(cb19),
      .i1(cb20),
      .i2(cb30),
      .i3(l41));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(0), .dq(100)) u48_dff (
      .q(q47),
      .c(clk),
      .ce(in0),
      .d(q5),
      .r(rst));
  fz_lut4 #(.init(21800)) u50_lut4 (
      .o(l49),
      .i0(rst),
      .i1(in1),
      .i2(cb19),
      .i3(cb36));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(1), .dq(100)) u52_dff (
      .q(q51),
      .c(clk),
      .ce(in0),
      .d(q1),
      .r(rst));
  fz_bufd #(.d(1000)) u54_bufd (
      .o(b53),
      .i(q47));
  fz_lut4 #(.init(14385)) u56_lut4 (
      .o(l55),
      .i0(cb21),
      .i1(l43),
      .i2(q39),
      .i3(l43));
  fz_lut4p #(.init(33612)) u58_lut4p (
      .o(l57),
      .i0(cb29),
      .i1(cb36),
      .i2(cb33),
      .i3(cb31));
  fz_lut4p #(.init(10795)) u60_lut4p (
      .o(l59),
      .i0(l37),
      .i1(cb36),
      .i2(l43),
      .i3(rst));
  fz_lut2p #(.init(7)) u62_lut2p (
      .o(l61),
      .i0(cb34),
      .i1(l7));
  fz_lut2p #(.init(8)) u64_lut2p (
      .o(l63),
      .i0(q39),
      .i1(in0));
  fz_lut2p #(.init(7)) u66_lut2p (
      .o(l65),
      .i0(b53),
      .i1(l43));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(1), .dq(500)) u68_dff (
      .q(q67),
      .c(clk),
      .ce(in0),
      .d(l43),
      .r(rst));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(2500)) u70_dff (
      .q(q69),
      .c(clk),
      .ce(in0),
      .d(cb34),
      .r(rst));
  fz_lut4p #(.init(26217)) u72_lut4p (
      .o(l71),
      .i0(cb17),
      .i1(q67),
      .i2(l45),
      .i3(q47));
  fz_lut4p #(.init(28943)) u74_lut4p (
      .o(l73),
      .i0(b53),
      .i1(l71),
      .i2(l41),
      .i3(cb16));
  fz_lut2 #(.init(4)) u76_lut2 (
      .o(l75),
      .i0(cb21),
      .i1(q47));
  fz_lut2p #(.init(13)) u78_lut2p (
      .o(l77),
      .i0(l45),
      .i1(cb31));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(500)) u80_dff (
      .q(q79),
      .c(clk),
      .ce(cb32),
      .d(l59),
      .r(rst));
  fz_lut2p #(.init(4)) u82_lut2p (
      .o(l81),
      .i0(l73),
      .i1(l43));
  assign ra83 = {cb20, cb30, l63, l43, l41};
  fz_ram32 #(.init(2058100668)) u85_ram32 (
      .o(rm84),
      .wclk(clk),
      .we(cb34),
      .d(cb23),
      .a(ra83));
  fz_lut2p #(.init(2)) u87_lut2p (
      .o(l86),
      .i0(l41),
      .i1(cb30));
  fz_lut2p #(.init(8)) u89_lut2p (
      .o(l88),
      .i0(cb18),
      .i1(l57));
  fz_dffp #(.init(1)) u91_dffp (
      .q(q90),
      .c(clk),
      .ce(in0),
      .d(cb23),
      .r(rst));
  fz_lut2 #(.init(10)) u93_lut2 (
      .o(l92),
      .i0(cb21),
      .i1(rm84));
  fz_lut2 #(.init(10)) u95_lut2 (
      .o(l94),
      .i0(cb19),
      .i1(cb32));
  fz_dffp #(.init(1)) u97_dffp (
      .q(q96),
      .c(clk),
      .ce(l57),
      .d(q79),
      .r(rst));
  assign cd98 = {q67, cb18, l86, q51};
  assign cs99 = {cb16, cb35, l92, cb16};
  fz_carry4 u102_carry4 (
      .co(co100),
      .o(cx101),
      .ci(cb35),
      .di(cd98),
      .s(cs99));
  assign cb103 = co100[0];
  assign cb104 = cx101[0];
  assign cb105 = co100[1];
  assign cb106 = cx101[1];
  assign cb107 = co100[2];
  assign cb108 = cx101[2];
  assign cb109 = co100[3];
  assign cb110 = cx101[3];
  fz_lut4p #(.init(35438)) u112_lut4p (
      .o(l111),
      .i0(l88),
      .i1(cb23),
      .i2(rst),
      .i3(cb105));
  assign ra113 = {rst, b53, l43, q90, q90};
  fz_ram32 #(.init(1103674776)) u115_ram32 (
      .o(rm114),
      .wclk(clk),
      .we(l9),
      .d(cb35),
      .a(ra113));
  fz_lut2p #(.init(12)) u117_lut2p (
      .o(l116),
      .i0(cb20),
      .i1(q39));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(0), .dq(500)) u119_dff (
      .q(q118),
      .c(clk),
      .ce(in0),
      .d(cb31),
      .r(rst));
  fz_lut4p #(.init(45771)) u121_lut4p (
      .o(l120),
      .i0(l77),
      .i1(rst),
      .i2(l77),
      .i3(l73));
  fz_lut4 #(.init(51611)) u123_lut4 (
      .o(l122),
      .i0(l65),
      .i1(cb108),
      .i2(q5),
      .i3(rm114));
  fz_lut4p #(.init(60927)) u125_lut4p (
      .o(l124),
      .i0(cb33),
      .i1(cb20),
      .i2(cb20),
      .i3(cb109));
  fz_lut2p #(.init(10)) u127_lut2p (
      .o(l126),
      .i0(l37),
      .i1(cb105));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(0), .dq(100)) u129_dff (
      .q(q128),
      .c(clk),
      .ce(in0),
      .d(q118),
      .r(rst));
  fz_dffp #(.init(0)) u131_dffp (
      .q(q130),
      .c(clk),
      .ce(in0),
      .d(l120),
      .r(rst));
  fz_dffp #(.init(0)) u133_dffp (
      .q(q132),
      .c(clk),
      .ce(in0),
      .d(cb106),
      .r(rst));
  assign out0 = l59;
  always @(out0) $display("FZ M %0d m0.out0 %b", $time, out0);
  assign out1 = cb109;
  always @(out1) $display("FZ M %0d m0.out1 %b", $time, out1);
  assign out2 = cb23;
  always @(out2) $display("FZ M %0d m0.out2 %b", $time, out2);
  assign out3 = q47;
  always @(out3) $display("FZ M %0d m0.out3 %b", $time, out3);
endmodule
