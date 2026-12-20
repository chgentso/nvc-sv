//
//  Copyright (C) 2026  Christos Gentsos
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//

module vlog_island_bind_hier1_dut #(
  parameter int N = 16
) (
  input  logic [31:0] req_i,
  input  logic [31:0] cfg_i [N],
  output logic [31:0] res_o,
  output logic        any_o
);
  logic [N-1:0] eq;
  logic [N-1:0] gt;
  logic [N-1:0] lt;
  logic [N-1:0] m_all;
  logic [N-1:0] p_chk;

  function automatic logic check_fn(logic [31:0] a, logic [31:0] b, logic m);
    logic [31:0] x;
    logic [31:0] y;
    logic [31:0] z;
    x = a ^ b;
    y = (x + 32'h12345678) ^ {x[15:0], x[31:16]};
    z = (y & a) | (~y & b);
    return m & (^z ^ x[0] ^ y[3]);
  endfunction

  // Duplicate pure generate-local checks so the component exceeds
  // NVC_ISLAND_MAX_NODES (8000) and exercises atom-grouped partitioning.
  for (genvar r = 0; r < N; r++) begin : g_regions
    logic unused_local;
    assign eq[r] = (req_i[31:2] == cfg_i[r][31:2]);
    assign gt[r] = (req_i[31:2] >  cfg_i[r][31:2]);
    assign lt[r] = (req_i[31:2] <  cfg_i[r][31:2]);
    always_comb begin
      case (cfg_i[r][1:0])
        2'b00:   m_all[r] = 1'b0;
        2'b01:   m_all[r] = eq[r];
        2'b10:   m_all[r] = gt[r] & lt[r];
        default: m_all[r] = eq[r] | (gt[r] & ~lt[r]);
      endcase
    end
    assign p_chk[r] = check_fn(req_i, cfg_i[r], m_all[r]);
    assign unused_local = ^{eq[r], gt[r], lt[r], m_all[r], p_chk[r]};
    for (genvar k = 0; k < 24; k++) begin : g_pad
      logic pad_bit;
      assign pad_bit = (cfg_i[r][k] ^ req_i[k]) & (m_all[r] | eq[r] | gt[r] | lt[r]);
    end
  end

  assign res_o = {{(32-N){1'b0}}, p_chk};
  assign any_o = |m_all;
endmodule

interface vlog_island_bind_hier1_obs #(
  parameter int N = 16
) (
  input logic any_i
);
  logic [N-1:0] obs_m;
  logic [N-1:0] obs_p;
  assign obs_m = vlog_island_bind_hier1_dut.m_all;
  assign obs_p = vlog_island_bind_hier1_dut.p_chk;
endinterface

module vlog_island_bind_hier1;
  localparam int N = 16;
  logic [31:0] req;
  logic [31:0] cfg [N];
  logic [31:0] res;
  logic        any;

  bind vlog_island_bind_hier1_dut vlog_island_bind_hier1_obs #(.N(N)) u_obs (
    .any_i(any_o)
  );

  vlog_island_bind_hier1_dut #(.N(N)) u_dut (
    .req_i(req),
    .cfg_i(cfg),
    .res_o(res),
    .any_o(any)
  );

  initial begin
    for (int i = 0; i < N; i++)
      cfg[i] = (i * 32'h10) | (i & 3);

    for (int t = 0; t < 4; t++) begin
      req = t * 32'h20;
      #1;
      $display("t=%0d res=%08x any=%0b obs_m=%04x obs_p=%04x",
               t, res, any, u_dut.u_obs.obs_m, u_dut.u_obs.obs_p);
    end
    $display("PASS");
    $finish;
  end
endmodule
