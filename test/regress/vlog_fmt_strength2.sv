module vlog_fmt_strength2;
  wire w;
  wire [1:0] v;
  wire p;
  wire z;
  tri t;
  assign (weak0, weak1) w = 1;
  assign (pull1, pull0) v = 2'b10;
  pullup (p);
  assign z = 1'bz;
  string fmt = "%v";
  string s;
  integer fd;
  initial begin
    #1;
    $display(fmt, w);
    $display(fmt, v[1]);
    $display(fmt, v[0]);
    $display(fmt, p);
    $display(fmt, z);
    $display(fmt, t);
    $display({"w=", fmt}, w);
    $display(1 ? fmt : "x", v[1]);
    $sformat(s, fmt, v[0]);
    $display("sformat %s", s);
    s = $sformatf(fmt, v[1]);
    $display("sformatf %s", s);
    $fdisplay(32'h80000001, fmt, w);
    $display("literal %b %0d", v[1], v[0]);
  end
endmodule
