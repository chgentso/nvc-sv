// Cone extraction for --sv-engine=fast (descriptor dump)

// Chain of continuous assignments with hidden intermediate nets: merged
// into one cone; the output port is not merged away
module d_chain(input logic [7:0] a, output logic [7:0] y);
  logic [7:0] t1, t2;
  assign t1 = a + 8'd1;
  assign t2 = t1 ^ 8'h55;
  assign y = t2 - 8'd3;
endmodule

// Assignment into always_comb into assignment: one combinational cone;
// always @* waits for a first event and is never merged
module d_comb(input logic [3:0] a, b, output logic [3:0] y, z);
  logic [3:0] s, c;
  assign s = a & b;
  always_comb c = s + 4'd1;
  assign y = c;
  always @* z = a | b;
endmodule

// Two flip-flop domains, one with an asynchronous reset, a memory and a
// register assigned twice in a time step
module d_ff(input logic clk, rst_n, input logic [7:0] d,
            output logic [7:0] q, r, output logic [7:0] rd);
  logic [7:0] mem [0:3];
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 8'h00;
    else begin
      q <= d;
      mem[d[1:0]] <= d;
    end
  always @(negedge clk) begin
    r <= 8'h00;
    if (d[0]) r <= d;
  end
  always_ff @(posedge clk) rd <= mem[q[1:0]];
endmodule

// Assignments to different bits of one vector: a false loop at net level,
// ordered per bit
module d_bits(input logic a, output logic [3:0] v);
  assign v[0] = a;
  assign v[1] = ~v[0];
  assign v[2] = v[1] & a;
  assign v[3] = v[2] | v[0];
endmodule

// A true combinational loop: the body stays in islands
module d_loop(input logic a, output logic y);
  logic p, q;
  assign p = a & q;
  assign q = p | a;
  assign y = q;
endmodule

// A net a kernel process waits on is published, its writer is a cone; the
// process stays in the kernel
module d_pub(input logic clk, input logic [3:0] a, output logic [3:0] y);
  logic [3:0] s;
  assign s = a + 4'd2;
  assign y = s;
  always @(s) if (s == 4'hf) $display("s full");
endmodule

// Latch, signed and 2-state nets, a generate loop (a cone per iteration)
// and a net written by an initial block feeding a cone
module d_misc(input logic [3:0] a, input logic en, output logic [3:0] l,
              output int s, output logic [3:0] g, output logic [3:0] k2);
  logic signed [7:0] sv;
  logic [3:0] k;
  always_latch if (en) l = a;
  assign sv = $signed(a) * 8'sd3;
  assign s = sv;
  for (genvar i = 0; i < 4; i++) begin : gb
    assign g[i] = a[3 - i];
  end
  initial k = 4'h5;
  assign k2 = k ^ a;
endmodule

// Variables a combinational block assigns on every path before it reads
// them are not inputs of its cone: no self_read, and the assignment that
// reads its result is merged; w is read before it is assigned
module d_temp(input logic [7:0] a, b, output logic [7:0] y, z);
  logic [7:0] t1, t2, u, w;
  always_comb begin
    t1 = a + b;
    t2 = t1 ^ 8'h0f;
    if (a[0]) u = t2;
    else u = t1;
  end
  assign y = u;
  always_comb begin
    if (a[1]) w = b;
    z = w;
  end
endmodule

// Port connections: a whole net shares a slot, an expression stays a
// kernel port map and publishes what it reads
module d_top(input logic clk, rst_n, input logic [7:0] d,
             output logic [7:0] y1, q);
  logic [7:0] w, r, rd;
  logic [3:0] y2, z2;
  logic [3:0] v;
  logic yl;
  d_chain u_chain(.a(d), .y(w));
  d_comb u_comb(.a(d[3:0]), .b(w[7:4] ^ 4'h3), .y(y2), .z(z2));
  d_ff u_ff(.clk, .rst_n, .d(w), .q, .r, .rd);
  d_bits u_bits(.a(d[0]), .v);
  d_loop u_loop(.a(d[1]), .y(yl));
  d_pub u_pub(.clk, .a(v), .y());
  d_misc u_misc(.a(d[7:4]), .en(rst_n), .l(), .s(), .g(), .k2());
  logic [7:0] ty, tz;
  d_temp u_temp(.a(d), .b(w), .y(ty), .z(tz));
  assign y1 = rd + {y2, z2} + ty + tz;
endmodule

module svsim_desc1;
  logic clk = 0, rst_n = 0;
  logic [7:0] d = 8'h11;
  wire [7:0] y1, q;
  d_top top(.*);
  always #5 clk = ~clk;
  initial begin
    #12 rst_n = 1;
    #40 $display("y1=%h q=%h", y1, q);
    $finish;
  end
endmodule
