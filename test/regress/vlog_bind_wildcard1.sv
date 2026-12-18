// Copyright (C) 2026  Christos Gentsos
//
// SPDX-License-Identifier: GPL-3.0-or-later

interface bind_if;
  int tag = 7;
endinterface

module vlog_bind_wildcard1;
  logic clk = 0;
  logic [7:0] a = 8'h11;
  logic [7:0] b = 8'h22;

  localparam int P1 = 8'h01;
  localparam int P2 = 8'h02;

  later_tgt #(.P1(8'h41)) u_tgt (.clk(clk));

  bind later_tgt checker_mod #(.P1(P1), .P2(P2)) u_chk (
    .b(b),
    .*
  );

  bind later_tgt bind_if u_bif ();

  typedef virtual bind_if vif_t;

  initial begin
    #1;
    clk = 1'b1;
    #1;
    begin
      automatic vif_t vif = vlog_bind_wildcard1.u_tgt.u_bif;
      if (vif.tag !== 7)
        $fatal(1, "bound interface tag mismatch: %0d", vif.tag);
    end
    $display("PASSED");
  end
endmodule

module later_tgt #(
  parameter int P1 = 8'h31,
  parameter int P2 = 8'h32
) (
  input logic clk
);
  logic [7:0] a = 8'hAA;
  logic [7:0] b = 8'hBB;
endmodule

module checker_mod #(
  parameter int P1 = 8'h91,
  parameter int P2 = 8'h92,
  parameter int P3 = 8'h93
) (
  input logic       clk,
  input logic [7:0] a,
  input logic [7:0] b
);
  always @(posedge clk) begin
    if (P1 !== 8'h41 || P2 !== 8'h32 || P3 !== 8'h93)
      $fatal(1, "param mismatch: %h %h %h", P1, P2, P3);
    if (a !== 8'hAA || b !== 8'hBB)
      $fatal(1, "port mismatch: a=%h b=%h", a, b);
  end
endmodule
