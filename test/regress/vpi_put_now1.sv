// A put with a zero delay from a read-write callback wakes the value
// change callbacks of an undriven net

`timescale 1ns/1ns

module vpi_put_now1;
   wire       clk;
   wire [3:0] bus;
endmodule
