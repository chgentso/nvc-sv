// A procedural assign / deassign pair in an always @(*) block: the target of
// the deassign is not read, so it adds nothing to the sensitivity list.
module vlog_deassign_star1;
  reg rst, q;
  reg [3:0] cnt;
  integer fails = 0;
  always @(*) begin
    if (rst) begin
      assign q = 1'b0;
      assign cnt = 4'd0;
    end
    else begin
      deassign q;
      deassign cnt;
    end
  end
  always @(posedge rst) ;
  initial begin
    rst = 0;
    #1 rst = 1;
    #1 if (q !== 1'b0 || cnt !== 4'd0) fails = fails + 1;
    #1 rst = 0;
    #1 q = 1'b1; cnt = 4'd7;
    #1 if (q !== 1'b1 || cnt !== 4'd7) fails = fails + 1;
    if (fails) $display("FAILED: %0d", fails);
    else $display("PASSED");
  end
endmodule
