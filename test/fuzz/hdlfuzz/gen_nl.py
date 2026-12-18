#
#  Copyright (C) 2026  Christos Gentsos
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation, either version 3 of the License, or
#  (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
#

"""Tier S1N: random netlists of small leaf cells (gen.generate(seed, "S1N")).

The cells are written here in the shape of post-synthesis primitives:
table lookups with an INIT parameter copied into a variable that is never
written again and X pessimism with === guards (one with a mux function
that assigns its result through the function name), flip-flops whose
output is a continuous assignment with a constant delay of an internal
register, held by a procedural assign while a global reset is active (a
net of a port-less module read through a hierarchical reference, which
the testbench instantiates), delay-free sequential UDP flip-flops (async
reset with enable/notifier and initial-0/1 variants) and a transparent
UDP latch, a carry chain cell, delay buffers with a single and with
rise/fall delays, and a RAM with delayed non-blocking writes.  The
netlist `m0` instantiates them (an SInst per cell, so svir.check()
verifies the connections); the cell modules are raw text (SModule.raw).

Race freedom (FORMAT.md "SV timing"): flip-flops run on clk (a cell with
IS_C_INV on its falling edge); every delayed net is a flip-flop output, a
testbench input or a buffer of one (at most two buffers deep), so the
delayed values change once per time step and settle before the next clock
edge (delays below 9 ns, period 20 ns); table cells, the carry cell and
sequential UDP cells have no delay.  The global reset is released at 7 ns
past a multiple of the period, away from every edge and input change.
The testbench observes the outputs at #0 after every posedge clk (between
the Active and NBA regions) so delay-free sequential UDP updates and
their combinational/latch fanout must commit in the Active region rather
than NBA.
"""

from . import prng
from .ir import Observe
from .svir import (SvT, SModule, SPort, SSignal, SInst, SPMap, SLParam,
                   SMonitor, SDesign, SClock, STbReset, SInput, STb, SvCase,
                   SAssign, SRef, SConst, SCat, SBsel, SIdx, TIME_CLASSES)

PERIOD = 20
IDX = SvT(32, True, True)       # type of constant indexes (int)

CELLS = r"""`timescale 1ns/1ps

module fz_gsr;
  wire GSR;
  reg gsr_r;
  assign (strong1, weak0) GSR = gsr_r;
  initial begin
    gsr_r = 1'b1;
    #(@REL@) gsr_r = 1'b0;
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

// Two buffers on one output net (a multi-source net)
module fz_msrc #(parameter integer da = 100, parameter integer db = 200)
  (output o, input i);
  fz_bufd #(.d(da)) a (.o(o), .i(i));
  fz_bufd #(.d(db)) b (.o(o), .i(i));
endmodule

module fz_invd (output o, input i);
  assign #(1.5, 2.5) o = ~i;
endmodule

// M1 shapes (derived clocks and net-declaration assignments, as in
// post-synthesis logic cells).  Two flip-flops share one derived clock
// polarized_clk = c ^ neg_clk, and the reset is pull-normalised in a net
// declaration assignment
module fz_dfx #(parameter [0:0] init0 = 1'b0, parameter [0:0] init1 = 1'b0,
                parameter [0:0] neg_clk = 1'b0,
                parameter integer dq0 = 100, parameter integer dq1 = 500)
  (output q0, q1, input c, ce, d0, d1, r);
  reg q0_r, q1_r;
  tri0 gsr = fz_gsr.GSR;
  wire polarized_clk = c ^ neg_clk;
  wire r_pd = (r === 1'bz) ? 1'b0 : r;
  wire ce_pu = (ce === 1'bz) ? 1'b1 : ce;
  assign #(dq0 * 0.001) q0 = q0_r;
  assign #(dq1 * 0.001) q1 = q1_r;
  always @(gsr)
    if (gsr) begin
      assign q0_r = init0;
      assign q1_r = init1;
    end
    else begin
      deassign q0_r;
      deassign q1_r;
    end
  always @(posedge polarized_clk)
    if (r_pd === 1'b1)
      q0_r <= 1'b0;
    else if (ce_pu === 1'b1)
      q0_r <= d0;
  always @(posedge polarized_clk)
    if (r_pd === 1'b1)
      q1_r <= 1'b0;
    else if (ce_pu === 1'b1)
      q1_r <= d1;
endmodule

// A derived clock made by a buffer, an inverter or a gate primitive, with
// two flip-flops on it, one of them on the other edge (mixed polarity)
module fz_dfy #(parameter integer mode = 0, parameter [0:0] other = 1'b0,
                parameter [0:0] init0 = 1'b0, parameter [0:0] init1 = 1'b0)
  (output q0, q1, input c, ce, d0, d1, r);
  reg q0_r, q1_r;
  tri0 gsr = fz_gsr.GSR;
  wire dclk;
  generate
    if (mode == 0) begin : g_buf
      assign dclk = c;
    end
    else if (mode == 1) begin : g_inv
      assign dclk = ~c;
    end
    else if (mode == 2) begin : g_not
      not n0 (dclk, c);
    end
    else begin : g_gbuf
      buf b0 (dclk, c);
    end
  endgenerate
  assign #0.1 q0 = q0_r;
  assign #0.3 q1 = q1_r;
  always @(gsr)
    if (gsr) begin
      assign q0_r = init0;
      assign q1_r = init1;
    end
    else begin
      deassign q0_r;
      deassign q1_r;
    end
  always @(posedge dclk)
    if (r && (r !== 1'bz))
      q0_r <= 1'b0;
    else if (ce || (ce === 1'bz))
      q0_r <= d0;
  generate
    if (other == 1'b0) begin : g_p
      always @(posedge dclk)
        if (ce || (ce === 1'bz))
          q1_r <= d1;
    end
    else begin : g_n
      always @(negedge dclk)
        if (ce || (ce === 1'bz))
          q1_r <= d1;
    end
  endgenerate
endmodule

// A clock derived in a cell, used by flip-flops of other cells
module fz_clkd #(parameter integer mode = 0, parameter [0:0] neg = 1'b0)
  (output cko, input c);
  generate
    if (mode == 0) begin : g_x
      wire cx = c ^ neg;
      assign cko = cx;
    end
    else if (mode == 1) begin : g_buf
      assign cko = c;
    end
    else if (mode == 2) begin : g_inv
      assign cko = ~c;
    end
    else if (mode == 3) begin : g_not
      not n0 (cko, c);
    end
    else begin : g_gbuf
      buf b0 (cko, c);
    end
  endgenerate
endmodule

// A logic cell whose function is a chain of net declaration assignments:
// pull-normalised inputs, a mux tree selected by them, an optional carry
module fz_lcx #(parameter [15:0] init = 16'h0000,
                parameter [0:0] carry_en = 1'b0)
  (output o, output co, input i0, i1, i2, i3, ci);
  wire i0_pd = (i0 === 1'bz) ? 1'b0 : i0;
  wire i1_pd = (i1 === 1'bz) ? 1'b0 : i1;
  wire i2_pd = (i2 === 1'bz) ? 1'b0 : i2;
  wire i3_pd = (i3 === 1'bz) ? 1'b0 : i3;
  wire ci_pu = (ci === 1'bz) ? 1'b1 : ci;
  wire mux_cin = carry_en ? ci_pu : i2_pd;
  wire [7:0] lut_s3 = i3_pd ? init[15:8] : init[7:0];
  wire [3:0] lut_s2 = mux_cin ? lut_s3[7:4] : lut_s3[3:0];
  wire [1:0] lut_s1 = i1_pd ? lut_s2[3:2] : lut_s2[1:0];
  wire lut_o = i0_pd ? lut_s1[1] : lut_s1[0];
  wire cout_i = carry_en ? ((i1_pd & i2_pd) | ((i1_pd | i2_pd) & ci_pu))
                         : 1'b0;
  assign o = lut_o;
  assign co = cout_i;
endmodule

module fz_ram32 #(parameter [31:0] init = 32'h0)
  (output o, input wclk, we, d, input [4:0] a);
  reg [31:0] mem = init;
  assign o = mem[a];
  always @(posedge wclk)
    if (we === 1'b1)
      mem[a] <= #0.1 d;
endmodule

primitive udp_dff_r (q, r, en, d, c, notif);
  output q;
  reg q;
  input r, en, d, c, notif;
  table
    // r en d c    notif : q : q_next
       1 ?  ? ?    ?     : ? : 0;
       0 1  0 r    ?     : ? : 0;
       0 1  1 r    ?     : ? : 1;
       0 0  ? p    ?     : ? : -;
       0 1  0 (0x) ?     : 0 : 0;
       0 1  1 (0x) ?     : 1 : 1;
       0 1  0 (1x) ?     : 0 : 0;
       0 1  1 (1x) ?     : 1 : 1;
       0 ?  ? n    ?     : ? : -;
       0 ?  ? ?    *     : ? : x;
       0 ?  * ?    ?     : b : -;
       0 *  ? ?    ?     : b : -;
       (?0) ? ? ?  ?     : ? : -;
  endtable
endprimitive

primitive udp_dff_i0 (q, d, c);
  output q;
  reg q;
  input d, c;
  initial q = 1'b0;
  table
    0 (01) : ? : 0;
    1 (01) : ? : 1;
    ? (?0) : ? : -;
    * ?    : ? : -;
  endtable
endprimitive

primitive udp_dff_i1 (q, d, c);
  output q;
  reg q;
  input d, c;
  initial q = 1'b1;
  table
    0 (01) : ? : 0;
    1 (01) : ? : 1;
    ? (?0) : ? : -;
    * ?    : ? : -;
  endtable
endprimitive

primitive udp_latch (q, en, d);
  output q;
  reg q;
  input en, d;
  table
    1 0 : ? : 0;
    1 1 : ? : 1;
    0 ? : ? : -;
    x 0 : 0 : 0;
    x 1 : 1 : 1;
  endtable
endprimitive

module fz_udff_r (output q, input c, ce, d, r, n);
  udp_dff_r u0 (q, r, ce, d, c, n);
endmodule

module fz_udff_i0 (output q, input c, d);
  udp_dff_i0 u0 (q, d, c);
endmodule

module fz_udff_i1 (output q, input c, d);
  udp_dff_i1 u0 (q, d, c);
endmodule

module fz_ulatch (output q, input en, d);
  udp_latch u0 (q, en, d);
endmodule
`timescale 1ns/1ns
"""

