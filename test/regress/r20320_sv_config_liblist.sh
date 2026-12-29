set -xe

# Regression test for R24-5:
# IEEE 1800-2017 section 33.4 `config` `liblist` clauses (default, cell,
# instance, hierarchical inheritance, qualified `use lib.cell`, and
# missing-cell diagnostics).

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

# libA: sub=20*W, leaf=200, mid=2, only_a=55
cat > liba_src.sv <<'SVEOF'
module sub #(parameter int W = 1) (output int y);
  assign y = 20 * W;
endmodule

module leaf (output int y);
  assign y = 200;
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
#    and library-qualified cell clause (`cell liba.leaf liblist libb`)
cat > cfg2.sv <<'SVEOF'
config cfg2;
  design work.tb;
  default liblist liba libb;
  cell sub liblist libb;
  cell liba.leaf liblist libb;
  instance tb.u_inst liblist liba;
  instance tb.u_use use libb.sub;
endconfig
SVEOF

nvc -a cfg2.sv
nvc -L . -e cfg2 -r > cfg2.out 2>&1
grep -q "RES def=30 cell=30 inst=20 use=30 param=60 only_a=55 m1=2,300 m2=2,300" cfg2.out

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
