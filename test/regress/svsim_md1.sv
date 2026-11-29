// Nets with several drivers of disjoint constant slices under
// --sv-engine=fast: two flip-flop processes on different clocks (one a
// gated copy) writing halves of one register, an output port whose upper
// bits no process drives (they stay z), a bit tied by an assignment next
// to bits a child instance drives, and slices assigned by continuous
// assignments with a kernel always @(...) block waiting on the vector.
// Compared with --rtl-islands=off per time step.

module md1_child(input logic [2:0] a, output logic [2:0] y);
  assign y = a ^ 3'b101;
endmodule

module md1_dut(input logic clk, input logic en, input logic [3:0] d,
               output logic [7:0] r, output wire [7:0] o,
               output wire [3:0] v);
  wire gclk;
  assign gclk = clk & en;

  always @(posedge clk)  r[3:0] <= d;
  always @(posedge gclk) r[7:4] <= r[3:0] + 4'd1;

  assign o[3:0] = r[7:4] ^ r[3:0];
  assign o[5:4] = r[1:0];

  assign v[0] = 1'b0;
  md1_child u(.a(d[2:0]), .y(v[3:1]));

  wire [7:0] w;
  assign w[3:0] = d;
  assign w[7:4] = ~d;
  always @(w) $display("%0t w=%h", $time, w);
endmodule

module svsim_md1;
  logic clk = 0, en = 0;
  logic [3:0] d = 4'h3;
  wire [7:0] r, o;
  wire [3:0] v;

  md1_dut u(.clk, .en, .d, .r, .o, .v);

  always #5 clk = !clk;

  initial begin
    repeat (8) begin
      @(negedge clk);
      $display("%0t r=%h o=%b v=%b", $time, r, o, v);
      d = d + 4'd5;
      en = !en;
    end
    $finish;
  end
endmodule
