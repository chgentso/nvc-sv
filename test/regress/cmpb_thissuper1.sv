class base;
  int m_x;
endclass

class derived extends base;
  function void set(int v);
    this.super.m_x = v;
  endfunction
endclass

module cmpb_thissuper1;
  initial begin
    automatic derived d = new;
    d.set(1000);
    $display("%0d", d.m_x);
  end
endmodule
