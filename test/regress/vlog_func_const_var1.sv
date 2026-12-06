// A constant variable among the items of a function with declarations in the
// body, next to input ports; const ref is still an argument direction.
module vlog_func_const_var1;
  function integer scale;
    input integer x;
    input khz;
    const integer mega = 1000000;
    integer y;
    begin
      y = x * mega;
      scale = khz ? y / 1000 : y;
    end
  endfunction

  function automatic integer sum2(const ref int a, const ref int b);
    return a + b;
  endfunction

  int p = 3, q = 4;
  initial begin
    if (scale(2, 0) !== 2000000 || scale(2, 1) !== 2000)
      $display("FAILED: %0d %0d", scale(2, 0), scale(2, 1));
    else if (sum2(p, q) !== 7)
      $display("FAILED: sum2 %0d", sum2(p, q));
    else
      $display("PASSED");
  end
endmodule
