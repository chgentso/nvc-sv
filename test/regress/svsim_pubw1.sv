// A net that a kernel always @(...) block waits on, written by continuous
// assignments run as cones of --sv-engine=fast: the net is published and
// the block wakes in each time step in which it changes.  An always_comb
// block writing such a net stays in the kernel, as the waiting block must
// see each change it makes in one activation.  Compared with
// --rtl-islands=off per time step.

module pubw1_dut(input logic clk, input logic [3:0] a, output logic [3:0] q);
  wire [3:0] s;
  logic [3:0] t;
  assign s[1:0] = a[1:0] + 2'd1;
  assign s[3:2] = a[3:2] ^ a[1:0];
  always_comb t = s + 4'd3;
  always @(s) $display("%0t s=%h", $time, s);
  always @(t or a) if (t == a) $display("%0t t=a=%h", $time, t);
  always_ff @(posedge clk) q <= s ^ t;
endmodule

module svsim_pubw1;
  logic clk = 0;
  logic [3:0] a = 4'h0;
  wire [3:0] q;

  pubw1_dut u(.clk, .a, .q);

  always #5 clk = !clk;

  initial begin
    repeat (8) begin
      @(negedge clk);
      $display("%0t q=%h", $time, q);
      a = a + 4'd7;
    end
    $finish;
  end
endmodule
