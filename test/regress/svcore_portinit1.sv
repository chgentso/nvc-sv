// An always @ of a net connected to the output port of a cell the core
// engine leaves to the kernel, or continuously assigned from such a net,
// runs at time zero only if the net gets a value with a 0 or 1 bit then

`timescale 1ns/1ps

module portinit_lut (output o, input i0, i1);
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    o_r = 1'b1 | i0 | i1;
endmodule

module portinit_dly #(parameter real d = 2.5, parameter [0:0] iv = 0)
  (output q);
  reg q_r = iv;
  assign #d q = q_r;
endmodule

module portinit_now (output q);
  reg q_r = 1'b0;
  assign q = q_r;
endmodule

module portinit_var (output logic q);
  initial #1.5 q = 1'b0;
endmodule

module portinit_vec (output logic [3:0] q);
  initial #2 q = 4'b1x0z;
endmodule

module portinit_x (output q);
  reg q_r;
  assign #1 q = q_r;
endmodule

`timescale 1ns/1ns

module portinit_m0 (output o1, o2, o3, o4, o5, o6, o7);
  wire a1, a2, a3, a5, a7, u;
  logic a4;
  wire a6;
  portinit_dly u1(.q(a1));
  portinit_lut l1(.o(o1), .i0(u), .i1(a1));
  portinit_now u2(.q(a2));
  portinit_lut l2(.o(o2), .i0(u), .i1(a2));
  portinit_var u3(.q(a3));
  portinit_lut l3(.o(o3), .i0(u), .i1(a3));
  portinit_dly #(.d(0.5)) u4(.q(a4));
  portinit_lut l4(.o(o4), .i0(u), .i1(a4));
  portinit_x u5(.q(a5));
  portinit_lut l5(.o(o5), .i0(u), .i1(a5));
  assign a6 = a1;
  portinit_lut l6(.o(o6), .i0(u), .i1(a6));
  portinit_dly #(.d(1.0), .iv(1'bz)) u7(.q(a7));
  portinit_lut l7(.o(o7), .i0(u), .i1(a7));
endmodule

module svcore_portinit1;
  wire o1, o2, o3, o4, o5, o6, o7, o8, o9, u;
  wire [3:0] a8;
  portinit_m0 dut(.*);
  // Bits of a vector variable output port
  portinit_vec u8(.q(a8));
  portinit_lut l8(.o(o8), .i0(u), .i1(a8[2]));
  portinit_lut l9(.o(o9), .i0(u), .i1(a8[3]));
  always @(o1) $display("%0t o1=%b", $realtime, o1);
  always @(o2) $display("%0t o2=%b", $realtime, o2);
  always @(o3) $display("%0t o3=%b", $realtime, o3);
  always @(o4) $display("%0t o4=%b", $realtime, o4);
  always @(o5) $display("%0t o5=%b", $realtime, o5);
  always @(o6) $display("%0t o6=%b", $realtime, o6);
  always @(o7) $display("%0t o7=%b", $realtime, o7);
  always @(o8) $display("%0t o8=%b", $realtime, o8);
  always @(o9) $display("%0t o9=%b", $realtime, o9);
  initial #10 $finish;
endmodule
