module formalgen1 #(parameter int N = 2) (
  input  logic         clk,
  input  logic [N-1:0] a,
  output logic [N-1:0] q
);
  genvar i;
  generate
    for (i = 0; i < N; i++) begin : g
      always_ff @(posedge clk) q[i] <= a[i];
      a_i: assert property (@(posedge clk) a[i] |=> q[i]);
    end
  endgenerate
endmodule
