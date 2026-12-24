// Verify $timeskew and $fullskew accept constant min:typ:max expressions for
// event_based_flag and remain_active_flag arguments (IEEE 1800-2017 A.7.5.1).

module vlog_timeskew_mtm1 (
  input  wire clk,
  input  wire data,
  output logic q
);
  specify
    $timeskew(posedge clk, negedge data, 10, , 1, 0:1:0);
    $fullskew(posedge clk, negedge data, 10, 12, , 1, 0:1:0);
  endspecify

  initial begin
    q = 1'b1;
    #1;
    $display("PASSED");
  end
endmodule
