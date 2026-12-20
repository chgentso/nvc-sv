// Verify resolve_signal_bit() / opt_resolve_signal_bit() do not keep a
// mutated bit index when walking CONCAT/EXTRACT/PART_INSERT fails to reach
// CORE_OP_NET_RD.  Before the fix, a 1-bit async reset extracted from a
// non-NET_RD expression inside CONCAT resolved to bit 0 instead of bit 3,
// so the reset domain never triggered.
module svcore_rst_bit1_dut(
  input  wire       clk,
  input  wire [4:0] a,
  input  wire [4:0] b,
  input  wire       sel,
  output reg  [7:0] q_concat,
  output reg  [7:0] q_extract
);
  // CONCAT whose bit 3 is a non-NET_RD expression (a[0] & b[0])
  wire [7:0] k = {a[3:0], (a[0] & b[0]), 3'b010};
  wire rst_concat = k[3];

  always @(posedge clk or posedge rst_concat) begin
    if (rst_concat)
      q_concat <= 8'hc3;
    else
      q_concat <= q_concat + 8'd1;
  end

  // EXTRACT of a wide vector driven by an arithmetic/OR expression
  wire [4:0] s = sel ? (a + b) : (a | b);
  wire rst_ext = s[3];

  always @(posedge clk or posedge rst_ext) begin
    if (rst_ext)
      q_extract <= 8'ha5;
    else
      q_extract <= q_extract + 8'd1;
  end

  // Verify the async-reset bit survives when nested inside PART_INSERT
  reg [7:0] q_part;
  wire [3:0] p_base = a[3:0];
  wire [3:0] p_ins = {a[2:0], (a[1] ^ b[1])};
  wire [7:0] p = {p_base, p_ins};
  wire rst_part = p[0];

  always @(posedge clk or posedge rst_part) begin
    if (rst_part)
      q_part <= 8'h3c;
    else
      q_part <= q_part + 8'd1;
  end
endmodule

module svcore_rst_bit1;
  reg clk = 1'b0;
  reg [4:0] a = 5'd0;
  reg [4:0] b = 5'd0;
  reg sel = 1'b0;
  wire [7:0] q_concat, q_extract;

  svcore_rst_bit1_dut u(clk, a, b, sel, q_concat, q_extract);

  initial begin
    #2;
    sel = 1'b1;
    a = 5'd3; // a[0]=1, a[1]=1
    b = 5'd5; // b[0]=1, b[1]=0 -> a+b=8 (bit3=1), a[0]&b[0]=1, a[1]^b[1]=1
    #2;
    $display("RST q_concat=%h q_extract=%h q_part=%h",
             q_concat, q_extract, u.q_part);
    if (q_concat !== 8'hc3 || q_extract !== 8'ha5 || u.q_part !== 8'h3c)
      $fatal(1, "FAIL rst");
    sel = 1'b0;
    a = 5'd0;
    b = 5'd0;
    #2 clk = 1'b1;
    #2;
    $display("INC q_concat=%h q_extract=%h q_part=%h",
             q_concat, q_extract, u.q_part);
    if (q_concat !== 8'hc4 || q_extract !== 8'ha6 || u.q_part !== 8'h3d)
      $fatal(1, "FAIL inc");
    $display("DONE");
    $finish;
  end
endmodule
