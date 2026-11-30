// always @(...) blocks under --sv-engine=fast wake on an event on their
// event control (IEEE 1800-2017 9.4.2), not on any change of a net they
// read: always @* waiting on r1[1] does not run when r1[0] changes (it
// keeps its initial x outputs); always @(a[1]) y = a[0] does not run
// again when only a[0] changes; always @(e or b) y = b runs when e
// changes although it does not read it; an always @* block waiting on
// g[1] runs when g[1] changes and changes back in one time step (each
// non-blocking assignment is an update event)

module svsim_sens1_dut(input logic clk, output logic [3:0] o1,
                       output logic y, output logic [3:0] z,
                       output logic [3:0] v, output logic [3:0] u);
  bit [1:0] r1;
  bit [4:0] r4;
  logic [18:0] s3;
  logic [1:0] a = 0;
  logic [3:0] c = 0;
  logic [3:0] e = 0;
  logic [3:0] b = 4'd6;
  logic [1:0] g = 0;
  logic [3:0] w;
  always @* begin
    w = 4'bx;
    if (g[1]) begin
    end else begin
      w[2:0] = {1'b1, g[0], 1'b0};
    end
  end
  always @(posedge clk) begin
    g <= 2'b11;
    g <= 2'b00;
  end
  assign u = w;
  always @* begin
    s3 = 19'bx;
    if (r1[1]) begin
    end else begin
      s3[5:1] = r4;
    end
  end
  always @(a[1]) y = a[0];
  always @(a[1] or c[3:2]) z = {a[0], c[2:0]};
  always @(e or b) v = b + 4'd1;
  always @(posedge clk) begin
    r1[0] <= ~r1[0];
    a <= a + 2'd1;
    c <= c + 4'd1;
    e <= e + 4'd3;
  end
  assign o1 = s3[3:0];
endmodule

module svsim_sens1;
  logic clk = 0;
  wire [3:0] o1, z, v, u;
  wire y;
  svsim_sens1_dut d(clk, o1, y, z, v, u);
  always #5 clk = ~clk;
  initial begin
    repeat (10) #10 $display("%0t o1=%b y=%b z=%b v=%b u=%b", $time, o1, y, z, v, u);
    $finish;
  end
endmodule
