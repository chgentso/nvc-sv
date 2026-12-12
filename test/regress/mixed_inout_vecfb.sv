`timescale 1ns/1ps
module mixed_inout_vecfb_lo(inout wire [1:0] p);
  assign p[1] = ~p[0];
endmodule

module mixed_inout_vecfb_top;
  wire [1:0] n;
  logic d = 1'bz;
  assign n[0] = d;
  mixed_inout_vecfb_mid u(.p(n));
  initial begin
    #10 d = 1'b1;
    #10;
    if (n !== 2'b01) begin
      $display("FAIL v1: n=%b", n);
      $finish;
    end
    d = 1'b0;
    #10;
    if (n !== 2'b10) begin
      $display("FAIL v1b: n=%b", n);
      $finish;
    end
    $display("PASSED_V1");
    $finish;
  end
endmodule

module mixed_inout_vecfb_smid(inout wire [1:0] p);
  mixed_inout_vecfb_leaf u(.p(p));
endmodule
