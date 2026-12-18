// A 3-level mixed hierarchy with a Verilog top, a VHDL middle entity and a
// Verilog leaf: the VHDL entity is a vpiForeignInst reachable via
// vpi_iterate(vpiForeignInst, ...), vpi_iterate(vpiInstance, ...),
// vpi_iterate(vpiInternalScope, ...) and vpi_handle_by_name(), its VHDL
// signals remain VHPI-only, and the Verilog leaf below it is visible both
// by iteration and by full name.  The C side is test/vpi/vpi30.c.

`timescale 1ns / 1ns

module vpi30_leaf(input wire [3:0] a, output wire [3:0] y);
   assign y = a ^ 4'h5;
endmodule

module vpi30;
   logic [3:0] d = 4'h3;
   wire [3:0]  y;

   vpi30_mid u_mid (.d(d), .y(y));

   initial begin
      #10;
      if (y !== 4'h6) $fatal(1, "y = %h", y);
   end
endmodule
