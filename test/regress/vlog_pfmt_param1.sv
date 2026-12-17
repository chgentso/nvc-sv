// %p of unpacked arrays whose size is set by a parameter of the instance
module pfmt_param1_sub #(parameter int n = 2, parameter int p[n] = '{4, 5}) ();
   int v[n];
   int w[n-1:0];
   int x[2][n];
   localparam string s = $sformatf("%p", p);

   initial begin
      #(n);
      foreach (v[i]) v[i] = i + 10;
      foreach (w[i]) w[i] = i + 20;
      foreach (x[i, j]) x[i][j] = i * 10 + j;
      $display("n=%0d p=%p v=%p w=%p", n, p, v, w);
      $display("n=%0d x=%p x1=%0p s=%s", n, x, x[1], s);
   end
endmodule

module vlog_pfmt_param1;
   pfmt_param1_sub #(.n(3), .p('{7, 8, 9})) s3();
   pfmt_param1_sub s2();
   pfmt_param1_sub #(.n(4), .p('{default: 1})) s4();
endmodule
