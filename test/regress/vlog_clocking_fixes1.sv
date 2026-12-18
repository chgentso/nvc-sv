// Clocking block fixes: ##0 cycle delay, input #0 Observed sampling,
// package-variable clock cycle drives, re-driving the same value after a
// procedural override, disable fork / wait fork isolation for pending drives,
// virtual interface clocking via hierarchical typedef, and unpacked input.
package clk_fix_pkg;
  bit pclk;
endpackage

interface clk_fix_if(input bit clk);
  bit w;
  logic inp = 1'b0;
  clocking cb @(posedge clk);
    input #0 inp;
    output w;
  endclocking
endinterface

interface clk_fix_tif(input bit clk);
  logic data = 1'b1;
  clocking cb @(posedge clk);
    input data;
  endclocking
endinterface

module clk_fix_sub(input bit clk);
  bit p;
  clocking pcb @(posedge clk_fix_pkg::pclk);
    output p;
  endclocking
endmodule

module clk_fix_main;
  initial begin
    #1 vlog_clocking_fixes1.clk_drv = 1'b1;
    #1 if (vlog_clocking_fixes1.vift.cb.data !== 1'b1) begin
      $display("FAIL vift.cb.data=%b", vlog_clocking_fixes1.vift.cb.data);
      $stop;
    end
  end
endmodule

module vlog_clocking_fixes1;
  logic clk = 1'b0;
  bit clk_drv = 1'b0;
  always #5 clk = ~clk;
  always @(clk) clk_fix_pkg::pclk = clk;

  typedef virtual clk_fix_tif VifT;
  clk_fix_tif ift(clk_drv);
  VifT vift = ift;
  clk_fix_main m1();

  clk_fix_if bif(clk);
  virtual clk_fix_if vbif;
  clk_fix_sub sub(clk);

  logic [7:0] d_last;
  bit k, kd, ks, dv;
  bit [1:0] udata[1:0];
  bit [1:0] usnap[1:0];
  int n0 = 0;

  default clocking cb @(posedge clk);
    input udata;
    output k, kd, dv;
    output #1 ks;
    output #0 d_last;
  endclocking

  always @(cb) usnap <= cb.udata;

  event ev;
  bit ev_data = 0;
  clocking ecb @ev;
    input #0 ev_data;
  endclocking

  int k_hits = 0, kd_hits = 0, ks_hits = 0, w_hits = 0, p_t = 0;
  always @(posedge k) k_hits++;
  always @(posedge kd) kd_hits++;
  always @(posedge ks) ks_hits++;
  always @(posedge bif.w) w_hits++;
  always @(posedge sub.p) p_t = int'($time);

  // ##0 before first edge waits for posedge clk at t=5; repeated ##0 stays at t=5
  initial begin
    ##0;
    if (int'($time) != 5) $stop;
    ##0;
    ##0;
    if (int'($time) != 5) $stop;
    ##n0;
    if (int'($time) != 5) $stop;
    ##1;
    if (int'($time) != 15) $stop;
  end

  // cb.x <= ##0 v followed by cb.x <= w lets w win
  initial begin
    @(posedge clk);
    cb.d_last <= ##0 8'h12;
    cb.d_last <= 8'h34;
    @(posedge clk);
    if (d_last !== 8'h34) $stop;
  end

  // input #0 samples in Observed region (sees Active change on same event)
  initial begin
    #1 ev_data = 1'b1;
    ->ev;
    #1 if (ecb.ev_data !== 1'b1) $stop;
  end

  initial begin
    @(posedge clk) bif.inp = 1'b1;
    #1 if (bif.cb.inp !== 1'b1) $stop;
  end

  // Package-variable clock cycle drive counts future cycle (t=15, not t=5)
  initial begin
    @(cb);
    sub.pcb.p <= ##1 1'b1;
  end

  // Re-driving same value after procedural override wakes the output driver
  initial begin
    vbif = bif;
    @(cb);
    cb.k <= 1'b1;
    cb.ks <= 1'b1;
    vbif.cb.w <= 1'b1;
    #2 k = 1'b0; ks = 1'b0; bif.w = 1'b0;
    @(cb);
    cb.k <= 1'b1;
    cb.ks <= 1'b1;
    vbif.cb.w <= 1'b1;
  end

  initial begin
    @(cb);
    cb.kd <= ##1 1'b1;
    @(cb);
    #2 kd = 1'b0;
    @(cb);
    cb.kd <= ##1 1'b1;
  end

  // disable fork does not kill pending clocking drive; wait fork does not block on it
  initial begin
    cb.dv <= ##1 1'b1;
    disable fork;
    wait fork;
    if (int'($time) != 0) $stop;
    #20;
    if (dv !== 1'b1) $stop;
  end

  // Unpacked array clocking input
  initial begin
    udata[0] = 2'd1;
    udata[1] = 2'd2;
    @(posedge clk);
    @(posedge clk);
    if (usnap[0] !== 2'd1 || usnap[1] !== 2'd2) $stop;
  end

  initial begin
    #60;
    if (k_hits != 2 || kd_hits != 2 || ks_hits != 2 || w_hits != 2) begin
      $display("FAIL hits k=%0d kd=%0d ks=%0d w=%0d", k_hits, kd_hits, ks_hits, w_hits);
      $stop;
    end
    if (p_t != 15) begin
      $display("FAIL p_t=%0d exp=15", p_t);
      $stop;
    end
    $display("PASSED");
    $finish;
  end
endmodule
