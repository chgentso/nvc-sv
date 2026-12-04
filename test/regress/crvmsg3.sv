// Constraints of the base class and of the derived class conflict.
class Base;
  rand int unsigned n;
  constraint c_base { n inside {[1:4]}; }
endclass

class Derived extends Base;
  constraint c_derived { n >= 20; }
endclass

module crvmsg3;
  Derived d = new;
  initial begin
    void'(d.randomize());
    $display("PASSED");
  end
endmodule
