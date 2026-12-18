`timescale 1ns/1ns

typedef logic [1023:0] uvm_hdl_data_t;
import "DPI-C" context function int uvm_hdl_check_path(string path);
import "DPI-C" context function int uvm_hdl_deposit(string path, uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_force(string path, uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_release_and_read(string path, inout uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_release(string path);
import "DPI-C" context function int uvm_hdl_read(string path, output uvm_hdl_data_t value);

module vlog_sparse_hdl1_sub;
  localparam int N4 = (1 << 27);
  localparam int N2 = (1 << 26);

  logic [15:0] mem [0 : N4 - 1];
  bit   [31:0] bmem [0 : N2 - 1];

  function logic [15:0] proc_read(int idx);
    return mem[idx];
  endfunction

  task proc_write(int idx, logic [15:0] val);
    mem[idx] = val;
  endtask
endmodule

module vlog_sparse_hdl1;
  vlog_sparse_hdl1_sub u0();

  uvm_hdl_data_t v;
  int ok;
  int err = 0;

  `define CHKV(what, w, exp) \
    if (ok !== 1 || v[w-1:0] !== exp) begin \
      err++; \
      $error("%s: ok=%0d value=%b expected=%b", what, ok, v[w-1:0], exp); \
    end

  initial begin
    // Path checks (whole array, word, part-select, out-of-range, missing)
    if (uvm_hdl_check_path("vlog_sparse_hdl1.u0.mem") != 1) begin err++; $error("whole mem"); end
    if (uvm_hdl_check_path("vlog_sparse_hdl1.u0.mem[1000000]") != 1) begin err++; $error("word mem"); end
    if (uvm_hdl_check_path("vlog_sparse_hdl1.u0.mem[1000000][7:4]") != 1) begin err++; $error("slice mem"); end
    if (uvm_hdl_check_path("vlog_sparse_hdl1.u0.mem[134217728]") != 0) begin err++; $error("oob mem"); end
    if (uvm_hdl_check_path("vlog_sparse_hdl1.u0.nope") != 0) begin err++; $error("nope"); end

    // Untouched reads return default (x for 4-state, 0 for 2-state) without allocating pages
    ok = uvm_hdl_read("vlog_sparse_hdl1.u0.mem[999999]", v);
    `CHKV("unwritten 4-state", 16, 16'hxxxx)
    ok = uvm_hdl_read("vlog_sparse_hdl1.u0.bmem[999999]", v);
    `CHKV("unwritten 2-state", 32, 32'h0)

    // Deposit + read 4-state whole word and part-select
    ok = uvm_hdl_deposit("vlog_sparse_hdl1.u0.mem[1000000]", 16'hBEEF);
    ok &= uvm_hdl_read("vlog_sparse_hdl1.u0.mem[1000000]", v);
    `CHKV("mem deposit", 16, 16'hBEEF)
    if (u0.proc_read(1000000) !== 16'hBEEF) begin err++; $error("proc read after deposit"); end

    ok = uvm_hdl_deposit("vlog_sparse_hdl1.u0.mem[1000000][7:4]", 4'hA);
    ok &= uvm_hdl_read("vlog_sparse_hdl1.u0.mem[1000000]", v);
    `CHKV("mem part deposit", 16, 16'hBEAF)
    ok = uvm_hdl_read("vlog_sparse_hdl1.u0.mem[1000000][15:8]", v);
    `CHKV("mem part read", 8, 8'hBE)

    // Deposit 4-state x/z bits
    ok = uvm_hdl_deposit("vlog_sparse_hdl1.u0.mem[1000001]", 16'bxz01_10zx_1010_0101);
    ok &= uvm_hdl_read("vlog_sparse_hdl1.u0.mem[1000001]", v);
    `CHKV("mem xz", 16, 16'bxz01_10zx_1010_0101)

    // Procedural write visible to uvm_hdl_read
    u0.proc_write(1000002, 16'h1234);
    ok = uvm_hdl_read("vlog_sparse_hdl1.u0.mem[1000002]", v);
    `CHKV("proc write", 16, 16'h1234)

    // 2-state deposit coerces x/z to 0
    ok = uvm_hdl_deposit("vlog_sparse_hdl1.u0.bmem[500000]", 32'hdead_beef);
    ok &= uvm_hdl_read("vlog_sparse_hdl1.u0.bmem[500000]", v);
    `CHKV("bmem deposit", 32, 32'hdead_beef)
    ok = uvm_hdl_deposit("vlog_sparse_hdl1.u0.bmem[500000][3:0]", 4'bxz10);
    ok &= uvm_hdl_read("vlog_sparse_hdl1.u0.bmem[500000]", v);
    `CHKV("bmem 2-state xz", 32, 32'hdead_bee2)

    if (err == 0)
      $display("PASSED");
    else
      $finish(1);
  end
endmodule

module vlog_sparse_hdl1_force;
  vlog_sparse_hdl1_sub u0();
  uvm_hdl_data_t v;
  int fok, rok, rrok;

  initial begin
    fok  = uvm_hdl_force("vlog_sparse_hdl1_force.u0.mem[2]", 16'h1234);
    rok  = uvm_hdl_release("vlog_sparse_hdl1_force.u0.mem[2]");
    rrok = uvm_hdl_release_and_read("vlog_sparse_hdl1_force.u0.mem[2]", v);
    $display("force_ok=%0d release_ok=%0d relread_ok=%0d", fok, rok, rrok);
  end
endmodule
