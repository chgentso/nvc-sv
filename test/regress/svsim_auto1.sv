// --sv-engine=auto: three subtrees of different kinds below one top

module auto1_gcell(input logic clk, input logic en, output logic gclk);
  logic en_l = 1'b0;
  always_ff @(negedge clk) en_l <= en;
  assign gclk = clk & en_l;
endmodule

module auto1_bank(input logic gclk, input logic rst_n, input logic [7:0] d,
                  output logic [7:0] q);
  logic [7:0] r0, r1, r2;
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) r0 <= 8'h00; else r0 <= d;
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) r1 <= 8'h11; else r1 <= r0 + 8'd1;
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) r2 <= 8'h22; else r2 <= r1 ^ r0;
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) q <= 8'h33; else q <= r2 - r0;
endmodule

// Flip-flops behind gated clocks: many clock groups per flip-flop
module auto1_big(input logic clk, input logic rst_n, input logic [3:0] en,
                 output logic [7:0] sum);
  logic g0, g1, g2, g3;
  logic [7:0] q0, q1, q2, q3;
  logic [255:0] hist;
  auto1_gcell c0(.clk, .en(en[0]), .gclk(g0));
  auto1_gcell c1(.clk, .en(en[1]), .gclk(g1));
  auto1_gcell c2(.clk, .en(en[2]), .gclk(g2));
  auto1_gcell c3(.clk, .en(en[3]), .gclk(g3));
  auto1_bank b0(.gclk(g0), .rst_n, .d(8'h05), .q(q0));
  auto1_bank b1(.gclk(g1), .rst_n, .d(q0), .q(q1));
  auto1_bank b2(.gclk(g2), .rst_n, .d(q1), .q(q2));
  auto1_bank b3(.gclk(g3), .rst_n, .d(q2), .q(q3));
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) hist <= '0; else hist <= {hist[247:0], q3};
  assign sum = q0 + q1 + q2 + q3 + hist[255:248];
endmodule

// Half of its processes stay in the kernel
module auto1_noisy(input logic clk, output logic [7:0] cnt,
                   output logic [7:0] late);
  logic [7:0] c1 = 8'd0, c2 = 8'd0, c3 = 8'd0;
  always_ff @(posedge clk) c1 <= c1 + 8'd1;
  always_ff @(posedge clk) c2 <= c1 + 8'd2;
  always_ff @(posedge clk) c3 <= c2 + 8'd3;
  always_ff @(posedge clk) cnt <= c3;
  always @(posedge clk) #1 late <= cnt;
endmodule

// Mostly ports
module auto1_wide(input logic [63:0] a, input logic [63:0] b,
                  output logic [63:0] x, output logic [63:0] y);
  logic [63:0] p, q;
  assign p = a ^ b;
  assign q = a & b;
  assign x = p | 64'h1;
  assign y = q | 64'h2;
endmodule

module svsim_auto1;
  logic clk = 0, rst_n = 0;
  logic [3:0] en = 4'b0000;
  logic [63:0] a = 64'h0123456789abcdef, b = 64'hfedcba9876543210;
  wire [7:0] sum, cnt, late;
  wire [63:0] x, y;
  auto1_big u_big(.clk, .rst_n, .en, .sum);
  auto1_noisy u_noisy(.clk, .cnt, .late);
  auto1_wide u_wide(.a, .b, .x, .y);
  always #5 clk = ~clk;
  always @(negedge clk) begin
    en <= en + 4'd3;
    a <= {a[62:0], a[63]};
  end
  always @(sum) $display("%t sum=%h", $time, sum);
  always @(late) $display("%t late=%h", $time, late);
  always @(x, y) $display("%t x=%h y=%h", $time, x, y);
  initial begin
    #12 rst_n = 1;
    #200 $display("end sum=%h cnt=%h x=%h", sum, cnt, x);
    $finish;
  end
endmodule
