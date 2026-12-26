package prog_spec_pkg;
  class Box #(int W = 8);
    bit [W-1:0] v;
    function new(bit [W-1:0] init = 0);
      v = init;
    endfunction
  endclass
endpackage

program prog_spec_test;
  import prog_spec_pkg::*;
  initial begin
    Box #(16) b = new(16'h1234);
    if (b.v !== 16'h1234)
      $fatal(1, "bad v=%h", b.v);
    $display("PASSED");
  end
endprogram

module vlog_program_spec1;
  prog_spec_test u();
endmodule
