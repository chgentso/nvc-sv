set -xe

# Regression test for R24-5 + audit fixes:
# IEEE 1800-2017 section 33.4 `config` `liblist` and `use` clauses:
# - default, cell, instance, hierarchical inheritance (including via `cell`)
# - same parent module with differing inherited liblists & --2state + for-gen
# - separate tracking of `use` target, parameter overrides, and `liblist`
# - config precedence over work packages / wrong-case modules / VHDL entities
# - parent-cell library inheritance (`design liba.tb`, `use liba.mid`, empty `liblist;`)
# - `cell lib.cell use ...` (valid) vs `cell lib.cell liblist ...` (error)

# work library: sub=10, mid instantiates leaf, tb
cat > work_src.sv <<'SVEOF'
module sub #(parameter int W = 1) (output int y);
  assign y = 10 * W;
endmodule

module leaf (output int y);
  assign y = 100;
endmodule

module mid (output int my, output int ly);
  assign my = 1;
  leaf u_leaf(.y(ly));
endmodule

module only_a (output int y);
  assign y = 999;
endmodule

module tb;
  int y_def, y_cell, y_inst, y_use, y_param, y_only_a;
  int my1, ly1, my2, ly2;

  sub u_def(.y(y_def));
  sub u_cell(.y(y_cell));
  sub u_inst(.y(y_inst));
  sub u_use(.y(y_use));
  sub #(.W(2)) u_param(.y(y_param));
  only_a u_only_a(.y(y_only_a));
  mid u_mid1(.my(my1), .ly(ly1));
  mid u_mid2(.my(my2), .ly(ly2));

  initial begin
    #1;
    $display("RES def=%0d cell=%0d inst=%0d use=%0d param=%0d only_a=%0d m1=%0d,%0d m2=%0d,%0d",
             y_def, y_cell, y_inst, y_use, y_param, y_only_a, my1, ly1, my2, ly2);
    $finish;
  end
endmodule
SVEOF

# libA: sub=20*W, leaf=200, mid=2, only_a=55, alt_leaf=222
cat > liba_src.sv <<'SVEOF'
module sub #(parameter int W = 1) (output int y);
  assign y = 20 * W;
endmodule

module leaf (output int y);
  assign y = 200;
endmodule

module alt_leaf (output int y);
  assign y = 222;
endmodule

module mid (output int my, output int ly);
  assign my = 2;
  leaf u_leaf(.y(ly));
endmodule

module only_a (output int y);
  assign y = 55;
endmodule
SVEOF

# libB: sub=30*W, leaf=300, mid=3 (no only_a here -> falls through to libA)
cat > libb_src.sv <<'SVEOF'
module sub #(parameter int W = 1) (output int y);
  assign y = 30 * W;
endmodule

module leaf (output int y);
  assign y = 300;
endmodule

module alt_leaf (output int y);
  assign y = 333;
endmodule

module mid (output int my, output int ly);
  assign my = 3;
  leaf u_leaf(.y(ly));
endmodule
SVEOF

nvc -a work_src.sv
nvc --work=liba -a liba_src.sv
nvc --work=libb -a libb_src.sv

# 1. default liblist ordering (libb before liba), instance liblist override,
#    qualified use, parameter override preserving liblist, hierarchical inheritance
cat > cfg1.sv <<'SVEOF'
config cfg1;
  design work.tb;
  default liblist libb liba;
  instance tb.u_inst liblist liba;
  instance tb.u_use use work.sub;
  instance tb.u_param use #(.W(4));
  instance tb.u_mid1 liblist liba;
endconfig
SVEOF

nvc -a cfg1.sv
nvc -L . -e cfg1 -r > cfg1.out 2>&1
grep -q "RES def=30 cell=30 inst=20 use=10 param=120 only_a=55 m1=2,200 m2=3,300" cfg1.out

# Also check separate -e and -r with --2state (exercises reheat + island config)
nvc -L . -e --2state cfg1
nvc -L . -r cfg1 > cfg1_sep.out 2>&1
grep -q "RES def=30 cell=30 inst=20 use=10 param=120 only_a=55 m1=2,200 m2=3,300" cfg1_sep.out

# 2. cell liblist overrides default, instance liblist overrides cell,
#    and library-qualified cell use clause (`cell liba.leaf use libb.leaf`)
cat > cfg2.sv <<'SVEOF'
config cfg2;
  design work.tb;
  default liblist liba libb;
  cell sub liblist libb;
  cell liba.leaf use libb.leaf;
  instance tb.u_inst liblist liba;
  instance tb.u_use use libb.sub;
endconfig
SVEOF

nvc -a cfg2.sv
nvc -L . -e cfg2 -r > cfg2.out 2>&1
grep -q "RES def=30 cell=30 inst=20 use=30 param=60 only_a=55 m1=2,300 m2=2,300" cfg2.out

