module vlog_sparse2;
  localparam longint unsigned BIG = 64'd1 << 30;
  bit [63:0] m64 [BIG];
  int        mi  [1 << 25];
  longint    idx;

  initial begin
    // Default 0 for 2-state sparse arrays
    if (m64[0] !== 64'd0 || m64[100000] !== 64'd0 || m64[BIG - 1] !== 64'd0)
      $fatal(1, "bad m64 default");
    if (mi[0] !== 0 || mi[(1 << 25) - 1] !== 0)
      $fatal(1, "bad mi default");

    // Writes at page boundaries and 2^30 - 1
    m64[0]        = 64'h0123_4567_89ab_cdef;
    m64[1023]     = 64'hfedc_ba98_7654_3210;
    m64[1024]     = 64'h1111_2222_3333_4444;
    idx           = BIG - 64'd1;
    m64[idx]      = 64'hdead_beef_cafe_babe;

    // Byte part-select, compound op, NBA on 64-bit 2-state
    m64[1024][15:8] = 8'haa;
    m64[0] += 64'd1;
    m64[idx] <= 64'haaaa_bbbb_cccc_dddd;

    // Signed int elements preserve sign
    mi[10] = -42;
    mi[(1 << 25) - 1] = -1000;
    if (mi[10] >= 0 || mi[10] != -42)
      $fatal(1, "bad signed mi[10]=%0d", mi[10]);
    if (mi[(1 << 25) - 1] != -1000)
      $fatal(1, "bad signed mi last");

    // OOR reads return 0; OOR writes ignored
    if (m64[BIG] !== 64'd0 || m64[-64'sd1] !== 64'd0)
      $fatal(1, "bad m64 oor read");
    m64[BIG] = 64'hffff_ffff_ffff_ffff;
    if (m64[999999] !== 64'd0)
      $fatal(1, "oor corrupted m64 default");

    #1;
    if (m64[0] !== 64'h0123_4567_89ab_cdf0)
      $fatal(1, "bad m64[0]=%h", m64[0]);
    if (m64[1023] !== 64'hfedc_ba98_7654_3210)
      $fatal(1, "bad m64[1023]=%h", m64[1023]);
    if (m64[1024] !== 64'h1111_2222_3333_aa44)
      $fatal(1, "bad m64[1024]=%h", m64[1024]);
    if (m64[idx] !== 64'haaaa_bbbb_cccc_dddd)
      $fatal(1, "bad m64[last]=%h", m64[idx]);

    $display("PASSED2");
    $finish;
  end
endmodule

module vlog_sparse2_4s;
  localparam longint unsigned SIZE = 64'd1 << 27;
  logic [31:0] m [SIZE];

  initial begin
    // Under --2state=all, untouched words default to 0 rather than x
    if (m[0] !== 32'h0000_0000 || m[SIZE - 1] !== 32'h0000_0000)
      $fatal(1, "bad 2state=all default: %h", m[0]);

    m[0] = 32'h1234_5678;
    m[SIZE - 1] <= 32'h8765_4321;
    m[0][15:8] = 8'hff;
    m[SIZE] = 32'hdead_beef;
    #1;
    if (m[0] !== 32'h1234_ff78 || m[SIZE - 1] !== 32'h8765_4321
        || m[4096] !== 32'h0000_0000)
      $fatal(1, "bad 2state=all values");

    $display("PASSED2_2STATE");
    $finish;
  end
endmodule
