`timescale 1ns/1ns
`timescale 1ns/1ps

module fz_gsr;
  wire GSR;
  reg gsr_r;
  assign (strong1, weak0) GSR = gsr_r;
  initial begin
    gsr_r = 1'b1;
    #(7) gsr_r = 1'b0;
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
  wire q7;
  wire l9;
  wire l11;
  wire q13;
  wire b15;
  wire l17;
  wire l19;
  wire [3:0] cd21;
  wire [3:0] cs22;
  wire [3:0] co23;
  wire [3:0] cx24;
  wire cb26;
  wire cb27;
  wire cb28;
  wire cb29;
  wire cb30;
  wire cb31;
  wire cb32;
  wire cb33;
  wire q34;
  wire q36;
  wire [4:0] ra38;
  wire rm39;
  wire l41;
  wire q43;
  wire q45;
  wire l47;
  wire l49;
  wire l51;
  wire q53;
  wire l55;
  wire q57;
  wire l59;
  wire b61;
  wire l63;
  wire q65;
  wire b67;
  wire l69;
  wire l71;
  wire [4:0] ra73;
  wire rm74;
  wire q76;
  wire q78;
  wire l80;
  wire l82;
  wire q84;
  wire q86;
  wire l88;
  wire l90;
  wire l92;
  wire l94;
  wire l96;
  wire q98;
  wire l100;
  wire q102;
  wire q104;
  wire q106;
  wire l108;
  wire b110;
  wire q112;
  wire l114;
  wire q116;
  wire l118;
  wire b120;
  wire l122;
  wire q124;
  wire l126;
  wire l128;
  wire q130;
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(1000)) u2_dff (
      .q(q1),
      .c(clk),
      .ce(in0),
      .d(rst),
      .r(rst));
  fz_dffp #(.init(1)) u4_dffp (
      .q(q3),
      .c(clk),
      .ce(in0),
      .d(in0),
      .r(rst));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(1), .dq(500)) u6_dff (
      .q(q5),
      .c(clk),
      .ce(in0),
      .d(rst),
      .r(rst));
  fz_dffp #(.init(1)) u8_dffp (
      .q(q7),
      .c(clk),
      .ce(in0),
      .d(rst),
      .r(rst));
  fz_lut2 #(.init(10)) u10_lut2 (
      .o(l9),
      .i0(rst),
      .i1(q1));
  fz_lut2p #(.init(8)) u12_lut2p (
      .o(l11),
      .i0(q1),
      .i1(rst));
  fz_dffp #(.init(0)) u14_dffp (
      .q(q13),
      .c(clk),
      .ce(in0),
      .d(l9),
      .r(rst));
  fz_bufd #(.d(3000)) u16_bufd (
      .o(b15),
      .i(rst));
  fz_lut4p #(.init(38828)) u18_lut4p (
      .o(l17),
      .i0(l9),
      .i1(q1),
      .i2(l11),
      .i3(q5));
  fz_lut4p #(.init(5722)) u20_lut4p (
      .o(l19),
      .i0(l9),
      .i1(in1),
      .i2(q5),
      .i3(l17));
  assign cd21 = {q13, q5, q3, l9};
  assign cs22 = {l9, q3, q5, q1};
  fz_carry4 u25_carry4 (
      .co(co23),
      .o(cx24),
      .ci(q3),
      .di(cd21),
      .s(cs22));
  assign cb26 = co23[0];
  assign cb27 = cx24[0];
  assign cb28 = co23[1];
  assign cb29 = cx24[1];
  assign cb30 = co23[2];
  assign cb31 = cx24[2];
  assign cb32 = co23[3];
  assign cb33 = cx24[3];
  fz_dffp #(.init(1)) u35_dffp (
      .q(q34),
      .c(clk),
      .ce(q13),
      .d(in1),
      .r(rst));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(1), .dq(500)) u37_dff (
      .q(q36),
      .c(clk),
      .ce(cb33),
      .d(q13),
      .r(rst));
  assign ra38 = {q7, q3, l11, q36, l17};
  fz_ram32 #(.init(822577804)) u40_ram32 (
      .o(rm39),
      .wclk(clk),
      .we(q13),
      .d(b15),
      .a(ra38));
  fz_lut2 #(.init(14)) u42_lut2 (
      .o(l41),
      .i0(q1),
      .i1(cb28));
  fz_dffp #(.init(1)) u44_dffp (
      .q(q43),
      .c(clk),
      .ce(in0),
      .d(l17),
      .r(rst));
  fz_dffp #(.init(0)) u46_dffp (
      .q(q45),
      .c(clk),
      .ce(in0),
      .d(q3),
      .r(rst));
  fz_lut2p #(.init(0)) u48_lut2p (
      .o(l47),
      .i0(cb26),
      .i1(q7));
  fz_lut2 #(.init(6)) u50_lut2 (
      .o(l49),
      .i0(cb29),
      .i1(cb33));
  fz_lut2 #(.init(15)) u52_lut2 (
      .o(l51),
      .i0(cb29),
      .i1(cb29));
  fz_dff #(.init(0), .is_c_inv(1), .is_d_inv(0), .dq(2500)) u54_dff (
      .q(q53),
      .c(clk),
      .ce(q43),
      .d(l47),
      .r(in1));
  fz_lut4 #(.init(37034)) u56_lut4 (
      .o(l55),
      .i0(q45),
      .i1(in0),
      .i2(q34),
      .i3(q3));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(2500)) u58_dff (
      .q(q57),
      .c(clk),
      .ce(in0),
      .d(cb33),
      .r(rst));
  fz_lut2p #(.init(10)) u60_lut2p (
      .o(l59),
      .i0(l49),
      .i1(l9));
  fz_invd u62_invd (
      .o(b61),
      .i(q5));
  fz_lut2p #(.init(12)) u64_lut2p (
      .o(l63),
      .i0(q36),
      .i1(q57));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(1), .dq(500)) u66_dff (
      .q(q65),
      .c(clk),
      .ce(in0),
      .d(q34),
      .r(rst));
  fz_invd u68_invd (
      .o(b67),
      .i(b15));
  fz_lut4p #(.init(2846)) u70_lut4p (
      .o(l69),
      .i0(q1),
      .i1(cb32),
      .i2(q3),
      .i3(cb28));
  fz_lut2 #(.init(9)) u72_lut2 (
      .o(l71),
      .i0(q36),
      .i1(q53));
  assign ra73 = {cb32, l19, b61, l63, cb31};
  fz_ram32 #(.init(801643205)) u75_ram32 (
      .o(rm74),
      .wclk(clk),
      .we(q1),
      .d(cb31),
      .a(ra73));
  fz_dffs #(.init(1)) u77_dffs (
      .q(q76),
      .c(clk),
      .ce(in0),
      .d(l51),
      .s(rst));
  fz_dffp #(.init(1)) u79_dffp (
      .q(q78),
      .c(clk),
      .ce(l9),
      .d(rst),
      .r(rst));
  fz_lut4p #(.init(64344)) u81_lut4p (
      .o(l80),
      .i0(l47),
      .i1(l49),
      .i2(l9),
      .i3(cb31));
  fz_lut4p #(.init(23657)) u83_lut4p (
      .o(l82),
      .i0(cb29),
      .i1(l71),
      .i2(q57),
      .i3(q43));
  fz_dffs #(.init(0)) u85_dffs (
      .q(q84),
      .c(clk),
      .ce(in0),
      .d(cb31),
      .s(rst));
  fz_dff #(.init(0), .is_c_inv(1), .is_d_inv(1), .dq(100)) u87_dff (
      .q(q86),
      .c(clk),
      .ce(b61),
      .d(q65),
      .r(in0));
  fz_lut4 #(.init(60753)) u89_lut4 (
      .o(l88),
      .i0(l9),
      .i1(l9),
      .i2(q3),
      .i3(l17));
  fz_lut4 #(.init(17594)) u91_lut4 (
      .o(l90),
      .i0(in1),
      .i1(rst),
      .i2(q84),
      .i3(l11));
  fz_lut4p #(.init(53551)) u93_lut4p (
      .o(l92),
      .i0(cb28),
      .i1(l47),
      .i2(rm74),
      .i3(q7));
  fz_lut2 #(.init(4)) u95_lut2 (
      .o(l94),
      .i0(l55),
      .i1(in1));
  fz_lut2p #(.init(11)) u97_lut2p (
      .o(l96),
      .i0(q13),
      .i1(l80));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(500)) u99_dff (
      .q(q98),
      .c(clk),
      .ce(in0),
      .d(q3),
      .r(rst));
  fz_lut2p #(.init(3)) u101_lut2p (
      .o(l100),
      .i0(q34),
      .i1(l96));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(0), .dq(100)) u103_dff (
      .q(q102),
      .c(clk),
      .ce(q3),
      .d(q57),
      .r(rst));
  fz_dffp #(.init(0)) u105_dffp (
      .q(q104),
      .c(clk),
      .ce(in0),
      .d(l9),
      .r(rst));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(1000)) u107_dff (
      .q(q106),
      .c(clk),
      .ce(in0),
      .d(in1),
      .r(rst));
  fz_lut4 #(.init(61501)) u109_lut4 (
      .o(l108),
      .i0(l80),
      .i1(l80),
      .i2(in1),
      .i3(l17));
  fz_bufd #(.d(3000)) u111_bufd (
      .o(b110),
      .i(q3));
  fz_dff #(.init(1), .is_c_inv(1), .is_d_inv(0), .dq(500)) u113_dff (
      .q(q112),
      .c(clk),
      .ce(in0),
      .d(l90),
      .r(in0));
  fz_lut4p #(.init(30803)) u115_lut4p (
      .o(l114),
      .i0(q84),
      .i1(b67),
      .i2(in0),
      .i3(q3));
  fz_dffp #(.init(0)) u117_dffp (
      .q(q116),
      .c(clk),
      .ce(in0),
      .d(q34),
      .r(rst));
  fz_lut4p #(.init(913)) u119_lut4p (
      .o(l118),
      .i0(q116),
      .i1(q98),
      .i2(l19),
      .i3(l96));
  fz_bufd #(.d(3000)) u121_bufd (
      .o(b120),
      .i(q34));
  fz_lut2p #(.init(14)) u123_lut2p (
      .o(l122),
      .i0(b120),
      .i1(in1));
  fz_dff #(.init(1), .is_c_inv(0), .is_d_inv(0), .dq(2500)) u125_dff (
      .q(q124),
      .c(clk),
      .ce(in0),
      .d(q5),
      .r(rst));
  fz_lut4 #(.init(49406)) u127_lut4 (
      .o(l126),
      .i0(l118),
      .i1(rm74),
      .i2(cb30),
      .i3(q1));
  fz_lut4p #(.init(37588)) u129_lut4p (
      .o(l128),
      .i0(in0),
      .i1(q34),
      .i2(q1),
      .i3(l47));
  fz_dff #(.init(0), .is_c_inv(0), .is_d_inv(0), .dq(2500)) u131_dff (
      .q(q130),
      .c(clk),
      .ce(in0),
      .d(q13),
      .r(rst));
  assign out0 = l100;
  always @(out0) $display("FZ M %0d m0.out0 %b", $time, out0);
  assign out1 = b110;
  always @(out1) $display("FZ M %0d m0.out1 %b", $time, out1);
  assign out2 = l47;
  always @(out2) $display("FZ M %0d m0.out2 %b", $time, out2);
  assign out3 = b67;
  always @(out3) $display("FZ M %0d m0.out3 %b", $time, out3);
endmodule