# 2b. Negative check (BUG 5): `cell lib.cell liblist ...;` is illegal per 33.4.1.4
cat > cfg_bad_cell_lib.sv <<'SVEOF'
config cfg_bad_cell_lib;
  design work.tb;
  cell liba.leaf liblist libb;
endconfig
SVEOF

rc=0
nvc -a cfg_bad_cell_lib.sv > cfg_bad_cell_lib.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "liblist" cfg_bad_cell_lib.out

# 3. liblist with missing cell must fail cleanly instead of silently binding work
cat > cfg_miss.sv <<'SVEOF'
config cfg_miss;
  design work.tb;
  default liblist liba;
  instance tb.u_only_a liblist libb;
endconfig
SVEOF

nvc -a cfg_miss.sv
rc=0
nvc -L . -e cfg_miss > cfg_miss.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "not found in liblist" cfg_miss.out

# 4. BUG 1: Two instances of the SAME `work.mid_same` module with differing
#    inherited liblists (`tb.u_mid1` -> `work liba`, default -> `work libb`)
#    where `liba.sleaf` and `libb.sleaf` differ in port direction/2-state
#    behavior, plus a `for-generate` block, tested under `-e` and `-e --2state` + `-r`.
cat > same_work.sv <<'SVEOF'
module mid_same (output logic [3:0] ly, output logic [3:0] gy0, output logic [3:0] gy1);
  wire [3:0] w;
  sleaf u_leaf(.p(w), .y(ly));
  for (genvar i = 0; i < 2; i++) begin : gen
    wire [3:0] gw;
    logic [3:0] tmp;
    sleaf u_gleaf(.p(gw), .y(tmp));
    if (i == 0) assign gy0 = tmp;
    else assign gy1 = tmp;
  end
endmodule

module tb_same;
  logic [3:0] l1, g10, g11, l2, g20, g21;
  mid_same u_mid1(.ly(l1), .gy0(g10), .gy1(g11));
  mid_same u_mid2(.ly(l2), .gy0(g20), .gy1(g21));

  initial begin
    #1;
    $display("SAME m1=%b,%b,%b m2=%b,%b,%b", l1, g10, g11, l2, g20, g21);
    $finish;
  end
endmodule
SVEOF

cat > same_liba.sv <<'SVEOF'
module sleaf (output wire [3:0] p, output logic [3:0] y);
  assign p = 4'b1010;
  assign y = p;
endmodule
SVEOF

