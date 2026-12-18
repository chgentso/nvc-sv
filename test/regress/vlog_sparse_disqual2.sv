`timescale 1ns/1ns

package vlog_sparse_disqual2_pk;
  class cfg_c;
    virtual vlog_sparse_disqual2_if vif;
  endclass

  class drv_c;
    cfg_c cfg = new;
    function logic [7:0] read_at(int idx);
      return cfg.vif.arr[idx];
    endfunction
  endclass
endpackage

interface vlog_sparse_disqual2_if #(parameter int W = 8);
  logic [W-1:0] arr [0:3];
  initial begin
    arr[0] = 8'h12;
    arr[1] = 8'h34;
    arr[2] = 8'h56;
    arr[3] = 8'h78;
  end
endinterface

module vlog_sparse_disqual2_vif;
  vlog_sparse_disqual2_if #(8) i();
  vlog_sparse_disqual2_pk::drv_c d = new;

  initial begin
    d.cfg.vif = i;
    #1;
    if (d.read_at(0) !== 8'h12 || d.read_at(2) !== 8'h56) begin
      $display("FAIL: arr[0]=%h arr[2]=%h", d.read_at(0), d.read_at(2));
      $finish(1);
    end
    $display("PASSED");
  end
endmodule

module vlog_sparse_disqual2_ref;
  bit ck;
  int ea [0:3];
  int eb [0:3];

  covergroup cg (ref int r) @(posedge ck);
    cp : coverpoint r {
      bins lo = {[0:9]};
      bins hi = {[10:19]};
    }
  endgroup

  class holder;
    function new(ref int x);
      x = 42;
    endfunction
  endclass

  cg c1 = new(ea[1]);
  holder h;

  initial begin
    ea[1] = 5;  #1 ck = 1; #1 ck = 0;
    ea[1] = 15; #1 ck = 1; #1 ck = 0;
    h = new(eb[2]);
    if (c1.get_inst_coverage() < 99.9 || eb[2] !== 42) begin
      $display("FAIL: cov=%0.2f eb[2]=%0d", c1.get_inst_coverage(), eb[2]);
      $finish(1);
    end
    $display("PASSED");
  end
endmodule
