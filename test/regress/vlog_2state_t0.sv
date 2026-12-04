// --2state-time0: an always @(...) block that waits only on level events
// runs once at time zero when its inputs are never assigned
module vlog_2state_t0;
  reg a, b, c;
  reg [3:0] r1, r2, r3, r4, r5;
  reg [3:0] q;

  always @(a or b) r1 = 5;              // Runs with the flag
  always @* r2 = 6 | a;                 // Runs with the flag
  always_comb r3 = 7 | b;               // Always runs at time zero
  always @(posedge c or a) r4 = 9;      // Mixed list: never runs
  always @(a) #1 r5 = 2;                // Timing inside: never runs

  initial begin
    #5 $display("%0d %0d %0d %0d %0d", r1, r2, r3, r4, r5);
    b = 1;   // Runs the @(a or b) block once more
    r1 = 0;
    #1 $display("%0d", r1);
    $finish;
  end
endmodule
