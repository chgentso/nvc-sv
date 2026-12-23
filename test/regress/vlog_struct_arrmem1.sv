// Non-pattern unpacked array member initializers in structs and
// opposite-direction typedef array elements in keyed assignment patterns.
module vlog_struct_arrmem1;
  typedef int asc_t[0:3];
  typedef int desc_t[3:0];
  typedef struct {
    int a[3:0];
    int tag;
  } wrap_t;
  typedef struct {
    real r[2];
    string s[2];
  } nonvec_t;

  localparam asc_t SRC1 = '{10, 11, 12, 13};
  localparam asc_t SRC2 = '{20, 21, 22, 23};

  initial begin
    automatic wrap_t w1 = '{a: SRC1, tag: 7};
    automatic wrap_t w2;
    automatic int plain_arr[0:3] = '{30, 31, 32, 33};
    automatic nonvec_t nv1 = '{r: '{1.5, 2.5}, s: '{"hi", "lo"}};
    automatic real ra[2] = '{3.25, 4.75};
    automatic string sa[2] = '{"aa", "bb"};
    automatic nonvec_t nv2;
    localparam wrap_t LPW = '{a: SRC1, tag: 9};
    localparam desc_t KEYED[2] = '{1: SRC1, 0: SRC2};
    automatic desc_t dyn_keyed[2];

    if (w1.a[3] != 10 || w1.a[2] != 11 || w1.a[1] != 12 || w1.a[0] != 13 || w1.tag != 7)
      $fatal(1, "FAIL w1");

    w2 = '{a: plain_arr, tag: 8};
    if (w2.a[3] != 30 || w2.a[0] != 33 || w2.tag != 8)
      $fatal(1, "FAIL w2");

    if (LPW.a[3] != 10 || LPW.a[0] != 13 || LPW.tag != 9)
      $fatal(1, "FAIL LPW");

    if (KEYED[1][3] != 10 || KEYED[1][0] != 13 || KEYED[0][3] != 20 || KEYED[0][0] != 23)
      $fatal(1, "FAIL KEYED");

    dyn_keyed = '{1: plain_arr, 0: SRC1};
    if (dyn_keyed[1][3] != 30 || dyn_keyed[1][0] != 33 || dyn_keyed[0][3] != 10)
      $fatal(1, "FAIL dyn_keyed");

    if (nv1.r[0] != 1.5 || nv1.r[1] != 2.5 || nv1.s[0] != "hi" || nv1.s[1] != "lo")
      $fatal(1, "FAIL nv1");

    nv2 = '{r: ra, s: sa};
    if (nv2.r[0] != 3.25 || nv2.r[1] != 4.75 || nv2.s[0] != "aa" || nv2.s[1] != "bb")
      $fatal(1, "FAIL nv2");

    $display("PASSED");
  end
endmodule
