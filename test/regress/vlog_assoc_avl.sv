// Pool-indexed AVL associative array: O(log n) descending/random insert & delete
module vlog_assoc_avl;
  task automatic fail(input string msg);
    $display("FAIL: %s", msg);
    $fatal(1, msg);
  endtask

  initial begin
    int m[int];
    int m2[int];
    int r[int];
    int sm[string];
    static int md[int] = '{default: -7};
    int k, prev_k, cnt;
    static int x = 1234567;
    string sk;

    // 1. 20,000 descending inserts + ordered forward & reverse traversal
    for (int i = 20000; i >= 1; i--)
      m[i] = i * 3;
    if (m.num() != 20000) fail("desc num");
    if (!m.first(k) || k != 1) fail("desc first");
    if (!m.last(k) || k != 20000) fail("desc last");

    cnt = 0;
    prev_k = 0;
    if (m.first(k)) do begin
      if (k != prev_k + 1 || m[k] != k * 3) fail("desc next order");
      prev_k = k;
      cnt++;
    end while (m.next(k));
    if (cnt != 20000) fail("desc next count");

    cnt = 0;
    prev_k = 20001;
    if (m.last(k)) do begin
      if (k != prev_k - 1) fail("desc prev order");
      prev_k = k;
      cnt++;
    end while (m.prev(k));
    if (cnt != 20000) fail("desc prev count");

    // 2. Copy isolation and equality across insertion orders
    m2 = m;
    if (!(m2 == m)) fail("eq after copy");
    m2.delete(10000);
    if (m2 == m) fail("neq after delete");
    if (!m.exists(10000) || m2.exists(10000)) fail("copy isolation");
    m2.delete(999999);  // missing key delete is a no-op
    if (m2.num() != 19999) fail("missing delete changed num");

    // 3. Delete 10,000 odd keys and verify remaining even keys sorted
    for (int i = 1; i <= 20000; i += 2)
      m.delete(i);
    if (m.num() != 10000) fail("after odd delete num");
    k = 5;
    if (!m.next(k) || k != 6) fail("next on missing key");
    k = 5;
    if (!m.prev(k) || k != 4) fail("prev on missing key");
    k = 0;
    if (!m.next(k) || k != 2) fail("next before first");
    k = 20001;
    if (!m.prev(k) || k != 20000) fail("prev after last");

    cnt = 0;
    prev_k = 0;
    foreach (m[idx]) begin
      if (idx != prev_k + 2 || m[idx] != idx * 3) fail("foreach even order");
      prev_k = idx;
      cnt++;
    end
    if (cnt != 10000) fail("foreach even count");

    // 4. 20,000 pseudo-random inserts + 10,000 deletes + sorted check
    x = 1234567;
    for (int i = 0; i < 20000; i++) begin
      x = x * 1103515245 + 12345;
      r[x] = i;
    end
    if (r.num() != 20000) fail("rand num");
    x = 1234567;
    for (int i = 0; i < 10000; i++) begin
      x = x * 1103515245 + 12345;
      r.delete(x);
    end
    if (r.num() != 10000) fail("rand after del num");
    cnt = 0;
    if (r.first(k)) begin
      prev_k = k;
      cnt = 1;
      while (r.next(k)) begin
        if (k <= prev_k) fail("rand sort order");
        prev_k = k;
        cnt++;
      end
    end
    if (cnt != 10000) fail("rand traversal count");

    // 5. String keys: descending inserts, next/prev on missing keys, delete
    sm["z"] = 3;
    sm["m"] = 2;
    sm["a"] = 1;
    if (!sm.first(sk) || sk != "a") fail("str first");
    if (!sm.last(sk) || sk != "z") fail("str last");
    sk = "b";
    if (!sm.next(sk) || sk != "m") fail("str next missing");
    sk = "b";
    if (!sm.prev(sk) || sk != "a") fail("str prev missing");
    sm.delete("m");
    if (sm.num() != 2 || sm.exists("m")) fail("str delete");
    if (sm["a"] != 1 || sm["z"] != 3) fail("str values");

    // 6. Default value preserved across delete()
    md[5] = 10;
    md[1] = 20;
    if (md[99] != -7) fail("default read");
    md.delete();
    if (md.num() != 0 || md[42] != -7) fail("default after clear");

    // 7. Re-insert after delete exercises free list
    md[10] = 100;
    md[20] = 200;
    md.delete(10);
    md[15] = 150;
    if (md.num() != 2 || md[15] != 150 || md[20] != 200) fail("freelist reuse");

    $display("PASSED");
  end
endmodule
