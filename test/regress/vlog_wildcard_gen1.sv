module arb2_pic (
  input  logic [1:0] ready,
  input  logic       shift,
  input  logic       clk,
  input  logic       rst_l,
  output logic       tid
);
  always_comb begin
    if (!rst_l)
      tid = 1'b0;
    else if (shift)
      tid = ready[1];
    else
      tid = ready[0];
  end
endmodule

module child_dflt (
  input  logic       sig,
  input  int         dflt = 7,
  output logic [3:0] out_v
);
  assign out_v = sig ? dflt[3:0] : 4'h0;
endmodule

module child_late (
  input  logic [1:0] late_ready,
  output logic       late_out
);
  assign late_out = late_ready[0];
endmodule

module vlog_wildcard_gen1;
  logic clk = 1'b0;
  logic rst_l = 1'b1;
  logic tid_if, tid_nest, tid_late;
  logic [3:0] out_dflt;

  // 1. .* inside an if-generate block finding local 'ready' plus module 'clk'/'rst_l'
  if (1) begin : gen_arb
    logic [1:0] ready;
    logic       arb_shift;
    assign ready = 2'b10;
    assign arb_shift = 1'b1;

    arb2_pic pic_arbiter (.*,
      .shift(arb_shift),
      .tid(tid_if));
  end

  // 2. Nested generate blocks: inner declaration shadows outer declaration
  logic [1:0] ready = 2'b00;
  if (1) begin : gen_outer
    logic [1:0] ready = 2'b01;
    if (1) begin : gen_inner
      logic [1:0] ready = 2'b10;
      arb2_pic pic_nest (.*,
        .shift(1'b1),
        .tid(tid_nest));
    end
  end

  // 3. Port without default connects to later local decl; port with default
  //    keeps its default value instead of binding to a later decl
  if (1) begin : gen_order
    child_late u_late (.*, .late_out(tid_late));
    logic [1:0] late_ready;
    assign late_ready = 2'b01;

    child_dflt u_dflt (.*, .sig(1'b1), .out_v(out_dflt));
    int dflt = 99;
  end

  initial begin
    #1;
    if (tid_if !== 1'b1)
      $fatal(1, "tid_if=%b expected 1", tid_if);
    if (tid_nest !== 1'b1)
      $fatal(1, "tid_nest=%b expected 1", tid_nest);
    if (tid_late !== 1'b1)
      $fatal(1, "tid_late=%b expected 1", tid_late);
    if (out_dflt !== 4'd7)
      $fatal(1, "out_dflt=%0d expected 7", out_dflt);
    $display("PASSED");
  end
endmodule
