module str_src(input x, output y);
  assign (weak0, weak1) y = x;
endmodule

module str_sink(input x);
endmodule

module vlog_str_hier1;
  reg d;
  wire w;
  reg [23:0] s;

  str_src u_src(.x(d), .y(w));
  str_sink u_sink(.x(w));

  initial begin
    d = 1'b0; #1;
    $sformat(s, "%v", u_src.y);  if (s !== "We0") $fatal(1, "FAIL src0 %s", s);
    $sformat(s, "%v", w);        if (s !== "We0") $fatal(1, "FAIL w0 %s", s);
    $sformat(s, "%v", u_sink.x); if (s !== "We0") $fatal(1, "FAIL sink0 %s", s);

    d = 1'b1; #1;
    $sformat(s, "%v", u_src.y);  if (s !== "We1") $fatal(1, "FAIL src1 %s", s);
    $sformat(s, "%v", w);        if (s !== "We1") $fatal(1, "FAIL w1 %s", s);
    $sformat(s, "%v", u_sink.x); if (s !== "We1") $fatal(1, "FAIL sink1 %s", s);

    $display("PASSED");
  end
endmodule