# Tier S1P: table cells and a flip-flop with module paths
CELLS_P = r"""// Module paths (IEEE 1800-2017 30.4): parallel, full, state dependent with
// ifnone, edge sensitive
module fz_lut2p #(parameter [3:0] init = 4'h0) (output o, input i0, i1);
  reg [3:0] init_r = init;
  reg o_r;
  assign o = o_r;
  generate
    if (1) begin : g_lut
      always @(i0 or i1)
        if ((i0 ^ i1) === 1'b0 || (i0 ^ i1) === 1'b1)
          o_r = init_r[{i1, i0}];
        else
          o_r = 1'bx;
    end
  endgenerate
  specify
    if (i1) (i0 => o) = (0.05, 0.1);
    ifnone (i0 => o) = (0.2, 0.15);
    (i1 *> o) = 0.1;
  endspecify
endmodule

// Two outputs as a vector, connected to a concatenation of nets
module fz_lutdp #(parameter [3:0] init = 4'h0, parameter [3:0] init2 = 4'h0)
  (output [1:0] o, input i0, i1, i2);
  reg [3:0] init_r = init;
  reg [3:0] init2_r = init2;
  reg [1:0] o_r;
  assign o = o_r;
  always @(i0 or i1 or i2)
    if ((i0 ^ i1 ^ i2) === 1'b0 || (i0 ^ i1 ^ i2) === 1'b1)
      o_r = {init2_r[{i2, i1}], init_r[{i1, i0}]};
    else
      o_r = 2'bxx;
  specify
    if (i2) (i0 => o[0]) = (0.05, 0.1);
    ifnone (i0 => o[0]) = (0.2, 0.15);
    (i1 *> o) = (0.1, 0.05);
    (i2 => o[1]) = (0.15, 0.1);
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

// Registered-output path cell with async reset
module fz_dffap #(parameter [0:0] init = 1'b0) (output q, input c, ce, d, ar);
  // 70 ps, not the 50 ps of the other cells: ar may glitch 50 ps after the
  // clock edge (fz_glt_p) and q changing in that step is a race (IEEE
  // 1800 4.7) that the path delay from the youngest source depends on
  reg q_r;
  tri0 gsr = fz_gsr.GSR;
  assign #0.07 q = q_r;
  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;
  always @(posedge c or posedge ar)
    if (ar && (ar !== 1'bz))
      q_r <= 1'b0;
    else if (ce || (ce === 1'bz))
      q_r <= d;
  specify
    (posedge c => (q : d)) = (0.3, 0.2);
    (posedge ar => (q : 1'b0)) = (0.25, 0.15);
  endspecify
endmodule

// Registered-output path cell clocked by a combinational signal
module fz_dffgp #(parameter [0:0] init = 1'b0) (output q, input gc, ce, d, r);
  reg q_r;
  tri0 gsr = fz_gsr.GSR;
  assign #0.05 q = q_r;
  always @(gsr)
    if (gsr)
      assign q_r = init;
    else
      deassign q_r;
  always @(posedge gc)
    if (r && (r !== 1'bz))
      q_r <= 1'b0;
    else if (ce || (ce === 1'bz))
      q_r <= d;
  specify
    (posedge gc => (q : d)) = (0.3, 0.2);
  endspecify
endmodule

// Combinational kernel-resident path cell producing zero-delay glitches
// (0->1->0 on g_pulse and 0->1->0->1 on g_dbl) when x rises
module fz_glt_p (output g_pulse, output g_dbl, output y, input x);
  wire nx = ~x;
  wire nnx = ~nx;
  assign g_pulse = x & nx;
  assign g_dbl = (x & nx) | nnx;
  assign y = x;
  specify
    (x => y) = (0.1, 0.1);
  endspecify
endmodule

"""

