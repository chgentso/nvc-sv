// Cross-island direct-linked signal read by an owned R-cone, plus
// for-generate report processes where multiple iterations fire on the same
// clock edge, verified against --rtl-islands=off, NVC_CHECKER_VERIFY=1,
// and VCD wave dump.

module rep6_src (
  input  logic       clk,
  input  logic       rst_n,
  input  logic [7:0] din,
  output logic [7:0] bus
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) bus <= 8'h00;
    else        bus <= din ^ 8'ha5;
  end
endmodule

module rep6_chk (
  input  logic       clk,
  input  logic       rst_n,
  input  logic [7:0] bus,
  output logic [7:0] out_q
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) out_q <= 8'h00;
    else        out_q <= bus + 8'h01;
  end

  // Reads direct-linked input bus (unpublished on non-hit cycles)
  always_ff @(negedge clk) begin
    if (rst_n && (bus[7:4] == 4'hb))
      $display("%m %0t DIRECT_HIT bus=%h out_q=%h", $time, bus, out_q);
  end

  // Generate-for report processes sharing one orig_stmt
  for (genvar i = 0; i < 4; i++) begin : g_lane
    always_ff @(negedge clk) begin
      if (rst_n && bus[i] && bus[7])
        $display("%m %0t LANE[%0d] bus=%h", $time, i, bus);
    end
  end
endmodule

module vlog_island_report6;
  logic       clk = 0;
  logic       rst_n = 0;
  logic [7:0] din = 8'h00;
  wire  [7:0] bus;
  wire  [7:0] out_q;

  rep6_src u_src (.clk, .rst_n, .din, .bus);
  rep6_chk u_chk (.clk, .rst_n, .bus, .out_q);

  always #5 clk = ~clk;

  initial begin
    #12 rst_n = 1;
    @(posedge clk); din <= 8'h10; // bus = b5 -> DIRECT_HIT + LANE[0,2]
    @(posedge clk); din <= 8'h20; // bus = 85 -> LANE[0,2]
    @(posedge clk); din <= 8'ha5; // bus = 00 -> no hit
    @(posedge clk); din <= 8'h1a; // bus = bf -> DIRECT_HIT + LANE[0,1,2,3]
    @(posedge clk); din <= 8'h00;
    @(posedge clk); #1;
    $display("DONE out_q=%h", out_q);
    $finish;
  end
endmodule
