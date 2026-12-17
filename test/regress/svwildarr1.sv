// IEEE 1800-2017 23.3.2.4: .* connects unpacked array ports to the
// arrays of the same name in the instantiating module, also when the
// parent drives or reads them only by element

module svwildarr1_sub (input logic [7:0] arr [2], input logic [3:0] sc,
                       output logic [7:0] res [2], output logic [7:0] q);
  assign q = arr[0] + arr[1] + sc;
  assign res[0] = arr[1];
  assign res[1] = arr[0];
endmodule

module svwildarr1;
  logic [7:0] arr [2];
  logic [7:0] res [2];
  logic [7:0] q, q2;
  logic [3:0] sc;
  logic [7:0] other [2];
  assign arr[0] = 8'd1;
  assign arr[1] = 8'd2;
  assign sc = 4'd4;
  svwildarr1_sub u (.*);
  // A named connection wins over the wildcard
  svwildarr1_sub u2 (.arr(other), .res(), .q(q2), .*);
  initial begin
    other[0] = 8'd10;
    other[1] = 8'd20;
    #1;
    if (q !== 8'd7) $display("FAILED q=%0d", q);
    else if (res[0] !== 8'd2 || res[1] !== 8'd1)
      $display("FAILED res=%0d %0d", res[0], res[1]);
    else if (q2 !== 8'd34) $display("FAILED q2=%0d", q2);
    else $display("PASSED");
  end
endmodule
