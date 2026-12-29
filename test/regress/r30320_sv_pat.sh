set -xe

# Regression tests for R33-1:
# Assignment-pattern replication overflow/bounds checks and struct/packed
# positional item counts (no SIGSEGV or out-of-bounds access).

# 1. Valid struct, array-of-struct, and packed-vector assignment patterns
cat > pat_ok.sv <<'SVEOF'
module pat_ok;
  typedef struct { logic [7:0] a; logic [7:0] b; } s_t;
  typedef struct packed { logic [3:0] hi; logic [3:0] lo; } ps_t;
  s_t s;
  s_t arr[2];
  ps_t ps;
  logic [7:0] v;
  logic [3:0][7:0] m;

  initial begin
    s = '{8'h12, 8'h34};
    if (s.a !== 8'h12 || s.b !== 8'h34) $fatal(1, "s=%h%h", s.a, s.b);
    s = '{2{8'hab}};
    if (s.a !== 8'hab || s.b !== 8'hab) $fatal(1, "s rep=%h%h", s.a, s.b);
    arr = '{'{8'h01, 8'h02}, '{8'h03, 8'h04}};
    if (arr[0].a !== 8'h01 || arr[1].b !== 8'h04) $fatal(1, "arr");
    arr = '{2{'{8'h55, 8'h66}}};
    if (arr[0].a !== 8'h55 || arr[1].b !== 8'h66) $fatal(1, "arr rep");
    ps = '{4'ha, 4'h5};
    if (ps !== 8'ha5) $fatal(1, "ps=%h", ps);
    v = '{8{1'b1}};
    if (v !== 8'hff) $fatal(1, "v=%h", v);
    m = '{4{'{8{1'b0}}}};
    if (m !== 32'h0) $fatal(1, "m=%h", m);
    m[0] = '{8{1'b1}};
    if (m[0] !== 8'hff) $fatal(1, "m[0]=%h", m[0]);
    $display("PASSED");
  end
endmodule
SVEOF

nvc -a pat_ok.sv -e pat_ok -r > pat_ok.out 2>&1
grep -q "PASSED" pat_ok.out

# 2. Huge replication count on struct must fail cleanly (no SIGSEGV)
cat > pat_struct_ovf.sv <<'SVEOF'
module pat_struct_ovf;
  typedef struct { logic [7:0] a; logic [7:0] b; } s_t;
  s_t s;
  initial begin
    s = '{64'd2147483648{8'h00}};
    $display("%h", s.a);
  end
endmodule
SVEOF

rc=0
timeout 30 nvc -a pat_struct_ovf.sv -e pat_struct_ovf -r > pat_struct_ovf.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qiE "replication count|too many elements|has .* elements" pat_struct_ovf.out

# 3. Huge replication count on packed vector must fail cleanly (no SIGSEGV)
cat > pat_vec_ovf.sv <<'SVEOF'
module pat_vec_ovf;
  logic [7:0] v;
  initial begin
    v = '{64'd2147483648{1'b1}};
    $display("%h", v);
  end
endmodule
SVEOF

rc=0
timeout 30 nvc -a pat_vec_ovf.sv -e pat_vec_ovf -r > pat_vec_ovf.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qiE "replication count|too many elements|has .* elements" pat_vec_ovf.out

# 4. Unknown replication count must be rejected
cat > pat_unk_rep.sv <<'SVEOF'
module pat_unk_rep;
  typedef struct { logic [7:0] a; logic [7:0] b; } s_t;
  s_t s;
  initial begin
    s = '{1'bx{8'h00}};
  end
endmodule
SVEOF

rc=0
timeout 30 nvc -a pat_unk_rep.sv > pat_unk_rep.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qiE "unknown|x or z|replication count" pat_unk_rep.out

# 5. Positional count mismatch on unpacked struct and packed vector
cat > pat_struct_cnt.sv <<'SVEOF'
module pat_struct_cnt;
  typedef struct { logic [7:0] a; logic [7:0] b; } s_t;
  s_t s;
  initial begin
    s = '{8'h01, 8'h02, 8'h03};
  end
endmodule
SVEOF

rc=0
timeout 30 nvc -a pat_struct_cnt.sv > pat_struct_cnt.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "struct assignment pattern has 3 elements but target struct has 2 members" pat_struct_cnt.out

cat > pat_vec_cnt.sv <<'SVEOF'
module pat_vec_cnt;
  logic [3:0] v;
  initial begin
    v = '{1'b1, 1'b0};
  end
endmodule
SVEOF

rc=0
timeout 30 nvc -a pat_vec_cnt.sv > pat_vec_cnt.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "array assignment pattern has 2 elements but target array has 4" pat_vec_cnt.out
