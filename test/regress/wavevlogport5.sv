module wavevlogport5_sub(input logic clk, input logic [1:0] p, input logic [3:0] d,
                         output logic [3:0] q);
  always @(posedge clk) q <= d + p;
endmodule

typedef enum logic [5:0] {OP_A, OP_B, OP_C, OP_D} wavevlogport5_op_t;
typedef struct packed { logic [3:0] hi; logic [1:0] lo; } wavevlogport5_ps_t;

module wavevlogport5_mid(input wavevlogport5_op_t op,
                         input wavevlogport5_ps_t ps, input logic clk,
                         output logic [3:0] q, output logic [3:0] qs);
  wavevlogport5_sub u(.clk(clk), .p(op[1:0]), .d(4'd1), .q(q));
  wavevlogport5_sub v(.clk(clk), .p(ps[3:2]), .d(4'd2), .q(qs));
endmodule

module wavevlogport5;
  wavevlogport5_op_t op;
  wavevlogport5_ps_t ps;
  logic mclk;
  logic [3:0] mq, mqs;
  wavevlogport5_mid m(op, ps, mclk, mq, mqs);
  logic [3:0] ck[1:0];
  logic [3:0] pp[1:0];
  logic [3:0] mm[1:0][2:0];
  logic [3:0][3:0] pk;
  logic [3:0] z5;
  logic [3:0] x, z0, z1, z2, z3, z4;
  logic [3:0] zg[1:0];
  wavevlogport5_sub u0(.clk(ck[1][0]), .p(pp[0][1:0]), .d(x), .q(z0));
  wavevlogport5_sub u1(.clk(ck[0][3]), .p(pp[1][2+:2]), .d(x), .q(z1));
  wavevlogport5_sub u2(.clk(ck[1][3-:1]), .p(pp[1][2:1]), .d(x), .q(z2));
  wavevlogport5_sub u3(.clk(ck[0][0]), .p(mm[1][0][3:2]), .d(mm[0][2]), .q(z3));
  wavevlogport5_sub u4(.clk(ck[1][1]), .p(mm[0][1][2:1]), .d(mm[1][1]), .q(z4));
  wavevlogport5_sub u5(.clk(pk[3][2]), .p(pk[2][1:0]), .d(pk[1][3:0]), .q(z5));
  for (genvar i = 0; i < 2; i++) begin : g
    wavevlogport5_sub u(.clk(ck[i][i + 1]), .p(pp[i][3:2]), .d(x), .q(zg[i]));
  end
  initial begin
    mclk = 0; op = OP_A; ps = 6'b0;
    pk = 16'h1234;
    ck[0] = 4'b0000; ck[1] = 4'b0000; pp[0] = 0; pp[1] = 0; x = 1;
    for (int i = 0; i < 2; i++) for (int j = 0; j < 3; j++) mm[i][j] = i * 3 + j;
    repeat (4) begin
      #3 x = x + 1; pp[0] = pp[0] + 1; pp[1] = pp[1] + 3;
      mm[1][0] = mm[1][0] + 4; mm[0][2] = mm[0][2] + 1; mm[0][1] = mm[0][1] + 2;
      mm[1][1] = mm[1][1] + 3; pk = pk + 16'h0501; pk[15:12] = ~pk[15:12];
      op = wavevlogport5_op_t'(op + 1); ps = ps + 6'd5;
      #2 ck[0] = ~ck[0]; ck[1] = ~ck[1]; mclk = ~mclk;
    end
    #1 $finish;
  end
endmodule
