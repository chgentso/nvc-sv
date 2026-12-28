module mf_sv_leaf (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  always_ff @(posedge clk) begin
    if (rst)
      dout <= 8'h00;
    else
      dout <= din + 8'd2;
  end
endmodule

// 1. SV parent -> VHDL child
module mf_sv_parent (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] leaf_q;
  mf_vhdl_leaf u_vleaf (
    .clk  (clk),
    .rst  (rst),
    .din  (din),
    .dout (leaf_q)
  );

  always_ff @(posedge clk) begin
    if (rst)
      dout <= 8'h00;
    else
      dout <= leaf_q ^ 8'h5a;
  end
endmodule

// 3a. SV -> VHDL -> SV middle
module mf_sv_mid_vh (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] vq;
  mf_vhdl_leaf u_vl (
    .clk  (clk),
    .rst  (rst),
    .din  (din),
    .dout (vq)
  );

  always_ff @(posedge clk) begin
    if (rst)
      dout <= 8'h00;
    else
      dout <= vq + 8'd4;
  end
endmodule

// 3b. SV -> VHDL -> SV outer
module mf_sv_v_sv (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] mq;
  mf_vhdl_mid_sv u_mid (
    .clk  (clk),
    .rst  (rst),
    .din  (din),
    .dout (mq)
  );

  always_ff @(posedge clk) begin
    if (rst)
      dout <= 8'h00;
    else
      dout <= mq ^ 8'h33;
  end
endmodule

// 4. Composite record port across SV <-> VHDL (tag[12:9], data[8:1], en[0])
module mf_sv_rec_wrap (
  input  logic        clk,
  input  logic        rst,
  input  logic [12:0] pin,
  output logic [12:0] pout
);
  logic [12:0] rq;
  mf_vhdl_rec_dut u_rec (
    .clk  (clk),
    .rst  (rst),
    .pin  (pin),
    .pout (rq)
  );

  always_ff @(posedge clk) begin
    if (rst)
      pout <= 13'h0;
    else
      pout <= rq;
  end
endmodule

// 5. Fusion + cutout coexistence (fuses mf_vhdl_leaf, cuts out mf_vhdl_real_cut)
module mf_sv_coexist (
  input  logic        clk,
  input  logic        rst,
  input  logic [7:0]  din,
  input  logic signed [31:0] rx,
  output logic [7:0]  dout,
  output logic signed [31:0] ry
);
  logic [7:0] lq;
  logic signed [31:0] rq;

  mf_vhdl_leaf u_fused (
    .clk  (clk),
    .rst  (rst),
    .din  (din),
    .dout (lq)
  );

  mf_vhdl_real_cut u_cut (
    .x (rx),
    .y (rq)
  );

  always_ff @(posedge clk) begin
    if (rst) begin
      dout <= 8'h00;
      ry   <= 32'sd0;
    end else begin
      dout <= lq + 8'd7;
      ry   <= rq;
    end
  end
endmodule

module tb_mixed_fuse1;
  logic        clk = 0;
  logic        rst = 1;
  logic [7:0]  din = 8'h00;
  logic [12:0] pin = 13'h0;
  logic signed [31:0] rx = 32'sd0;

  wire [7:0]  sv_p_out;
  wire [7:0]  vh_p_out;
  wire [7:0]  svvsv_out;
  wire [7:0]  vhsvh_out;
  wire [12:0] rec_out;
  wire [7:0]  coex_out;
  wire signed [31:0] coex_ry;

  mf_sv_parent   u_svp   (.clk(clk), .rst(rst), .din(din), .dout(sv_p_out));
  mf_vhdl_parent u_vhp   (.clk(clk), .rst(rst), .din(din), .dout(vh_p_out));
  mf_sv_v_sv     u_svvsv (.clk(clk), .rst(rst), .din(din), .dout(svvsv_out));
  mf_vh_s_vh     u_vhsvh (.clk(clk), .rst(rst), .din(din), .dout(vhsvh_out));
  mf_sv_rec_wrap u_rec   (.clk(clk), .rst(rst), .pin(pin), .pout(rec_out));
  mf_sv_coexist  u_coex  (.clk(clk), .rst(rst), .din(din), .rx(rx),
                          .dout(coex_out), .ry(coex_ry));

  always #5 clk = ~clk;

  integer i;
  initial begin
    @(negedge clk);
    @(negedge clk);
    rst = 0;
    for (i = 0; i < 12; i = i + 1) begin
      din = 8'h10 + i[7:0];
      pin = {i[3:0], (8'h40 + i[7:0]), i[0]};
      rx  = i * 4;
      @(posedge clk); #1;
      $display("C%02d svp=%02h vhp=%02h svvsv=%02h vhsvh=%02h rec=%04h coex=%02h ry=%0d",
               i, sv_p_out, vh_p_out, svvsv_out, vhsvh_out, rec_out, coex_out, coex_ry);
    end
    $display("DONE");
    $finish;
  end
endmodule
