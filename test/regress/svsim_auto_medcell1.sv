// --sv-engine=auto sends a structural netlist of strictly-flat medium cells
// (>24 statements each, so not small leaf cells) to svsim.

module my_mac_cell #(
  parameter [7:0] COEFF = 8'h03
) (
  input  logic        clk,
  input  logic        rst,
  input  logic [7:0]  a_in,
  input  logic [15:0] acc_in,
  output logic [7:0]  a_out,
  output logic [15:0] acc_out
);
  // Strictly flat: ~34 statements (>24 small-cell limit, <=512 medium-cell limit)
  logic [7:0]  s0, s1, s2, s3, s4, s5, s6, s7;
  logic [15:0] p0, p1, p2, p3, p4, p5, p6, p7;
  logic [15:0] m0, m1, m2, m3, m4, m5, m6, m7;
  logic [15:0] r0, r1, r2, r3, r4, r5, r6, r7;

  assign s0 = a_in ^ COEFF;
  assign s1 = s0 + 8'd1;
  assign s2 = {s1[6:0], s1[7]};
  assign s3 = s2 ^ 8'h5a;
  assign s4 = s3 + COEFF;
  assign s5 = {s4[5:0], s4[7:6]};
  assign s6 = s5 ^ s0;
  assign s7 = s6 + s1;

  assign p0 = {8'd0, s0} * {8'd0, COEFF};
  assign p1 = {8'd0, s1} + p0;
  assign p2 = p1 ^ {8'd0, s2};
  assign p3 = p2 + {8'd0, s3};
  assign p4 = p3 ^ {8'd0, s4};
  assign p5 = p4 + {8'd0, s5};
  assign p6 = p5 ^ {8'd0, s6};
  assign p7 = p6 + {8'd0, s7};

  assign m0 = p0 + acc_in;
  assign m1 = p1 ^ m0;
  assign m2 = p2 + m1;
  assign m3 = p3 ^ m2;
  assign m4 = p4 + m3;
  assign m5 = p5 ^ m4;
  assign m6 = p6 + m5;
  assign m7 = p7 + m6;

  always @(posedge clk) if (rst) r0 <= 16'd0; else r0 <= m0;
  always @(posedge clk) if (rst) r1 <= 16'd0; else r1 <= m1;
  always @(posedge clk) if (rst) r2 <= 16'd0; else r2 <= m2;
  always @(posedge clk) if (rst) r3 <= 16'd0; else r3 <= m3;
  always @(posedge clk) if (rst) r4 <= 16'd0; else r4 <= m4;
  always @(posedge clk) if (rst) r5 <= 16'd0; else r5 <= m5;
  always @(posedge clk) if (rst) r6 <= 16'd0; else r6 <= m6;
  always @(posedge clk) if (rst) r7 <= 16'd0; else r7 <= m7;

  assign a_out   = r7[7:0] ^ s7;
  assign acc_out = r7 ^ r3 ^ r0;
endmodule

module svsim_auto_medcell1_dut (
  input  logic        clk,
  input  logic        rst,
  input  logic [7:0]  din,
  output logic [15:0] dout
);
  wire [7:0]  a [0:20];
  wire [15:0] acc [0:20];

  assign a[0]   = din;
  assign acc[0] = 16'h1234;

  genvar g;
  generate
    for (g = 0; g < 20; g = g + 1) begin : stage
      my_mac_cell #(.COEFF(8'h11 + g[7:0])) u_cell (
        .clk(clk), .rst(rst),
        .a_in(a[g]), .acc_in(acc[g]),
        .a_out(a[g + 1]), .acc_out(acc[g + 1])
      );
    end
  endgenerate

  assign dout = acc[20];
endmodule

module svsim_auto_medcell1;
  logic        clk = 0;
  logic        rst = 1;
  logic [7:0]  din = 8'h00;
  logic [15:0] dout;
  integer i;

  svsim_auto_medcell1_dut dut (.clk(clk), .rst(rst), .din(din), .dout(dout));

  always #5 clk = ~clk;

  initial begin
    repeat (3) @(posedge clk);
    #1 $display("rst dout=%04h", dout);
    rst = 0;
    for (i = 1; i <= 32; i = i + 1) begin
      din = i[7:0] * 8'd7 + 8'd3;
      @(posedge clk);
      #1 $display("c=%0d dout=%04h", i, dout);
    end
    $finish;
  end
endmodule
