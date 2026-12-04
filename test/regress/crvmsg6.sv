class Bad;
  rand bit [3:0] v;
  constraint c { v > 12; v < 2; }
endclass

module crvmsg6;
  Bad b = new;
  initial begin
    for (int i = 0; i < 10; i++)
      void'(b.randomize());
    $display("PASSED");
  end
endmodule
