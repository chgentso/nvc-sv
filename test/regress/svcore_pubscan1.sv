module svcore_pubscan1_dut(input logic clk, input logic rst, input logic [7:0] d,
                           output logic [799:0] q);
  for (genvar i = 0; i < 100; i++) begin : g
    logic [7:0] r, s, t;
    logic [31:0] w;
    always @(posedge clk) begin
      if (rst) begin r <= i; w <= 32'd0; end
      else begin r <= r + d + i; w <= {w[30:0], r[0] ^ w[31]}; end
    end
    assign s = r ^ {r[3:0], r[7:4]};
    assign t = s + d;
    assign q[i * 8 +: 8] = t ^ w[7:0];
  end
endmodule

module svcore_pubscan1;
  logic clk = 0, rst = 1;
  logic [7:0] d = 8'd1;
  logic [799:0] q;
  svcore_pubscan1_dut u(clk, rst, d, q);
  always #5 clk = ~clk;
  integer n;
  initial begin
    #12 rst = 0;
    for (n = 0; n < 30; n++) begin
      #10 d = d * 3 + 1;
      if (n == 15) #3 d = 8'hxx;
    end
    $display("q %h", q);
    $finish;
  end
endmodule
