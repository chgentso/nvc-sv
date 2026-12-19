// Chained virtual-interface clocking drives through a class handle property
// (cfg.vif.cb.x <= v, <= ##1 v, <= ##n v, and re-drive after override).
// Regression test: cloning the clocking prefix with vlog_copy() followed
// I_REF into the class and interface declarations, producing an unqualified
// type reference ("required library Cfg not found").

interface clk_vif_chain_if(input logic clk);
  logic x;
  logic y;
  clocking cb @(posedge clk);
    output x;
    output y;
  endclocking
endinterface

package clk_vif_chain_pkg;
  class Cfg;
    virtual clk_vif_chain_if vif;
  endclass

  class Drv;
    Cfg cfg;

    task drive_plain(input logic v);
      cfg.vif.cb.x <= v;
    endtask

    task drive_delay1(input logic v);
      cfg.vif.cb.y <= ##1 v;
    endtask

    task drive_delay_var(input int n, input logic v);
      cfg.vif.cb.x <= ##n v;
    endtask

    task wait_cb();
      @(cfg.vif.cb);
    endtask
  endclass
endpackage

module vlog_clocking_vif_chain1;
  logic clk = 0;
  clk_vif_chain_if u(clk);

  task automatic tick();
    #1; clk = 1;
    #1; clk = 0;
  endtask

  initial begin
    automatic clk_vif_chain_pkg::Cfg c = new;
    automatic clk_vif_chain_pkg::Drv d = new;
    c.vif = u;
    d.cfg = c;

    // 1. Plain drive through cfg.vif.cb
    d.drive_plain(1'b1);
    tick();
    if (u.x !== 1'b1) $fatal(1, "plain drive: expected x=1, got %b", u.x);

    // 2. Re-drive same value after procedural override (uses cb$x$t tick)
    u.x = 1'b0;
    #1;
    d.drive_plain(1'b1);
    tick();
    if (u.x !== 1'b1) $fatal(1, "re-drive: expected x=1, got %b", u.x);

    // 3. Cycle-delayed drive through cfg.vif.cb (##1 drives on next posedge)
    d.drive_delay1(1'b1);
    #1;
    if (u.y === 1'b1) $fatal(1, "##1 fired before posedge: y=%b", u.y);
    clk = 1; #1; clk = 0;
    if (u.y !== 1'b1) $fatal(1, "##1 drive: expected y=1, got %b", u.y);

    // 4. Runtime variable delay n=0 and n=2
    d.drive_delay_var(0, 1'b0);
    tick();
    if (u.x !== 1'b0) $fatal(1, "##n(0) drive: expected x=0, got %b", u.x);

    d.drive_delay_var(2, 1'b1);
    tick();
    if (u.x === 1'b1) $fatal(1, "##n(2) fired early: x=%b", u.x);
    tick();
    if (u.x !== 1'b1) $fatal(1, "##n(2) drive: expected x=1, got %b", u.x);

    // 5. Event wait through cfg.vif.cb
    begin
      automatic bit seen = 0;
      fork
        begin
          d.wait_cb();
          seen = 1;
        end
      join_none
      tick();
      if (!seen) $fatal(1, "@(cfg.vif.cb) did not wake");
    end

    $display("PASSED");
    $finish;
  end
endmodule
