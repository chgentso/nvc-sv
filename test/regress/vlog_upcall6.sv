// Enough instances (over 32) to use the child block hash index, calling
// a subroutine of the compilation unit and one of an enclosing instance
function integer unit_fn(input integer x);
  return x + 1000;
endfunction

module upcall6_leaf(output integer o, output integer p);
  initial begin
    #1;
    o = unit_fn(1);
    p = up_fn();
  end
endmodule

module upcall6_mid #(parameter K = 1) (output integer o, output integer p);
  function automatic integer up_fn(); up_fn = K; endfunction
  upcall6_leaf l(.o(o), .p(p));
endmodule

module vlog_upcall6;
  localparam N = 200;
  integer o [N];
  integer p [N];
  genvar g;
  for (g = 0; g < N; g++) begin : gen
    upcall6_mid #(.K(g)) m(.o(o[g]), .p(p[g]));
  end
  integer bad = 0;
  initial begin
    #2;
    for (int i = 0; i < N; i++)
      if (o[i] != 1001 || p[i] != i) bad++;
    $display("bad=%0d o0=%0d p0=%0d p199=%0d", bad, o[0], p[0], p[N-1]);
    if (bad == 0) $display("PASSED");
  end
endmodule
