// Regression test for R23-3: std::randomize constraints on unpacked/packed
// struct members and associative arrays / associative array elements.

module r20320_sv_stdrand;
  typedef struct {
    int a;
    int b;
  } st_t;

  typedef struct packed {
    logic [3:0] a;
    logic [3:0] b;
  } ps_t;

  typedef enum bit [2:0] { E_ONE = 3'd1, E_FIVE = 3'd5 } e_t;

  typedef struct {
    e_t tag;
    int val;
  } est_t;

  initial begin
    st_t s, s2;
    ps_t ps;
    est_t es;
    int aa[int];
    int k;
    bit ok;

    // 1. Unpacked struct whole randomization (matching initial values)
    s.a = 5; s.b = 7;
    ok = std::randomize(s) with { s.a == 5; s.b == 7; };
    if (!ok || s.a !== 5 || s.b !== 7)
      $fatal(1, "case1 failed: ok=%0d a=%0d b=%0d", ok, s.a, s.b);

    // 2. Unpacked struct whole randomization (non-matching initial values)
    s.a = 9; s.b = 9;
    ok = std::randomize(s) with { s.a == 5; s.b == 11; };
    if (!ok || s.a !== 5 || s.b !== 11)
      $fatal(1, "case2 failed: ok=%0d a=%0d b=%0d", ok, s.a, s.b);

    // 3. Relational constraint across unpacked struct fields
    s.a = 1; s.b = 99;
    ok = std::randomize(s) with { s.a inside { [10:20] }; s.b == s.a + 3; };
    if (!ok || s.a < 10 || s.a > 20 || s.b !== s.a + 3)
      $fatal(1, "case3 failed: ok=%0d a=%0d b=%0d", ok, s.a, s.b);

    // 4. Single unpacked struct member + state reference to another struct
    s.a = 0; s.b = 42;
    s2.a = 17; s2.b = 88;
    ok = std::randomize(s.a) with { s.a == s2.a; };
    if (!ok || s.a !== 17 || s.b !== 42)
      $fatal(1, "case4 failed: ok=%0d s.a=%0d s.b=%0d", ok, s.a, s.b);

    // 5. Enum field inside unpacked struct keeps valid enum domain
    for (int i = 0; i < 8; i++) begin
      ok = std::randomize(es) with { es.val == i; };
      if (!ok || es.val !== i || (es.tag !== E_ONE && es.tag !== E_FIVE))
        $fatal(1, "case5 failed: ok=%0d tag=%0d val=%0d", ok, es.tag, es.val);
    end

    // 6. Packed struct member randomization preserves sibling field
    ps.a = 4'hA; ps.b = 4'h5;
    ok = std::randomize(ps.a) with { ps.a inside { 4'hC, 4'hD }; };
    if (!ok || (ps.a !== 4'hC && ps.a !== 4'hD) || ps.b !== 4'h5)
      $fatal(1, "case6 failed: ok=%0d ps=%h", ok, ps);

    // 7. Associative array whole randomization with element comparison
    aa[0] = 5;
    aa[1] = 1;
    ok = std::randomize(aa) with { aa[0] < aa[1]; aa[0] inside { [0:10] }; aa[1] inside { [0:10] }; };
    if (!ok || !(aa[0] < aa[1]) || aa[0] < 0 || aa[1] > 10)
      $fatal(1, "case7 failed: ok=%0d aa[0]=%0d aa[1]=%0d", ok, aa[0], aa[1]);

    // 8. Associative array whole randomization with foreach
    aa[0] = 100;
    aa[1] = 200;
    ok = std::randomize(aa) with { foreach (aa[idx]) aa[idx] inside { [1:4] }; };
    if (!ok || aa[0] < 1 || aa[0] > 4 || aa[1] < 1 || aa[1] > 4)
      $fatal(1, "case8 failed: ok=%0d aa[0]=%0d aa[1]=%0d", ok, aa[0], aa[1]);

    // 9. Associative array element with variable key
    k = 7;
    aa[k] = 99;
    ok = std::randomize(aa[k]) with { aa[k] inside { 10, 20 }; };
    if (!ok || (aa[k] !== 10 && aa[k] !== 20))
      $fatal(1, "case9 failed: ok=%0d aa[k]=%0d", ok, aa[k]);

    // 10. Associative array element with constant key
    aa[0] = 99;
    ok = std::randomize(aa[0]) with { aa[0] inside { 30, 40 }; };
    if (!ok || (aa[0] !== 30 && aa[0] !== 40))
      $fatal(1, "case10 failed: ok=%0d aa[0]=%0d", ok, aa[0]);

    $display("PASSED");
    $finish;
  end
endmodule
