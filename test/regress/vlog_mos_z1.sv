// IEEE 1800-2017 28.7 Table 28-6: a MOS switch passes z data as z, whatever
// its control.  Each bit of y also has a weak driver of 0, which wins only
// when the switch drives z; bare has no other driver and shows the z itself.
module vlog_mos_z1;
  reg d, c;
  wire [5:0] y;
  wire       bare;

  nmos   (y[0], d, c);
  rnmos  (y[1], d, c);
  pmos   (y[2], d, ~c);
  rpmos  (y[3], d, ~c);
  cmos   (y[4], d, c, ~c);
  rcmos  (y[5], d, c, ~c);
  nmos   (bare, d, c);

  assign (weak0, weak1) y = 6'b0;

  int fails = 0;

  task automatic check(input logic [5:0] exp_y, input logic exp_bare);
    if (y !== exp_y || bare !== exp_bare) begin
      $display("FAILED: d=%b c=%b y=%b bare=%b, expected %b %b",
               d, c, y, bare, exp_y, exp_bare);
      fails++;
    end
  endtask

  initial begin
    d = 1; c = 1;
    #1 check(6'b111111, 1'b1);   // On: strong 1 wins over the weak 0
    d = 1'bz;
    #1 check(6'b000000, 1'bz);   // On with z data
    c = 1'bx;
    #1 check(6'b000000, 1'bz);
    c = 1'bz;
    #1 check(6'b000000, 1'bz);
    c = 0;
    #1 check(6'b000000, 1'bz);   // Off
    if (fails == 0)
      $display("PASSED");
  end
endmodule
