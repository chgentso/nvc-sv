// Waveforms of --sv-engine=fast (svsim_wave1.sh): nets svsim keeps to
// itself are dumped with their end-of-step values
module svsim_wave1_core(input logic clk, input logic rst,
                        input logic [7:0] a, input logic [7:0] b,
                        output logic [7:0] q, output logic [8:0] sum,
                        output logic [71:0] wide);
  logic [7:0] t1, t2, t3;
  logic [7:0] mem [0:3];
  logic [1:0] wa;
  bit   [3:0] cnt2;
  logic       par;
  assign sum = a + b;
  always_comb t1 = a ^ b;
  always @* t2 = t1 + 8'd3;
  assign t3 = rst ? 8'hzz : t2 & 8'hf0;
  assign par = ^t3;
  always @(t1 or b) wide = {t1, b, 56'h0123456789abcd} ^ {64'h0, t2};
  always_ff @(posedge clk or posedge rst)
    if (rst) begin q <= 8'hxx; wa <= 0; cnt2 <= 0; end
    else begin q <= t2 ^ mem[wa]; wa <= wa + 1; cnt2 <= cnt2 + 1; end
  always_ff @(posedge clk) mem[wa] <= t1;
endmodule

module svsim_wave1;
  logic clk = 0, rst = 1;
  logic [7:0] a = 8'h11, b;
  wire [7:0] q0, q1;
  wire [8:0] s0, s1;
  wire [71:0] w0, w1;
  svsim_wave1_core u0(clk, rst, a, b, q0, s0, w0);
  svsim_wave1_core u1(.clk(clk), .rst(rst), .a(q0), .b(a), .q(q1),
                      .sum(s1), .wide(w1));
  always #5 clk = ~clk;
  initial begin
    #1 b = 8'h22;
    #11 rst = 0;
    repeat (12) @(negedge clk) begin a = a * 3 + 1; b = b + 5; end
    #3 $display("end q1=%h s1=%h", q1, s1);
    $finish;
  end
endmodule
