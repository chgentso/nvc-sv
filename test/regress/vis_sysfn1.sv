// System functions that run as VPI calls read their arguments by name, so
// the signals they read stay visible under --access=auto: continuous
// assignments, net and variable initialisers
module dut (
  input  logic [31:0] din,
  output logic [5:0]  o_clog2,
  output logic [5:0]  o_ones,
  output logic        o_hot
);
  assign o_clog2 = $clog2(din);
  wire [5:0] w_ones = $countones(din);
  wire       w_hot = $onehot(din);
  assign o_ones = w_ones;
  assign o_hot = w_hot;
endmodule

module vis_sysfn1;
  logic [31:0] din;
  logic [5:0]  o_clog2, o_ones;
  logic        o_hot;

  dut u_dut (.*);

  initial begin
    din = 32'd16;
    #1;
    if (o_clog2 !== 6'd4 || o_ones !== 6'd1 || o_hot !== 1'b1) begin
      $display("FAIL 16: %0d %0d %b", o_clog2, o_ones, o_hot);
      $fatal(1);
    end
    din = 32'd7;
    #1;
    if (o_clog2 !== 6'd3 || o_ones !== 6'd3 || o_hot !== 1'b0) begin
      $display("FAIL 7: %0d %0d %b", o_clog2, o_ones, o_hot);
      $fatal(1);
    end
    $display("PASSED");
  end
endmodule
