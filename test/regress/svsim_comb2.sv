// Boundaries of svsim bodies (--sv-engine=fast): values at time zero, an
// output read by kernel processes before they run in the same time step,
// inputs written by a non-blocking assignment, ports connected to slices,
// a chain through a body that stays in RTL islands, force and release of
// a net and a variable that cones write, a variable an output port
// initialises (port x-init), and a net between two svsim children that a
// kernel process of the parent reads.  Compared with --rtl-islands=off.

module b_buf(input logic [3:0] a, output logic [3:0] y);
  assign y = a;
endmodule

// A kernel process reads a net between two svsim children
module b_pair(input logic [3:0] a, output logic [3:0] y, output logic [3:0] n);
  logic [3:0] mid;
  b_buf u1(.a(a), .y(mid));
  b_buf u2(.a(mid), .y(y));
  assign n = ~a;
  always @(mid) $display("%0t pair mid=%h", $time, mid);
endmodule

module b_gen(input logic a, output logic y);   // Generate scope: a cone
  if (1) begin : g
    assign y = a;
  end
endmodule

module b_mix(input logic [7:0] v, input logic en,
             output logic [7:0] w, output logic [7:0] q, output logic p,
             output logic [3:0] hi, output logic [3:0] lo);
  assign w = v + 8'd1;                  // Forced from the testbench
  always_comb q = en ? w : 8'h00;       // Variable, forced and released
  always @* p = ^q;                     // Port x-init until q changes
  b_buf ubh(.a(v[7:4]), .y(hi));        // Ports on slices
  b_buf ubl(.a(v[3:0]), .y(lo));
endmodule

module svsim_comb2;
  logic src = 1'b1;
  wire n1, n2, n3, n4;
  logic [7:0] v = 8'h10;
  logic en = 1'b1;
  logic clk = 1'b0;
  wire [7:0] w, q;
  wire [3:0] hi, lo;
  wire p;
  wire [3:0] py, pn;
  int edges = 0;

  b_buf  u1(.a({3'b0, src}), .y({n1}));
  b_gen  u2(.a(n1), .y(n2));
  b_buf  u3(.a({3'b0, n2}), .y({n3}));
  assign n4 = n3;
  b_mix  um(.v, .en, .w, .q, .p, .hi, .lo);
  b_pair up(.a(lo), .y(py), .n(pn));

  initial begin
    // Continuous assignments have their value before time zero (an
    // always_comb block runs after the initial procedures have started)
    $display("t0 n4=%b w=%h hi=%h lo=%h", n4, w, hi, lo);
  end

  // Samples what the cones computed from inputs set in the same step
  always @(posedge clk) begin
    $display("%0t edge %0d n4=%b w=%h q=%h p=%b hi=%h lo=%h py=%h pn=%h",
             $time, edges, n4, w, q, p, hi, lo, py, pn);
    edges <= edges + 1;
  end

  // Inputs change one step before the edges that sample the outputs
  always #1 clk = ~clk;

  initial begin
    #2 src = 1'b0; v = 8'h2a;
    #2 src <= 1'b1; v <= 8'h3b;
    #2 force um.w = 8'h77;
    #2 v = 8'h44;
    #2 force um.q = 8'h5a;
    #2 v = 8'h45; en = 1'b0;
    #2 release um.q;
    #2 release um.w;
    #2 en = 1'b1;
    #2 $display("end n4=%b w=%h q=%h p=%b hi=%h lo=%h", n4, w, q, p, hi, lo);
    $finish;
  end
endmodule
