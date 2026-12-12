// An event trigger in a procedure with an implicit sensitivity list reads
// no value (IEEE 1800-2017 9.2.2.2 and 15.5.1)
module vlog_evtrig1;
  event e, f[1:0];
  reg [1:0] a = 0;
  reg y = 0, z = 0;
  integer n = 0, m = 0, k = 0;

  always @* begin
    y = a[0];
    ->e;
  end

  always @* begin
    if (a[1]) ->f[a[0]];
  end

  always_comb begin
    z = a[1];
    ->> e;
  end

  always @e n = n + 1;
  always @(f[1]) k = k + 1;
  always @(f[0]) m = m + 1;

  initial begin
    #1 a = 1;
    #1 a = 2;
    #1 a = 3;
    #1 $display("n=%b m=%0d k=%0d y=%b z=%b", n > 0, m, k, y, z);
  end
endmodule
