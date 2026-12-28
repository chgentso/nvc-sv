module mc_sv_child (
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

module mc_sv_parent (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] leaf_q;
  mc_vhdl_leaf u_vleaf (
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

module tb_mixed_cutout1;
  logic       clk = 0;
  logic       rst = 1;
  logic [7:0] din = 8'h00;
  wire  [7:0] sv_p_out;
  wire  [7:0] vh_p_out;

  mc_sv_parent   u_svp (.clk(clk), .rst(rst), .din(din), .dout(sv_p_out));
  mc_vhdl_parent u_vhp (.clk(clk), .rst(rst), .din(din), .dout(vh_p_out));

  always #5 clk = ~clk;

  integer i;
  initial begin
    @(negedge clk);
    @(negedge clk);
    rst = 0;
    for (i = 0; i < 6; i = i + 1) begin
      din = 8'h10 + i[7:0];
      @(posedge clk); #1;
      $display("C%0d sv_p=%02h vh_p=%02h", i, sv_p_out, vh_p_out);
    end
    $display("DONE");
    $finish;
  end
endmodule
