module jmp(.A(w), .B(w));
  inout w;
  wire w;
endmodule

module holder;
  wire [1:0] x;
  reg e = 0, d = 0;
  assign x[0] = e ? d : 1'bz;
endmodule

module vlog_alias_href1;
  holder h();
  wire p2;
  reg e2 = 0, d2 = 0;
  assign p2 = e2 ? d2 : 1'bz;
  jmp u(.A(vlog_alias_href1.h.x[0]), .B(p2));

  initial begin
    #1;
    if (h.x[0] !== 1'bz || p2 !== 1'bz) begin
      $display("FAIL init x0=%b p2=%b", h.x[0], p2);
      $fatal(1);
    end
    h.e = 1; h.d = 1;
    #1;
    if (h.x[0] !== 1'b1 || p2 !== 1'b1) begin
      $display("FAIL x0<=1 x0=%b p2=%b", h.x[0], p2);
      $fatal(1);
    end
    h.e = 0; e2 = 1; d2 = 0;
    #1;
    if (h.x[0] !== 1'b0 || p2 !== 1'b0) begin
      $display("FAIL p2<=0 x0=%b p2=%b", h.x[0], p2);
      $fatal(1);
    end
    h.e = 1; h.d = 1;
    #1;
    if (h.x[0] !== 1'bx || p2 !== 1'bx) begin
      $display("FAIL both x0=%b p2=%b", h.x[0], p2);
      $fatal(1);
    end
    $display("PASSED");
    $finish;
  end
endmodule