# Tier S1P and S1Q only (not the SDF tiers): M3 shapes
CELLS_M3 = r"""// M3 shapes: cells whose paths a netlist engine may host.  Delays come from
// a few small values (50, 100, 150 ps) so that equal arrivals and
// coincidences of clock and data are frequent.
// Unbalanced mux tree of pull-normalised net declarations (LUT form)
module fz_lutu #(parameter [7:0] init = 8'h00) (output o, input i0, i1, i2);
  wire i0_pd = (i0 === 1'bz) ? 1'b0 : i0;
  wire i1_pd = (i1 === 1'bz) ? 1'b0 : i1;
  wire i2_pd = (i2 === 1'bz) ? 1'b0 : i2;
  wire t = i1_pd ? init[0] : init[1];
  wire v = i0_pd ? init[3] : init[4];
  wire u = i2_pd ? init[2] : v;
  wire w = i0_pd ? t : u;
  assign o = w;
  specify
    (i0 => o) = (0.1, 0.05);
    (i1 => o) = (0.05, 0.1);
    (i2 => o) = (0.15, 0.1);
  endspecify
endmodule

// One assign
module fz_luta (output o, input i0, i1, i2);
  assign o = (i0 ^ i1) | (i2 & ~i0);
  specify
    (i0 => o) = 0.1;
    (i1 => o) = 0.1;
    (i2 => o) = 0.05;
  endspecify
endmodule

// One always @* process
module fz_lutal (output o, input i0, i1, i2);
  reg o_r;
  assign o = o_r;
  always @*
    o_r = i0 ? (i1 & i2) : (i1 | i2);
  specify
    (i0 => o) = (0.05, 0.15);
    (i1 => o) = 0.1;
    (i2 => o) = 0.1;
  endspecify
endmodule

// One combinational UDP
primitive udp_mux2 (o, s, a, b);
  output o;
  input s, a, b;
  table
    0 1 ? : 1;
    0 0 ? : 0;
    1 ? 1 : 1;
    1 ? 0 : 0;
    ? 1 1 : 1;
    ? 0 0 : 0;
  endtable
endprimitive

module fz_udpm (output o, input s, a, b);
  udp_mux2 u0 (o, s, a, b);
  specify
    (s => o) = 0.1;
    (a => o) = 0.05;
    (b => o) = 0.15;
  endspecify
endmodule

// Reconvergent gate cone: i0 reaches the output through two paths of
// different depth (a glitch at the output when i0 changes)
module fz_recon (output o, input i0, i1, i2);
  wire n1 = ~i0;
  wire n2 = ~n1;
  wire a = n2 & i1;
  wire b = ~i0 | i2;
  assign o = a ^ b;
  specify
    (i0 => o) = (0.1, 0.05);
    (i1 => o) = 0.05;
    (i2 => o) = 0.1;
  endspecify
endmodule

// Paths from two of the three inputs the function depends on
module fz_lutps (output o, input i0, i1, i2);
  assign o = i0 ^ i1 ^ i2;
  specify
    (i0 => o) = 0.1;
    (i1 => o) = 0.05;
  endspecify
endmodule

// Gated clock with paths
module fz_clkand (output go, input c, en);
  assign go = c & en;
  specify
    (c => go) = 0.1;
    (en => go) = 0.05;
  endspecify
endmodule


"""

def _no_vector_paths():
    """HDLFUZZ_SDF_PROFILE=icarus: no cells with paths to bits of a vector
    (Icarus applies a bit select path to the whole vector)"""
    from . import gen_sdf
    return gen_sdf.icarus_profile()


T1 = SvT(1, scalar=True)


def _times():
    return list(TIME_CLASSES)


def _sig(name, t=T1, kind="comb", rank=0):
    return SSignal(name, t, net=True, kind=kind, rank=rank, times=_times())


def _cell(name, ports, params, raw=""):
    """A raw cell module: ports [(name, dir, width)], params [(name, v)]."""
    sp = [SPort(n, d, SvT(w, scalar=(w == 1))) for n, d, w in ports]
    # An input port reads any rank, an output drives rank 0 or more
    # (svir port_facts)
    sigs = [SSignal(n, SvT(w, scalar=(w == 1)), net=True,
                    kind="clk" if n in ("c", "wclk", "cko") else "comb",
                    rank=(1 << 20) if d == "in" else 0,
                    times=_times()) for n, d, w in ports]
    return SModule(name, sp, [], [], sigs, [],
                   [SLParam(n, v) for n, v in params], raw=raw)


