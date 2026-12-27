module wr_alias_child (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output wire  [7:0] p_out
);
  logic [7:0] r_in;
  always_ff @(posedge clk) begin
    if (rst) r_in <= 8'h12;
    else     r_in <= din + 8'h05;
  end
  assign p_out = r_in ^ 8'h3c;
endmodule

module wr_alias_parent (
  input  logic       clk,
  input  logic       rst,
  input  logic [7:0] din,
  output logic [7:0] sampled_q
);
  wire [7:0] w_par;
  wr_alias_child u_child (.clk(clk), .rst(rst), .din(din), .p_out(w_par));

  always_ff @(posedge clk) begin
    if (rst) sampled_q <= 8'h00;
    else     sampled_q <= w_par;
  end
endmodule

module fastpath_wr_alias_force1;
  logic       clk = 1'b0;
  logic       rst = 1'b1;
  logic [7:0] din = 8'h04;
  logic [7:0] sampled_q;

  wr_alias_parent u_par (.clk(clk), .rst(rst), .din(din), .sampled_q(sampled_q));

  always #5 clk = ~clk;

  initial begin
    #12 rst = 1'b0;
    @(negedge clk);
    $display("S0 q=%02h par=%02h child=%02h", sampled_q, u_par.w_par, u_par.u_child.p_out);

    force u_par.u_child.p_out = 8'haa;
    #1;
    $display("S1_FORCE par=%02h child=%02h", u_par.w_par, u_par.u_child.p_out);
    @(negedge clk);
    $display("S2_SAMPLED q=%02h par=%02h child=%02h", sampled_q, u_par.w_par, u_par.u_child.p_out);

    release u_par.u_child.p_out;
    #1;
    $display("S3_REL par=%02h child=%02h", u_par.w_par, u_par.u_child.p_out);
    @(negedge clk);
    $display("S4_AFTER q=%02h par=%02h child=%02h", sampled_q, u_par.w_par, u_par.u_child.p_out);
    $finish;
  end
endmodule
