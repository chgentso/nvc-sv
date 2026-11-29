// Conditional expression choosing between assignment patterns of an
// unpacked array
module vlog_condpat1 #(parameter t = 1);
   localparam int pa[2:0] = t ? '{1, 2, 3} : '{4, 5, 6};
   localparam int pb[1:0] = !t ? '{1, 2} : '{7, 8};
   localparam w = pa[0] + pb[0];

   int vi[2:0] = t ? '{1, 2, 3} : '{4, 5, 6};
   int m[1:0][1:0] = !t ? '{'{1, 2}, '{3, 4}} : '{'{5, 6}, '{7, 8}};
   int c[2:0], x[2:0] = '{9, 10, 11};
   bit [7:0] b[1:0];
   bit sel;

   initial begin
      $display("%0d %0d %0d w=%0d", pa[0], pa[1], pa[2], w);
      $display("%0d %0d %0d", vi[0], vi[1], vi[2]);
      $display("%0d %0d %0d %0d", m[1][1], m[1][0], m[0][1], m[0][0]);
      c = t ? '{1, 2, 3} : x;
      $display("%0d %0d %0d", c[0], c[1], c[2]);
      c = !t ? '{1, 2, 3} : x;
      $display("%0d %0d %0d", c[0], c[1], c[2]);
      c = sel ? x : (t ? '{4, 5, 6} : '{7, 8, 9});
      $display("%0d %0d %0d", c[0], c[1], c[2]);
      sel = 1;
      c = sel ? x : '{4, 5, 6};
      $display("%0d %0d %0d", c[0], c[1], c[2]);
      b = sel ? '{8'h12, 8'h34} : '{8'h56, 8'h78};
      $display("%h %h", b[0], b[1]);
   end
endmodule
