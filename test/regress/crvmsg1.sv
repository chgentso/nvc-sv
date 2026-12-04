// The failure of a randomize() call names the call and the constraints that
// cannot hold together (IEEE 1800-2017 18.6.3).
class Packet;
  rand bit [3:0] len;
  constraint c_big   { len > 10; }
  constraint c_small { len < 5; }
endclass

module crvmsg1;
  Packet p = new;
  initial begin
    p.len = 3;
    p.randomize();
    if (p.len !== 3) $error("variable changed by a failed call");
    $display("PASSED");
  end
endmodule
