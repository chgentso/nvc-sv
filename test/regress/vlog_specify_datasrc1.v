`timescale 1ns/1ps
// Edge sensitive path declarations with a data source and no edge identifier
// (1364-2005 14.2.4): the parenthesised output has a polarity and a data
// source expression, with a full or a parallel connection.
module dcell(input [1:0] in, input a, output [1:0] out, output q);
  assign out = in;
  assign q = a;
  specify
    ( in[0] *> (out[0] +: in[0]) ) = (50.0:50.0:50.0, 50.0:50.0:50.0);
    ( in[1] *> (out[1] -: in[1]) ) = (1, 2);
    ( a => (q +: a) ) = 1;
    ( a +=> (q : a) ) = 2;
  endspecify
endmodule

module vlog_specify_datasrc1;
  reg [1:0] in = 2'b10;
  reg a = 1'b1;
  wire [1:0] out;
  wire q;
  dcell c (in, a, out, q);
  initial begin
    #100;   // The longest path delay is 50
    if (out !== 2'b10 || q !== 1'b1) $display("FAILED: %b %b", out, q);
    else $display("PASSED");
  end
endmodule
