set -xe

# A level-watched variable backed by a packed 2-state kernel signal
# (SIG_F_PACKED2) starts at 0, not x, so an absorbed always_comb or assign
# driving 1'b0 at time zero must not trigger a falling edge.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

src=$TESTDIR/regress/svsim_2state_watch_edge1.sv

# 1. --2state=all: both logic and bit nets start at 0
nvc --work=w2off -a $src -e --2state=all --rtl-islands=off svsim_2state_watch_edge1 -r 2>&1 \
    | grep -E '^(LOGIC|BIT)' > 2s_off.txt
nvc --work=w2def -a $src -e --2state=all svsim_2state_watch_edge1 -r 2>&1 \
    | grep -E '^(LOGIC|BIT)' > 2s_def.txt
nvc --work=w2f -a $src -e --2state=all --sv-engine=fast svsim_2state_watch_edge1 -r 2>&1 \
    | grep -E '^(LOGIC|BIT)' > 2s_fast.txt

cat > 2s_gold.txt <<'EOF'
LOGIC neg=0,0,0,0 pos=0,0,1,1
BIT   neg=0,0,0,0 pos=0,0,1,1
EOF

diff -u 2s_gold.txt 2s_off.txt
diff -u 2s_gold.txt 2s_def.txt
diff -u 2s_gold.txt 2s_fast.txt

# 2. Default 4-state mode: logic starts at x (x->0 is negedge), bit starts at 0
nvc --work=w4off -a $src -e --rtl-islands=off svsim_2state_watch_edge1 -r 2>&1 \
    | grep -E '^(LOGIC|BIT)' > 4s_off.txt
nvc --work=w4def -a $src -e svsim_2state_watch_edge1 -r 2>&1 \
    | grep -E '^(LOGIC|BIT)' > 4s_def.txt
nvc --work=w4f -a $src -e --sv-engine=fast svsim_2state_watch_edge1 -r 2>&1 \
    | grep -E '^(LOGIC|BIT)' > 4s_fast.txt

cat > 4s_gold.txt <<'EOF'
LOGIC neg=1,1,0,0 pos=0,0,1,1
BIT   neg=0,0,0,0 pos=0,0,1,1
EOF

diff -u 4s_gold.txt 4s_off.txt
diff -u 4s_gold.txt 4s_def.txt
diff -u 4s_gold.txt 4s_fast.txt
