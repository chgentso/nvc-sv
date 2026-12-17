// A conditional expression in a comparison inside a class is folded
// without visiting the tree during the fold rewrite
class packet;
  rand bit [7:0] b;
  rand bit [7:0] c;
  rand bit       sel;
  constraint cond { (sel == 1 ? b : c) != 17; }
  constraint fix { b == 17 || c == 17; }
endclass

module vlog_condconstr1;
  packet p = new;
  initial begin
    for (int i = 0; i < 20; i++) begin
      if (p.randomize() != 1) $display("FAILED randomize");
      if ((p.sel == 1 ? p.b : p.c) == 17) $display("FAILED %p", p);
    end
    $display("PASSED");
  end
endmodule
