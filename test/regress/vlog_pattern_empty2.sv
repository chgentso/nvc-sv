// The default '{} of a parameter array whose size is another parameter
// is not checked before the instance gives the size, and it is not used
// when the instance overrides the array

module empty2_sub #(parameter int n = 0, parameter int p[n] = '{},
                    parameter int q[n + 1] = '{default: 3}) ();
  initial begin
    #(n);
    $display("n=%0d first=%0d last=%0d q=%0d", n, p[0], p[n - 1], q[n]);
  end
endmodule

module vlog_pattern_empty2;
  localparam int L = 2;
  empty2_sub #(.n(L), .p('{5, 6})) u1();
  empty2_sub #(.n(3), .p('{7, 8, 9})) u2();
endmodule
