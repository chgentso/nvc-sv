// Regression test: inout clockvars with default input #0 output #0 must not
// let Observed-region sampling overwrite a pending drive through a virtual
// interface handle (both scalar and unpacked array clockvars).
interface ci0_if;
  bit clk;
  int x;
  int a[2:0];

  clocking cb @(posedge clk);
    default input #0 output #0;
    inout x;
    inout a;
  endclocking
endinterface

class ci0_drv;
  virtual ci0_if vif;
  int idx = 0;

  function new(virtual ci0_if v);
    vif = v;
  endfunction

  task drive(int vx, int va);
    vif.cb.x <= vx;
    vif.cb.a[idx] <= va;
  endtask
endclass

module vlog_clocking_inout0;
  ci0_if if1();
  ci0_if if2();

  task automatic tick();
    #2;
    if1.clk = ~if1.clk;
    if2.clk = ~if2.clk;
    #2;
    if1.clk = ~if1.clk;
    if2.clk = ~if2.clk;
  endtask

  initial begin
    automatic ci0_drv d = new(if1);
    tick();
    if (if1.x !== 0 || if1.a[0] !== 0 || if1.a[1] !== 0) $stop;

    d.drive(8, 12);
    tick();
    if (if1.x !== 8 || if1.a[0] !== 12 || if1.a[1] !== 0) $stop;
    if (if2.x !== 0 || if2.a[0] !== 0) $stop;

    d.idx = 1;
    d.vif = if2;
    tick();
    if (if1.x !== 8 || if1.a[0] !== 12 || if1.a[1] !== 0) $stop;
    if (if2.x !== 0 || if2.a[0] !== 0 || if2.a[1] !== 0) $stop;

    d.drive(5, 9);
    tick();
    if (if1.x !== 8 || if1.a[0] !== 12) $stop;
    if (if2.x !== 5 || if2.a[0] !== 0 || if2.a[1] !== 9) $stop;

    $display("PASSED");
    $finish;
  end
endmodule
