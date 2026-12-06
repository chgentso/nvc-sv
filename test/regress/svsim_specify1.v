`timescale 1ns/1ps
// A leaf cell whose specify block only has path delays and specparams: the
// block does nothing at run time, so it neither pins the cell's nets nor
// stays behind as a kernel process when svsim takes the cell over.
module spf_and (output y, input a, b);
  wire a_in, b_in;
  buf (a_in, a);
  buf (b_in, b);
  assign y = a_in & b_in;
  specify
    specparam tpd = 0.1;
    (a => y) = (tpd, tpd);
    (b *> y) = (0.2, 0.2);
  endspecify
endmodule

// Timing checks with a limit of zero never report either
module spf_ff (output reg q, input c, d);
  reg ntf = 1'b0;
  always @(posedge c) q <= d;
  specify
    specparam tSetup = (0.0);
    $setup(d, posedge c, tSetup, ntf);
    $hold(posedge c, d, 0, ntf);
  endspecify
endmodule

module svsim_specify1;
  reg a = 0, b = 0;
  wire y;
  integer errors = 0;
  wire q;
  spf_and u (y, a, b);
  spf_ff f (q, a, b);
  initial begin
    #1 a = 1;
    #1 if (y !== 1'b0) errors = errors + 1;
    b = 1;
    #1 if (y !== 1'b1) errors = errors + 1;
    a = 0;
    #1 if (y !== 1'b0) errors = errors + 1;
    if (errors == 0) $display("PASSED");
    else $display("FAILED: %0d", errors);
  end
endmodule