cat > same_libb.sv <<'SVEOF'
module sleaf (input wire [3:0] p, output logic [3:0] y);
  assign y = (p === 4'bzzzz) ? 4'b0101 : 4'b1111;
endmodule
SVEOF

nvc -a same_work.sv
nvc --work=liba -a same_liba.sv
nvc --work=libb -a same_libb.sv

cat > cfg_same.sv <<'SVEOF'
config cfg_same;
  design work.tb_same;
  default liblist work libb;
  instance tb_same.u_mid1 liblist work liba;
endconfig
SVEOF

nvc -a cfg_same.sv
nvc -L . -e cfg_same -r > cfg_same_4s.out 2>&1
grep -q "SAME m1=1010,1010,1010 m2=0101,0101,0101" cfg_same_4s.out
nvc -L . -e --2state cfg_same
nvc -L . -r cfg_same > cfg_same.out 2>&1
grep -q "SAME m1=1010,1010,1010 m2=" cfg_same.out

# 5. BUG 2: Combined `liblist` and `use` rules on the same instance/cell in
#    EITHER order (`use #(...)` + `liblist`, `use libb.mid` + `liblist liba`,
#    and combined `cell` rules).
cat > tb_comb.sv <<'SVEOF'
module tb_comb;
  int y1, y2, y3, my1, ly1, my2, ly2;
  sub u1(.y(y1));
  sub u2(.y(y2));
  sub u3(.y(y3));
  mid u_mid1(.my(my1), .ly(ly1));
  mid u_mid2(.my(my2), .ly(ly2));

  initial begin
    #1;
    $display("COMB y1=%0d y2=%0d y3=%0d m1=%0d,%0d m2=%0d,%0d",
             y1, y2, y3, my1, ly1, my2, ly2);
    $finish;
  end
endmodule

config cfg_comb;
  design work.tb_comb;
  default liblist libb;
  cell sub liblist liba;
  cell sub use #(.W(3));
  instance tb_comb.u1 liblist liba;
  instance tb_comb.u1 use #(.W(4));
  instance tb_comb.u2 use #(.W(4));
  instance tb_comb.u2 liblist liba;
  instance tb_comb.u_mid1 use libb.mid;
  instance tb_comb.u_mid1 liblist liba;
  instance tb_comb.u_mid2 liblist liba;
  instance tb_comb.u_mid2 use libb.mid;
endconfig
SVEOF

nvc -a tb_comb.sv
nvc -L . -e cfg_comb -r > cfg_comb.out 2>&1
grep -q "COMB y1=80 y2=80 y3=60 m1=3,200 m2=3,200" cfg_comb.out

# 6. BUG 3: `work` contains `package`, differently-cased module, and VHDL entity
#    while config `default liblist liba;` overrides all three cleanly.
#    Also check `program` and `primitive` targets in `use` and case mismatch rejection.
cat > shadow_work.sv <<'SVEOF'
package psub;
  parameter int X = 1;
endpackage

module Csub (output int y);
  assign y = 999;
endmodule
SVEOF

cat > shadow_vhdl.vhd <<'VHDEOF'
entity vsub is
  port (y : out integer);
end entity;
architecture rtl of vsub is
begin
  y <= 888;
end architecture;
VHDEOF

cat > shadow_liba.sv <<'SVEOF'
module psub (output int y);
  assign y = 11;
endmodule

module csub (output int y);
  assign y = 22;
endmodule

module vsub (output int y);
  assign y = 33;
endmodule

primitive ubuf (output y, input a);
  table
    0 : 0;
    1 : 1;
  endtable
endprimitive

module gate_wrap (output logic y, input logic a);
  assign y = ~a;
endmodule
SVEOF

cat > shadow_tb.sv <<'SVEOF'
module tb_shadow;
  int yp, yc, yv;
  logic yg;
  psub u_p(.y(yp));
  csub u_c(.y(yc));
  vsub u_v(.y(yv));
  gate_wrap u_g(yg, 1'b1);

  initial begin
    #1;
    $display("SHADOW p=%0d c=%0d v=%0d g=%0d", yp, yc, yv, yg);
    $finish;
  end
endmodule

config cfg_shadow;
  design work.tb_shadow;
  default liblist liba;
  instance tb_shadow.u_g use liba.ubuf;
endconfig
SVEOF

nvc -a shadow_work.sv
nvc -a shadow_vhdl.vhd
nvc --work=liba -a shadow_liba.sv
nvc -a shadow_tb.sv
nvc -L . -e cfg_shadow -r > cfg_shadow.out 2>&1
grep -q "SHADOW p=11 c=22 v=33 g=1" cfg_shadow.out

# Wrong-case `use` target (`work.csub` when `work` only has `Csub`) must fail
cat > cfg_case_err.sv <<'SVEOF'
config cfg_case_err;
  design work.tb_shadow;
  default liblist liba;
  instance tb_shadow.u_c use work.csub;
endconfig
SVEOF

nvc -a cfg_case_err.sv
rc=0
nvc -L . -e cfg_case_err > cfg_case_err.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128

# 7. BUG 4:
# (a) Multi-level liblist inheritance via `cell mid liblist liba;`
# (b) Parent-cell library inheritance under `design liba.tb_inh;` (no default liblist),
#     under `use liba.mid;` (no default liblist), and omitted-library `use alt_leaf;`
# (c) Empty `instance ... liblist;` overriding `default liblist liba;`
cat > inh_liba.sv <<'SVEOF'
module tb_design_liba;
  int my, ly;
  mid u_mid(.my(my), .ly(ly));
  initial begin
    #1;
    $display("DESLIBA m=%0d,%0d", my, ly);
    $finish;
  end
endmodule
SVEOF

cat > inh_work.sv <<'SVEOF'
module tb_inh;
  int my1, ly1, my2, ly2, y_empty, my3, ly3, my4, ly4;
  mid u_m1(.my(my1), .ly(ly1));
  mid u_m2(.my(my2), .ly(ly2));
  sub u_empty(.y(y_empty));
  mid u_m3(.my(my3), .ly(ly3));
  mid u_m4(.my(my4), .ly(ly4));

  initial begin
    #1;
    $display("INH m1=%0d,%0d m2=%0d,%0d emp=%0d m3=%0d,%0d m4=%0d,%0d",
             my1, ly1, my2, ly2, y_empty, my3, ly3, my4, ly4);
    $finish;
  end
endmodule

// 7a: cell mid liblist liba propagates downward to u_leaf (overriding default libb)
config cfg_cell_inh;
  design work.tb_inh;
  default liblist libb;
  cell mid liblist liba;
  instance tb_inh.u_empty liblist;
  instance tb_inh.u_m3 liblist;
  instance tb_inh.u_m4 use libb.mid;
  instance tb_inh.u_m4.u_leaf use alt_leaf;
endconfig

// 7b: design liba.tb_design_liba with NO default liblist inherits liba
config cfg_des_liba;
  design liba.tb_design_liba;
endconfig

// 7c: design work.tb_inh with NO default liblist: u_m1 uses liba.mid ->
// u_m1.u_leaf inherits parent cell's library (liba), while u_m2 stays in work
config cfg_parent_lib;
  design work.tb_inh;
  instance tb_inh.u_m1 use liba.mid;
  instance tb_inh.u_m4 use libb.mid;
  instance tb_inh.u_m4.u_leaf use alt_leaf;
endconfig
SVEOF

nvc --work=liba -a inh_liba.sv
nvc -a inh_work.sv

# 7a + 7c empty liblist + omitted-library use:
# u_m1,u_m2 -> cell mid liblist liba -> liba.mid(2), liba.leaf(200)
# u_empty -> empty liblist -> work.sub(10)
# u_m3 -> empty liblist -> work.mid(1), work.leaf(100)
# u_m4 -> use libb.mid(3), u_leaf use alt_leaf -> libb.alt_leaf(333)
nvc -L . -e cfg_cell_inh -r > cfg_cell_inh.out 2>&1
grep -q "INH m1=2,200 m2=2,200 emp=10 m3=1,100 m4=3,333" cfg_cell_inh.out

# Also check separate -e --2state + -r for cell inheritance & empty liblist
nvc -L . -e --2state cfg_cell_inh
nvc -L . -r cfg_cell_inh > cfg_cell_inh_sep.out 2>&1
grep -q "INH m1=2,200 m2=2,200 emp=10 m3=1,100 m4=3,333" cfg_cell_inh_sep.out

# 7b: design liba.tb_design_liba (no default liblist) -> liba.mid(2), liba.leaf(200)
nvc -L . -e cfg_des_liba -r > cfg_des_liba.out 2>&1
grep -q "DESLIBA m=2,200" cfg_des_liba.out

# 7c: parent-cell library inheritance without default liblist
nvc -L . -e cfg_parent_lib -r > cfg_parent_lib.out 2>&1
grep -q "INH m1=2,200 m2=1,100 emp=10 m3=1,100 m4=3,333" cfg_parent_lib.out

# 8. BUG 1 (`W_WORK` mapping under --work=<other>) and `program` target in `use`
cat > prog_liba.sv <<'SVEOF'
program uprog (output int y);
  initial begin
    y = 77;
    #2;
  end
endprogram
SVEOF

cat > custom_work.sv <<'SVEOF'
module leaf_cw (output int y);
  assign y = 400;
endmodule

module prog_stub (output int y);
  assign y = 0;
endmodule

module tb_cw;
  int yl, yp;
  leaf_cw u_l(.y(yl));
  prog_stub u_p(.y(yp));

  initial begin
    #1;
    $display("CW l=%0d p=%0d", yl, yp);
    $finish;
  end
endmodule

config cfg_cw;
  design work.tb_cw;
  default liblist work liba;
  cell work.leaf_cw use libb.leaf;
  instance tb_cw.u_p use liba.uprog;
endconfig
SVEOF

nvc --work=liba -a prog_liba.sv
nvc --work=mywork -a custom_work.sv
nvc --work=mywork -L . -e --2state cfg_cw
nvc --work=mywork -L . -r cfg_cw > cfg_cw.out 2>&1
grep -q "CW l=300 p=77" cfg_cw.out

# 9. Instance array under `instance ... liblist` with separate `-e --2state` + `-r`
#    (reheat must strip `[index]` before matching the instance liblist clause)
cat > arr_tb.sv <<'SVEOF'
module tb_arr;
  logic [3:0] la0, la1, ga00, ga01, ga10, ga11;
  logic [3:0] lb0, lb1, gb00, gb01, gb10, gb11;
  mid_same u_arr[0:1](
    .ly({la0, la1}),
    .gy0({ga00, ga10}),
    .gy1({ga01, ga11})
  );
  mid_same u_def[0:1](
    .ly({lb0, lb1}),
    .gy0({gb00, gb10}),
    .gy1({gb01, gb11})
  );

  initial begin
    #1;
    $display("ARR a=%b,%b,%b,%b,%b,%b b=%b,%b",
             la0, ga00, ga01, la1, ga10, ga11, lb0, lb1);
    $finish;
  end
endmodule

config cfg_arr;
  design work.tb_arr;
  default liblist work libb;
  instance tb_arr.u_arr liblist work liba;
endconfig
SVEOF

nvc -a arr_tb.sv
nvc -L . -e cfg_arr -r > cfg_arr_4s.out 2>&1
grep -q "ARR a=1010,1010,1010,1010,1010,1010 b=0101,0101" cfg_arr_4s.out
nvc -L . -e --2state cfg_arr
nvc -L . -r cfg_arr > cfg_arr_2s.out 2>&1
grep -q "ARR a=1010,1010,1010,1010,1010,1010 b=" cfg_arr_2s.out
