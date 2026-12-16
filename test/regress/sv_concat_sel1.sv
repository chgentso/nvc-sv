// A select of a concatenation (IEEE 1800-2017 11.4.12, A.8.1) including
// a concatenation of a single constant
module sv_concat_sel1;
  logic [7:0] a = 8'h12, b = 8'h34;
  logic [7:0] z;
  initial begin
    if ({16'h1234}[0] !== 1'b0) $fatal(1, "FAILED: bit 0");
    if ({16'h1234}[2] !== 1'b1) $fatal(1, "FAILED: bit 2");
    z = {8'h12, 8'h34}[11:4];
    if (z !== 8'h23) $fatal(1, "FAILED: z=%h", z);
    if ({a, b}[11:4] !== 8'h23) $fatal(1, "FAILED: vars");
    if ({4'h5}[3:0] !== 4'h5) $fatal(1, "FAILED: single");
    if ({16'habcd}[11:4] !== 8'hbc) $fatal(1, "FAILED: part");
    $display("PASSED");
  end
endmodule
