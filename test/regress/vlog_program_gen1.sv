// Verify generate constructs and inherited automatic lifetime inside program
// blocks (IEEE 1800-2017 24.3 / A.1.7).

program automatic prog_gen;
  if (1) begin : g1
    function int inc_auto(int x);
      int n = 1;
      n = n + x;
      return n;
    endfunction
  end

  initial begin
    if (g1.inc_auto(5) !== 6 || g1.inc_auto(5) !== 6)
      $fatal(1, "program generate automatic function mismatch");
    $display("PASSED");
  end
endprogram

module vlog_program_gen1;
  prog_gen u_prog();
endmodule
