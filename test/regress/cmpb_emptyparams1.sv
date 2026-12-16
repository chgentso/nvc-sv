class base;
  int m_x = 3;
endclass

class derived extends base#();
endclass

module cmpb_emptyparams1;
  initial begin
    automatic derived d = new;
    automatic base#() b = d;
    $display("%0d", b.m_x);
  end
endmodule
