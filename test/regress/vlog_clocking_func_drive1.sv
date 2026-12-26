// IEEE 1800-2017 13.4 / 14.16: clocking-block drives are legal in functions
interface cb_if(input logic clk);
  logic [7:0] data;
  clocking cb @(posedge clk);
    output data;
  endclocking
  modport tb(clocking cb);
endinterface

class drv;
  virtual cb_if.tb vif;
  function new(virtual cb_if.tb v);
    vif = v;
    vif.cb.data <= 8'hA5;
  endfunction
  function void drive_val(logic [7:0] x);
    vif.cb.data <= x;
  endfunction
endclass

module vlog_clocking_func_drive1;
  logic clk = 0;
  always #5 clk = ~clk;

  cb_if u_if(clk);

  logic [7:0] local_sig;
  clocking lcb @(posedge clk);
    output local_sig;
  endclocking

  function void drive_local(logic [7:0] x);
    lcb.local_sig <= x;
  endfunction

  initial begin
    drv d = new(u_if.tb);
    drive_local(8'h5A);
    @(posedge clk);
    #1;
    if (u_if.data !== 8'hA5)
      $fatal(1, "expected u_if.data=a5, got %h", u_if.data);
    if (local_sig !== 8'h5A)
      $fatal(1, "expected local_sig=5a, got %h", local_sig);
    d.drive_val(8'h3C);
    drive_local(8'hC3);
    @(posedge clk);
    #1;
    if (u_if.data !== 8'h3C)
      $fatal(1, "expected u_if.data=3c, got %h", u_if.data);
    if (local_sig !== 8'hC3)
      $fatal(1, "expected local_sig=c3, got %h", local_sig);
    $display("PASSED");
    $finish;
  end
endmodule
