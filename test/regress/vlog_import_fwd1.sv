// Copyright (C) 2026  Christos Gentsos
//
// SPDX-License-Identifier: GPL-3.0-or-later

module vlog_import_fwd1;
  import vlog_import_fwd1_pkg::*;
  my_t v = K;
  initial begin
    if (v === 8'd42) $display("PASSED");
    else $display("FAILED %0d", v);
  end
endmodule

package vlog_import_fwd1_pkg;
  typedef logic [7:0] my_t;
  localparam my_t K = 8'd42;
endpackage
