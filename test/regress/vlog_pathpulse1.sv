// Check that a 1-bit specify path stage does not miscompare pending
// transactions with the same logic value when inertial rejection walks
// a multi-entry waveform created with PATHPULSE$.
`timescale 1ps/1ps

module pulse_cell (output o, input i0, i1, i2);
  reg o_r;
  assign o = o_r;
  always @(i0 or i1 or i2)
    o_r = i2 ^ i0 ^ i1;
  specify
    (i2 => o) = 200;
    (i0 => o) = 200;
    (i1 => o) = 250;
    specparam PATHPULSE$i0$o = (0, 0);
  endspecify
endmodule

module vlog_pathpulse1;
  reg i0 = 0, i1 = 0, i2 = 0;
  wire o;
  integer err = 0;
  time t_edge;

  pulse_cell u (.o(o), .i0(i0), .i1(i1), .i2(i2));

  always @(o) t_edge = $time;

  initial begin
    #1000;
    // Cycle 1: 0 -> 1 at 1000 (+200 = 1200), 1 -> 0 at 1100 (+200 = 1300, r=0),
    //          0 -> 1 at 1150 (+250 = 1400, r=250 -> rejects 1300, keeps 1200)
    i2 = 1;
    #100 i0 = 1;
    #50  i1 = 1;
    #100; // t = 1250
    if (o !== 1'b1 || t_edge !== 1200) begin
      $display("FAIL cycle 1: o=%b t_edge=%0t (expected 1 at 1200)", o, t_edge);
      err = err + 1;
    end
    #750; // t = 2000

    // Cycle 2: 1 -> 0 at 2000 (+200 = 2200), 0 -> 1 at 2100 (+200 = 2300, r=0),
    //          1 -> 0 at 2150 (+250 = 2400, r=250 -> rejects 2300, keeps 2200)
    i2 = 0;
    #100 i0 = 0;
    #50  i1 = 0;
    #100; // t = 2250
    if (o !== 1'b0 || t_edge !== 2200) begin
      $display("FAIL cycle 2: o=%b t_edge=%0t (expected 0 at 2200)", o, t_edge);
      err = err + 1;
    end
    #750; // t = 3000

    if (err == 0)
      $display("PASSED");
    else
      $fatal(1, "failed %0d checks", err);
    $finish;
  end
endmodule
