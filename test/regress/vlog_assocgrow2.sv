// Loading many entries into an associative array in ascending key order,
// as a memory model does when it reads a program, takes time linear in
// their number.  IEEE 1800-2017 7.8, 7.9.
module vlog_assocgrow2;
  localparam int N = 400000;
  logic [7:0] mem [logic [31:0]];
  int dflt [int] = '{default: -1};
  int errs = 0;
  initial begin
    logic [31:0] a;
    for (int i = 0; i < N; i++) mem[32'h80000000 + i] = i[7:0];
    for (int i = 0; i < N; i++) dflt[i] = i;
    if (mem.num() != N || dflt.num() != N) errs++;
    if (mem[32'h80000000 + N - 1] != 8'(N - 1) || dflt[N - 1] != N - 1) errs++;
    if (dflt[N] != -1) errs++;
    if (!mem.last(a) || a != 32'h80000000 + N - 1) errs++;
    if (errs == 0) $display("PASSED");
  end
endmodule
