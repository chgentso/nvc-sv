// Armed flip-flop skipping: registers with two writers, registers
// assigned twice in one sample, blocking writes inside edge blocks
module arm_multi_dut(input logic clk, input logic a, input logic b,
                     input logic [3:0] d, output logic [3:0] v,
                     output logic [3:0] w, output logic g);
  logic [3:0] c;
  always_ff @(posedge clk) if (a) v <= 4'h1;
  always_ff @(posedge clk) if (b) v <= 4'h0;
  always_ff @(posedge clk) begin
    w[1:0] <= d[1:0];
  end
  always_ff @(posedge clk) begin
    w[3:2] <= d[3:2];
  end
  always_ff @(posedge clk) begin
    c <= 4'h0;          // assigned twice: an event for always @(c)
    c <= d;
  end
  always @(c) g = ^c;
  always @(c) $display("%0t c=%h", $time, c);   // kernel reader of c
endmodule

module svsim_arm_multi1;
  logic clk = 0, a = 1, b = 0;
  logic [3:0] d = 4'h3;
  wire [3:0] v, w;
  wire g;
  arm_multi_dut u(.*);
  always #5 clk = ~clk;
  always @(negedge clk)
    $display("%0t v=%h w=%h g=%b", $time, v, w, g);
  initial begin
    #22 b = 1;
    #20 b = 0;              // a still 1: v goes back to 1
    #20 d = 4'hc;
    #20 a = 0;
    #20 d = 4'h0;
    #30 $finish;
  end
endmodule
