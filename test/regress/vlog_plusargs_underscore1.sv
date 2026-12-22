// Check $value$plusargs with underscore-only numeric inputs across radices,
// as well as empty inputs and valid numbers containing underscores.
module vlog_plusargs_underscore1;
  logic [7:0] d1, d2, b1, o1, h1, e1, ok1;
  int errs = 0;

  task automatic check(logic [7:0] got, logic [7:0] exp, string what);
    if (got !== exp) begin
      $display("FAILED %s: got %b exp %b", what, got, exp);
      errs++;
    end
  endtask

  initial begin
    d1 = 8'd0;
    d2 = 8'd0;
    b1 = 8'd0;
    o1 = 8'd0;
    h1 = 8'd0;
    e1 = 8'h5a;
    ok1 = 8'd0;

    if (!$value$plusargs("d1=%d", d1)) errs++;
    if (!$value$plusargs("d2=%d", d2)) errs++;
    if (!$value$plusargs("b1=%b", b1)) errs++;
    if (!$value$plusargs("o1=%o", o1)) errs++;
    if (!$value$plusargs("h1=%h", h1)) errs++;
    if (!$value$plusargs("e1=%d", e1)) errs++;
    if (!$value$plusargs("ok1=%d", ok1)) errs++;

    check(d1, 8'bx, "d1_single_underscore");
    check(d2, 8'bx, "d2_multi_underscore");
    check(b1, 8'bx, "b1_underscore");
    check(o1, 8'bx, "o1_underscore");
    check(h1, 8'bx, "h1_underscore");
    check(e1, 8'd0, "e1_empty");
    check(ok1, 8'd42, "ok1_valid");

    if (errs == 0)
      $display("PASSED");
    else
      $fatal(1, "failed with %0d errors", errs);
  end
endmodule
