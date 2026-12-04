// A variable a continuous assignment drives, also through a port
// connection, has an event when the simulation starts like a net, with
// --2state=islands as without --2state; the start value of a variable
// written only procedurally is no event (vlog_2state_t0assign.sh)

module vlog_2state_t0assign_src1 (output logic [3:0] o);
  assign o = 4'd9;
endmodule

module vlog_2state_t0assign_src2 (input logic clk, output logic o);
  always_ff @(posedge clk) o <= 1'b1;
endmodule

module vlog_2state_t0assign_snk (input logic [3:0] i, output int n);
  initial n = 0;
  always @(i) n++;
endmodule

module vlog_2state_t0assign;
  logic clk = 0;
  logic a = 1;
  logic y;                 // Continuous assignment
  logic [3:0] p;           // Output port of src1, a continuous assignment
  logic q;                 // Output port of src2, written procedurally
  logic r;                 // Written procedurally
  logic [3:0] c;           // Continuous assignment, read by a submodule
  logic [99:0] w;          // Wide
  int ny, np, nq, nr, nw, nc;

  assign y = a;
  assign c = 4'd3;
  assign w = {50'h1, 50'h2};
  always_ff @(posedge clk) r <= a;

  vlog_2state_t0assign_src1 s1 (.o(p));
  vlog_2state_t0assign_src2 s2 (.clk, .o(q));
  vlog_2state_t0assign_snk k (.i(c), .n(nc));

  initial begin ny = 0; np = 0; nq = 0; nr = 0; nw = 0; end
  always @(y) ny++;
  always @(p) np++;
  always @(q) nq++;
  always @(r) nr++;
  always @(w) nw++;

  initial begin
    #1 $display("t1: %0d %0d %0d %0d %0d %0d", ny, np, nq, nr, nw, nc);
    a = 0;
    #1 $display("t2: %0d %0d %0d %0d %0d %0d", ny, np, nq, nr, nw, nc);
    if (ny == 2 && np == 1 && nq == 0 && nr == 0 && nw == 1 && nc == 1)
      $display("PASSED");
    $finish;
  end
endmodule
