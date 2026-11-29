// The index of a hierarchical reference to a generate block array may be
// an expression of constants
`define N 3
module vlog_genidx1_leaf #(parameter V = 0);
   wire [3:0] q = V;
endmodule

module vlog_genidx1_mid;
   for (genvar i = 0; i < `N; i++) begin : g
      vlog_genidx1_leaf #(.V(i + 4)) l();
   end
endmodule

module vlog_genidx1;
   vlog_genidx1_mid u();
   localparam P = 3;
   wire [3:0] a = u.g[`N-1].l.q;
   wire [3:0] b = u.g[P-2].l.q;
   wire [3:0] c = u.g[(P-1)*1].l.q;
   wire [3:0] d = u.g[0].l.q;

   initial #1 $display("%0d %0d %0d %0d", a, b, c, d);
endmodule
