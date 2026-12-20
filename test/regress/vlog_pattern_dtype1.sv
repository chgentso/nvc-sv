// Recursive data-type keys in nested unpacked structure assignment patterns
module vlog_pattern_dtype1;
  typedef struct {
    int a;
    struct {
      int b;
      int c;
      struct {
        int d;
        shortint e;
      } inner;
    } mid;
  } outer_t;

  outer_t s;

  initial begin
    s = '{int: 10, default: 5};
    if (s.a !== 10 || s.mid.b !== 10 || s.mid.c !== 10
        || s.mid.inner.d !== 10 || s.mid.inner.e !== 5)
      $fatal(1, "int key mismatch");

    s = '{shortint: 7, default: 3};
    if (s.a !== 3 || s.mid.b !== 3 || s.mid.c !== 3
        || s.mid.inner.d !== 3 || s.mid.inner.e !== 7)
      $fatal(1, "shortint key mismatch");

    $display("PASSED");
  end
endmodule
