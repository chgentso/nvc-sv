// A recursive generate calls a subroutine of an enclosing instance from
// 100 levels down: the path to the declaring scope is as long as the
// hierarchy is deep
module upcall5_leaf;
  initial #1 if (f() == 100 || f() == 0) $display("%m f=%0d", f());
endmodule

module upcall5_rec #(parameter D = 3);
  function automatic integer f(); f = D; endfunction
  upcall5_leaf l();
  if (D > 0) begin : g
    upcall5_rec #(D-1) u();
  end
endmodule

module vlog_upcall5;
  upcall5_rec #(100) r();
  initial #2 $display("PASSED");
endmodule
