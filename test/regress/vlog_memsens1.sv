// The indices of every select of an array read by a combinational process
// are in its implicit sensitivity list (IEEE 1800-2023 9.2.2.2.1, 9.4.2.2)
module vlog_memsens1;
  logic [1:0] r = 2'd1, a = 2'd1, k = 2'd0;
  logic [3:0] mem0 [0:3] = '{4'd1, 4'd2, 4'd4, 4'd8};
  logic [7:0] vec = 8'b1010_0101;
  logic [3:0] y1, y2, y3, y4;
  always_comb y1 = mem0[r] + mem0[a];
  always @* y2 = mem0[r] + mem0[a];
  always_comb y3 = mem0[r] | mem0[a][k +: 2];
  always @* y4 = {vec[r], vec[a], vec[k +: 2]};
  initial begin
    #1 $display("%0d %0d %b %b", y1, y2, y3, y4);
    a = 2'd2;
    #1 $display("%0d %0d %b %b", y1, y2, y3, y4);
    r = 2'd0;
    #1 $display("%0d %0d %b %b", y1, y2, y3, y4);
    k = 2'd1;
    #1 $display("%0d %0d %b %b", y1, y2, y3, y4);
    $finish;
  end
endmodule
