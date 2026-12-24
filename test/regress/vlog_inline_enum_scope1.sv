// Verify anonymous inline enum declarations inside unnamed scopes (such as
// for-loop initializers and constraint foreach blocks) do not crash when
// constructing their display scope prefix.

module vlog_inline_enum_scope1;
  int total;

  class Item;
    rand int arr[3];
    constraint c_arr {
      foreach (arr[i])
        arr[i] inside {[0 : $bits(enum logic [2:0] { E_A, E_B })]};
    }
  endclass

  initial begin
    total = 0;
    for (enum { ST_ZERO = 0, ST_ONE = 1, ST_TWO = 2 } s = ST_ZERO;
         s != ST_TWO; s = (s == ST_ZERO) ? ST_ONE : ST_TWO) begin
      total = total + s + 1;
    end
    if (total !== 3) $fatal(1, "expected total 3, got %0d", total);

    begin
      Item it = new();
      if (!it.randomize()) $fatal(1, "randomize failed");
      foreach (it.arr[i])
        if (it.arr[i] < 0 || it.arr[i] > 3)
          $fatal(1, "arr[%0d]=%0d out of range", i, it.arr[i]);
    end

    $display("PASSED");
  end
endmodule