def _library(rel, paths=False, sdf=None):
    text = CELLS.replace("@REL@", str(rel))
    if paths:
        cells_p = CELLS_P if sdf else CELLS_P + CELLS_M3
        if sdf:
            # tiers S1D, S1E, S1C: the cells of gen_sdf (paths and checks
            # with default limits that the SDF file replaces)
            from . import gen_sdf
            cells_p = gen_sdf.library_text(
                gen_sdf.PATH_CELLS + (gen_sdf.CHECK_CELLS
                                      if sdf == "C" else ()))
        # The netlist of the SDF tiers is in ps, so that its monitors show
        # a difference of one picosecond between two annotations
        text = text.replace("`timescale 1ns/1ns\n", "") + cells_p \
            + ("`timescale 1ps/1ps\n" if sdf else "`timescale 1ns/1ns\n")
    mods = [
        _cell("fz_lut2", [("o", "out", 1), ("i0", "in", 1), ("i1", "in", 1)],
              [("init", 0)]),
        _cell("fz_lut4", [("o", "out", 1)] +
              [("i%d" % i, "in", 1) for i in range(4)], [("init", 0)]),
        _cell("fz_dff", [("q", "out", 1), ("c", "in", 1), ("ce", "in", 1),
                         ("d", "in", 1), ("r", "in", 1)],
              [("init", 0), ("is_c_inv", 0), ("is_d_inv", 0), ("dq", 100)]),
        _cell("fz_dffs", [("q", "out", 1), ("c", "in", 1), ("ce", "in", 1),
                          ("d", "in", 1), ("s", "in", 1)], [("init", 1)]),
        _cell("fz_carry4", [("co", "out", 4), ("o", "out", 4),
                            ("ci", "in", 1), ("di", "in", 4),
                            ("s", "in", 4)], []),
        _cell("fz_bufd", [("o", "out", 1), ("i", "in", 1)], [("d", 1000)]),
        _cell("fz_invd", [("o", "out", 1), ("i", "in", 1)], []),
        _cell("fz_msrc", [("o", "out", 1), ("i", "in", 1)],
              [("da", 100), ("db", 200)]),
        _cell("fz_dfx", [("q0", "out", 1), ("q1", "out", 1), ("c", "in", 1),
                         ("ce", "in", 1), ("d0", "in", 1), ("d1", "in", 1),
                         ("r", "in", 1)],
              [("init0", 0), ("init1", 0), ("neg_clk", 0), ("dq0", 100),
               ("dq1", 500)]),
        _cell("fz_dfy", [("q0", "out", 1), ("q1", "out", 1), ("c", "in", 1),
                         ("ce", "in", 1), ("d0", "in", 1), ("d1", "in", 1),
                         ("r", "in", 1)],
              [("mode", 0), ("other", 0), ("init0", 0), ("init1", 0)]),
        _cell("fz_clkd", [("cko", "out", 1), ("c", "in", 1)],
              [("mode", 0), ("neg", 0)]),
        _cell("fz_lcx", [("o", "out", 1), ("co", "out", 1), ("i0", "in", 1),
                         ("i1", "in", 1), ("i2", "in", 1), ("i3", "in", 1),
                         ("ci", "in", 1)], [("init", 0), ("carry_en", 0)]),
        _cell("fz_ram32", [("o", "out", 1), ("wclk", "in", 1),
                           ("we", "in", 1), ("d", "in", 1),
                           ("a", "in", 5)], [("init", 0)]),
        _cell("fz_udff_r", [("q", "out", 1), ("c", "in", 1), ("ce", "in", 1),
                            ("d", "in", 1), ("r", "in", 1), ("n", "in", 1)],
              []),
        _cell("fz_udff_i0", [("q", "out", 1), ("c", "in", 1), ("d", "in", 1)],
              []),
        _cell("fz_udff_i1", [("q", "out", 1), ("c", "in", 1), ("d", "in", 1)],
              []),
        _cell("fz_ulatch", [("q", "out", 1), ("en", "in", 1), ("d", "in", 1)],
              []),
    ]
    if paths:
        mods += [
            _cell("fz_lut2p", [("o", "out", 1), ("i0", "in", 1),
                               ("i1", "in", 1)], [("init", 0)]),
            _cell("fz_lutdp", [("o", "out", 2), ("i0", "in", 1),
                               ("i1", "in", 1), ("i2", "in", 1)],
                  [("init", 0), ("init2", 0)]),
            _cell("fz_lut4p", [("o", "out", 1)] +
                  [("i%d" % i, "in", 1) for i in range(4)], [("init", 0)]),
            _cell("fz_dffp", [("q", "out", 1), ("c", "in", 1),
                              ("ce", "in", 1), ("d", "in", 1),
                              ("r", "in", 1)], [("init", 0)]),
            _cell("fz_dffap", [("q", "out", 1), ("c", "in", 1),
                               ("ce", "in", 1), ("d", "in", 1),
                               ("ar", "in", 1)], [("init", 0)]),
            _cell("fz_dffgp", [("q", "out", 1), ("gc", "in", 1),
                               ("ce", "in", 1), ("d", "in", 1),
                               ("r", "in", 1)], [("init", 0)]),
            _cell("fz_glt_p", [("g_pulse", "out", 1), ("g_dbl", "out", 1),
                               ("y", "out", 1), ("x", "in", 1)], []),
        ]
        if not sdf:
            for n in ("fz_lutu", "fz_luta", "fz_lutal", "fz_recon",
                      "fz_lutps"):
                mods.append(_cell(n, [("o", "out", 1), ("i0", "in", 1),
                                      ("i1", "in", 1), ("i2", "in", 1)],
                                  [("init", 0)] if n == "fz_lutu" else []))
            mods.append(_cell("fz_udpm", [("o", "out", 1), ("s", "in", 1),
                                          ("a", "in", 1), ("b", "in", 1)],
                              []))
            mods.append(_cell("fz_clkand", [("go", "out", 1), ("c", "in", 1),
                                            ("en", "in", 1)], []))
        if sdf == "C":
            from . import gen_sdf
            for n in gen_sdf.CHECK_CELLS:
                nv = gen_sdf.CELLS[n].nv
                mods.append(_cell(n, [("q", "out", 1), ("v", "out", nv),
                                      ("c", "in", 1), ("ce", "in", 1),
                                      ("d", "in", 1), ("r", "in", 1)],
                                  [("init", 0)]))
    # The whole library is the text of the first cell; the others are
    # declarations for the checker only
    mods[0].raw = text
    for m in mods[1:]:
        m.raw = "\n"
    return mods


