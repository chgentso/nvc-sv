// A carry chain written as vectors: a combinational cycle at net level
// that is free of cycles at bit level runs in svsim (--sv-engine=fast)
module t_carry4 (output [3:0] CO, output [3:0] O, input CI, input CYINIT,
                 input [3:0] DI, input [3:0] S);
  wire ci_in = CI;
  wire [3:0] cfb;
  assign cfb = {CO[2:0], ci_in || CYINIT};
  assign O = S ^ cfb;
  assign CO = (S & cfb) | (~S & DI);
endmodule

// Bit 1 depends on bit 0 and bit 0 on bit 1 through another net: a real
// loop at bit level stays in the kernel
module t_loop (output [1:0] q, input a);
  wire [1:0] r;
  assign r = {q[0], q[1] & a};
  assign q = r;
endmodule

module svsim_carry1_dut (input [11:0] a, b, input cin, output [11:0] sum,
                         output cout, output [1:0] lq);
  wire [11:0] co;
  genvar i;
  for (i = 0; i < 3; i = i + 1) begin : g
    t_carry4 c (.CO(co[4*i+3:4*i]), .O(sum[4*i+3:4*i]),
                .CI(i == 0 ? 1'b0 : co[4*i-1]), .CYINIT(i == 0 ? cin : 1'b0),
                .DI(a[4*i+3:4*i]), .S(a[4*i+3:4*i] ^ b[4*i+3:4*i]));
  end
  assign cout = co[11];
  t_loop l (.q(lq), .a(cin));
endmodule

module svsim_carry1;
  reg [11:0] a, b;
  reg cin;
  wire [11:0] sum;
  wire cout;
  wire [1:0] lq;
  svsim_carry1_dut dut (.a(a), .b(b), .cin(cin), .sum(sum), .cout(cout),
                        .lq(lq));
  integer i;
  initial begin
    a = 12'hfff; b = 12'h001; cin = 0;
    #1 $display("%t %h + %h + %b = %b %h lq=%b", $time, a, b, cin, cout, sum, lq);
    for (i = 0; i < 30; i = i + 1) begin
      a = (i * 397) ^ (i << 7); b = ~(i * 211); cin = i[0];
      #1 $display("%t %h + %h + %b = %b %h lq=%b", $time, a, b, cin, cout, sum, lq);
      if ({cout, sum} !== a + b + cin)
        $display("FAILED");
    end
    a = 12'h0x1;
    #1 $display("%t %h + %h + %b = %b %h lq=%b", $time, a, b, cin, cout, sum, lq);
    $finish;
  end
endmodule
