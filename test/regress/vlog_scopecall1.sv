// A call with a class scope (Base::method()) from a derived class calls the
// implementation in that class, not the override (IEEE 1800-2017 8.23)

class base;
  int n;
  virtual function int f(int x);
    return x + 1;
  endfunction
  virtual task t(output int r);
    r = 100;
  endtask
  virtual function void g();
    $display("base::g");
  endfunction
  static function int s(int x);
    return x * 2;
  endfunction
endclass

class mid extends base;
  virtual function int f(int x);
    return x + 10;
  endfunction
  virtual task t(output int r);
    base::t(r);
    r += 20;
  endtask
endclass

class pb #(int W = 4) extends mid;
  virtual function int f(int x);
    return mid::f(x) + W;
  endfunction
endclass

class leaf extends pb #(8);
  virtual function int f(int x);
    n++;
    if (n > 5) begin
      $display("FAIL: recursion");
      $finish;
    end
    return 1000 + pb#(8)::f(x) + base::f(x) + leaf::h();
  endfunction
  virtual task t(output int r);
    mid::t(r);
    r += 3;
  endtask
  virtual function void g();
    void'(mid::f(0));
    base::g();     // Inherited by mid, declared in base
    mid::g();
  endfunction
  extern virtual function int h();
endclass

function int leaf::h();
  return base::s(4) + mid::f(0);   // 8 + 10
endfunction

module vlog_scopecall1;
  initial begin
    automatic leaf l = new;
    automatic base b = l;
    automatic int r;
    $display("f %0d", b.f(1));     // 1000 + (11 + 8) + 2 + 18
    b.t(r);
    $display("t %0d", r);          // 100 + 20 + 3
    b.g();
    $display("n %0d", l.n);
    $display("PASSED");
  end
endmodule
