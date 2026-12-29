set -xe

# Regression tests for R33-2, R33-4, R33-7:
# - R33-2: unsized decimal literals > 32 bits preserve full value and width
# - R33-4: enum next()/prev() on non-member return base default; constant step wraps mod N
# - R33-7: enum rejects negative unsized literal on unsigned base and mismatched sized literal

# 1. Valid literals, enum next()/prev(), and valid enum declarations
cat > lit_enum_ok.sv <<'SVEOF'
module lit_enum_ok;
  logic [63:0] x;
  logic [127:0] w;
  typedef enum int { A = 2, B = 7, C = 11 } e2_t;
  typedef enum logic [2:0] { D = 1, E = 5 } e4_t;
  typedef enum int { NEG = -2147483648, ZERO = 0 } es_t;
  typedef enum logic [2:0] { U0 = 0, U1 = 3'd1, U2 = 'd2 } eu_t;
  typedef enum logic [3:0] { EB = $bits(byte) } eb_t;
  typedef enum longint { LMIN = -64'h8000000000000000, LZERO = 0 } el_t;
  typedef enum logic [63:0] { U64MAX = 'd18446744073709551615 } eu64_t;
  typedef enum logic [63:0] { U64P2 = 9223372036854775808 } eu64p_t;
  e2_t e2, e2_uninit;
  e4_t e4, e4_uninit;
  logic [31:0] cb;

  initial begin
    // R33-2: unsized decimal literals > 32 bits
    x = 4294967296;
    if (x !== 64'd4294967296) $fatal(1, "4294967296=%0d", x);
    if ($bits(0) != 32) $fatal(1, "bits(0)=%0d", $bits(0));
    if ($bits(2147483647) != 32) $fatal(1, "bits(2^31-1)=%0d", $bits(2147483647));
    if ($bits(2147483648) != 33) $fatal(1, "bits(2^31)=%0d", $bits(2147483648));
    if ($bits(4294967296) != 34) $fatal(1, "bits(2^32)=%0d", $bits(4294967296));
    if ($bits('d4294967295) != 32) $fatal(1, "bits('d2^32-1)=%0d", $bits('d4294967295));
    if ($bits('d4294967296) != 33) $fatal(1, "bits('d2^32)=%0d", $bits('d4294967296));
    x = 5000000000;
    if (x !== 64'd5000000000) $fatal(1, "5e9=%0d", x);
    x = 10000000000;
    if (x !== 64'd10000000000) $fatal(1, "1e10=%0d", x);
    w = 99999999999999999999999999999999999999;
    if (w !== 128'h4b3b4ca85a86c47a098a223fffffffff)
      $fatal(1, "38d=%h", w);

    // R33-4: non-member and uninitialized enum next()/prev()
    e2 = e2_t'(4);
    e4 = e4_t'(3);
    if (e2.next() !== 0 || e2.prev() !== 0)
      $fatal(1, "e2 non-member next=%0d prev=%0d", e2.next(), e2.prev());
    if (e4.next() !== 3'bxxx || e4.prev() !== 3'bxxx)
      $fatal(1, "e4 non-member next=%b prev=%b", e4.next(), e4.prev());
    if (e2_uninit.next() !== 0 || e2_uninit.prev() !== 0)
      $fatal(1, "e2 uninit");
    if (e4_uninit.next() !== 3'bxxx || e4_uninit.prev() !== 3'bxxx)
      $fatal(1, "e4 uninit next=%b prev=%b", e4_uninit.next(), e4_uninit.prev());

    // Valid member next()/prev() including large/zero constant steps
    e2 = A;
    if (e2.next() !== B) $fatal(1, "A.next");
    if (e2.prev() !== C) $fatal(1, "A.prev");
    if (e2.next(0) !== A || e2.prev(0) !== A) $fatal(1, "step 0");
    if (e2.next(32'hffffffff) !== A) $fatal(1, "step max32=%0d", e2.next(32'hffffffff));
    if (e2.next(64'h7fffffffffffffff) !== A) $fatal(1, "step int64max");
    if (e2.prev(64'h7fffffffffffffff) !== A) $fatal(1, "prev int64max");
    if (e2.next(64'h7ffffffffffffffe) !== C) $fatal(1, "step int64max-1");
    if (e2.prev(64'h7ffffffffffffffe) !== B) $fatal(1, "prev int64max-1");
    if (e2.next(128'h1_00000000_00000000_00000000) !== A)
      $fatal(1, "step 128b zero=%0d", e2.next(128'h1_00000000_00000000_00000000));
    if (e2.prev(128'h1_00000000_00000000_00000000) !== A)
      $fatal(1, "prev 128b zero=%0d", e2.prev(128'h1_00000000_00000000_00000000));
    if (e2.next(128'h1_00000000_00000000_00000001) !== B)
      $fatal(1, "step 128b one=%0d", e2.next(128'h1_00000000_00000000_00000001));

    // Signed enum INT_MIN, 64-bit extremes, $bits(byte) in enum & concat
    if (int'(NEG) !== -2147483648 || int'(ZERO) !== 0) $fatal(1, "es");
    if (U0 !== 3'd0 || U1 !== 3'd1 || U2 !== 3'd2) $fatal(1, "eu");
    if (EB !== 4'd8) $fatal(1, "EB=%0d", EB);
    cb = {$bits(byte)};
    if (cb !== 32'd8) $fatal(1, "cb=%0d", cb);
    if (longint'(LMIN) !== -64'sd9223372036854775808 || longint'(LZERO) !== 0)
      $fatal(1, "el");
    if (U64MAX !== 64'hffffffffffffffff) $fatal(1, "U64MAX=%h", U64MAX);
    if (U64P2 !== 64'h8000000000000000) $fatal(1, "U64P2=%h", U64P2);
    $display("PASSED");
  end
endmodule
SVEOF

nvc -a lit_enum_ok.sv -e lit_enum_ok -r > lit_enum_ok.out 2>&1
grep -q "PASSED" lit_enum_ok.out

# 2. R33-7: negative unsized literal on unsigned enum base must error
cat > enum_neg_uns.sv <<'SVEOF'
module enum_neg_uns;
  typedef enum logic [2:0] { A = -1, B = 1 } e_t;
  e_t e;
endmodule
SVEOF

rc=0
nvc -a enum_neg_uns.sv > enum_neg_uns.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "out of range for 3-bit unsigned base type" enum_neg_uns.out

# 3. R33-7: explicitly sized 32-bit literal on 3-bit enum base must error
cat > enum_size_mis.sv <<'SVEOF'
module enum_size_mis;
  typedef enum logic [2:0] { A = 32'd1 } e_t;
  e_t e;
endmodule
SVEOF

rc=0
nvc -a enum_size_mis.sv > enum_size_mis.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "is 32 but the base type has 3 bits" enum_size_mis.out

# 4. BUG-4: 64-bit / 128-bit negative, wrap, and wide literal bypasses
check_enum_err() {
  local name="$1"
  local decl="$2"
  local pat="$3"
  cat > "${name}.sv" <<SVEOF
module ${name};
  ${decl}
  e_t e;
endmodule
SVEOF
  local r=0
  nvc -a "${name}.sv" > "${name}.out" 2>&1 || r=$?
  test "$r" -ne 0
  test "$r" -lt 128
  grep -qiE "$pat" "${name}.out"
}

check_enum_err enum_neg_u64_m1   "typedef enum logic [63:0] { A = -1 } e_t;"                    "out of range for 64-bit unsigned"
check_enum_err enum_neg_u64_h1   "typedef enum logic [63:0] { A = -64'h1 } e_t;"                 "out of range for 64-bit unsigned"
check_enum_err enum_neg_lu_m1    "typedef enum longint unsigned { A = -1 } e_t;"                 "out of range for 64-bit unsigned"
check_enum_err enum_neg_time_m1  "typedef enum time { A = -1 } e_t;"                             "out of range for 64-bit unsigned"
check_enum_err enum_neg_u128_m1  "typedef enum logic [127:0] { A = -1 } e_t;"                    "out of range for 128-bit unsigned"
check_enum_err enum_neg_s64_ff   "typedef enum longint { A = -64'hffffffffffffffff } e_t;"       "out of range for 64-bit signed"
check_enum_err enum_neg_s64_smin "typedef enum longint { A = -64'sh8000000000000000 } e_t;"      "out of range for 64-bit signed"
check_enum_err enum_big_u3       "typedef enum logic [2:0] { A = 'd18446744073709551615 } e_t;"  "out of range for 3-bit unsigned"
check_enum_err enum_big_s64      "typedef enum longint { A = 9223372036854775808 } e_t;"         "out of range for 64-bit signed"
check_enum_err enum_big_u64      "typedef enum logic [63:0] { A = 18446744073709551616 } e_t;"   "out of range for 64-bit unsigned"
check_enum_err enum_neg_sz_mis   "typedef enum logic [2:0] { A = -32'd1 } e_t;"                  "is 32 but the base type has 3 bits"

# 5. BUG-2: 33-hop forward-typedef cycle must fail cleanly (no hang / crash)
python3 - <<'PYEOF'
lines = ["module fwd_cyc;"]
for i in range(33):
    lines.append(f"  typedef t{i};")
for i in range(33):
    lines.append(f"  typedef t{(i + 1) % 33} t{i};")
lines.append("  localparam int W = $bits(t0);")
lines.append("endmodule")
with open("fwd_cyc.sv", "w") as f:
    f.write("\n".join(lines) + "\n")
PYEOF

rc=0
nvc -a fwd_cyc.sv > fwd_cyc.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
