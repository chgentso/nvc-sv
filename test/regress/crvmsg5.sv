// std::randomize() with {} reports its conflicting constraints too.
module crvmsg5;
  int a;
  initial begin
    a = 4;
    if (!std::randomize(a) with { a > 9; a < 3; })
      $display("failed, a=%0d", a);
    std::randomize(a) with { a > 9; a < 3; };
  end
endmodule
