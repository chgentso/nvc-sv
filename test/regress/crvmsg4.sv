// A failure the caller can see is a note, one it cannot is a warning.
class Bad;
  rand bit [3:0] v;
  constraint c { v > 12; v < 2; }
endclass

module crvmsg4;
  Bad b = new;
  int ok;
  initial begin
    b.randomize();
    if (!b.randomize()) $display("checked by if");
    ok = b.randomize();
    assert (b.randomize()) else $display("checked by assert");
    $display("ok=%0d", ok);
  end
endmodule
