interface intf;
  int status;
  function int get_status;
    return status;
  endfunction
endinterface

class cls;
  virtual intf i;
  function int get_status;
    return i.get_status;
  endfunction
endclass

module vlog_vif_func_noparen;
  intf ifc ();
  virtual intf v;
  cls c;
  int x;

  initial begin
    ifc.status = 'hdead;
    v = ifc;
    c = new();
    c.i = ifc;
    x = ifc.get_status;
    if (x !== 'hdead) $fatal(1, "ifc %0d", x);
    x = v.get_status;
    if (x !== 'hdead) $fatal(1, "v %0d", x);
    if (c.get_status !== 'hdead) $fatal(1, "c");
    $display("PASSED");
  end
endmodule
