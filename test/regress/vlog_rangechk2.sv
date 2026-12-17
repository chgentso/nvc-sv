// A range in a generate block which is not elaborated is not checked:
// with an unsigned width of zero [W-1:0] has 2^32 elements but the
// branch which declares it is never taken

package vlog_rangechk2_pkg;
  function automatic integer nbits(integer value);
    return (value == 1) ? 1 : $clog2(value);
  endfunction

  parameter int unsigned Width = 8;
endpackage

module vlog_rangechk2_fifo #(parameter int unsigned Depth = 4) (output int w);
  if (Depth == 0) begin : g_pass
    assign w = 0;
  end
  else if (Depth == 1) begin : g_one
    localparam int unsigned PtrW = Depth - 1;
    logic [PtrW-1+1:0] one;   // Unsigned arithmetic: [0:0]
    assign w = 100 + $bits(one);
  end
  else begin : g_normal
    localparam int unsigned PtrW = vlog_rangechk2_pkg::nbits(Depth);
    logic [PtrW-1:0] wptr, rptr;
    assign w = $bits(wptr) + $bits(rptr);

    if (PtrW > 2) begin : g_wide
      localparam int unsigned Extra = PtrW - 2;
      logic [Extra-1:0] extra;   // Not taken for Depth 4
    end
  end

  case (Depth)
    2: begin : g_c2   // No instance has a depth of 2
      localparam int unsigned Z = Depth - 2;
      logic [Z-1:0] never;
    end
    default: begin : g_cn
    end
  endcase

  for (genvar i = 0; i < int'(Depth) - 4; i++) begin : g_loop
    localparam int unsigned L = Depth - 7;
    logic [L-1:0] loop_var;   // No iterations for a depth of 4 or less
  end
endmodule

module vlog_rangechk2;
  int w0, w1, w4, w8;

  vlog_rangechk2_fifo #(.Depth(0)) u0 (w0);
  vlog_rangechk2_fifo #(.Depth(1)) u1 (w1);
  vlog_rangechk2_fifo #(.Depth(4)) u4 (w4);
  vlog_rangechk2_fifo #(.Depth(8)) u8 (w8);   // Four iterations

  // Folded when the module is analysed with the package parameter
  if (vlog_rangechk2_pkg::Width > 8) begin : g_never
    function automatic logic [(vlog_rangechk2_pkg::Width-8)-1:0] msbs(
      logic [7:0] x);
      return x;
    endfunction
  end

  initial begin
    #1;
    if (w0 !== 0) $display("FAILED: w0=%0d", w0);
    if (w1 !== 101) $display("FAILED: w1=%0d", w1);
    if (w4 !== 4) $display("FAILED: w4=%0d", w4);
    if (w8 !== 6) $display("FAILED: w8=%0d", w8);
    $display("PASSED");
  end
endmodule
