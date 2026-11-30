// --sv-engine=auto with -e and -r in one command lowers the design again
// when the engines chosen differ from the ones the elaboration lowered
// for.  The elaboration already initialised the instances: a system
// function in a variable initialiser bound the scope of its instance for
// VPI and each instance exported its DPI subroutines.  The run must use
// the new instances only.

module auto2_leaf #(parameter int ID = 0);
  int state = ID * 100;
  integer fd = $fopen($sformatf("auto2_%0d.out", ID), "w");
  logic [7:0] q = 0;

  export "DPI-C" function sv_bump;
  function int sv_bump(int delta);
    state += delta;
    return state;
  endfunction

  import "DPI-C" context function int dpi_call_bump(int delta);

  initial $fmonitor(fd, "%m t=%0t q=%0d", $time, q);
  initial #(ID + 2) $display("%m bump=%0d", dpi_call_bump(ID + 1));
  initial #40 $fclose(fd);
endmodule

module svsim_auto2;
  logic clk = 0;
  logic [7:0] q0 = 0, q1 = 0, q2 = 0;
  auto2_leaf #(1) a();
  auto2_leaf #(2) b();
  always #5 clk = ~clk;
  always_ff @(posedge clk) q0 <= q0 + 8'd1;
  always_ff @(posedge clk) q1 <= q0;
  always_ff @(posedge clk) q2 <= q1 ^ q0;
  always @(q2) a.q = q2;
  initial $monitor("t=%0t q2=%0d", $time, q2);
  initial #42 $finish;
endmodule
