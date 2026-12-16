class base;
  int m_x = 3;
endclass

class derived extends base#();
endclass

module cmpb_emptyparams1;
  cmpb_emptyparams1_b b ();
  initial begin
    automatic derived d = new;
    automatic base#() b = d;
    $display("%0d", b.m_x);
  end
endmodule

// At module scope the declaration is not an instance
module cmpb_emptyparams1_b;
  base#() v = new;
  initial $display("%0d", v.m_x);
endmodule
