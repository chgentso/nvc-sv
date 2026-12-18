module vlog_sparse1;
  localparam longint unsigned SIZE = 64'd1 << 27;
  logic [31:0] memory [SIZE];
  logic [31:0] sig;
  logic [31:0] got;
  logic [63:0] idx64;
  longint      sidx;
  logic [31:0] xidx;
  int          b;
  int          fe_seen;

  function automatic logic [31:0] add_one(input logic [31:0] v);
    return v + 32'd1;
  endfunction

  task automatic check32(input string tag, input logic [31:0] actual,
                         input logic [31:0] expect_val);
    if (actual !== expect_val) begin
      $display("FAIL %s: got=%h exp=%h", tag, actual, expect_val);
      $fatal(1);
    end
  endtask

  initial begin
    // Untouched reads return x without allocating pages
    check32("init0", memory[0], 32'hxxxx_xxxx);
    check32("init_mid", memory[50000], 32'hxxxx_xxxx);
    check32("init_last", memory[SIZE - 1], 32'hxxxx_xxxx);

    // Basic writes at 0, page boundary 1023/1024, and last index (2^27 - 1)
    memory[0]        = 32'hdead_beef;
    memory[1023]     = 32'h1234_5678;
    memory[1024]     = 32'h0000_0000;
    idx64            = SIZE - 64'd1;
    memory[idx64]    = 32'hcafe_babe;

    check32("rd0", memory[0], 32'hdead_beef);
    check32("rd1023", memory[1023], 32'h1234_5678);
    check32("rd_last", memory[SIZE - 1], 32'hcafe_babe);
    check32("rd_untouched_in_page0", memory[1], 32'hxxxx_xxxx);

    // Byte part-select writes and bit-select read/write
    for (b = 0; b < 4; b = b + 1)
      memory[1024][8*b +: 8] = 8'h11 * (b + 1);
    check32("part_wr", memory[1024], 32'h4433_2211);

    memory[0][31] = 1'b0;
    check32("bit_wr", memory[0], 32'h5ead_beef);
    if (memory[0][31] !== 1'b0 || memory[0][0] !== 1'b1) begin
      $display("FAIL bit_rd");
      $fatal(1);
    end

    // Compound assignment and ++/--
    memory[1023] += 32'h0000_0008;
    check32("pluseq", memory[1023], 32'h1234_5680);
    got = memory[1023]++;
    check32("postinc_ret", got, 32'h1234_5680);
    check32("postinc_val", memory[1023], 32'h1234_5681);
    got = --memory[1023];
    check32("predec_ret", got, 32'h1234_5680);

    // Input subroutine argument
    check32("func_arg", add_one(memory[1024]), 32'h4433_2212);

    // Concat LHS mixing signal and sparse element (page 2: 2048, 2049)
    {sig, memory[2048]} = 64'haaaa_bbbb_cccc_dddd;
    check32("concat_sig1", sig, 32'haaaa_bbbb);
    check32("concat_mem1", memory[2048], 32'hcccc_dddd);
    {memory[2049], sig} = 64'h1122_3344_5566_7788;
    check32("concat_mem2", memory[2049], 32'h1122_3344);
    check32("concat_sig2", sig, 32'h5566_7788);

    // foreach (early break; reads untouched elements 1..3 without allocating)
    fe_seen = 0;
    foreach (memory[i]) begin
      if (i == 0)
        check32("fe0", memory[i], 32'h5ead_beef);
      else
        check32("fe_x", memory[i], 32'hxxxx_xxxx);
      fe_seen = fe_seen + 1;
      if (i == 4)
        break;
    end
    if (fe_seen != 5) begin
      $display("FAIL foreach count=%0d", fe_seen);
      $fatal(1);
    end

    // Out-of-range, negative, huge 64-bit, and x-index reads/writes
    sidx = -64'sd5;
    xidx = 32'h0000_000x;
    idx64 = 64'h8000_0000_0000_0000;

    check32("oor_hi_rd", memory[SIZE], 32'hxxxx_xxxx);
    check32("oor_neg_rd", memory[sidx], 32'hxxxx_xxxx);
    check32("oor_huge_rd", memory[idx64], 32'hxxxx_xxxx);
    check32("oor_x_rd", memory[xidx], 32'hxxxx_xxxx);

    memory[SIZE]  = 32'h9999_9999;
    memory[sidx]  = 32'h8888_8888;
    memory[idx64] = 32'h7777_7777;
    memory[xidx]  = 32'h6666_6666;
    memory[SIZE][7:0] = 8'hff;
    memory[xidx]  <= 32'h5555_5555;

    // Verify OOR writes did not corrupt default cell or valid elements
    check32("post_oor_default", memory[50000], 32'hxxxx_xxxx);
    check32("post_oor_rd0", memory[0], 32'h5ead_beef);
    check32("post_oor_rdlast", memory[SIZE - 1], 32'hcafe_babe);

    // NBA and intra-assignment delay NBA
    memory[0] <= 32'h1111_2222;
    memory[1024][15:8] <= 8'hee;
    memory[SIZE - 1] <= #5 32'h3333_4444;
    // Before NBA region, old values are still visible
    check32("pre_nba0", memory[0], 32'h5ead_beef);
    check32("pre_nba1024", memory[1024], 32'h4433_2211);

    #1;
    check32("post_nba0", memory[0], 32'h1111_2222);
    check32("post_nba1024", memory[1024], 32'h4433_ee11);
    check32("pre_dly_nba", memory[SIZE - 1], 32'hcafe_babe);

    #5;
    check32("post_dly_nba", memory[SIZE - 1], 32'h3333_4444);

    $display("PASSED");
    $finish;
  end
endmodule
