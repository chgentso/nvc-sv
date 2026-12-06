// IEEE 1800-2017 6.4 and 10.6.2: force and release of dynamic types
interface forcedyn1_if;
  logic sig;
endinterface

module forcedyn1;
  class C;
    int prop;
  endclass

  typedef struct {
    int    x;
    string str;
    C      c;
  } ok_s_t;

  typedef struct {
    int    x;
    string str;
    C      c;
    int    da[];
    int    q[$];
    int    aa[string];
  } bad_s_t;

  typedef string str_arr_t[2];

  string str;
  C c;
  int da[];
  int q[$];
  int aa[string];
  string sa[2];
  C ca[2];
  str_arr_t sat;
  ok_s_t ok_s;
  bad_s_t bad_s;
  virtual forcedyn1_if vif;

  initial begin
    // Allowed: singular dynamic types and struct members of singular types
    force str = "hi";                           // OK
    release str;                                // OK
    force c = null;                             // OK
    release c;                                  // OK
    force ok_s.str = "hi";                      // OK
    release ok_s.str;                           // OK
    force ok_s.c = null;                        // OK
    release ok_s.c;                             // OK
    force ok_s = '{x: 1, str: "hi", c: null};   // OK
    release ok_s;                               // OK
    force bad_s.x = 1;                          // OK
    release bad_s.x;                            // OK
    force bad_s.str = "hi";                     // OK
    release bad_s.str;                          // OK
    force bad_s.c = null;                       // OK
    release bad_s.c;                            // OK

    // Forbidden: dynamic array, queue, associative array
    force da = '{1, 2};                         // Error (line 60)
    release da;                                 // Error (line 61)
    force q = '{1, 2};                          // Error (line 62)
    release q;                                  // Error (line 63)
    force aa = '{"k": 1};                       // Error (line 64)
    release aa;                                 // Error (line 65)

    // Forbidden: unpacked arrays of dynamic types
    force sa = '{"a", "b"};                     // Error (line 68)
    release sa;                                 // Error (line 69)
    force ca = '{null, null};                   // Error (line 70)
    release ca;                                 // Error (line 71)
    force sat = '{"a", "b"};                    // Error (line 72)
    release sat;                                // Error (line 73)

    // Forbidden: dynamic aggregate members and struct containing them
    force bad_s.da = '{1};                      // Error (line 76)
    release bad_s.da;                           // Error (line 77)
    force bad_s.q = '{1};                       // Error (line 78)
    release bad_s.q;                            // Error (line 79)
    force bad_s.aa = '{"k": 1};                 // Error (line 80)
    release bad_s.aa;                           // Error (line 81)
    force bad_s = bad_s;                        // Error (line 82)
    release bad_s;                              // Error (line 83)

    // Forbidden: selects into dynamic types
    force da[0] = 1;                            // Error (line 86)
    release da[0];                              // Error (line 87)
    force q[0] = 1;                             // Error (line 88)
    release q[0];                               // Error (line 89)
    force aa["k"] = 1;                          // Error (line 90)
    release aa["k"];                            // Error (line 91)
    force bad_s.da[0] = 1;                      // Error (line 92)
    force bad_s.q[0] = 1;                       // Error (line 93)
    force bad_s.aa["k"] = 1;                    // Error (line 94)
    force str[0] = "a";                         // Error (line 95)
    force bad_s.str[0] = "a";                   // Error (line 96)
    force da[0:1] = '{1, 2};                    // Error (line 97)
    force q[0:1] = '{1, 2};                     // Error (line 98)

    // Forbidden: class property and virtual interface member
    force c.prop = 1;                           // Error (line 101)
    release c.prop;                             // Error (line 102)
    force vif.sig = 1'b1;                       // Error (line 103)
    release vif.sig;                            // Error (line 104)
  end
endmodule
