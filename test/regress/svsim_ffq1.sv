// FF cones whose sample changes no net (the commit is skipped): equal data,
// a wide net, unknown bits, two FFs writing halves of one vector, a force
// and release of an FF output
module f_core(input logic clk, input logic [1:0] sel, input logic [127:0] d,
              input logic [3:0] lo, input logic [3:0] hi,
              output logic [127:0] w, output logic [1:0] s,
              output logic [7:0] v);
  always_ff @(posedge clk) w <= d;
  always_ff @(posedge clk) s <= sel;
  always_ff @(posedge clk) v[3:0] <= lo;
  always_ff @(posedge clk) v[7:4] <= hi;
endmodule

module svsim_ffq1;
  logic clk = 0;
  logic [1:0] sel = 0;
  logic [127:0] d = 128'h1;
  logic [3:0] lo = 1, hi = 2;
  logic [127:0] w;
  logic [1:0] s;
  logic [7:0] v;
  f_core u(clk, sel, d, lo, hi, w, s, v);

  always #5 clk = ~clk;
  always @(posedge clk) #1 $display("%0t w=%h s=%b v=%h", $time, w, s, v);

  initial begin
    repeat (2) @(posedge clk);          // same data again
    @(negedge clk) d = {d[126:0], 1'b1};
    repeat (2) @(posedge clk);
    @(negedge clk) sel = 2'bx1;
    repeat (2) @(posedge clk);
    @(negedge clk) begin lo = 4'ha; sel = 2'b10; end
    @(posedge clk);
    @(negedge clk) hi = 4'hx;
    repeat (2) @(posedge clk);
    @(negedge clk) force u.s = 2'b11;
    repeat (2) @(posedge clk);
    @(negedge clk) release u.s;
    repeat (2) @(posedge clk);
    @(negedge clk) d[127] = 1'bz;
    repeat (2) @(posedge clk);
    $finish;
  end
endmodule
