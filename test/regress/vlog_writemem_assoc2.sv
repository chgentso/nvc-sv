// Round-trip $writememh/$writememb and $readmemh/$readmemb on associative
// arrays (IEEE 1800-2017 21.5.3): @addr specifiers, full dump, ascending,
// descending, start-only, sparse keys, and negative signed keys.
module vlog_writemem_assoc2;
  logic [7:0] a[int];
  logic [7:0] b[int];
  logic [7:0] u[bit [15:0]];
  logic [7:0] u2[bit [15:0]];
  logic [7:0] fixed[0:7];
  int fd;
  string line;
  int errs = 0;

  task automatic check8(logic [7:0] got, logic [7:0] exp, string what);
    if (got !== exp) begin
      $display("FAILED %s: got %x exp %x", what, got, exp);
      errs++;
    end
  endtask

  initial begin
    // Sparse signed keys (including negative)
    a[-2] = 8'hee;
    a[2]  = 8'h22;
    a[4]  = 8'h44;
    a[6]  = 8'h66;
    a[1000] = 8'haa;

    // Full hex dump
    $writememh("wma_full.hex", a);
    b.delete();
    $readmemh("wma_full.hex", b);
    if (b.num() != 5) begin $display("FAILED full hex num=%0d", b.num()); errs++; end
    check8(b[-2], 8'hee, "full_hex_-2");
    check8(b[2],  8'h22, "full_hex_2");
    check8(b[4],  8'h44, "full_hex_4");
    check8(b[6],  8'h66, "full_hex_6");
    check8(b[1000], 8'haa, "full_hex_1000");

    // Ascending hex range [2, 5]
    $writememh("wma_asc.hex", a, 2, 5);
    b.delete();
    $readmemh("wma_asc.hex", b);
    if (b.num() != 2) begin $display("FAILED asc hex num=%0d", b.num()); errs++; end
    check8(b[2], 8'h22, "asc_hex_2");
    check8(b[4], 8'h44, "asc_hex_4");

    // Verify descending hex range [5, 2] writes @4 before @2
    $writememh("wma_desc.hex", a, 5, 2);
    foreach (fixed[i]) fixed[i] = 8'hff;
    $readmemh("wma_desc.hex", fixed);
    check8(fixed[2], 8'h22, "desc_hex_fixed_2");
    check8(fixed[3], 8'hff, "desc_hex_fixed_3");
    check8(fixed[4], 8'h44, "desc_hex_fixed_4");
    check8(fixed[6], 8'hff, "desc_hex_fixed_6");

    fd = $fopen("wma_desc.hex", "r");
    void'($fgets(line, fd));
    if (line != "@4\n") begin $display("FAILED desc order line1=%p", line); errs++; end
    void'($fgets(line, fd));
    if (line != "44\n") begin $display("FAILED desc order line2=%p", line); errs++; end
    void'($fgets(line, fd));
    if (line != "@2\n") begin $display("FAILED desc order line3=%p", line); errs++; end
    void'($fgets(line, fd));
    if (line != "22\n") begin $display("FAILED desc order line4=%p", line); errs++; end
    $fclose(fd);

    // Start-only hex dump (keys >= 6)
    $writememh("wma_start.hex", a, 6);
    b.delete();
    $readmemh("wma_start.hex", b);
    if (b.num() != 2) begin $display("FAILED start hex num=%0d", b.num()); errs++; end
    check8(b[6], 8'h66, "start_hex_6");
    check8(b[1000], 8'haa, "start_hex_1000");

    // Full binary dump round-trip on unsigned sparse keys
    u[16'h0003] = 8'b1010_0101;
    u[16'h0010] = 8'b11x0_0z11;
    u[16'hfff0] = 8'b0011_1100;
    $writememb("wma_u.bin", u);
    u2.delete();
    $readmemb("wma_u.bin", u2);
    if (u2.num() != 3) begin $display("FAILED full bin num=%0d", u2.num()); errs++; end
    check8(u2[16'h0003], 8'b1010_0101, "bin_0003");
    check8(u2[16'h0010], 8'b11x0_0z11, "bin_0010");
    check8(u2[16'hfff0], 8'b0011_1100, "bin_fff0");

    // Descending binary range on unsigned keys
    $writememb("wma_u_desc.bin", u, 16'hfff0, 16'h0010);
    u2.delete();
    $readmemb("wma_u_desc.bin", u2);
    if (u2.num() != 2) begin $display("FAILED desc bin num=%0d", u2.num()); errs++; end
    check8(u2[16'h0010], 8'b11x0_0z11, "desc_bin_0010");
    check8(u2[16'hfff0], 8'b0011_1100, "desc_bin_fff0");

    if (errs == 0)
      $display("PASSED");
    else
      $fatal(1, "failed with %0d errors", errs);
  end
endmodule
