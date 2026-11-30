set -xe

# Under --2state=all, four-state packed types are lowered as two-state
# vectors (8 bytes per <=64-bit element instead of 16).  VPI memory layout
# and $readmemh/$readmemb into associative arrays and memories must use the
# matching two-state element layout.

cat >rm2s.sv <<'EOF2'
module rm2s;
  logic [7:0]  amem [int];
  logic [15:0] lmem [0:3];
  int f;

  initial begin
    f = $fopen("rm2s.hex", "w");
    $fwrite(f, "@00000000\n81 40 01 41 81 41 01 42\n@00000100\nDE AD BE EF\n");
    $fclose(f);

    f = $fopen("rm2s_l.hex", "w");
    $fwrite(f, "1234 5678 9abc def0\n");
    $fclose(f);

    $readmemh("rm2s.hex", amem);
    if (amem.num() !== 12) $fatal(1, "bad amem.num()=%0d", amem.num());
    if (!amem.exists(0) || amem[0] !== 8'h81) $fatal(1, "amem[0]=%h", amem[0]);
    if (!amem.exists(1) || amem[1] !== 8'h40) $fatal(1, "amem[1]=%h", amem[1]);
    if (!amem.exists(2) || amem[2] !== 8'h01) $fatal(1, "amem[2]=%h", amem[2]);
    if (!amem.exists(3) || amem[3] !== 8'h41) $fatal(1, "amem[3]=%h", amem[3]);
    if (!amem.exists(7) || amem[7] !== 8'h42) $fatal(1, "amem[7]=%h", amem[7]);
    if (!amem.exists(32'h100) || amem[32'h100] !== 8'hde) $fatal(1, "amem[100]=%h", amem[32'h100]);
    if (!amem.exists(32'h103) || amem[32'h103] !== 8'hef) $fatal(1, "amem[103]=%h", amem[32'h103]);
    if (amem.exists(32'h50)) $fatal(1, "unexpected amem[50]");

    $readmemh("rm2s_l.hex", lmem);
    if (lmem[0] !== 16'h1234 || lmem[1] !== 16'h5678 ||
        lmem[2] !== 16'h9abc || lmem[3] !== 16'hdef0)
      $fatal(1, "bad lmem: %h %h %h %h", lmem[0], lmem[1], lmem[2], lmem[3]);

    $display("PASSED");
  end
endmodule
EOF2

nvc --work=w4 -a rm2s.sv -e rm2s -r rm2s >out4.txt 2>&1
grep -q 'PASSED' out4.txt

nvc --work=w2 -a rm2s.sv -e --2state=all rm2s -r rm2s >out2.txt 2>&1
grep -q 'PASSED' out2.txt

nvc --work=w2o -a rm2s.sv -e --2state=all --rtl-islands=off rm2s -r rm2s >out2o.txt 2>&1
grep -q 'PASSED' out2o.txt
