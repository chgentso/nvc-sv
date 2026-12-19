package empty_pkg;
  typedef logic [7:0] byte_t;
  localparam int MAGIC = 42;
endpackage

package cov_pkg;
  function automatic int pkg_fn(input int x);
    if (x > 0)
      return x + 1;
    else
      return -x;
  endfunction

  function automatic int pkg_case_fn(input int sel);
    case (sel)
      0: return 10;
      1: return 20;
      default: return 30;
    endcase
  endfunction

  function automatic int pkg_tern_fn(input bit flag, input int v);
    return flag ? (v + 5) : (v - 5);
  endfunction

  task automatic pkg_tsk(input bit take, output int out);
    if (take)
      out = 77;
    else
      out = 88;
  endtask

  virtual class BaseCls;
    pure virtual function int vf(input int x);
  endclass

  class PkgCls extends BaseCls;
    int bias;

    function new(input int b);
      if (b >= 0)
        bias = b;
      else
        bias = 0;
    endfunction

    virtual function int vf(input int x);
      if (x == 0)
        return bias;
      else
        return bias + x;
    endfunction

    static function int helper(input bit mode, input int v);
      if (mode)
        return v * 2;
      else
        return v * 3;
    endfunction

    task automatic forked_bump(input int a, output int res);
      int t1 = 0;
      fork
        begin
          if (a > 0)
            t1 = a + 10;
          else
            t1 = -a;
        end
      join
      res = t1;
    endtask

    class Inner;
      function automatic int scale(input int v);
        if (v > 5)
          return v * 4;
        else
          return v;
      endfunction
    endclass
  endclass

  class Box #(int W = 8);
    function automatic int clamp(input int v);
      if (v > W)
        return W;
      else
        return v;
    endfunction
  endclass
endpackage

function automatic int unit_fn(input int a);
  if (a != 0)
    return a + 100;
  else
    return 0;
endfunction

class UnitCls;
  function automatic int add_one(input bit en, input int v);
    if (en)
      return v + 1;
    else
      return v;
  endfunction
endclass

module sub_mod #(parameter bit TAKE = 1'b1) (output int out);
  class ModCls;
    function automatic int pick(input bit sel, input int x);
      if (sel)
        return x + 1;
      else
        return x - 1;
    endfunction
  endclass

  initial begin
    automatic ModCls mc = new();
    out = mc.pick(TAKE, 10);
  end
endmodule

module vlog_cover_pkgcls;
  import cov_pkg::*;

  int o1, o2;
  sub_mod #(1'b1) u1 (.out(o1));
  sub_mod #(1'b0) u2 (.out(o2));

  initial begin
    automatic int r = 0;
    automatic int t = 0;
    automatic int fb = 0;
    automatic PkgCls obj = new(5);
    automatic PkgCls::Inner inn = new();
    automatic Box #(8) b8 = new();
    automatic Box #(16) b16 = new();
    automatic UnitCls uc = new();

    #1;
    r = pkg_fn(3);
    if (r != 4) $fatal(1, "pkg_fn=%0d", r);

    r = pkg_case_fn(0);
    if (r != 10) $fatal(1, "pkg_case_fn=%0d", r);

    r = pkg_tern_fn(1'b1, 10);
    if (r != 15) $fatal(1, "pkg_tern_fn=%0d", r);

    pkg_tsk(1'b1, t);
    if (t != 77) $fatal(1, "pkg_tsk=%0d", t);

    r = obj.vf(4);
    if (r != 9) $fatal(1, "obj.vf=%0d", r);

    r = PkgCls::helper(1'b0, 6);
    if (r != 18) $fatal(1, "helper=%0d", r);

    obj.forked_bump(2, fb);
    if (fb != 12) $fatal(1, "forked_bump=%0d", fb);

    r = inn.scale(3);
    if (r != 3) $fatal(1, "inner=%0d", r);

    r = b8.clamp(12);
    if (r != 8) $fatal(1, "b8=%0d", r);

    r = b16.clamp(12);
    if (r != 12) $fatal(1, "b16=%0d", r);

    r = unit_fn(7);
    if (r != 107) $fatal(1, "unit_fn=%0d", r);

    r = uc.add_one(1'b1, 20);
    if (r != 21) $fatal(1, "uc=%0d", r);

    if (o1 != 11 || o2 != 9)
      $fatal(1, "sub_mod o1=%0d o2=%0d", o1, o2);

    $display("PASSED");
  end
endmodule
