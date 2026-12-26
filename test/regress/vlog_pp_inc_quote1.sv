// Macro-stringified include paths (`include `"dir/file`" per IEEE 1800-2017 22.4/22.5.1)
`define inc_file(dir, name) `include `"dir/name`"

`inc_file(svinc/a/b, m.vh)

module vlog_pp_inc_quote1;
  wire [7:0] o;
  svincrel_m u(.o(o));
  initial begin
    #1;
    if (o !== 8'hff)
      $fatal(1, "expected 8'hff, got %h", o);
    $display("PASSED");
    $finish;
  end
endmodule
