// %p shows a conditional expression of unpacked arrays element by
// element (IEEE 1800-2017 21.2.1.7 and 11.4.11)
module vlog_condfmt1_dut(input logic c, output string o);
  logic [3:0] m[3] = '{1, 2, 3}, n[3] = '{1, 5, 6};
  always_comb o = $sformatf("%p", c ? m : n);
endmodule

module vlog_condfmt1;
  int a[2] = '{1, 2}, b[2] = '{3, 4};
  typedef int iarr_t[2];
  iarr_t ta = '{7, 8};
  string s1[2] = '{"x", "y"}, s2[2] = '{"x", "q"};
  int q1[$] = '{1}, q2[$] = '{2, 3};
  int d2a[2][2] = '{'{1, 2}, '{3, 4}}, d2b[2][2] = '{'{1, 0}, '{3, 4}};
  logic c = 1, k = 1;
  string str, o;

  vlog_condfmt1_dut d(.c, .o);

  initial begin
    $display("int: %p %0p", c ? a : b, !c ? a : b);
    $display("typedef: %p", c ? ta : a);
    $display("string: %p", c ? s1 : s2);
    $display("queue: %p", c ? q1 : q2);
    $display("2d: %p", c ? d2a : d2b);
    $display("nested: %p", c ? (k ? b : a) : a);
    str = $sformatf("%p", !c ? a : b);
    $display("sformatf: %s", str);
    c = 1'bx;
    $display("x: %p %p %p", c ? a : a, c ? s1 : s2, c ? d2a : d2b);
    #1 $display("dut x: %s", o);
    c = 0;
    #1 $display("dut 0: %s", o);
  end
endmodule
