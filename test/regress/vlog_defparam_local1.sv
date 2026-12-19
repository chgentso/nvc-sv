// Copyright (C) 2026  Christos Gentsos
//
// SPDX-License-Identifier: GPL-3.0-or-later

module vlog_defparam_local1;
  parameter [1:0] c = 2'd1;
  defparam c = 2'd2;
  initial begin
    if (c === 2'd2) $display("PASSED");
    else $display("FAILED %0d", c);
  end
endmodule