class NlGen:
    def __init__(self, seed, paths=False, sdf=None):
        self.seed = seed
        # tiers S1D/S1E/S1C ("D", "E", "C"): SDF back-annotation of the
        # cells (gen_sdf), on the netlist of S1P (paths True) or S1Q ("once")
        self.sdf = sdf
        self.vnets = []
        # Tier S1P: cells with module paths in place of most table cells
        self.paths = paths
        self.rng = prng.Rng(prng.mix64(seed ^ 0x6e65746c697374))
        self.signals = []
        self.items = []
        self.n = 0
        # Nets by kind: "q" changes once per time step (flip-flop outputs,
        # inputs and their buffers), "c" combinational (any number of
        # changes in a time step), with the buffer depth of q nets.
        # act_clk tracks nets that can change in the Active region at
        # posedge clk (delay-free sequential UDP flops and their
        # zero-delay combinational/latch fanout); posedge-clocked flops
        # and RAMs never sample act_clk directly (avoiding Active-region
        # shoot-through races), only through a delay buffer.
        self.q = []
        self.c = []
        self.act_clk = set()
        self.n_ulatch = 0
        self.udp_ff_q = []
        self.udp_q = []
        self.udp_init = []
        self.delayed_q = []
        self.rank = {}
        # M1 shapes (derived clocks, net declaration assignments) draw from
        # a stream of their own, so the other shapes of a seed stay as they
        # were; the clocks a cell can use: clk and the nets derived from it
        self.r2 = prng.Rng(prng.mix64(seed ^ 0x6d31636c6b))
        self.clks = ["clk"]
        self.r3 = prng.Rng(prng.mix64(seed ^ 0x6d33746368))
        self.r4 = prng.Rng(prng.mix64(seed ^ 0x6d33706174))

    def net(self, prefix, kind, depth=0, w=1, reads=(), act_clk=False,
            pooled=True):
        """A new net: kind "q" (a register-like net, rank 0) or "c"
        (combinational, of a rank above the nets it is computed from)"""
        self.n += 1
        name = "%s%d" % (prefix, self.n)
        rank = 0 if kind == "q" else \
            1 + max([self.rank.get(x, 0) for x in reads] + [0])
        self.rank[name] = rank
        if act_clk or any(x in self.act_clk for x in reads):
            self.act_clk.add(name)
        self.signals.append(_sig(name, SvT(w, scalar=(w == 1)),
                                 kind="reg" if kind == "q" else "comb",
                                 rank=rank))
        if w == 1 and pooled:
            if kind == "q":
                self.q.append((name, depth))
            else:
                self.c.append(name)
        return name

    def any_net(self):
        pool = [n for n, _ in self.q] + self.c
        return self.rng.choice(pool)

    def safe_net(self):
        """A net that never changes in the Active region at posedge clk."""
        pool = [n for n, _ in self.q if n not in self.act_clk] + \
               [n for n in self.c if n not in self.act_clk]
        return self.rng.choice(pool)

    def check_net(self):
        """A net for the data pin of a cell with timing checks: S1C reports
        every violation, and a net that changes more than once in a time
        step (a RAM read, say, whose address bits arrive in two phases) may
        or may not glitch to a value that violates a check (LRM 4.7), so
        only nets that change once per time step"""
        pool = [n for n, dp in self.q if dp < 2 and n not in self.act_clk]
        return self.rng.choice(pool) if pool else self.safe_net()

    def inst(self, module, ports, params=()):
        self.n += 1
        label = "u%d_%s" % (self.n, module[3:])
        self.items.append(SInst(label, module,
                                [SPMap(f, a) for f, a in ports],
                                [SLParam(k, v) for k, v in params]))

    def lutp(self):
        """A table cell with module paths.  Tier S1P reads and drives any
        net; tier S1Q only nets that change once per time step (flip-flop
        outputs, inputs and the nets of such cells, at most two deep)"""
        r = self.rng
        if self.paths == "once":
            cand = [(n, dp) for n, dp in self.q if dp < 2]
            if len(cand) < 4:
                return False

            def pick(k):
                return [r.choice(cand) for _ in range(k)]

            def out(ins):
                return self.net("l", "q", max(dp for _, dp in ins) + 1)
        else:
            # The SDF tiers compare the time of a path output, which follows
            # the youngest source event: a source that may glitch in a time
            # step (a carry ripple, a RAM read) may or may not show the
            # event before it settles (LRM 4.7), so only nets that change
            # once per time step
            cand = [(n, dp) for n, dp in self.q if dp < 2] if self.sdf else []

            def pick(k):
                if len(cand) >= 4:
                    return [r.choice(cand) for _ in range(k)]
                return [(self.any_net(), 0) for _ in range(k)]

            def out(ins):
                return self.net("l", "c", reads=[n for n, _ in ins])

        if r.chance(25) and not (self.sdf and _no_vector_paths()):
            # Two outputs connected to a concatenation of nets
            ins = pick(3)
            o1 = out(ins)
            o2 = out(ins)
            self.inst("fz_lutdp", [("o", "{%s, %s}" % (o2, o1)),
                                   ("i0", ins[0][0]), ("i1", ins[1][0]),
                                   ("i2", ins[2][0])],
                      [("init", r.below(16)), ("init2", r.below(16))])
        elif r.chance(40):
            ins = pick(2)
            o = out(ins)
            self.inst("fz_lut2p", [("o", o), ("i0", ins[0][0]),
                                   ("i1", ins[1][0])],
                      [("init", r.below(16))])
        else:
            ins = pick(4)
            o = out(ins)
            self.inst("fz_lut4p", [("o", o)] +
                      [("i%d" % i, ins[i][0]) for i in range(4)],
                      [("init", r.below(1 << 16))])
        return True

    def lut(self):
        r = self.rng
        if self.paths and r.chance(70) and self.lutp():
            return
        if r.chance(40):
            ins = [self.any_net() for _ in range(2)]
            o = self.net("l", "c", reads=ins)
            self.inst("fz_lut2", [("o", o), ("i0", ins[0]), ("i1", ins[1])],
                      [("init", r.below(16))])
        else:
            ins = [self.any_net() for _ in range(4)]
            o = self.net("l", "c", reads=ins)
            self.inst("fz_lut4", [("o", o)] +
                      [("i%d" % i, ins[i]) for i in range(4)],
                      [("init", r.below(1 << 16))])

    def known_net(self):
        """A check_net whose change time after a clk edge is known
        (gen_sdf.nominal_offsets), or any check_net"""
        from . import gen_sdf
        off = gen_sdf.nominal_offsets(self.items)
        pool = [n for n, dp in self.q if dp < 2 and n not in self.act_clk
                and n in off]
        return self.rng.choice(pool) if pool else self.check_net()

    def flop(self, ce, rst, clk="clk", kind=None):
        r = self.rng
        d = self.check_net() if self.sdf == "C" else self.safe_net()
        if self.sdf == "C" and self.r3.chance(40):
            d = self.known_net()
        q = self.net("q", "q")
        self.delayed_q.append(q)
        if r.chance(20) and kind is None:
            self.inst("fz_dffs", [("q", q), ("c", clk), ("ce", ce),
                                  ("d", d), ("s", rst)],
                      [("init", r.below(2))])
        elif self.sdf == "C" and (kind or r.chance(65)) and clk == "clk":
            from . import gen_sdf
            kind = kind or r.choice(gen_sdf.CHECK_CELLS)
            if kind == "fz_dffm":
                # conditions on the data and the reference event: an input
                # that changes at the clock edges, a data net that never
                # does (a flip-flop output)
                ce = self.ins[0]
                d = self.known_net()
            vs = [self.net("v", "q", 2, pooled=False)
                  for _ in range(gen_sdf.CELLS[kind].nv)]
            self.vnets += vs
            rr = rst
            if kind == "fz_dffr" and r.chance(40):
                # the reference of recovery and removal: like the data
                # of a check, a net that changes once per time step (a
                # glitch is a negedge only in some engines, LRM 4.7)
                rr = self.check_net()
            self.inst(kind, [("q", q), ("v", "{%s}" % ", ".join(reversed(vs))
                                       if len(vs) > 1 else vs[0]),
                             ("c", "clk"), ("ce", ce), ("d", d), ("r", rr)],
                      [("init", r.below(2))])
        elif self.paths and clk == "clk" and r.chance(50):
            self.inst("fz_dffp", [("q", q), ("c", "clk"), ("ce", ce),
                                  ("d", d), ("r", rst)],
                      [("init", r.below(2))])
        else:
            neg = r.chance(15)
            if neg:
                # The reset changes at a falling edge with a blocking
                # assignment: a race with a flip-flop on that edge
                rst = r.choice(self.ins)
            self.inst("fz_dff", [("q", q), ("c", clk), ("ce", ce),
                                 ("d", d), ("r", rst)],
                      [("init", r.below(2)),
                       ("is_c_inv", 1 if neg else 0),
                       ("is_d_inv", 1 if r.chance(20) else 0),
                       ("dq", r.choice([100, 100, 500, 1000, 2500]))])

    def udp_flop(self, ce, rst, kind=None, d=None):
        """Delay-free sequential UDP flip-flop (updates in the Active region)."""
        r = self.rng
        d = d if d is not None else self.safe_net()
        q = self.net("uq", "q", act_clk=True)
        self.udp_ff_q.append(q)
        self.udp_q.append(q)
        if kind is None:
            kind = r.weighted([("r", 50), ("i0", 25), ("i1", 25)])
        if kind == "r":
            notif = self.z0 if r.chance(80) else \
                (r.choice(self.delayed_q) if self.delayed_q else self.z0)
            if self.paths:
                # A notifier event makes the output x in the time step of
                # the delayed flop, so the path cells reading both see the
                # two change in one time step and the delay a state
                # dependent path selects follows their order; in the
                # netlists with paths the notifier stays quiet
                notif = self.z0
            self.inst("fz_udff_r", [("q", q), ("c", "clk"), ("ce", ce),
                                    ("d", d), ("r", rst), ("n", notif)])
        elif kind == "i0":
            self.udp_init.append(q)
            self.inst("fz_udff_i0", [("q", q), ("c", "clk"), ("d", d)])
        else:
            self.udp_init.append(q)
            self.inst("fz_udff_i1", [("q", q), ("c", "clk"), ("d", d)])
        return q

    def udp_latch(self):
        """Delay-free level-sensitive UDP latch.  d is a glitch-free
        sequential UDP flop output (changes only at posedge clk or rst),
        and en is constant 1'b1 or a delayed flop output (changes only at
        t + dq, never at posedge clk or rst), so en and d never change in
        the same time step and no combinational glitch can be latched.

        In tiers with module paths (S1P/S1Q), every other cell delay is a
        multiple of 50 ps; buffering d and en through distinct non-50-ps
        delays keeps each latch output changing in its own time step,
        avoiding same-step ties (IEEE 1800 4.7) when path cells read it."""
        r = self.rng
        if not self.udp_ff_q:
            return None
        d = r.choice(self.udp_ff_q)
        en = self.o1 if (not self.delayed_q or r.chance(30)) else \
            r.choice(self.delayed_q)
        if not self.paths and en == self.o1 and d in self.udp_init:
            # An open latch passes the initial value of the flop on in
            # time step 0: whether an always @ reading the latch output
            # sees that change depends on the order the processes start
            # in (IEEE 1800 4.7, 9.2.2.2.2), so d is a flop without an
            # initial value
            plain = [x for x in self.udp_ff_q if x not in self.udp_init]
            if not plain:
                return None
            d = r.choice(plain)
        if self.paths:
            idx = self.n_ulatch
            self.n_ulatch += 1
            d_delay = 100 + (13, 19, 23, 29)[idx % 4]
            en_delay = 300 + (31, 37, 41, 43)[idx % 4]
            ud = self.net("ub", "q", depth=2, pooled=False)
            self.inst("fz_bufd", [("o", ud), ("i", d)], [("d", d_delay)])
            d = ud
            if en != self.o1:
                ue = self.net("ub", "q", depth=2, pooled=False)
                self.inst("fz_bufd", [("o", ue), ("i", en)], [("d", en_delay)])
                en = ue
            # Glitch-free and changes at most once per time step; depth=1
            # lets S1Q path cells read it directly while keeping ub out of
            # S1Q's cand pool (depth < 2).
            q = self.net("ul", "q" if self.paths == "once" else "c",
                         depth=1, reads=[en, d])
        else:
            q = self.net("ul", "c", reads=[en, d])
        self.udp_q.append(q)
        self.inst("fz_ulatch", [("q", q), ("en", en), ("d", d)])
        return q

    def buf(self):
        r = self.rng
        cand = [(n, dp) for n, dp in self.q if dp < 2]
        if not cand:
            return
        src, dp = r.choice(cand)
        o = self.net("b", "q", dp + 1)
        if r.chance(30):
            self.inst("fz_invd", [("o", o), ("i", src)])
        else:
            self.inst("fz_bufd", [("o", o), ("i", src)],
                      [("d", r.choice([100, 300, 1000, 2000, 3000]))])

    def carry(self, ci):
        cin = ci or self.any_net()
        # 4-bit buses from single-bit nets
        bits = [self.any_net() for _ in range(8)]
        di = self.net("cd", "c", w=4, reads=bits[:4])
        s = self.net("cs", "c", w=4, reads=bits[4:])
        co = self.net("co", "c", w=4, reads=[cin, di, s])
        o = self.net("cx", "c", w=4, reads=[co])
        self.items.append(SAssign("a_%s" % di, SRef(SvT(4), di),
                                  SCat(SvT(4), [SRef(T1, b)
                                                for b in bits[:4]])))
        self.items.append(SAssign("a_%s" % s, SRef(SvT(4), s),
                                  SCat(SvT(4), [SRef(T1, b)
                                                for b in bits[4:]])))
        self.inst("fz_carry4", [("co", co), ("o", o), ("ci", cin),
                                ("di", di), ("s", s)])
        outs = []
        for k in range(4):
            for bus in (co, o):
                b = self.net("cb", "c", reads=[bus])
                self.items.append(SAssign("a_%s" % b, SRef(T1, b),
                                          SBsel(SvT(1), SRef(SvT(4), bus),
                                                SIdx(IDX, k))))
                outs.append(b)
        return outs[-2]   # CO[3]

    def ram(self):
        r = self.rng
        bits = [self.safe_net() for _ in range(5)]
        a = self.net("ra", "c", w=5, reads=bits)
        self.items.append(SAssign("a_%s" % a, SRef(SvT(5), a),
                                  SCat(SvT(5), [SRef(T1, b) for b in bits])))
        we, d = self.safe_net(), self.safe_net()
        o = self.net("rm", "c", reads=[a, we, d])
        self.inst("fz_ram32", [("o", o), ("wclk", "clk"),
                               ("we", we), ("d", d), ("a", a)],
                  [("init", r.below(1 << 31))])

    def clk_net(self):
        """A new clock net (derived in a cell)"""
        self.n += 1
        name = "dk%d" % self.n
        self.rank[name] = 0
        self.signals.append(SSignal(name, T1, net=True, kind="clk",
                                    times=_times()))
        return name

    def m1_shapes(self, ce):
        """Shapes of the M1 optimisations of the netlist engine: clocks
        derived in a cell (buffer, inverter, gate primitive, xor with a
        parameter, also one derived from another), two flip-flops on one
        derived clock, flip-flops of other cells on a derived clock, mixed
        polarities, and logic cells made of net declaration assignments
        (pull normalisation, mux chains, a carry).  Zero-delay clock
        derivation changes the derived clock in the Active region of the
        clk edge, before the NBA region, like clk itself, and every
        flip-flop output is delayed, so the designs stay race free."""
        r = self.r2
        self.m1_out = []
        for _ in range(r.range(1, 3)):
            src = r.choice(self.clks)
            co = self.clk_net()
            self.inst("fz_clkd", [("cko", co), ("c", src)],
                      [("mode", r.below(5)), ("neg", r.below(2))])
            self.clks.append(co)
        rst = lambda: "rst" if r.chance(75) else r.choice(self.ins)
        for _ in range(r.range(1, 3)):
            q0 = self.net("q", "q")
            q1 = self.net("q", "q")
            self.delayed_q += [q0, q1]
            self.m1_out += [q0, q1]
            self.inst("fz_dfx", [("q0", q0), ("q1", q1),
                                 ("c", r.choice(self.clks)),
                                 ("ce", ce if r.chance(70) else
                                  self.safe_net()),
                                 ("d0", self.safe_net()),
                                 ("d1", self.safe_net()), ("r", rst())],
                      [("init0", r.below(2)), ("init1", r.below(2)),
                       ("neg_clk", r.below(2)),
                       ("dq0", r.choice([100, 500, 1000])),
                       ("dq1", r.choice([100, 500, 1000, 2500]))])
        for _ in range(r.range(1, 2)):
            q0 = self.net("q", "q")
            q1 = self.net("q", "q")
            self.delayed_q += [q0, q1]
            self.m1_out += [q0, q1]
            self.inst("fz_dfy", [("q0", q0), ("q1", q1),
                                 ("c", r.choice(self.clks)),
                                 ("ce", ce if r.chance(70) else
                                  self.safe_net()),
                                 ("d0", self.safe_net()),
                                 ("d1", self.safe_net()), ("r", rst())],
                      [("mode", r.below(4)), ("other", r.below(2)),
                       ("init0", r.below(2)), ("init1", r.below(2))])
        # a plain flip-flop of another cell on a derived clock
        for _ in range(r.range(1, 2)):
            self.flop(ce, "rst", clk=r.choice(self.clks))
        # chains of logic cells of net declaration assignments
        ci = None
        for _ in range(r.range(2, 5)):
            ins = [self.any_net() for _ in range(4)]
            cin = ci if ci and r.chance(70) else self.any_net()
            carry = r.chance(50)
            o = self.net("l", "c", reads=ins + [cin])
            co = self.net("l", "c", reads=ins + [cin])
            self.inst("fz_lcx", [("o", o), ("co", co), ("i0", ins[0]),
                                 ("i1", ins[1]), ("i2", ins[2]),
                                 ("i3", ins[3]), ("ci", cin)],
                      [("init", r.below(1 << 16)),
                       ("carry_en", 1 if carry else 0)])
            ci = co
            self.m1_out += [o, co]

    def apart_pool(self):
        """Nets that cannot change in the same time step as the source nets
        of a path cell with sources a few picoseconds apart (100 to 250 ps
        after the clk edge): the inputs of the design (they change at the
        edge) and outputs of flip-flops 300 ps or more after a rising or
        any time after a falling edge.  Not the outputs of other path
        cells: their change times are not known here."""
        from . import gen_sdf
        off = gen_sdf.nominal_offsets(self.items)
        qn = dict(self.q)
        return list(self.ins) + [n for n, (e, d0) in off.items()
                                 if (e == "p" and d0 >= 300 or e == "n")
                                 and n in qn and qn[n] < 2
                                 and n not in self.act_clk]

    def multi_source(self):
        """A net driven by two buffers of one source (INTERCONNECT from
        either): x between the two delays (different, so the two changes of
        the net are in different time steps), read by a cell with paths"""
        r = self.r3
        for _ in range(r.range(1, 2)):
            cand = [n for n, dp in self.q if dp < 1 and n not in self.act_clk]
            src = r.choice(cand)
            da = r.choice([100, 200, 300])
            db = r.choice([x for x in (150, 250, 350, 450) if x != da])
            m = self.net("m", "q", 1)
            self.inst("fz_msrc", [("o", m), ("i", src)],
                      [("da", da), ("db", db)])
            ins = [m, r.choice(self.apart_pool())]
            o = self.net("l", "q", 1) if self.paths == "once" else \
                self.net("l", "c", reads=ins)
            self.inst("fz_lut2p", [("o", o), ("i0", ins[0]),
                                   ("i1", ins[1])],
                      [("init", r.below(16))])
            self.near_out.append(o)

    def near_pairs(self, ce):
        """Path cells whose sources change a few picoseconds apart: two
        flip-flops of clk on the same data with different delays (100 to
        250 ps, never equal, so that the state dependent paths of the cell
        do not depend on the order of two changes in a time step) feed a
        cell with module paths.  Path delays of 50 to 500 ps and pulse
        limits below them make the pending queue of the path output deeper
        than one."""
        r = self.r3
        self.near_out = []
        for _ in range(r.range(1, 3)):
            d = self.safe_net()
            dqa = r.choice([100, 150, 200])
            dqb = r.choice([x for x in (100, 150, 200, 250) if x != dqa])
            nets = []
            for dq in (dqa, dqb):
                q = self.net("q", "q")
                self.delayed_q.append(q)
                self.inst("fz_dff", [("q", q), ("c", "clk"), ("ce", ce),
                                     ("d", d), ("r", "rst")],
                          [("init", r.below(2)), ("is_c_inv", 0),
                           ("is_d_inv", r.below(2)), ("dq", dq)])
                nets.append(q)
            cand = [n for n, dp in self.q if dp < 2 and n not in self.act_clk]
            if r.chance(50):
                ins = nets
                o = self.net("l", "q", 1) if self.paths == "once" else \
                    self.net("l", "c", reads=ins)
                self.inst("fz_lut2p", [("o", o), ("i0", ins[0]),
                                       ("i1", ins[1])],
                          [("init", r.below(16))])
            else:
                pool = self.apart_pool()
                ins = nets + [r.choice(pool), r.choice(pool)]
                o = self.net("l", "q", 1) if self.paths == "once" else \
                    self.net("l", "c", reads=ins)
                self.inst("fz_lut4p", [("o", o)] +
                          [("i%d" % i, ins[i]) for i in range(4)],
                          [("init", r.below(1 << 16))])
            self.near_out.append(o)

    def m3_shapes(self, ce):
        """Shapes of the M3 optimisations (path cones in a netlist engine):
        cells with an unbalanced mux tree of net declarations, a single
        assign, a single always @*, a combinational UDP, a reconvergent gate
        cone of unequal depth, paths from only some of the inputs, constant
        inputs (time-zero events), and flip-flops clocked by a gated clock
        that goes through a cell with paths.  Delays are 50, 100 or 150 ps."""
        r = self.r4
        self.m3_out = []
        once = self.paths == "once"
        cand = [(n, dp) for n, dp in self.q if dp < 2 and n not in self.act_clk]
        for _ in range(r.range(3, 8)):
            kind = r.weighted([("fz_lutu", 25), ("fz_luta", 15),
                               ("fz_lutal", 15), ("fz_udpm", 15),
                               ("fz_recon", 20), ("fz_lutps", 10)])
            ins = []
            for _k in range(3):
                if r.chance(15):
                    ins.append((r.choice([self.z0, self.o1]), 0))
                else:
                    ins.append(r.choice(cand))
            names = [n for n, _ in ins]
            o = self.net("l", "q", max(dp for _, dp in ins) + 1) if once \
                else self.net("l", "c", reads=names)
            if kind == "fz_udpm":
                self.inst(kind, [("o", o), ("s", names[0]), ("a", names[1]),
                                 ("b", names[2])])
            else:
                self.inst(kind, [("o", o), ("i0", names[0]),
                                 ("i1", names[1]), ("i2", names[2])],
                          [("init", r.below(256))] if kind == "fz_lutu"
                          else [])
            self.m3_out.append(o)
        # gated clocks: the enable changes while clk is low (a flip-flop on
        # the falling edge), so the gated clock does not glitch
        from . import gen_sdf
        off = gen_sdf.nominal_offsets(self.items)
        dpool = list(self.ins) + [n for n, (e, d0) in off.items()
                                  if (e == "p" and d0 >= 300 or e == "n")
                                  and n in dict(self.q)
                                  and n not in self.act_clk]
        for _ in range(r.range(1, 2)):
            en = self.net("q", "q")
            self.delayed_q.append(en)
            self.inst("fz_dff", [("q", en), ("c", "clk"), ("ce", ce),
                                 ("d", self.safe_net()), ("r", "rst")],
                      [("init", r.below(2)), ("is_c_inv", 1),
                       ("is_d_inv", 0), ("dq", r.choice([100, 500, 1000]))])
            g = self.net("g", "c", reads=[en])
            self.inst("fz_clkand", [("go", g), ("c", "clk"), ("en", en)])
            for _k in range(r.range(1, 2)):
                q = self.net("qg", "q")
                self.delayed_q.append(q)
                self.inst("fz_dffgp", [("q", q), ("gc", g), ("ce", self.o1),
                                       ("d", r.choice(dpool)),
                                       ("r", self.z0)],
                          [("init", r.below(2))])
                self.m3_out.append(q)

    def generate(self):
        r = self.rng
        cycles = r.range(24, 48)
        rel = PERIOD * r.range(0, 3) + 7
        n_in = r.range(2, 6)
        ports = [SPort("clk", "in", T1), SPort("rst", "in", T1)]
        self.signals = [SSignal("clk", T1, net=True, kind="clk",
                                times=_times()),
                        _sig("rst")]
        ins = []
        for i in range(n_in):
            p = "in%d" % i
            ports.append(SPort(p, "in", T1))
            self.signals.append(_sig(p))
            self.q.append((p, 0))
            ins.append(p)
        self.ins = ins
        self.q.append(("rst", 0))
        ce = ins[0]

        self.z0 = "z0"
        self.o1 = "o1"
        self.rank[self.z0] = 0
        self.rank[self.o1] = 0
        self.signals.append(_sig(self.z0, kind="comb", rank=0))
        self.signals.append(_sig(self.o1, kind="comb", rank=0))
        self.items.append(SAssign("a_z0", SRef(T1, self.z0),
                                  SConst(T1, "0")))
        self.items.append(SAssign("a_o1", SRef(T1, self.o1),
                                  SConst(T1, "1")))

        n_ff = r.range(3, 20)
        n_lut = r.range(3, 30)
        for _ in range(r.range(1, 4)):
            self.flop(ce if r.chance(70) else self.safe_net(), "rst")
        # Always include delay-free sequential UDP flops (one driven directly
        # by an input so every seed toggles at posedge clk and tests Active
        # vs NBA ordering at #0)
        self.udp_flop(ce, "rst", kind=r.choice(["i0", "i1"]),
                      d=r.choice(ins))
        self.udp_flop(ce, "rst", kind="r")
        steps = (["ff"] * (n_ff - 1) + ["lut"] * n_lut +
                 ["uff"] * r.range(1, 5) + ["ulat"] * r.range(1, 4) +
                 ["buf"] * r.range(0, 5) + ["carry"] * r.range(0, 3) +
                 ["ram"] * r.range(0, 2))
        r.shuffle(steps)
        ci = None
        for st in steps:
            if st == "ff":
                self.flop(ce if r.chance(70) else self.safe_net(), "rst")
            elif st == "lut":
                self.lut()
            elif st == "uff":
                self.udp_flop(ce if r.chance(70) else self.safe_net(), "rst")
            elif st == "ulat":
                self.udp_latch()
            elif st == "buf":
                self.buf()
            elif st == "carry":
                ci = self.carry(ci if r.chance(50) else None)
            else:
                self.ram()
        self.m1_out = []
        self.near_out = []
        if not self.sdf:
            self.m1_shapes(ce)
        if self.paths and self.sdf != "C":
            self.near_pairs(ce)
        if self.sdf in ("D", "E"):
            self.multi_source()
        self.m3_out = []
        if self.paths and not self.sdf:
            self.m3_shapes(ce)
        if self.sdf == "C":
            # many instances of one cell: one shape of timing checks, the
            # limits of every instance set by the SDF file of its own
            from . import gen_sdf
            kind = self.r3.choice(gen_sdf.CHECK_CELLS)
            for _ in range(self.r3.range(5, 14)):
                self.flop(ce, "rst", kind=kind)
        # Flip-flops at the end too, so table outputs feed state
        for _ in range(r.range(1, 4)):
            self.flop(ce, "rst")

        # In S1P, add path-bearing FFs whose clock or async reset is driven
        # by combinational kernel logic that produces zero-delay glitches
        # (0->1->0 and 0->1->0->1 within a single time step)
        glt_outs = []
        if (self.paths is True or self.sdf == "E") and self.delayed_q:
            src = r.choice(self.delayed_q)
            gp = self.net("gp", "c", reads=[src])
            gd = self.net("gd", "c", reads=[src])
            gy = self.net("gy", "c", reads=[src])
            self.inst("fz_glt_p", [("g_pulse", gp), ("g_dbl", gd),
                                   ("y", gy), ("x", src)])
            # Async-reset FF reset by glitching 0->1->0 pulse
            qa = self.net("qa", "q")
            self.delayed_q.append(qa)
            glt_outs.append(qa)
            self.inst("fz_dffap", [("q", qa), ("c", "clk"), ("ce", ce),
                                   ("d", r.choice(ins)), ("ar", gp)],
                      [("init", r.below(2))])
            # FF clocked by glitching 0->1->0->1 (or 0->1->0) kernel signal
            qc = self.net("qc", "q")
            self.delayed_q.append(qc)
            glt_outs.append(qc)
            gclk = gd if r.chance(50) else gp
            self.inst("fz_dffgp", [("q", qc), ("gc", gclk), ("ce", self.o1),
                                   ("d", r.choice(ins)), ("r", self.z0)],
                      [("init", r.below(2))])

        pool = [n for n, _ in self.q if n not in ins and n != "rst"] + self.c
        want = min(len(pool), r.range(3, 10))
        must = [self.udp_init[0]] + glt_outs + self.vnets[:12] \
            + self.r2.sample(self.m1_out, min(len(self.m1_out), 4)) \
            + self.near_out + self.r4.sample(self.m3_out,
                                              min(len(self.m3_out), 4))
        other_udp = [n for n in self.udp_q if n not in must]
        if other_udp and want > len(must):
            must.append(r.choice(other_udp))
        rest = [n for n in pool if n not in must]
        outs = must + r.sample(rest, min(len(rest), max(0, want - len(must))))
        out_ports = []
        for k, n in enumerate(outs):
            p = "out%d" % k
            out_ports.append(p)
            ports.append(SPort(p, "out", T1))
            self.signals.append(_sig(p, rank=self.rank.get(n, 0) + 1))
            self.items.append(SAssign("a_%s" % p, SRef(T1, p), SRef(T1, n)))
            self.items.append(SMonitor("m_%s" % p, p))

        top = SModule("m0", ports, [], [], self.signals, self.items)
        mods = _library(rel, self.paths, self.sdf) + [top]

        inputs = []
        for p in ins:
            mode = r.weighted([("fall", 50), ("rise", 50)])
            vals = [r.bits(1, "01") if c == 0 or r.below(100) < 92 else
                    r.bits(1, "xz") for c in range(cycles)]
            inputs.append(SInput(p, mode, 0, vals))
        act_obs = ('  always @(posedge clk) begin #0; '
                   '$display("FZ R %%0d act %%b", $time, {%s}); end'
                   % ", ".join(out_ports))
        tb = STb(PERIOD, cycles, [SClock("clk", PERIOD // 2, PERIOD // 2)],
                 STbReset("rst", "1", 3, PERIOD * r.range(1, 3) + 3),
                 inputs, Observe(vcd=False, monitors=True, sampler=True,
                                 final=True), [],
                 extra=["  fz_gsr fz_gsr();", act_obs])
        feats = ["netlist", "obs:full"]
        tier = ("S1Q" if self.paths == "once" else "S1P") if self.paths \
            else "S1N"
        if self.sdf:
            tier = "S1" + self.sdf
            feats.append("paths:once" if self.paths == "once" else "paths:any")
        return SvCase(1, self.seed, tier,
                      "netlist", feats, False,
                      SDesign("m0", mods), tb)


def generate(seed, paths=False, sdf=None):
    return NlGen(seed, paths, sdf).generate()
