// An inline with {} constraint is named in the conflict, a soft constraint is
// counted but is not part of it.
class Item;
  rand bit [7:0] x;
  constraint c_lo { x > 100; }
  constraint c_soft { soft x == 7; }
endclass

module crvmsg2;
  Item it = new;
  initial begin
    if (it.randomize() with { x < 50; x != 3; })
      $error("unexpected success");
    else
      $display("PASSED");
  end
endmodule
