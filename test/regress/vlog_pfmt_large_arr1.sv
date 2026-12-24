// Verify %p formatting on structs and classes with fixed unpacked arrays
// larger than the inline-unroll threshold (>32 elements) uses the runtime
// loop cleanly and does not hang on huge array declarations.

module vlog_pfmt_large_arr1;
  typedef struct {
    int a[40];
    int tag;
  } medium_s;

  typedef struct {
    int huge[400000000];
  } huge_s;

  class Holder;
    huge_s h[];
    int v;
  endclass

  medium_s m;
  string s;

  initial begin
    for (int i = 0; i < 40; i++)
      m.a[i] = i;
    m.tag = 99;
    s = $sformatf("%0p", m);
    if (s.len() < 40)
      $fatal(1, "unexpected short %%p output: %s", s);
    $display("PASSED");
  end
endmodule
