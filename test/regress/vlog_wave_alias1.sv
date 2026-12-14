module ff #(parameter W=1)(input logic clk, input logic [W-1:0] din, output logic [W-1:0] dout);
  always_ff @(posedge clk) dout <= din;
endmodule
module wrap #(parameter W=1)(input logic clk, input logic [W-1:0] din, output logic [W-1:0] dout);
  ff #(W) dffs(.*);
endmodule
module vlog_wave_alias1;
  logic clk=0; logic [2:0] a, o0;
  logic [3:0][2:0] outs;
  always #5 clk=~clk;
  initial begin a=0; repeat(6) begin @(posedge clk); a<=a+1; end
     @(posedge clk); #1 $display("outs %b o0 %b", outs, o0); $finish; end
  wrap #(3) w0(.clk(clk), .din(a), .dout({o0[2:0]}));
  for (genvar j=0;j<2;j++) begin : g
    wrap #(3) w(.clk(clk), .din(j==0 ? a : 3'd5), .dout(outs[j]));
  end
endmodule
