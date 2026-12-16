`timescale 1ns/1ns
module wdir6_leaf #(parameter W=4)(input logic clk, input logic [W-1:0] d, output logic [W-1:0] q, input logic b0, output logic o0);
  logic [W-1:0] r; wire [W-1:0] inv = ~r;
  always_ff @(posedge clk) r <= d + {{(W-1){1'b0}}, b0};
  assign q = r; assign o0 = b0 ^ r[0];
endmodule
module wdir6_inner(input logic clk, input logic rst, input logic [15:0] din, output logic [15:0] dout);
  logic [15:0] bus; logic [127:0] wide; wire [3:0] ob; wire [3:0] q0, q1; wire [7:0] q8; wire [15:0] qq;
  wdir6_leaf #(4) l0(.clk, .d(bus[3:0]), .q(q0), .b0(bus[7]), .o0(ob[0]));
  wdir6_leaf #(4) l1(.clk, .d(bus[11:8]), .q(qq[7:4]), .b0(wide[100]), .o0(ob[1]));
  wdir6_leaf #(8) l2(.clk, .d({q0,q1}), .q(q8), .b0(bus[7]), .o0(ob[2]));
  wdir6_leaf #(4) l3(.clk, .d(wide[67:64]), .q(qq[3:0]), .b0(wide[3]), .o0(ob[3]));
  wdir6_leaf #(4) l4(.clk, .d(wide[3:0]), .q(qq[11:8]), .b0(1'b1), .o0());
  assign q1 = qq[7:4]; assign qq[15:12] = q8[3:0];
  always_ff @(posedge clk or posedge rst) if (rst) begin bus <= 0; wide <= 0; end
    else begin bus <= din ^ {bus[14:0], bus[15]}; wide <= {wide[111:0], din}; end
  assign dout = bus ^ {q8, q0, ob};
endmodule
module wdir6;
  logic clk = 0, rst = 1; logic [15:0] din = 16'h0001; wire [15:0] dout;
  wdir6_inner i(.*);
  always #5 clk = ~clk;
  class C;
    task rd(int k);
      case (k)
        0: $display("%0t c bus[7] %b l0.b0 %b", $time, wdir6.i.bus[7], wdir6.i.l0.b0);
        1: $display("%0t c l2.b0 %b l0.d %h", $time, wdir6.i.l2.b0, wdir6.i.l0.d);
        2: $display("%0t c wide %h", $time, wdir6.i.wide[99:64]);
        3: $display("%0t c l3.q %h qq %h", $time, wdir6.i.l3.q, wdir6.i.qq);
        4: $display("%0t c l1.r %h inv %h", $time, wdir6.i.l1.r, wdir6.i.l1.inv);
        5: begin @(wdir6.i.l4.r); $display("%0t c ev l4.r %h", $time, wdir6.i.l4.r); end
        6: begin wait (wdir6.i.q8[0] === 1'b1); $display("%0t c wait q8 %h", $time, wdir6.i.q8); end
        7: begin @(posedge wdir6.i.ob[2]); $display("%0t c pos ob %b l2.o0 %b", $time, wdir6.i.ob, wdir6.i.l2.o0); end
        9: begin force wdir6.i.l3.r = 4'ha; #12 $display("%0t c forced l3.r %h q %h", $time, wdir6.i.l3.r, wdir6.i.l3.q); release wdir6.i.l3.r; #10 $display("%0t c rel l3.r %h", $time, wdir6.i.l3.r); end
      endcase
    endtask
  endclass
  initial begin #12 rst = 0; din = 16'h1234; #10 din = 16'h0351; #10 din = 16'hffff; #20 din = 16'h8001; #10 din = 16'h7e3c; #20 din = 16'h00a5; #200 $finish; end
  int sel, at;
  initial begin C c; c = new; if (!$value$plusargs("sel=%d", sel)) sel = -1; if (!$value$plusargs("at=%d", at)) at = 41;
    #(at);
    if (sel >= 0) c.rd(sel); else for (int k = 0; k < 10; k++) begin c.rd(k); #3; end
    #20 for (int k = 0; k < 5; k++) c.rd(k);
  end
endmodule
