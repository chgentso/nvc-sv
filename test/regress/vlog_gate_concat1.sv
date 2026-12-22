// Test concatenation output terminals on single gate instances
// (IEEE 1800-2017 28.3).
module vlog_gate_concat1;
  reg a, b, en;
  wire y_not, y_buf, y_and, y_or, y_dly;
  wire hi_not, lo_not, hi_buf, lo_buf;
  wire [1:0] bus;
  wire e_hi, e_lo, n_lo;
  wire p_hi, p_lo, pd_hi, pd_lo;
  logic comb_out;
  int errs = 0;

  not    g_not ({y_not}, a);
  buf    g_buf ({y_buf}, a);
  and    g_and ({y_and}, a, b);
  or     g_or  ({y_or}, a, b);
  not #2 g_dly ({y_dly}, a);

  not g_not2 ({hi_not, lo_not}, a);
  buf g_buf2 ({hi_buf, lo_buf}, a);
  not g_bus  ({bus[1], bus[0]}, a);

  bufif1 g_bif ({e_hi, e_lo}, a, en);
  notif1 g_nif ({n_lo}, a, en);

  pullup   g_pu ({p_hi, p_lo});
  pulldown g_pd ({pd_hi, pd_lo});

  always_comb comb_out = y_not ^ y_and;

  task automatic chk(logic got, logic exp, string msg);
    if (got !== exp) begin
      $display("FAIL %s: got %b exp %b", msg, got, exp);
      errs++;
    end
  endtask

  initial begin
    a = 1'b0; b = 1'b0; en = 1'b0;
    #5;
    chk(y_not,  1'b1, "not 0");
    chk(y_buf,  1'b0, "buf 0");
    chk(y_and,  1'b0, "and 00");
    chk(y_or,   1'b0, "or 00");
    chk(y_dly,  1'b1, "dly 0");
    chk(hi_not, 1'b0, "not2 hi 0");
    chk(lo_not, 1'b1, "not2 lo 0");
    chk(hi_buf, 1'b0, "buf2 hi 0");
    chk(lo_buf, 1'b0, "buf2 lo 0");
    chk(bus[1], 1'b0, "bus[1] 0");
    chk(bus[0], 1'b1, "bus[0] 0");
    chk(e_hi,   1'b0, "bif hi off");
    chk(e_lo,   1'bz, "bif lo off");
    chk(n_lo,   1'bz, "nif lo off");
    chk(p_hi,   1'b1, "pu hi");
    chk(p_lo,   1'b1, "pu lo");
    chk(pd_hi,  1'b0, "pd hi");
    chk(pd_lo,  1'b0, "pd lo");
    chk(comb_out, 1'b1, "comb 00");

    a = 1'b1; b = 1'b1; en = 1'b1;
    #1;
    chk(y_dly,  1'b1, "dly before edge");
    #4;
    chk(y_not,  1'b0, "not 1");
    chk(y_buf,  1'b1, "buf 1");
    chk(y_and,  1'b1, "and 11");
    chk(y_or,   1'b1, "or 11");
    chk(y_dly,  1'b0, "dly 1");
    chk(hi_not, 1'b0, "not2 hi 1");
    chk(lo_not, 1'b0, "not2 lo 1");
    chk(hi_buf, 1'b0, "buf2 hi 1");
    chk(lo_buf, 1'b1, "buf2 lo 1");
    chk(bus[1], 1'b0, "bus[1] 1");
    chk(bus[0], 1'b0, "bus[0] 1");
    chk(e_hi,   1'b0, "bif hi on");
    chk(e_lo,   1'b1, "bif lo on");
    chk(n_lo,   1'b0, "nif lo on");
    chk(comb_out, 1'b1, "comb 11");

    a = 1'bx; en = 1'b1;
    #5;
    chk(y_not,  1'bx, "not x");
    chk(hi_not, 1'b0, "not2 hi x");
    chk(lo_not, 1'bx, "not2 lo x");
    chk(e_lo,   1'bx, "bif lo x");
    chk(n_lo,   1'bx, "nif lo x");

    if (errs == 0)
      $display("PASSED");
    else
      $display("FAILED errs=%0d", errs);
  end
endmodule
