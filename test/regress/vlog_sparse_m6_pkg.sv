`ifdef SMALL
  `define N  2048
  `define R0 64
  `define R1 32
`else
  `define N  (1 << 27)
  `define R0 (1 << 14)
  `define R1 (1 << 13)
`endif

// Compilation-unit ($unit) sparse arrays + helper referencing hierarchical path
logic [31:0] unit_mem [`N];
bit [63:0]   unit_bit [`N];

function automatic logic [31:0] unit_read(input int idx);
  return unit_mem[idx];
endfunction

task automatic unit_write(input int idx, input logic [31:0] val);
  unit_mem[idx] = val;
endtask

`ifdef UNIT_HREF
function automatic logic [31:0] unit_href_flag();
  return vlog_sparse_m6_pkg.href_val;
endfunction
`endif

package sparse_m6_pkg;
  logic [31:0] pkg_mem [`N];
  logic [31:0] pkg_def [`N] = '{default: 32'hA5A5_5A5A};
  logic [15:0] pkg_2d [`R0][`R1];
  bit   [63:0] pkg_bit [`N];

  function automatic logic [31:0] pkg_read(input int idx);
    return pkg_mem[idx];
  endfunction

  task automatic pkg_write(input int idx, input logic [31:0] val);
    pkg_mem[idx] = val;
  endtask
endpackage

