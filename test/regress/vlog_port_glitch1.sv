// A blocking-assignment glitch (x -> 0 -> x inside one execution of an
// always @*) wakes an always @* that waits on the same variable: the
// event happened (LRM 4.4, 9.4.2), so the reader runs and leaves state.
// Across a port the reader sees the sink of a continuous assignment
// (LRM 23.3.3, 4.9.1), evaluated either after the writer suspended (no
// event on the sink) or interleaved (LRM 4.7): both results are legal.

module port_glitch_child(input logic [3:0] i0, output logic [3:0] o);
  logic [3:0] s0;
  always @* begin s0 <= 4'd0; if (i0) begin end end
  assign o = s0;
endmodule

module port_glitch_same(input logic [1:0] i2, output logic [3:0] o);
  logic [3:0] r3;       // stays x
  logic [3:0] s3, s0;
  always @* begin s3 = 4'd0; s3[3:2] = i2; s3 = r3; end
  // same module: must run at the glitch
  always @* begin s0 <= 4'd0; if (s3) begin end end
  assign o = s0;
endmodule

module port_glitch_port(input logic [1:0] i2, output logic [3:0] o);
  logic [3:0] r3;       // stays x
  logic [3:0] s3;
  always @* begin s3 = 4'd0; s3[3:2] = i2; s3 = r3; end
  // across a port: may or may not run
  port_glitch_child u0(.i0(s3), .o(o));
endmodule

module vlog_port_glitch1;
  logic [1:0] i2;
  wire [3:0] o1, o2;
  port_glitch_same d1(.i2(i2), .o(o1));
  port_glitch_port d2(.i2(i2), .o(o2));
  initial begin
    #2 i2 = 2'b00;
    #8 $display("o1=%b o2=%b", o1, o2);
    if (o1 === 4'b0000 && (o2 === 4'b0000 || o2 === 4'bxxxx))
      $display("PASSED");
    else
      $display("FAILED");
    $finish;
  end
endmodule
