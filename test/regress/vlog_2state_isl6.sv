// A combinational always @(...) block whose inputs are driven to 0 from
// time zero runs once at time zero, as without --2state
module sub(input c1, input c2, input c3, output reg [3:0] y);
  always @(c1 or c2 or c3)
    case ({c1, c2, c3})
      3'b100: y = 4'd1;
      3'b010: y = 4'd2;
      default: y = 4'd9;
    endcase
endmodule

module vlog_2state_isl6;
  wire z = 1'b0;
  wire [1:0] a = 2'b00;
  reg  [3:0] y1;
  wire [3:0] y2;
  reg clk = 0;
  reg [3:0] q1, q2;

  always @(a) case (a) 2'd0: y1 = 4'd5; default: y1 = 4'd7; endcase
  sub s(z, z, z, y2);

  always #5 clk = ~clk;
  always @(posedge clk) begin q1 <= y1; q2 <= y2; end

  initial begin
    #20 $display("y1=%0d y2=%0d q1=%0d q2=%0d", y1, y2, q1, q2);
    $finish;
  end
endmodule
