// Copyright (C) 2026  Christos Gentsos
//
// SPDX-License-Identifier: GPL-3.0-or-later

module tri1_inout_sub(inout tri1 z);
endmodule

module tri0_inout_sub(inout tri0 z);
endmodule

module tri_pair_sub(inout tri1 p_hi, p_hi2, input logic en);
  assign p_hi  = en ? 1'b0 : 1'bz;
  assign p_hi2 = en ? 1'b0 : 1'bz;
endmodule

module tri_nonansi_sub(a, b);
  inout tri1 a;
  output tri0 b;
endmodule

module tri_out_range_sub(
  input  logic       en,
  output tri1  [3:0] up_desc,
  output tri0  [0:3] dn_asc
);
  assign up_desc = en ? 4'bzzzz : 4'b0101;
  assign dn_asc  = en ? 4'bzzzz : 4'b1010;
endmodule

module vlog_tri_resolve1;
  // 1. Full 16-entry IEEE 1800-2017 Table 6-3 (wand/triand) and Table 6-4 (wor/trior)
  logic [15:0] a, b;
  wand   [15:0] w_and;
  triand [15:0] t_and;
  wor    [15:0] w_or;
  trior  [15:0] t_or;

  assign w_and = a;
  assign w_and = b;
  assign t_and = a;
  assign t_and = b;
  assign w_or  = a;
  assign w_or  = b;
  assign t_or  = a;
  assign t_or  = b;

  // 2. tri0 / tri1 ports (ANSI, grouped, non-ANSI)
  tri n_up, n_dn, n_p1, n_p2, n_na, n_nb;
  logic p_en = 1'b0;
  tri1_inout_sub u_up(.z(n_up));
  tri0_inout_sub u_dn(.z(n_dn));
  tri_pair_sub u_pair(.p_hi(n_p1), .p_hi2(n_p2), .en(p_en));
  tri_nonansi_sub u_na(.a(n_na), .b(n_nb));

  // 3. tri0 / tri1 output ports connected to parent part-selects with contention
  logic r_en = 1'b0;
  wire [7:0] bus_up;
  wire [0:7] bus_dn;
  tri_out_range_sub u_rng(.en(r_en), .up_desc(bus_up[5:2]), .dn_asc(bus_dn[2:5]));
  assign bus_up[7:6] = 2'b10;
  assign bus_up[5:2] = r_en ? 4'b0010 : 4'bzzzz;
  assign bus_up[1:0] = 2'b01;
  assign bus_dn[0:1] = 2'b01;
  assign bus_dn[2:5] = r_en ? 4'b1101 : 4'bzzzz;
  assign bus_dn[6:7] = 2'b10;

  // Encode 0,1,x,z across all 16 pairs
  localparam logic [15:0] A_PAT = 16'b0000_1111_xxxx_zzzz;
  localparam logic [15:0] B_PAT = 16'b01xz_01xz_01xz_01xz;
  localparam logic [15:0] EXP_AND = 16'b0000_01x1_0xxx_01xz;
  localparam logic [15:0] EXP_OR  = 16'b01x0_1111_x1xx_01xz;

  initial begin
    a = A_PAT;
    b = B_PAT;
    #1;
    if (w_and !== EXP_AND || t_and !== EXP_AND)
      $fatal(1, "wand/triand mismatch: w=%b t=%b exp=%b", w_and, t_and, EXP_AND);
    if (w_or !== EXP_OR || t_or !== EXP_OR)
      $fatal(1, "wor/trior mismatch: w=%b t=%b exp=%b", w_or, t_or, EXP_OR);

    // Reverse driver order to check symmetry
    a = B_PAT;
    b = A_PAT;
    #1;
    if (w_and !== EXP_AND || t_and !== EXP_AND)
      $fatal(1, "wand/triand symmetric mismatch: w=%b t=%b exp=%b", w_and, t_and, EXP_AND);
    if (w_or !== EXP_OR || t_or !== EXP_OR)
      $fatal(1, "wor/trior symmetric mismatch: w=%b t=%b exp=%b", w_or, t_or, EXP_OR);

    // tri1/tri0 inout and non-ANSI ports pull parent tri nets
    if (n_up !== 1'b1 || n_dn !== 1'b0)
      $fatal(1, "tri1/tri0 inout mismatch: up=%b dn=%b", n_up, n_dn);
    if (n_p1 !== 1'b1 || n_p2 !== 1'b1)
      $fatal(1, "grouped tri1 inout mismatch: p1=%b p2=%b", n_p1, n_p2);
    if (n_na !== 1'b1 || n_nb !== 1'b0)
      $fatal(1, "non-ANSI tri1/tri0 mismatch: a=%b b=%b", n_na, n_nb);

    p_en = 1'b1;
    #1;
    if (n_p1 !== 1'b0 || n_p2 !== 1'b0)
      $fatal(1, "grouped tri1 driven low mismatch: p1=%b p2=%b", n_p1, n_p2);

    // Output port range pulls: child drives strong when r_en=0
    if (bus_up !== 8'b10_0101_01 || bus_dn !== 8'b01_1010_10)
      $fatal(1, "output tri range driven mismatch: up=%b dn=%b", bus_up, bus_dn);

    // When r_en=1, child releases to tri1/tri0 pull and parent strong driver wins
    r_en = 1'b1;
    #1;
    if (bus_up !== 8'b10_0010_01 || bus_dn !== 8'b01_1101_10)
      $fatal(1, "output tri range pull-dominance mismatch: up=%b dn=%b", bus_up, bus_dn);

    $display("PASSED");
  end
endmodule
