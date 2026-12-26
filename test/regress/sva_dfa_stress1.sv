// SVA-DFA stress test covering:
// - disable iff (sync + async mid-sequence abort, and X-valued disable)
// - multi-clock property (@(posedge clk1) ... |=> @(posedge clk2) ...)
// - X-valued antecedent (vacuous) and X-valued consequent (fail)
// - overlapping sequences (##[1:3], [*1:2], ##0, throughout)
// Verified bit-for-bit across off/fast/core (DFA=0/1) and --threads=4.

module sva_dfa_core_dut (
  input  logic       clk1,
  input  logic       clk2,
  input  logic       rst,
  input  logic       req,
  input  logic       ack,
  input  logic       en,
  input  logic [7:0] din,
  output logic [7:0] q
);
  logic [7:0] pipe0, pipe1;

  always @(posedge clk1) begin
    if (rst === 1'b1) begin
      pipe0 <= 8'h0;
      pipe1 <= 8'h0;
    end else begin
      pipe0 <= din ^ {7'h0, req};
      pipe1 <= pipe0 + {7'h0, ack};
    end
  end

  assign q = pipe0 ^ pipe1;

  // 1. disable iff with overlapping ##[1:3]
  property p_dis_ovl;
    @(posedge clk1) disable iff (rst)
      req |-> ##[1:3] ack;
  endproperty
  a_dis_ovl: assert property (p_dis_ovl)
    $display("T=%0t A_DIS_OVL PASS", $time);
  else
    $display("T=%0t A_DIS_OVL FAIL", $time);

  // 2. throughout + repetition [*1:2]
  property p_thru;
    @(posedge clk1) disable iff (rst)
      (req && en) |=> (en throughout (##[0:1] ack));
  endproperty
  a_thru: assert property (p_thru)
    $display("T=%0t A_THRU PASS", $time);
  else
    $display("T=%0t A_THRU FAIL", $time);

  // 3. Same-cycle ##0 + X-sensitive consequent
  property p_same_x;
    @(posedge clk1) disable iff (rst)
      (req === 1'b1) |-> ##0 (ack == 1'b1);
  endproperty
  a_same_x: assert property (p_same_x)
    $display("T=%0t A_SAME_X PASS", $time);
  else
    $display("T=%0t A_SAME_X FAIL", $time);

  // 4. Multi-clock property across clk1 -> clk2
  property p_mclk;
    @(posedge clk1) disable iff (rst)
      (req && !ack) |=> @(posedge clk2) ack;
  endproperty
  a_mclk: assert property (p_mclk)
    $display("T=%0t A_MCLK PASS", $time);
  else
    $display("T=%0t A_MCLK FAIL", $time);

  // 5. Cover overlapping sequence
  c_ovl: cover property (@(posedge clk1) disable iff (rst)
    req ##1 en[*1:2] ##1 ack)
    $display("T=%0t C_OVL HIT", $time);
endmodule

module sva_dfa_stress1;
  logic       clk1 = 1'b0;
  logic       clk2 = 1'b0;
  logic       rst  = 1'b1;
  logic       req  = 1'b0;
  logic       ack  = 1'b0;
  logic       en   = 1'b0;
  logic [7:0] din  = 8'h0;
  wire  [7:0] q;

  sva_dfa_core_dut u_dut (
    .clk1(clk1), .clk2(clk2), .rst(rst),
    .req(req), .ack(ack), .en(en), .din(din), .q(q)
  );

  always #5 clk1 = ~clk1;
  always #7 clk2 = ~clk2;

  initial begin
    // Initial reset
    #12;
    rst = 1'b0;

    // Cycle 1: vacuous (req=0)
    @(negedge clk1); req = 0; ack = 0; en = 1; din = 8'h11;

    // Cycle 2-4: overlapping reqs, ack arrives in window -> PASS + C_OVL
    @(negedge clk1); req = 1; ack = 0; en = 1; din = 8'h22;
    @(negedge clk1); req = 1; ack = 0; en = 1; din = 8'h33;
    @(negedge clk1); req = 0; ack = 1; en = 1; din = 8'h44;
    @(negedge clk1); req = 0; ack = 1; en = 1; din = 8'h55;

    // Cycle 6-8: req with no ack -> FAIL
    @(negedge clk1); req = 1; ack = 0; en = 1; din = 8'h66;
    @(negedge clk1); req = 0; ack = 0; en = 0; din = 8'h77;
    @(negedge clk1); req = 0; ack = 0; en = 0; din = 8'h88;
    @(negedge clk1); req = 0; ack = 0; en = 0; din = 8'h99;

    // Cycle 10: async rst mid-sequence -> must abort without FAIL
    @(negedge clk1); req = 1; ack = 0; en = 1; din = 8'haa;
    #2; rst = 1'b1;
    #3; rst = 1'b0;
    @(negedge clk1); req = 0; ack = 0; en = 0; din = 8'hbb;
    @(negedge clk1); req = 0; ack = 0; en = 0; din = 8'hcc;

    // Cycle 13: X-valued antecedent (req=x -> must NOT fire A_DIS_OVL)
    @(negedge clk1); req = 1'bx; ack = 0; en = 1; din = 8'hdd;
    @(negedge clk1); req = 0;    ack = 0; en = 1; din = 8'hee;

    // Cycle 15: X-valued consequent (req=1, ack=x -> A_SAME_X FAIL)
    @(negedge clk1); req = 1'b1; ack = 1'bx; en = 1; din = 8'h12;
    @(negedge clk1); req = 0;    ack = 1'b1; en = 1; din = 8'h34;

    // Cycle 17: X-valued disable iff (rst=x -> does NOT disable)
    @(negedge clk1); rst = 1'bx; req = 1'b1; ack = 1'b1; en = 1; din = 8'h56;
    @(negedge clk1); rst = 1'b0; req = 0;    ack = 1'b1; en = 1; din = 8'h78;

    repeat (4) @(negedge clk1);
    $display("FINAL q=%02h", q);
    $finish;
  end
endmodule
