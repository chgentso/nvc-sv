// Regression test: $writememh/$readmemh with descending bounds on fixed and
// associative arrays must not crash in vpi_mem_bounds64 / vpi_array_bounds.
module vlog_writemem_assoc1;
  logic [7:0] mem[0:7];
  logic [7:0] got[0:7];
  logic [7:0] assoc[int];
  int fd;

  initial begin
    fd = $fopen("wm_in.hex", "w");
    $fdisplay(fd, "11");
    $fdisplay(fd, "22");
    $fdisplay(fd, "33");
    $fclose(fd);

    foreach (mem[i]) mem[i] = 8'hff;
    $readmemh("wm_in.hex", mem, 5, 3);
    if ({mem[2], mem[3], mem[4], mem[5], mem[6]} !== 40'hff_33_22_11_ff)
      $fatal(1, "readmemh descend failed");

    foreach (mem[i]) mem[i] = 8'(8'h10 + i);
    $writememh("wm_out.hex", mem, 5, 3);
    foreach (got[i]) got[i] = 8'hff;
    $readmemh("wm_out.hex", got, 0, 2);
    if ({got[0], got[1], got[2], got[3]} !== 32'h15_14_13_ff)
      $fatal(1, "writememh descend failed");

    assoc[2] = 8'h22;
    assoc[4] = 8'h44;
    assoc[6] = 8'h66;
    $writememh("wm_assoc.hex", assoc, 5, 2);
    foreach (got[i]) got[i] = 8'hff;
    $readmemh("wm_assoc.hex", got);
    if ({got[2], got[3], got[4], got[6]} !== 32'h22_ff_44_ff)
      $fatal(1, "writememh assoc descend failed: %x %x %x %x",
             got[2], got[3], got[4], got[6]);

    $display("PASSED");
    $finish;
  end
endmodule
