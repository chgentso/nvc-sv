// Unique and priority checks in svsim cones (--sv-engine=fast)

module uniq1_dut (input logic clk, input logic [1:0] sel,
                  output logic [3:0] y, output logic [3:0] q);
  always_comb begin
    unique case (sel)
      2'd0: y = 4'h1;
      2'd1: y = 4'h2;
      2'd2: y = 4'h4;
    endcase
  end

  always_ff @(posedge clk) begin
    priority case (sel)
      2'd0: q <= 4'h1;
      2'd1: q <= 4'h2;
    endcase
  end
endmodule

module svsim_uniq1;
  logic clk = 0;
  logic [1:0] s0 = 0, s1 = 0;
  logic [3:0] y0, y1, q0, q1;

  uniq1_dut u0 (clk, s0, y0, q0);
  uniq1_dut u1 (clk, s1, y1, q1);

  always #5 clk = ~clk;

  initial begin
    #1 s0 = 3;            // Violation of u0's unique case at 1
    #1 s0 = 0;
    #1 s1 = 3;            // u1 violates at 3, u0's run at 3 is replaced
       s0 = 3;            // by a later one in the same time step: the
       #0 s0 = 1;         // reports are kept per instance
    #10 s1 = 2;           // u1's flip-flop violates at 5, 15, 25, ...
    #20 s0 = 2;           // u0's flip-flop violates at 35 and 45, the
                          // second time with an unchanged input
    #20 s0 = 0;
    #10 $display("%0t y0=%h y1=%h q0=%h q1=%h", $time, y0, y1, q0, q1);
    $finish;
  end
endmodule
