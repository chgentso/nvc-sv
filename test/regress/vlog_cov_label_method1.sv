// Test coverpoint labels matching expression names, implicit single-identifier
// coverpoint names, grouped ref formals, and out-of-range empty bins.
module vlog_cov_label_method1;
  bit [3:0] sig_a;
  bit       toggle;

  covergroup cg_basic;
    coverpoint sig_a;
    toggle: coverpoint (toggle) {
      bins lo = {0};
      bins hi = {1};
    }
    ax: cross sig_a, toggle;
  endgroup

  int xv, yv;
  covergroup cg_ref(int xb, yb, ref int x, y);
    coverpoint x {
      bins b[] = {[0:3]} with (item <= xb);
    }
    coverpoint y {
      bins b[] = {[0:3]} with (item <= yb);
    }
  endgroup

  covergroup cg_oob with function sample(bit [3:0] v);
    weighted: coverpoint v {
      bins none = {[20:30]};
    }
    unweighted: coverpoint v {
      option.weight = 0;
      bins none = {[20:30]};
    }
  endgroup

  function automatic void chk(string tag, real got, real exp);
    if (got < exp - 0.02 || got > exp + 0.02) begin
      $display("FAILED %s: got=%0.2f exp=%0.2f", tag, got, exp);
      $stop;
    end
  endfunction

  initial begin
    automatic cg_basic cb = new;
    automatic cg_ref cr = new(1, 2, xv, yv);
    automatic cg_oob co = new;

    sig_a = 4'd0; toggle = 1'b0; cb.sample();
    sig_a = 4'd1; toggle = 1'b1; cb.sample();
    chk("sig_a", cb.sig_a.get_inst_coverage(), 12.50);
    chk("sig_a_noparen", cb.sig_a.get_inst_coverage, 12.50);
    chk("toggle", cb.toggle.get_inst_coverage(), 100.00);
    chk("ax", cb.ax.get_inst_coverage(), 6.25);

    xv = 0; yv = 0; cr.sample();
    xv = 1; yv = 2; cr.sample();
    chk("ref_x", cr.x.get_inst_coverage(), 100.00);
    chk("ref_y", cr.y.get_inst_coverage(), 66.67);
    chk("ref_cg", cr.get_inst_coverage(), 83.33);

    co.sample(4'd1);
    chk("oob_w", co.weighted.get_inst_coverage(), 0.00);
    chk("oob_u", co.unweighted.get_inst_coverage(), 100.00);

    $display("PASSED");
  end
endmodule
