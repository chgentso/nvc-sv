// Copyright (C) 2026  Christos Gentsos
// Method calls on virtual interfaces whose name matches an array reduction
// method (e.g. sum) must parse a single identifier argument as a regular
// argument rather than an array iterator variable.
package vif_math_pkg;
  typedef struct packed {
    int a;
    int b;
  } pair_t;
endpackage

interface calc_if;
  function automatic int sum(vif_math_pkg::pair_t p);
    return p.a + p.b;
  endfunction

  function automatic int min(int x);
    return x - 1;
  endfunction
endinterface

class runner_c;
  virtual calc_if vif;

  function int run_sum(vif_math_pkg::pair_t p);
    return vif.sum(p);
  endfunction

  function int run_min(int x);
    return vif.min(x);
  endfunction
endclass

module vlog_vif_method_arg1;
  calc_if cif();
  runner_c r;

  initial begin
    vif_math_pkg::pair_t val;
    val.a = 17;
    val.b = 25;
    r = new();
    r.vif = cif;
    if (r.run_sum(val) !== 42) $fatal(1, "sum got %0d", r.run_sum(val));
    if (r.run_min(10) !== 9) $fatal(1, "min got %0d", r.run_min(10));
    $display("PASSED");
    $finish;
  end
endmodule
