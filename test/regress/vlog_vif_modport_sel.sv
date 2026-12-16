interface my_if (input logic clk);
  logic [7:0] data;
  modport active_mp(output data);
  modport signal_mp(input data);
endinterface

class Context;
  virtual my_if vif;
endclass

class Driver;
  virtual my_if.active_mp drv;
  function void connect(Context cntxt);
    drv = cntxt.vif.active_mp;
  endfunction
  task drive(input logic [7:0] val);
    drv.data = val;
  endtask
endclass

class Reader;
  virtual my_if.signal_mp sig;
  function void connect(Context cntxt);
    automatic virtual my_if tmp = cntxt.vif;
    sig = tmp.signal_mp;
  endfunction
  function logic [7:0] get();
    return sig.data;
  endfunction
endclass

module vlog_vif_modport_sel;
  logic clk = 0;
  my_if vif (.clk(clk));

  initial begin
    automatic Context c = new;
    automatic Driver d = new;
    automatic Reader r = new;
    c.vif = vif;
    d.connect(c);
    r.connect(c);
    d.drive(8'h5a);
    #1;
    if (r.get() !== 8'h5a) $fatal(1, "got %h", r.get());
    $display("PASSED");
  end
endmodule
