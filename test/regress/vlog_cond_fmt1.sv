// Conditional expression with string literal branches used as a format string
// in $sformatf, $sformat, $swrite, and $display.
module vlog_cond_fmt1;
  initial begin
    automatic logic c = 1'b1;
    automatic logic c2 = 1'b0;
    automatic string s;
    automatic reg [8*16-1:0] vec;

    s = $sformatf(c ? "hi=%0d" : "lo=%0d", 42);
    if (s != "hi=42") $fatal(1, "FAIL sformatf true: '%s'", s);

    c = 1'b0;
    s = $sformatf(c ? "hi=%0d" : "lo=%0d", 42);
    if (s != "lo=42") $fatal(1, "FAIL sformatf false: '%s'", s);

    // Nested conditional format string
    s = $sformatf(c ? "a=%0d" : (c2 ? "b=%0d" : "c=%0d"), 7);
    if (s != "c=7") $fatal(1, "FAIL nested: '%s'", s);

    // Different-length branches with $sformat and $swrite
    c = 1'b1;
    $sformat(s, c ? "x=%0h" : "longer=%0h", 8'hab);
    if (s != "x=ab") $fatal(1, "FAIL sformat: '%s'", s);

    c = 1'b0;
    $swrite(s, c ? "x=%0h" : "longer=%0h", 8'hcd);
    if (s != "longer=cd") $fatal(1, "FAIL swrite: '%s'", s);

    // Unknown condition on distinct string literals produces empty format string
    c = 1'bx;
    s = $sformatf(c ? "a" : "b");
    if (s != "") $fatal(1, "FAIL x-cond: '%s'", s);

    // Integral context still works for c ? "a" : "b"
    c = 1'b1;
    vec = c ? "AB" : "CD";
    if (vec !== 128'h4142) $fatal(1, "FAIL integral ctx: %h", vec);

    $display(c ? "PASS %0s" : "FAIL %0s", "OK");
  end
endmodule
