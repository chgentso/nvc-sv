module formalmc1 #(parameter bit DISABLE = 0) (
  input  logic                clk1,
  input  logic                clk2,
  input  logic [(1 <<< 1)-1:0] a,
  output logic [(1 <<< 1)-1:0] q1,
  output logic                q2
);
  genvar i;
  generate
    if (!DISABLE) begin : g_en
      for (i = 0; i < (1 <<< 1); i++) begin : g_bit
        always_ff @(posedge clk1) q1[i] <= a[i];
        a_1clk: assert property (@(posedge clk1) a[i] |=> q1[i]);
      end
    end
  endgenerate

  always_ff @(posedge clk2) q2 <= q1[0];
  a_2clk: assert property (((@(posedge clk1) a[0]) ##1 (@(posedge clk2) q1[0]))
                           |=> @(posedge clk2) q2);
  a_clk2: assert property (@(posedge clk2) q1[0] |=> q2);
endmodule
