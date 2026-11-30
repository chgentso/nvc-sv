// A class found by the elaboration after the initialisation of a
// package ran to fold a constant, which lowered the units that dispatch
// on the class of an object

package vlog_class_late1_pk;
  virtual class root;
  endclass

  virtual class base extends root;
    pure virtual function string name();
  endclass

  class reg_ #(type T = int) extends base;
    virtual function string name(); return $typename(T); endfunction
    static function base get(); reg_ #(T) r = new; return r; endfunction
  endclass

  function automatic string call(base b); return b.name(); endfunction

  function automatic bit is_base(root r);
    base b;
    return $cast(b, r);
  endfunction

  class rbase;
    rand bit [3:0] x;
    constraint cx { x == 3; }
  endclass

  function automatic int rand_x(rbase r);
    if (!r.randomize()) return -1;
    return r.x;
  endfunction

  class item; endclass
  rbase rb = new;
  int solved = rand_x(rb);
  string first = call(reg_ #(item)::get());
  bit cast_ok = is_base(reg_ #(item)::get());
endpackage

module vlog_class_late1_sub #(parameter int W = 4);
  import vlog_class_late1_pk::*;
  // The initial value runs the package initialisation when the range of
  // the class member below is folded
  string path = first;
  class local_item;
    logic [W-1:0] v;
  endclass
  initial #1 $display("%s %s", path, call(reg_ #(local_item)::get()));
endmodule

module vlog_class_late1_late;
  import vlog_class_late1_pk::*;
  class late_item; endclass
  class rlate extends vlog_class_late1_pk::rbase;
    rand bit [3:0] y;
    constraint cy { y == x + 4; }
  endclass
  initial #2 begin
    automatic base b = reg_ #(late_item)::get();
    $display("%0d", is_base(b));
    $display("%s", call(b));
    begin
      automatic rlate r = new;
      $display("%0d %0d %0d", rand_x(r), r.y, vlog_class_late1_pk::solved);
    end
  end
endmodule

module vlog_class_late1;
  vlog_class_late1_sub #(8) u();
  vlog_class_late1_late l();
  initial #3 $display("%s %0d", vlog_class_late1_pk::first,
                      vlog_class_late1_pk::cast_ok);
endmodule
