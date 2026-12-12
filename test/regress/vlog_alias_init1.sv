module jmp(.A(w), .B(w));
  inout w;
  wire w;
endmodule

module vlog_alias_init1;
  wire p1, p2;
  assign p1 = 1'b1;
  jmp u1(.A(p1), .B(p2));

  wire q1, q2;
  assign q1 = 1'b0;
  jmp u2(.A(q1), .B(q2));

  wire [7:0] x, y;
  assign x = 8'hA5;
  alias x[3:0] = y[7:4];

  integer np1 = 0, np2 = 0, nq1 = 0, nq2 = 0, nx = 0, ny = 0;
  always @(posedge p1) np1 = np1 + 1;
  always @(posedge p2) np2 = np2 + 1;
  always @(negedge q1) nq1 = nq1 + 1;
  always @(negedge q2) nq2 = nq2 + 1;
  always @(x) nx = nx + 1;
  always @(y) ny = ny + 1;

  initial begin
    #1;
    if (p1 !== 1'b1 || p2 !== 1'b1 || np1 !== 1 || np2 !== 1) begin
      $display("FAIL posedge p1=%b p2=%b np1=%0d np2=%0d", p1, p2, np1, np2);
      $fatal(1);
    end
    if (q1 !== 1'b0 || q2 !== 1'b0 || nq1 !== 1 || nq2 !== 1) begin
      $display("FAIL negedge q1=%b q2=%b nq1=%0d nq2=%0d", q1, q2, nq1, nq2);
      $fatal(1);
    end
    if (y !== 8'h5z || nx !== 1 || ny !== 1) begin
      $display("FAIL level y=%h nx=%0d ny=%0d", y, nx, ny);
      $fatal(1);
    end
    $display("PASSED");
    $finish;
  end
endmodule
