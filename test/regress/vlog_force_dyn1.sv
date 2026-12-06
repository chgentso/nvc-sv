// IEEE 1800-2017 6.4 and 10.6.2: force and release of singular dynamic
// types (strings and class handles), standalone and as unpacked struct members.
module vlog_force_dyn1_dut;
  class Item;
    int id;
    function new(int i);
      id = i;
    endfunction
  endclass

  typedef struct {
    int    x;
    string name;
    Item   it;
  } dut_s_t;

  dut_s_t s;
endmodule

module vlog_force_dyn1;
  class Box;
    int id;
    function new(int i);
      id = i;
    endfunction
  endclass

  typedef struct {
    int    x;
    string name;
    Box    box;
  } s_t;

  typedef struct {
    int    x;
    string name;
    int    da[];
    int    q[$];
    int    aa[string];
  } mixed_t;

  vlog_force_dyn1_dut dut();

  s_t v, w;
  mixed_t m;
  string s_var, src_str;
  Box b_var, b1, b2, b3;
  int errors = 0;

  task check(string what, bit ok);
    if (!ok) begin
      $display("FAIL %s", what);
      errors++;
    end
  endtask

  initial begin
    b1 = new(11);
    b2 = new(22);
    b3 = new(33);
    src_str = "alpha";

    // 1. Force/release on string and class-handle members of an unpacked struct
    v = '{x: 1, name: "init", box: b1};
    #1;
    force v.name = src_str;
    force v.box = b2;
    #1 check("member force", v.name == "alpha" && v.box == b2 && v.box.id == 22);

    v.name = "blocked";
    v.box = b3;
    v.x = 42;
    #1 check("member assign", v.name == "alpha" && v.box == b2 && v.x == 42);

    w = '{x: 7, name: "whole_w", box: b1};
    v = w;
    #1 check("whole assign", v.name == "alpha" && v.box == b2 && v.x == 7);

    v.name <= "nba_name";
    v.box <= b3;
    v.x <= 8;
    #1 check("member nba", v.name == "alpha" && v.box == b2 && v.x == 8);

    src_str = "beta";
    #1 check("member follow", v.name == "beta");

    release v.name;
    release v.box;
    #1 check("member release keep", v.name == "beta" && v.box == b2);

    v.name = "after";
    v.box = b3;
    src_str = "gamma";
    #1 check("member after release", v.name == "after" && v.box == b3);

    // 2. Force/release on a whole unpacked struct with string + class handle + scalar
    force v = '{x: 99, name: "forced_s", box: b1};
    #1 check("struct force", v.x == 99 && v.name == "forced_s" && v.box == b1);

    v.x = 5;
    v.name = "nope";
    v.box = b3;
    #1 check("struct member assign", v.x == 99 && v.name == "forced_s" && v.box == b1);

    v = '{x: 6, name: "nope2", box: b2};
    #1 check("struct whole assign", v.x == 99 && v.name == "forced_s" && v.box == b1);

    release v;
    #1 check("struct release keep", v.x == 99 && v.name == "forced_s" && v.box == b1);

    v.x = 123;
    v.name = "free";
    v.box = b2;
    #1 check("struct after release", v.x == 123 && v.name == "free" && v.box == b2);

    // 3. Force/release on scalar & string members of a struct that also has da/q/aa
    m.x = 1;
    m.name = "m0";
    m.da = new[2];
    m.da[0] = 10;
    m.da[1] = 20;
    m.q.push_back(30);
    m.aa["k"] = 40;
    #1;
    force m.x = 77;
    force m.name = "m_forced";
    #1 check("mixed force", m.x == 77 && m.name == "m_forced"
             && m.da[0] == 10 && m.q[0] == 30 && m.aa["k"] == 40);

    m.x = 2;
    m.name = "m_blocked";
    m.da[0] = 11;
    m.q.push_back(31);
    m.aa["k"] = 41;
    #1 check("mixed assign", m.x == 77 && m.name == "m_forced"
             && m.da[0] == 11 && m.q.size() == 2 && m.aa["k"] == 41);

    release m.x;
    release m.name;
    m.x = 3;
    m.name = "m_free";
    #1 check("mixed after release", m.x == 3 && m.name == "m_free");

    // 4. Force/release on standalone string and class-handle variables
    s_var = "orig";
    b_var = b1;
    #1;
    force s_var = "stand_forced";
    force b_var = b2;
    #1 check("standalone force", s_var == "stand_forced" && b_var == b2);

    s_var = "blocked";
    b_var = b3;
    #1 check("standalone assign", s_var == "stand_forced" && b_var == b2);

    s_var <= "blocked_nba";
    b_var <= b1;
    #1 check("standalone nba", s_var == "stand_forced" && b_var == b2);

    release s_var;
    release b_var;
    #1 check("standalone release keep", s_var == "stand_forced" && b_var == b2);

    s_var = "done";
    b_var = b3;
    #1 check("standalone after release", s_var == "done" && b_var == b3);

    // 5. Hierarchical force/release on struct string member
    dut.s.name = "dut_init";
    dut.s.x = 1;
    #1;
    force dut.s.name = "dut_forced";
    dut.s.name = "dut_blocked";
    dut.s.x = 2;
    #1 check("hier force", dut.s.name == "dut_forced" && dut.s.x == 2);

    release dut.s.name;
    dut.s.name = "dut_free";
    #1 check("hier after release", dut.s.name == "dut_free");

    if (errors == 0) $display("PASSED");
    else $display("FAILED");
  end
endmodule
