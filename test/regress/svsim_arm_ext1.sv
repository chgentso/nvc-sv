// Armed flip-flop skipping and writes from outside the cones
module arm_ext_dut(input logic clk, input logic [7:0] d,
                   output logic [7:0] q, output logic [7:0] m,
                   output logic [7:0] m2);
  logic [7:0] r, s;
  logic [7:0] mem [0:7];
  always_ff @(posedge clk) r <= d;          // forced and released below
  always_ff @(posedge clk) s <= r + 8'd1;   // reads the forced register
  always_ff @(posedge clk) q <= s ^ 8'h0f;
  always_ff @(posedge clk) m <= mem[3];     // $readmemh changes mem
  always_ff @(posedge clk) mem[2] <= d;     // $readmemh overwrites it
  always_ff @(posedge clk) m2 <= mem[2];
endmodule

module svsim_arm_ext1;
  logic clk = 0;
  logic [7:0] d = 8'h10;
  wire [7:0] q, m, m2;
  arm_ext_dut u(.*);
  always #5 clk = ~clk;
  always @(negedge clk)
    $display("%0t r=%h s=%h q=%h m=%h m2=%h", $time, u.r, u.s, q, m, m2);
  initial begin
    #42 force u.r = 8'h55;
    #30 release u.r;
    #30 $readmemh("svsim_arm_ext1.hex", u.mem);
    #30 force d = 8'h20;
    #30 release d;
    #30 d = 8'h33;
    #40 $finish;
  end
endmodule
