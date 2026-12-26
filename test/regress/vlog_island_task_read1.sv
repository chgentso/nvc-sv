// Module signals updated by an RTL-island process and read/written by module
// tasks or functions (e.g. called hierarchically from a testbench) must be
// published out of the island.

module island_sub(input logic clk);
  int unsigned cyc = 0;
  always @(posedge clk) cyc <= cyc + 1;

  function automatic int unsigned get_cyc();
    return cyc;
  endfunction

  task automatic check_cyc(int unsigned exp);
    if (cyc !== exp)
      $fatal(1, "task saw cyc=%0d, expected %0d", cyc, exp);
  endtask
endmodule

module vlog_island_task_read1;
  logic clk = 0;
  always #5 clk = ~clk;

  island_sub u(.clk(clk));

  initial begin
    #30; // 3 rising edges: 5, 15, 25
    if (u.get_cyc() !== 3)
      $fatal(1, "func saw cyc=%0d, expected 3", u.get_cyc());
    u.check_cyc(3);
    #20; // 2 more rising edges: 35, 45
    if (u.get_cyc() !== 5)
      $fatal(1, "func saw cyc=%0d, expected 5", u.get_cyc());
    u.check_cyc(5);
    $display("PASSED");
    $finish;
  end
endmodule
