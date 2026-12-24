module vlog_queue_slice_dir1;
  typedef int intq_t[$];

  int q[$];
  int sub[$];
  int bq[$:5];
  intq_t tq;
  logic [7:0] vq[$];
  logic [7:0] vsub[$];
  int arrq[2][$];
  logic [7:0] da[];
  logic [7:0] dsub[$];

  initial begin
    // Queue ascending slice + assignment pattern comparison
    q = '{10, 20, 30, 40, 50};
    sub = q[1:3];
    if (sub != '{20, 30, 40})
      $fatal(1, "ascending queue slice mismatch");

    // Queue reversed slice yields empty queue (IEEE 1800-2017 7.10.1)
    sub = q[3:1];
    if (sub.size() != 0)
      $fatal(1, "reversed queue slice not empty: %0d", sub.size());

    // Queue slice write (LHS)
    q[1:3] = '{99, 88, 77};
    if (q != '{10, 99, 88, 77, 50})
      $fatal(1, "queue slice assign mismatch");

    // Bounded queue ascending and reversed slices
    bq = '{0, 1, 2, 3, 4, 5};
    sub = bq[2:4];
    if (sub != '{2, 3, 4})
      $fatal(1, "bounded queue slice mismatch");
    sub = bq[4:2];
    if (sub.size() != 0)
      $fatal(1, "bounded queue reversed slice not empty: %0d", sub.size());

    // Typedef queue slice
    tq = '{7, 8, 9, 10};
    sub = tq[1:2];
    if (sub != '{8, 9})
      $fatal(1, "typedef queue slice mismatch");

    // Queue of packed vectors: queue slice and element part-select
    vq = '{8'h12, 8'h34, 8'h56, 8'h78};
    vsub = vq[1:2];
    if (vsub.size() != 2 || vsub[0] !== 8'h34 || vsub[1] !== 8'h56)
      $fatal(1, "packed-elem queue slice mismatch");
    if (vq[0][7:4] !== 4'h1 || vq[1][3:0] !== 4'h4)
      $fatal(1, "packed-elem bit part-select mismatch");

    // Fixed-size unpacked array of queues
    arrq[0] = '{100, 200, 300};
    sub = arrq[0][1:2];
    if (sub != '{200, 300})
      $fatal(1, "array-of-queues slice mismatch");
    sub = arrq[0][2:1];
    if (sub.size() != 0)
      $fatal(1, "array-of-queues reversed slice not empty");

    // Dynamic array slice
    da = new[4];
    da = '{8'ha0, 8'hb1, 8'hc2, 8'hd3};
    dsub = da[1:2];
    if (dsub.size() != 2 || dsub[0] !== 8'hb1 || dsub[1] !== 8'hc2)
      $fatal(1, "dynarray slice mismatch");

    $display("PASSED");
    $finish;
  end
endmodule
