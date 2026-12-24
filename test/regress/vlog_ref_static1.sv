// Verify IEEE 1800-2023 13.5.2 'ref static' subroutine arguments, including
// non-blocking assignments and static local variable initializers.

module vlog_ref_static1;
  logic a = 1'b1;
  logic b = 1'b0;

  task automatic drive_nba(ref static logic sig, input logic val);
    sig <= val;
  endtask

  function automatic logic read_ref(ref static logic x, y);
    static logic captured = y;
    return x ^ captured;
  endfunction

  initial begin
    logic res;
    res = read_ref(a, b);
    drive_nba(b, 1'b1);
    #1;
    if (b !== 1'b1)
      $fatal(1, "ref static NBA mismatch: b=%b", b);
    $display("PASSED");
  end
endmodule
