set -xe

# Regression tests for recursive class parameter defaults and self-referential
# parameter types in specialise_class(): must fail cleanly without unbounded
# recursion or memory growth.

expect_err() {
  local src="$1"
  local pat="$2"
  local out="${src%.sv}.out"
  set +e
  nvc -a "$src" > "$out" 2>&1
  local rc=$?
  set -e
  if [ "$rc" -eq 0 ]; then
    echo "FAIL: $src unexpectedly succeeded"
    cat "$out"
    exit 1
  fi
  if [ "$rc" -ge 128 ]; then
    echo "FAIL: $src crashed with exit code $rc"
    cat "$out"
    exit 1
  fi
  grep -q "$pat" "$out"
}

# 1. Self-referential default type parameter (replay_default recursion)
cat > rec_type_def.sv <<'SVEOF'
class H#(type a = H); endclass
module m;
  H h;
endmodule
SVEOF
expect_err rec_type_def.sv "nested too deeply"

# 2. Self-referential parameter type with no default value
cat > rec_param_nodef.sv <<'SVEOF'
class G#(G #(null) o); endclass
module m2;
  G g;
endmodule
SVEOF
expect_err rec_param_nodef.sv "has no default value"

# 3. Self-referential parameter type with constant default (replay_param_type_in_scope recursion)
cat > rec_param_type.sv <<'SVEOF'
class G2#(G2 #(0) o = 0); endclass
module m3;
  G2 g;
endmodule
SVEOF
expect_err rec_param_type.sv "nested too deeply"

# 4. Multi-parameter self-referential defaults (must not blow up exponentially)
cat > rec_multi_def.sv <<'SVEOF'
class H2#(type a = H2, type b = H2); endclass
module m4;
  H2 h;
endmodule
SVEOF
expect_err rec_multi_def.sv "nested too deeply"

# 5. Valid default specialisation still works cleanly
cat > ok_def.sv <<'SVEOF'
class Ok#(type T = int);
  T x;
endclass
module ok_def;
  Ok o;
  initial begin
    o = new;
    o.x = 42;
    if (o.x !== 42)
      $fatal(1, "mismatch: %0d", o.x);
    $display("PASSED");
  end
endmodule
SVEOF
nvc -a ok_def.sv -e ok_def -r > ok_def.out 2>&1
grep -q "PASSED" ok_def.out
