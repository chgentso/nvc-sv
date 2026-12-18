module vlog_sparse4;
  logic [31:0] mem  [0:31];
  bit   [15:0] mem2 [15:0];
  int signed   smem [-8:7];
  logic [31:0] sig;
  logic [31:0] tmp;
  logic [31:0] xidx;
  longint      sidx;
  int          k;

  function automatic logic [31:0] mix(input logic [31:0] a, input bit [15:0] b);
    return a ^ {16'h0, b};
  endfunction

  initial begin
    // Initial default values
    $display("INIT %h %h %0d", mem[0], mem2[15], smem[-8]);

    // $readmemh and $readmemb into small arrays
    $readmemh("s4.hex", mem, 2, 5);
    $readmemb("s4.bin", mem2, 10, 12);

    // Indexed writes, byte part-selects, bit selects
    mem[0] = 32'h0102_0304;
    mem[31] = 32'h8070_6050;
    for (k = 0; k < 4; k = k + 1)
      mem[6][8*k +: 8] = 8'ha0 + k;
    mem[6][31 -: 8] = 8'hff;
    mem[0][15] = 1'b1;

    // Descending range & negative bounds
    mem2[0]  = 16'h1234;
    mem2[15] = 16'h5678;
    smem[-8] = -100;
    smem[0]  = 25;
    smem[7]  = -1;

    // Compound ops & ++/--
    mem[2] += 32'h10;
    mem[3] ^= 32'h00ff_00ff;
    tmp = mem[4]++;
    $display("INC %h %h", tmp, mem[4]);
    tmp = --smem[-8];
    $display("DEC %0d %0d", tmp, smem[-8]);

    // Concat LHS mixing signal and array element
    {sig, mem[7]} = 64'h1122_3344_5566_7788;
    $display("CAT %h %h", sig, mem[7]);

    // OOR, negative, and x-index reads & writes
    xidx = 32'h0000_000x;
    sidx = -64'sd10;
    $display("OOR %h %h %h %h %0d", mem[32], mem[sidx], mem[xidx], mem2[16], smem[8]);
    mem[32]   = 32'hdead_dead;
    mem[sidx] = 32'hbeef_beef;
    mem[xidx] = 32'hcafe_cafe;
    mem2[16]  = 16'hffff;
    smem[8]   = 999;

    // NBA & delayed NBA
    mem[8] <= 32'h9988_7766;
    mem[6][7:0] <= 8'h55;
    mem[9] <= #2 32'h1357_2468;
    mem2[1] <= 16'habcd;
    $display("PRENBA %h %h %h", mem[8], mem[6], mem[9]);

    #1;
    $display("NBA1 %h %h %h %h", mem[8], mem[6], mem[9], mem2[1]);
    #2;
    $display("NBA2 %h", mem[9]);

    // Input func arg + foreach
    $display("MIX %h", mix(mem[2], mem2[10]));
    foreach (mem[i])
      $display("M[%0d]=%h", i, mem[i]);
    foreach (mem2[j])
      $display("M2[%0d]=%h", j, mem2[j]);
    foreach (smem[s])
      $display("S[%0d]=%0d", s, smem[s]);

    $writememh("s4_out.hex", mem, 0, 10);
    $finish;
  end
endmodule
