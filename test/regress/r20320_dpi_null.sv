// DPI-C regression test: NULL pointer return for packed vector must fail
// cleanly instead of dereferencing NULL.
module r20320_dpi_null;
  import "DPI-C" function logic [95:0] r20320_null_lvec();

  logic [95:0] v;

  initial begin
    v = r20320_null_lvec();
    $display("FAILED: got %h", v);
  end
endmodule
