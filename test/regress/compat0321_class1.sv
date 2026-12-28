// Forward base class methods, module-scoped class methods and scoped
// static typedef lookup through a forward class.
module compat0321_class1;

  typedef class Owner;

  class Holder #(type T = int);
    T value;
  endclass

  class User;
    Holder #(Owner::word_t) holder;
  endclass

  typedef class Base;

  class Derived extends Base;
    function int f();
      return g();
    endfunction
  endclass

  class Base;
    function int g();
      return 7;
    endfunction
  endclass

  class Owner;
    typedef bit [4:0] word_t;
    static int value = 5;
  endclass

  class ModClass;
    static function int get();
      return module_value;
    endfunction
  endclass

  int module_value = 42;

  initial begin
    automatic Derived d = new;
    automatic User u = new;
    if (d.f() != 7) $fatal(1, "forward base method %0d", d.f());
    if ($bits(u.holder.value) != 5)
      $fatal(1, "scoped static typedef width %0d", $bits(u.holder.value));
    if (ModClass::get() != 42)
      $fatal(1, "module class method %0d", ModClass::get());
    $display("PASSED");
    $finish;
  end

endmodule
