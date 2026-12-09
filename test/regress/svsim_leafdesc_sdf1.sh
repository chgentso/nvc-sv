#!/bin/sh
set -xe

# M4 leaf_desc for SDF-annotated cells:
# - Annotated leaf cells with IOPATH + INTERCONNECT + live $setuphold stay in
#   mir_leaf_table_t (leaf_desc > 0, stages > 0, tcheck > 0)
# - MIR function count stays flat as N scales from 4 to 64 annotated instances
# - Separate -e/-r (elab_mir:yes) round-trips stage shapes, cvals, tcheck_slots
# - 3-engine parity (off, auto, fast) including live $setuphold violation

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE

cat >cells.sv <<'EOF'
`timescale 1ns/1ps

module nl_leaf_cell #(
  parameter [0:0] INV = 1'b0
) (
  input  wire d,
  input  wire clk,
  output wire y,
  output wire q
);
  wire d_eff = INV ? ~d : d;
  assign y = d_eff;

  reg q_reg = 1'b0;
  always @(posedge clk)
    q_reg <= d_eff;
  assign q = q_reg;

  specify
    (d => y) = (0.0, 0.0);
    (posedge clk => (q +: d)) = (0.0, 0.0);
    $setuphold(posedge clk, d, 0.0, 0.0);
  endspecify
endmodule
EOF

gen_case() {
  N=$1
  VFILE=$2
  SFILE=$3

  {
    echo '`timescale 1ns/1ps'
    echo "module top_${N};"
    echo "  reg clk = 0;"
    echo "  reg din = 0;"
    echo "  wire [0:${N}] chain;"
    echo "  wire [0:${N}-1] qout;"
    echo "  assign chain[0] = din;"
    i=0
    while [ "$i" -lt "$N" ]; do
      inv=$((i & 1))
      echo "  nl_leaf_cell #(.INV(1'b${inv})) u${i}(.d(chain[${i}]), .clk(clk), .y(chain[$((i+1))]), .q(qout[${i}]));"
      i=$((i + 1))
    done
    echo "  initial begin"
    echo "    #5  din = 1;"
    echo "    #10 clk = 1; #5 clk = 0;"
    echo "    #5  din = 0;"
    echo "    #10 clk = 1; #5 clk = 0;"
    echo "    #5  din = 1;"
    echo "    #10 clk = 1; #5 clk = 0;"
    echo "    #10 \$display(\"RES_${N} chain=%b q=%h\", chain[${N}], qout[0:3]);"
    echo "    \$finish;"
    echo "  end"
    echo "endmodule"
  } > "$VFILE"

  {
    echo '(DELAYFILE (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)'
    echo "  (CELL (CELLTYPE \"top_${N}\") (INSTANCE)"
    echo "    (DELAY (ABSOLUTE"
    i=1
    while [ "$i" -lt "$N" ]; do
      d=$((20 + (i % 31) * 5))
      echo "      (INTERCONNECT u$((i-1))/y u${i}/d (${d}:${d}:${d}))"
      i=$((i + 1))
    done
    echo "    ))"
    echo "  )"
    i=0
    while [ "$i" -lt "$N" ]; do
      dr=$((40 + (i % 19) * 3))
      df=$((45 + (i % 17) * 3))
      dq=$((60 + (i % 13) * 4))
      su=$((50 + (i % 7) * 10))
      hd=$((30 + (i % 5) * 10))
      echo "  (CELL (CELLTYPE \"nl_leaf_cell\") (INSTANCE u${i})"
      echo "    (DELAY (ABSOLUTE"
      if [ "$i" -eq 0 ]; then
        echo "      (PORT d (20:20:20))"
      fi
      echo "      (IOPATH d y (${dr}:${dr}:${dr}) (${df}:${df}:${df}))"
      echo "      (IOPATH (posedge clk) q (${dq}:${dq}:${dq}) (${dq}:${dq}:${dq}))"
      echo "    ))"
      echo "    (TIMINGCHECK (SETUPHOLD d (posedge clk) (${su}:${su}:${su}) (${hd}:${hd}:${hd})))"
      echo "  )"
      i=$((i + 1))
    done
    echo ")"
  } > "$SFILE"
}

gen_case 4  top4.sv  top4.sdf
gen_case 64 top64.sv top64.sdf

nvc --std=2019 -a cells.sv top4.sv top64.sv

# 1. Elaborate and run N=4 and N=64 in fast engine with stats
nvc --std=2019 -e --sv-engine=fast --sdf=top4.sdf top_4
NVC_LEAF_DESC_STATS=1 nvc --std=2019 -r --stats top_4 > run4_fast.out 2>&1
cat run4_fast.out

nvc --std=2019 -e --sv-engine=fast --sdf=top64.sdf top_64
NVC_LEAF_DESC_STATS=1 nvc --std=2019 -r --stats top_64 > run64_fast.out 2>&1 || true
cat run64_fast.out

# Verify elab_mir:yes and leaf_desc active on N=64
grep -q "elab_mir:yes" run64_fast.out
grep -q "^RES_64" run64_fast.out
descs64=$(sed -n 's/.*leaf_desc: descs=\([0-9]*\).*/\1/p' run64_fast.out | tail -n 1)
stages64=$(sed -n 's/.*stages=\([0-9]*\).*/\1/p' run64_fast.out | tail -n 1)
tcheck64=$(sed -n 's/.*tcheck=\([0-9]*\).*/\1/p' run64_fast.out | tail -n 1)
hits64=$(sed -n 's/.*hits=\([0-9]*\).*/\1/p' run64_fast.out | tail -n 1)
funcs4=$(sed -n 's/.*funcs:\([0-9]*\).*/\1/p' run4_fast.out | tail -n 1)
funcs64=$(sed -n 's/.*funcs:\([0-9]*\).*/\1/p' run64_fast.out | tail -n 1)

test "$descs64" -ge 64
test "$hits64" -ge 64
test "$stages64" -ge 192
test "$tcheck64" -gt 0
# funcs must stay flat between N=4 and N=64 (not +60 per-instance init funcs!)
test "$funcs64" -le $((funcs4 + 4))

# 2. 3-engine parity on N=64 (off vs auto vs fast), including live violations
nvc --std=2019 -e --rtl-islands=off --sdf=top64.sdf top_64
nvc --std=2019 -r top_64 > run64_off.out 2>&1 || true

nvc --std=2019 -e --sv-engine=auto --sdf=top64.sdf top_64
nvc --std=2019 -r top_64 > run64_auto.out 2>&1 || true

grep -E "^RES_64|timing check violation|instance ':top_64:" run64_off.out  > res_off.txt
grep -E "^RES_64|timing check violation|instance ':top_64:" run64_auto.out > res_auto.txt
grep -E "^RES_64|timing check violation|instance ':top_64:" run64_fast.out > res_fast.txt

grep -q "timing check violation" res_fast.txt
diff -u res_off.txt res_auto.txt
diff -u res_off.txt res_fast.txt

echo "PASS svsim_leafdesc_sdf1 (descs=$descs64 stages=$stages64 tcheck=$tcheck64 funcs4=$funcs4 funcs64=$funcs64)"
