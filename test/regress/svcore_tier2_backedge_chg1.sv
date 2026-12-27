module backedge_dut (
  input  logic       clk,
  input  logic       rst,
  input  logic       l_en,
  input  logic [7:0] cnt,
  output logic [7:0] a,
  output logic [7:0] b,
  output logic [7:0] c,
  output logic [7:0] r_a,
  output logic [7:0] r_b
);
  logic [7:0] y1, y2, q_lat;

  always_latch begin
    if (l_en)
      q_lat = a;
  end

  // Multi-output combinational step where `a` feeds the earlier latch
  // (back-edge, idempotent so it converges in <=1 pass) while `b` and `c`
  // feed downstream combinational steps and FF banks.
  always_comb begin
    a = (cnt[2:0] == 3'b000) ? 8'h00 : (q_lat | cnt);
    b = (cnt + 8'h13) ^ {4'h5, q_lat[3:0]};
    c = (cnt ^ 8'ha5) + (l_en ? 8'h07 : 8'h01);
  end

  always_comb begin
    y1 = b ^ 8'h5a;
    y2 = c + 8'h21;
  end

  always_ff @(posedge clk) begin
    if (rst) begin
      r_a <= 8'h00;
      r_b <= 8'h00;
    end else begin
      r_a <= y1;
      r_b <= y2;
    end
  end
endmodule

module svcore_tier2_backedge_chg1;
  logic       clk = 1'b0;
  logic       rst = 1'b1;
  logic       l_en = 1'b0;
  logic [7:0] cnt = 8'h00;
  logic [7:0] a, b, c, r_a, r_b;

  backedge_dut u_dut (
    .clk(clk), .rst(rst), .l_en(l_en), .cnt(cnt),
    .a(a), .b(b), .c(c), .r_a(r_a), .r_b(r_b)
  );

  initial begin
    for (int i = 0; i < 64; i++) begin
      cnt  = i[7:0];
      l_en = (i >= 10) && (i[1:0] != 2'b00);
      if (i == 2) rst = 1'b0;
      #5 clk = 1'b1;
      #5 clk = 1'b0;
      if (i >= 8 && (i % 4 == 0))
        $display("C%02d a=%02h b=%02h c=%02h ra=%02h rb=%02h", i, a, b, c, r_a, r_b);
    end
    $finish;
  end
endmodule
