// Copyright (C) 2026  Christos Gentsos
// Whole interface arrays, slices, multi-dimensional arrays, and hierarchical
// interface arrays assigned to virtual interface arrays or passed to methods
// and class constructors.
interface bus_if;
  int data;
endinterface

module child_m;
  bus_if local_ifs[2] ();
  initial begin
    local_ifs[0].data = 40;
    local_ifs[1].data = 41;
  end
endmodule

class holder_c;
  virtual bus_if arr[2];

  function new(virtual bus_if init_arr[2]);
    arr = init_arr;
  endfunction

  extern function void write_elem(virtual bus_if buses[2], int idx, int val);
endclass

function void holder_c::write_elem(virtual bus_if buses[2], int idx, int val);
  buses[idx].data = val;
endfunction

module vlog_vif_array1;
  bus_if asc[0:3] ();
  bus_if desc[3:0] ();
  bus_if grid[1:0][0:1] ();
  child_m u_child();

  virtual bus_if w[4];
  virtual bus_if s[2];
  virtual bus_if w2d[2][2];
  holder_c h;

  initial begin
    asc[0].data = 10; asc[1].data = 11; asc[2].data = 12; asc[3].data = 13;
    desc[0].data = 20; desc[1].data = 21; desc[2].data = 22; desc[3].data = 23;
    grid[0][0].data = 30;
    grid[0][1].data = 31;
    grid[1][0].data = 32;
    grid[1][1].data = 33;
    #1;

    w = asc;
    if (w[0].data !== 10 || w[3].data !== 13) $fatal(1, "asc");
    w = desc;
    if (w[0].data !== 23 || w[3].data !== 20) $fatal(1, "desc");

    s = asc[1:2];
    if (s[0].data !== 11 || s[1].data !== 12) $fatal(1, "asc slice");
    s = desc[2:1];
    if (s[0].data !== 22 || s[1].data !== 21) $fatal(1, "desc slice");

    w2d = grid;
    if (w2d[0][0].data !== 32 || w2d[0][1].data !== 33
        || w2d[1][0].data !== 30 || w2d[1][1].data !== 31)
      $fatal(1, "2d grid");

    s = u_child.local_ifs;
    if (s[0].data !== 40 || s[1].data !== 41) $fatal(1, "hier array");

    h = new(u_child.local_ifs);
    h.write_elem(u_child.local_ifs, 1, 99);
    if (h.arr[0].data !== 40 || h.arr[1].data !== 99)
      $fatal(1, "ctor/method array");

    $display("PASSED");
    $finish;
  end
endmodule
