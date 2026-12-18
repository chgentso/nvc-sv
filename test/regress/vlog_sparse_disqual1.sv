module vlog_sparse_disqual1_ev;
  logic [31:0] mem [0:(1<<27)-1];
  logic [31:0] q;

  always @(mem)
    q = mem[0];
endmodule

module vlog_sparse_disqual1_slice;
  logic [31:0] mem [0:(1<<27)-1];
  logic [31:0] sub [0:3];

  initial sub = mem[0:3];
endmodule

module vlog_sparse_disqual1_child(input logic [31:0] p [0:(1<<27)-1]);
endmodule

module vlog_sparse_disqual1_port;
  logic [31:0] mem [0:(1<<27)-1];
  vlog_sparse_disqual1_child u(.p(mem));
endmodule

module vlog_sparse_disqual1_opt;
  logic [31:0] mem_ok [0:15];
  logic [31:0] mem_ev [0:15];
  logic [31:0] q;

  always @(mem_ev)
    q = mem_ev[0];

  initial begin
    foreach (mem_ok[i])
      mem_ok[i] = i;
    $display("ok=%0d", mem_ok[3]);
  end
endmodule
