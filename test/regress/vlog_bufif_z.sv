// IEEE 1800-2017 28.5: enabled bufif0/1 and notif0/1 with z data drive x
`timescale 1ps/1ps
module vlog_bufif_z;
  wire a, b, c, d;
  logic en = 0;

  bufif1 (a, 1'bz, en);
  bufif0 (b, 1'bz, ~en);
  notif1 (c, 1'bz, en);
  notif0 (d, 1'bz, ~en);

  assign (weak1, weak0) a = 1'b0;
  assign (weak1, weak0) b = 1'b0;
  assign (weak1, weak0) c = 1'b0;
  assign (weak1, weak0) d = 1'b0;

  initial begin
    #500;
    if (a !== 1'b0 || b !== 1'b0 || c !== 1'b0 || d !== 1'b0) begin
      $display("FAIL disabled: %b %b %b %b", a, b, c, d);
      $finish;
    end
    en = 1;
    #500;
    if (a !== 1'bx || b !== 1'bx || c !== 1'bx || d !== 1'bx) begin
      $display("FAIL enabled: %v %v %v %v", a, b, c, d);
      $finish;
    end
    $display("PASSED");
    $finish;
  end
endmodule
