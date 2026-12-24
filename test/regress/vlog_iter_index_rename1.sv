// Verify array iterator index() method call chaining (IEEE 1800-2017 7.12.4)
// and IEEE 1800-2023 7.12.5 index method name override.

module vlog_iter_index_rename1;
  typedef struct { int index; } rec_t;

  initial begin
    int assoc[string];
    int total;
    rec_t src[4];
    rec_t matched[$];

    assoc["10"] = 1;
    assoc["25"] = 2;
    total = assoc.sum(e) with (e + e.index().atoi());
    if (total !== 38)
      $fatal(1, "assoc sum mismatch: %0d", total);

    src[0] = '{index: 0};
    src[1] = '{index: 9};
    src[2] = '{index: 2};
    src[3] = '{index: 7};
    matched = src.find(it, idx_m) with (it.index != it.idx_m());
    if (matched.size() !== 2 || matched[0].index !== 9 || matched[1].index !== 7)
      $fatal(1, "find mismatch: size=%0d", matched.size());

    $display("PASSED");
  end
endmodule
