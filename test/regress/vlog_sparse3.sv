module sparse3_mem;
  localparam longint unsigned SIZE = 64'd1 << 27;
  logic [31:0] memory [0:SIZE-1];
  bit   [7:0]  bmem   [0:SIZE-1];
endmodule

module sparse3_loader;
  initial begin
    // Hierarchical $readmemh with start/finish and @addr into 2^27 sparse array
    $readmemh("init.hex", vlog_sparse3.u_mem.memory, 10, 15);
    $readmemh("at.hex", vlog_sparse3.u_mem.memory);
    // Hierarchical $readmemb with start/finish into 2-state sparse array
    $readmemb("init.bin", vlog_sparse3.u_mem.bmem, 1023, 1025);

    // Dump ranges including untouched words (must print x/0 without allocating)
    $writememh("dump_lo.hex", vlog_sparse3.u_mem.memory, 9, 15);
    $writememh("dump_hi.hex", vlog_sparse3.u_mem.memory, 134217724, 134217727);
    $writememb("dump_bin.bin", vlog_sparse3.u_mem.bmem, 1022, 1026);

    #1;
    $display("LOADER_DONE");
    $finish;
  end
endmodule

module vlog_sparse3;
  sparse3_mem u_mem();
  sparse3_loader u_ldr();
endmodule
