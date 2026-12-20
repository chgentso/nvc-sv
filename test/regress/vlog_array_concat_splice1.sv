// Unpacked array concatenation splicing constant arrays, slices, and defaults
package arr_splice_pkg;
  localparam logic [15:0] PKG_A[2] = '{16'hA001, 16'hA002};
endpackage

module vlog_array_concat_splice1;
  localparam logic [15:0] BASE[3] = '{16'h1001, 16'h1002, 16'h1003};
  localparam logic [15:0] EXTRA[2] = '{16'h2001, 16'h2002};
  localparam logic [15:0] DFLT[2] = '{default: 16'h5555};
  localparam logic [15:0] DESC[2:0] = '{16'hD000, 16'hD001, 16'hD002};
  localparam int unsigned N = 2;

  localparam logic [15:0] S_HEAD[4] = {BASE[0:1], 16'h3001, 16'h3002};
  localparam logic [15:0] S_MID[5]  = {16'hFFFF, BASE[0:1], 16'h4001, 16'h4002};
  localparam logic [15:0] S_FULL[5] = {BASE, EXTRA};
  localparam logic [15:0] S_DFLT[3] = {DFLT, 16'h6666};
  localparam logic [15:0] S_DESC[3] = {DESC[1:0], 16'h7777};
  localparam logic [15:0] S_PAR[3]  = {BASE[0:N-1], 16'h8888};
  localparam logic [15:0] S_PKG[3]  = {arr_splice_pkg::PKG_A, 16'h9999};
  localparam logic [15:0] S_PSLC[3] = {arr_splice_pkg::PKG_A[1:1], 16'h1111, 16'h2222};

  initial begin
    if (S_HEAD[0] !== 16'h1001 || S_HEAD[1] !== 16'h1002 || S_HEAD[2] !== 16'h3001 || S_HEAD[3] !== 16'h3002)
      $fatal(1, "S_HEAD mismatch");
    if (S_MID[0] !== 16'hFFFF || S_MID[1] !== 16'h1001 || S_MID[2] !== 16'h1002 || S_MID[4] !== 16'h4002)
      $fatal(1, "S_MID mismatch");
    if (S_FULL[0] !== 16'h1001 || S_FULL[2] !== 16'h1003 || S_FULL[3] !== 16'h2001 || S_FULL[4] !== 16'h2002)
      $fatal(1, "S_FULL mismatch");
    if (S_DFLT[0] !== 16'h5555 || S_DFLT[1] !== 16'h5555 || S_DFLT[2] !== 16'h6666)
      $fatal(1, "S_DFLT mismatch");
    if (S_DESC[0] !== 16'hD001 || S_DESC[1] !== 16'hD002 || S_DESC[2] !== 16'h7777)
      $fatal(1, "S_DESC mismatch");
    if (S_PAR[0] !== 16'h1001 || S_PAR[1] !== 16'h1002 || S_PAR[2] !== 16'h8888)
      $fatal(1, "S_PAR mismatch");
    if (S_PKG[0] !== 16'hA001 || S_PKG[1] !== 16'hA002 || S_PKG[2] !== 16'h9999)
      $fatal(1, "S_PKG mismatch");
    if (S_PSLC[0] !== 16'hA002 || S_PSLC[1] !== 16'h1111 || S_PSLC[2] !== 16'h2222)
      $fatal(1, "S_PSLC mismatch");
    $display("PASSED");
  end
endmodule