module sub_writer;
  import sparse_m6_pkg::*;

  task automatic do_writes();
    pkg_mem[0] = 32'h1122_3344;
    pkg_mem[1023] = 32'hDEAD_BEEF;
    pkg_mem[1024] = 32'hCAFE_BABE;
    pkg_mem[`N - 1] = 32'h89AB_CDEF;
    pkg_mem[0][15:8] = 8'hFF;

    pkg_def[1025] = 32'h1234_5678;

    pkg_2d[0][0] = 16'h0102;
    pkg_2d[`R0 - 1][`R1 - 1] = 16'hFEDC;

    pkg_bit[0] = 64'h0123_4567_89AB_CDEF;
    pkg_bit[`N - 1] = 64'hFEDC_BA98_7654_3210;

    unit_write(0, 32'h5566_7788);
    unit_write(1024, 32'h99AA_BBCC);
    unit_mem[`N - 1] = 32'hFACE_B00C;
    unit_bit[1023] = 64'hA1B2_C3D4_E5F6_0718;

    // Out-of-range and X-index writes must be ignored
    pkg_mem[-1] = 32'hBAD0_0001;
    pkg_mem[`N] = 32'hBAD0_0002;
    unit_mem[-1] = 32'hBAD0_0003;
    unit_mem[32'hxx] = 32'hBAD0_0004;
  endtask
endmodule

module sub_reader(input logic clk, output logic [31:0] q_pkg, output logic [31:0] q_unit);
  always @(posedge clk) begin
    q_pkg  <= sparse_m6_pkg::pkg_mem[1024];
    q_unit <= unit_mem[1024];
  end
endmodule

module vlog_sparse_m6_pkg;
  logic [31:0] href_val = 32'h4242_0001;
  logic clk = 0;
  logic [31:0] q_pkg, q_unit;

  sub_writer u_wr();
  sub_reader u_rd(.clk(clk), .q_pkg(q_pkg), .q_unit(q_unit));

  initial begin
    // Default values before any write (must not allocate)
    if (sparse_m6_pkg::pkg_mem[500] !== 32'hxxxx_xxxx) $fatal(1, "pkg_mem default");
    if (sparse_m6_pkg::pkg_def[500] !== 32'hA5A5_5A5A) $fatal(1, "pkg_def default");
    if (sparse_m6_pkg::pkg_2d[1][1] !== 16'hxxxx)      $fatal(1, "pkg_2d default");
    if (sparse_m6_pkg::pkg_bit[500] !== 64'd0)         $fatal(1, "pkg_bit default");
    if (unit_mem[500] !== 32'hxxxx_xxxx)               $fatal(1, "unit_mem default");
    if (unit_bit[500] !== 64'd0)                       $fatal(1, "unit_bit default");

    u_wr.do_writes();

    // Verify reads via qualified name, helper functions, and untouched defaults
    if (sparse_m6_pkg::pkg_mem[0] !== 32'h1122_FF44)         $fatal(1, "pkg_mem[0]=%h", sparse_m6_pkg::pkg_mem[0]);
    if (sparse_m6_pkg::pkg_read(1023) !== 32'hDEAD_BEEF)     $fatal(1, "pkg_mem[1023]");
    if (sparse_m6_pkg::pkg_mem[1024] !== 32'hCAFE_BABE)      $fatal(1, "pkg_mem[1024]");
    if (sparse_m6_pkg::pkg_mem[`N - 1] !== 32'h89AB_CDEF)    $fatal(1, "pkg_mem[last]");
    if (sparse_m6_pkg::pkg_mem[500] !== 32'hxxxx_xxxx)       $fatal(1, "pkg_mem[500]");
    if (sparse_m6_pkg::pkg_mem[-1] !== 32'hxxxx_xxxx)        $fatal(1, "pkg_mem[-1]");
    if (sparse_m6_pkg::pkg_mem[`N] !== 32'hxxxx_xxxx)        $fatal(1, "pkg_mem[N]");
    if (sparse_m6_pkg::pkg_mem[32'hxx] !== 32'hxxxx_xxxx)    $fatal(1, "pkg_mem[x]");

    if (sparse_m6_pkg::pkg_def[1025] !== 32'h1234_5678)      $fatal(1, "pkg_def[1025]");
    if (sparse_m6_pkg::pkg_def[1026] !== 32'hA5A5_5A5A)      $fatal(1, "pkg_def[1026]");

    if (sparse_m6_pkg::pkg_2d[0][0] !== 16'h0102)            $fatal(1, "pkg_2d[0][0]");
    if (sparse_m6_pkg::pkg_2d[`R0 - 1][`R1 - 1] !== 16'hFEDC) $fatal(1, "pkg_2d[last]");
    if (sparse_m6_pkg::pkg_2d[1][2] !== 16'hxxxx)            $fatal(1, "pkg_2d[1][2]");

    if (sparse_m6_pkg::pkg_bit[0] !== 64'h0123_4567_89AB_CDEF)     $fatal(1, "pkg_bit[0]");
    if (sparse_m6_pkg::pkg_bit[`N - 1] !== 64'hFEDC_BA98_7654_3210) $fatal(1, "pkg_bit[last]");
    if (sparse_m6_pkg::pkg_bit[200] !== 64'd0)                     $fatal(1, "pkg_bit[200]");

    if (unit_mem[0] !== 32'h5566_7788)         $fatal(1, "unit_mem[0]");
    if (unit_read(1024) !== 32'h99AA_BBCC)     $fatal(1, "unit_mem[1024]");
    if (unit_mem[`N - 1] !== 32'hFACE_B00C)    $fatal(1, "unit_mem[last]");
    if (unit_mem[-1] !== 32'hxxxx_xxxx)        $fatal(1, "unit_mem[-1]");
    if (unit_bit[1023] !== 64'hA1B2_C3D4_E5F6_0718) $fatal(1, "unit_bit[1023]");
    if (unit_bit[0] !== 64'd0)                 $fatal(1, "unit_bit[0]");

    // NBA reads across submodule boundary
    #1 clk = 1;
    #1;
    if (q_pkg !== 32'hCAFE_BABE)  $fatal(1, "q_pkg=%h", q_pkg);
    if (q_unit !== 32'h99AA_BBCC) $fatal(1, "q_unit=%h", q_unit);

    // Package helper write
    sparse_m6_pkg::pkg_write(2000, 32'h3344_5566);
    if (sparse_m6_pkg::pkg_read(2000) !== 32'h3344_5566) $fatal(1, "pkg_write");

`ifdef UNIT_HREF
    if (unit_href_flag() !== 32'h4242_0001) $fatal(1, "unit_href_flag");
`endif

    $display("PASSED");
  end
endmodule
