// The static variables of a class specialised in a module are
// initialised before the initial procedures of the module start, also
// when one command elaborates and runs the design (UVM registers a test
// declared in the top module with the factory this way)

package vlog_spec_init1_pk;
  string names[$];
  function automatic bit add(string s);
    names.push_back(s);
    return 1;
  endfunction
  class reg_ #(type T = int);
    static bit me = add($typename(T));
  endclass
  class base; endclass
  typedef reg_ #(base) base_reg;
endpackage

module vlog_spec_init1;
  import vlog_spec_init1_pk::*;
  initial $display("%p", names);
  class my_test;
    typedef reg_ #(my_test) type_id;
  endclass
endmodule
