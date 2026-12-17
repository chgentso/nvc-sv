// Entries added to an associative array in ascending key order are
// appended in place; every other change must still see the array as a
// value.  Self-checking.  IEEE 1800-2017 7.8 (index types, default
// value), 7.9 (num, size, delete, exists, first, last, next, prev),
// 7.6 and 7.9.11 (whole array assignment copies), 12.7.3 (foreach),
// 13.5 (arguments by value and by reference).
`define CHK(tag, got, exp) if ((got) !== (exp)) begin errs++; $error("%s: got %0d expected %0d", tag, got, exp); end
class obj;
  int x;
  function new(int x); this.x = x; endfunction
endclass
typedef struct { int a; int q[$]; } rec_t;
module vlog_assocgrow1;
  int errs = 0;
  logic [7:0] mem [logic [31:0]];
  int ia [int];
  int ib [int];
  int dflt [int] = '{default: 7};
  int wild [*];
  string sk [string];
  obj oa [int];
  rec_t ra [int];
  int nest [int][int];
  bit ref_set [int];

  function automatic void add_byval(int m [int], int k);
    m[k] = 1;
  endfunction

  function automatic void add_byref(ref int m [int], input int k);
    m[k] = 1;
  endfunction

  function automatic int count_order(int m [int]);
    // Number of keys, checking that first/next give ascending keys
    int k, prev, n = 0;
    if (m.first(k)) begin
      do begin
        if (n > 0 && k <= prev) return -1;
        prev = k; n++;
      end while (m.next(k));
    end
    return n;
  endfunction

  initial begin
    int k, n, sum;
    logic [31:0] a;

    // Ascending inserts into a four-state keyed memory
    for (int i = 0; i < 5000; i++) mem[32'h80000000 + i] = i[7:0];
    `CHK("mem num", mem.num(), 5000)
    `CHK("mem 0", mem[32'h80000000], 8'h00)
    `CHK("mem last", mem[32'h80000000 + 4999], 8'(4999))
    n = 0;
    foreach (mem[i]) begin
      if (i != 32'h80000000 + n || mem[i] != n[7:0]) errs++;
      n++;
    end
    `CHK("mem foreach", n, 5000)
    `CHK("mem first", mem.first(a), 1) `CHK("mem first key", a, 32'h80000000)
    `CHK("mem last", mem.last(a), 1) `CHK("mem last key", a, 32'h80000000 + 4999)
    `CHK("mem prev", mem.prev(a), 1) `CHK("mem prev key", a, 32'h80000000 + 4998)
    `CHK("mem exists", mem.exists(32'h80000000 + 17), 1)
    `CHK("mem not exists", mem.exists(32'h7fffffff), 0)

    // Interleaved inserts and deletes keep key order
    for (int i = 0; i < 300; i++) ia[i * 2] = i;          // ascending
    for (int i = 299; i >= 0; i--) ia[i * 2 + 1] = -i;    // into the middle
    for (int i = 0; i < 600; i += 3) ia.delete(i);
    for (int i = 600; i < 700; i++) ia[i] = i;            // ascending again
    ia.delete(699); ia.delete(650);
    ia[699] = 5; ia[1000] = 6; ia[-5] = 7;
    `CHK("ia order", count_order(ia), 600 - 200 + 100 - 2 + 3)
    `CHK("ia -5", ia[-5], 7) `CHK("ia 1", ia[1], 0) `CHK("ia 5", ia[5], -2)
    `CHK("ia 4", ia[4], 2) `CHK("ia 650", ia.exists(650), 0) `CHK("ia 699", ia[699], 5)
    `CHK("ia 1000", ia[1000], 6) `CHK("ia last", ia.last(k), 1) `CHK("ia last key", k, 1000)

    // A copy is a separate value in both directions
    ib = ia;
    ia[2000] = 1;
    ib[3000] = 2;
    ib[4] = 99;
    `CHK("copy a num", ia.num(), 502) `CHK("copy b num", ib.num(), 502)
    `CHK("copy a 3000", ia.exists(3000), 0) `CHK("copy b 2000", ib.exists(2000), 0)
    `CHK("copy a 4", ia[4], 2) `CHK("copy b 4", ib[4], 99)

    // Arguments by value and by reference
    ib.delete();
    for (int i = 0; i < 10; i++) ib[i] = i;
    add_byval(ib, 10);
    `CHK("byval", ib.num(), 10)
    add_byref(ib, 10);
    add_byref(ib, 11);
    `CHK("byref", ib.num(), 12) `CHK("byref 11", ib[11], 1)
    ib.delete();
    `CHK("delete all", ib.num(), 0)
    ib[1] = 1; ib[2] = 2;
    `CHK("after delete all", count_order(ib), 2)

    // Default values move with the appended entries
    for (int i = 0; i < 50; i++) dflt[i] += i;
    `CHK("dflt num", dflt.num(), 50) `CHK("dflt 0", dflt[0], 7)
    `CHK("dflt 49", dflt[49], 56) `CHK("dflt missing", dflt[1000], 7)
    dflt.delete(10);
    dflt[100]++;
    `CHK("dflt 10", dflt[10], 7) `CHK("dflt 100", dflt[100], 8)

    // Wildcard index, string keys, class handles, structures, nesting
    for (int i = 0; i < 100; i++) wild[i] = i * 3;
    `CHK("wild", wild[99], 297) `CHK("wild num", wild.num(), 100)
    for (int i = 0; i < 100; i++) sk[$sformatf("k%03d", i)] = $sformatf("v%0d", i);
    `CHK("sk num", sk.num(), 100)
    if (sk["k042"] != "v42") begin errs++; $error("sk k042 %s", sk["k042"]); end
    for (int i = 0; i < 100; i++) begin automatic obj o = new(i); oa[i] = o; end
    sum = 0;
    foreach (oa[i]) sum += oa[i].x;
    `CHK("oa sum", sum, 4950)
    for (int i = 0; i < 100; i++) begin
      automatic rec_t r; r.a = i; r.q.push_back(i); ra[i] = r;
    end
    ra[5].q.push_back(1);
    `CHK("ra 99", ra[99].a, 99) `CHK("ra 5 q", ra[5].q.size(), 2) `CHK("ra 6 q", ra[6].q.size(), 1)
    for (int i = 0; i < 20; i++) for (int j = 0; j < 20; j++) nest[i][j] = i * j;
    `CHK("nest", nest[19][19], 361) `CHK("nest num", nest[7].num(), 20)

    // Deleting the current key in foreach goes on with the next key
    ib.delete();
    for (int i = 0; i < 100; i++) ib[i] = i;
    n = 0;
    foreach (ib[i]) begin
      if (i != n) errs++;
      n++;
      if (i % 2 == 0) ib.delete(i);
    end
    `CHK("foreach visits", n, 100) `CHK("foreach num", ib.num(), 50)
    for (int i = 100; i < 200; i++) ib[i] = i;
    `CHK("foreach order", count_order(ib), 150)

    // Comparison of whole arrays
    ib = ia;
    if (ib != ia) begin errs++; $error("compare equal"); end
    ib[5000] = 1;
    if (ib == ia) begin errs++; $error("compare different"); end

    if (errs == 0) $display("PASSED");
  end
endmodule
