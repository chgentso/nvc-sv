// Regression test for R23-1: null SV event handles must not crash on trigger,
// NBA trigger, .triggered, @(e), @(a or e), wait(e.triggered), or wait_order.

module r20320_sv_event;
  event a, e;
  int woken = 0;

  initial begin
    e = null;

    if (e.triggered !== 1'b0)
      $fatal(1, "null event .triggered should be 0");

    // IEEE 1800-2017 15.5.5.2: triggering a null event has no effect
    -> e;
    ->> e;
    ->> #1 e;
    #2;

    if (e.triggered !== 1'b0)
      $fatal(1, "null event .triggered after trigger should still be 0");

    // @(a or e) with null e must wake on ->a without crashing
    fork
      begin
        @(a or e);
        woken = 1;
      end
    join_none
    #1 -> a;
    #1;
    if (woken !== 1)
      $fatal(1, "@(a or null_event) failed to wake on ->a");

    // Waiting directly on null event / wait_order with null must not crash
    fork : null_waits
      begin @(e); end
      begin wait(e.triggered); end
      begin wait_order(a, e) ; else ; end
    join_none
    #1 -> a;
    #1;
    disable null_waits;

    $display("PASSED");
    $finish;
  end
endmodule
