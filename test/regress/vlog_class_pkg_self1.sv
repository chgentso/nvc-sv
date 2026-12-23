// Test package-qualified self-reference inside a class declaration extending a
// base class from another package.
package base_pkg;
  class registry_c #(type T = int);
    static function int tag();
      return 7;
    endfunction
  endclass

  class base_c;
    typedef registry_c #(base_c) reg_t;
    int val = 1;
  endclass
endpackage

package ext_pkg;
  import base_pkg::*;

  class derived_c extends base_pkg::base_c;
    typedef registry_c #(ext_pkg::derived_c) reg_t;
    static function ext_pkg::derived_c create();
      ext_pkg::derived_c o = new;
      o.val = reg_t::tag();
      return o;
    endfunction
  endclass
endpackage

module vlog_class_pkg_self1;
  import ext_pkg::*;
  initial begin
    derived_c d;
    d = derived_c::create();
    if (d == null || d.val !== 7) begin
      $display("FAILED");
      $stop;
    end
    $display("PASSED");
  end
endmodule
