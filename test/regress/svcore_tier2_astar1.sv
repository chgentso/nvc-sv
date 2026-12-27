module astar_dut (
  input  logic       clk,
  input  logic [7:0] cnt,
  output logic [7:0] r_out,
  output logic       late_hit
);
  logic [7:0] s1, s2;
  logic       late_trig;
  logic [7:0] hit_cnt;

  always_comb begin
    s1 = cnt + 8'h03;
    s2 = s1 ^ 8'h5a;
  end

  always_ff @(posedge clk) begin
    r_out <= s2;
    if (cnt == 8'd20)
      late_trig <= 1'b1;
    else if (cnt == 8'd0)
      late_trig <= 1'b0;
  end

  always @* begin
    late_hit = (late_trig === 1'b1);
  end
endmodule

module svcore_tier2_astar1;
  logic       clk = 1'b0;
  logic [7:0] cnt = 8'h00;
  logic [7:0] r_out;
  logic       late_hit;
  int         seen = 0;

  astar_dut u_dut (
    .clk(clk), .cnt(cnt), .r_out(r_out), .late_hit(late_hit)
  );

  always @(posedge late_hit) begin
    seen = seen + 1;
    $display("ASTAR T=%0t cnt=%0d seen=%0d", $time, cnt, seen);
  end

  initial begin
    for (int i = 0; i < 40; i++) begin
      cnt = i[7:0];
      #5 clk = 1'b1;
      #5 clk = 1'b0;
    end
    $display("FINAL r_out=%02h late_hit=%b seen=%0d", r_out, late_hit, seen);
    $finish;
  end
endmodule
