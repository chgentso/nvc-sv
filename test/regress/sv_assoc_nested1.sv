// An assignment to an element of an associative-array member of a
// structure held in another associative array creates the outer entry
typedef struct { int x; int rf[int]; } sv_assoc_nested1_blk;

module sv_assoc_nested1;
  sv_assoc_nested1_blk blks[int];
  initial begin
    blks[1].rf[10] = 101;
    blks[1].rf[11] += 5;
    if (blks.num() != 1) $fatal(1, "FAILED: num=%0d", blks.num());
    if (!blks.exists(1)) $fatal(1, "FAILED: no entry");
    if (blks[1].rf[10] != 101 || blks[1].rf[11] != 5
        || blks[1].rf.num() != 2)
      $fatal(1, "FAILED: values");
    blks[2].x = 3;
    if (blks.num() != 2) $fatal(1, "FAILED: num after x");
    $display("PASSED");
  end
endmodule
