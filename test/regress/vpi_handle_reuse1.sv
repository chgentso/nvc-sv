// Handle slots are reused after a handle is released while handles
// held by the application stay valid, and a released handle is
// rejected; a long chain of one-shot callbacks keeps reusing slots

`timescale 1ns/1ns

module vpi_handle_reuse1;
   logic [7:0] a = 8'd3, b = 8'd5;
   int         ticks = 0;

   initial begin
      #200000 $display("ticks=%0d", ticks);
      $finish;
   end
endmodule
