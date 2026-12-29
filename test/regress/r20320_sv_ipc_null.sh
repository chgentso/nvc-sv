set -xe

# Regression tests for:
# - R23-2: null mailbox / semaphore / process handle method calls must produce
#          a clean runtime null-access error instead of SIGSEGV.
# - R23-6: wait_order failure without an else clause must emit a runtime error,
#          while an explicit empty `else ;` suppresses the error.

expect_null_err() {
  name="$1"
  cat > "${name}.sv"
  nvc -a "${name}.sv" -e "$name"
  rc=0
  nvc -r "$name" > "${name}.out" 2>&1 || rc=$?
  # Must fail cleanly (exit 1), never signal crash (>= 128 or "Caught signal")
  test "$rc" -ne 0
  test "$rc" -lt 128
  ! grep -q "Caught signal" "${name}.out"
  grep -qi "null" "${name}.out"
}

expect_null_err mbox_num <<'EOF'
module mbox_num;
  initial begin
    mailbox #(int) m = null;
    $display("%0d", m.num());
  end
endmodule
EOF

expect_null_err mbox_put <<'EOF'
module mbox_put;
  initial begin
    mailbox #(int) m;
    m.put(1);
  end
endmodule
EOF

expect_null_err mbox_try_put <<'EOF'
module mbox_try_put;
  initial begin
    mailbox #(int) m = null;
    void'(m.try_put(1));
  end
endmodule
EOF

expect_null_err mbox_get <<'EOF'
module mbox_get;
  initial begin
    mailbox #(int) m = null;
    int v;
    m.get(v);
  end
endmodule
EOF

expect_null_err mbox_try_get <<'EOF'
module mbox_try_get;
  initial begin
    mailbox #(int) m = null;
    int v;
    void'(m.try_get(v));
  end
endmodule
EOF

expect_null_err mbox_peek <<'EOF'
module mbox_peek;
  initial begin
    mailbox #(int) m = null;
    int v;
    m.peek(v);
  end
endmodule
EOF

expect_null_err mbox_try_peek <<'EOF'
module mbox_try_peek;
  initial begin
    mailbox #(int) m = null;
    int v;
    void'(m.try_peek(v));
  end
endmodule
EOF

expect_null_err sem_put <<'EOF'
module sem_put;
  initial begin
    semaphore s = null;
    s.put(1);
  end
endmodule
EOF

expect_null_err sem_get <<'EOF'
module sem_get;
  initial begin
    semaphore s;
    s.get(1);
  end
endmodule
EOF

expect_null_err sem_try_get <<'EOF'
module sem_try_get;
  initial begin
    semaphore s = null;
    void'(s.try_get(1));
  end
endmodule
EOF

expect_null_err proc_status <<'EOF'
module proc_status;
  initial begin
    process p = null;
    $display("%0d", p.status());
  end
endmodule
EOF

expect_null_err proc_kill <<'EOF'
module proc_kill;
  initial begin
    process p = null;
    p.kill();
  end
endmodule
EOF

# R23-6: wait_order without else must emit a runtime error on failure
cat > wo_no_else.sv <<'EOF'
module wo_no_else;
  event a, b;
  initial begin
    fork
      begin
        wait_order(a, b);
      end
    join_none
    #1 -> b;
    #1 $finish;
  end
endmodule
EOF

nvc -a wo_no_else.sv -e wo_no_else
rc=0
nvc -r wo_no_else > wo_no_else.out 2>&1 || rc=$?
grep -q "wait_order failed" wo_no_else.out

# R23-6: explicit empty `else ;` suppresses the runtime error
cat > wo_empty_else.sv <<'EOF'
module wo_empty_else;
  event a, b;
  initial begin
    fork
      begin
        wait_order(a, b) else ;
      end
    join_none
    #1 -> b;
    #1 $display("OK");
    $finish;
  end
endmodule
EOF

nvc -a wo_empty_else.sv -e wo_empty_else
nvc -r wo_empty_else > wo_empty_else.out 2>&1
! grep -q "wait_order failed" wo_empty_else.out
grep -q "OK" wo_empty_else.out

# BUG-3: wait_order semantic checks (non-event args, unpacked event array,
# illegal procedural contexts, and no spurious infinite-loop warning)
expect_analyze_err() {
  name="$1"
  pat="$2"
  cat > "${name}.sv"
  rc=0
  nvc -a "${name}.sv" > "${name}.out" 2>&1 || rc=$?
  test "$rc" -ne 0
  test "$rc" -lt 128
  ! grep -q "Caught signal" "${name}.out"
  grep -qi "$pat" "${name}.out"
}

expect_analyze_err wo_non_event "named event" <<'EOF'
module wo_non_event;
  int x, y;
  initial wait_order(x, y);
endmodule
EOF

expect_analyze_err wo_event_arr "named event" <<'EOF'
module wo_event_arr;
  event ev[2], a;
  initial wait_order(ev, a);
endmodule
EOF

expect_analyze_err wo_in_final "final" <<'EOF'
module wo_in_final;
  event a, b;
  final wait_order(a, b);
endmodule
EOF

expect_analyze_err wo_in_func "function" <<'EOF'
module wo_in_func;
  event a, b;
  function void f();
    wait_order(a, b);
  endfunction
endmodule
EOF

expect_analyze_err wo_in_comb "always_comb" <<'EOF'
module wo_in_comb;
  event a, b;
  always_comb wait_order(a, b);
endmodule
EOF

expect_analyze_err wo_in_ff "always_ff" <<'EOF'
module wo_in_ff;
  event a, b;
  bit clk;
  always_ff @(posedge clk) wait_order(a, b);
endmodule
EOF

cat > wo_always_ok.sv <<'EOF'
module wo_always_ok;
  event e1, e2;
  always wait_order(e1, e2) ; else ;
endmodule
EOF

nvc -a wo_always_ok.sv > wo_always_ok.out 2>&1
! grep -qi "loop forever" wo_always_ok.out

# BUG-3b: hierarchical non-event or unindexed event array in wait_order must
# fail cleanly during elaboration/lowering instead of crashing at runtime
expect_elab_or_init_err() {
  name="$1"
  pat="$2"
  cat > "${name}.sv"
  nvc -a "${name}.sv"
  rc=0
  nvc -e "$name" -r "$name" > "${name}.out" 2>&1 || rc=$?
  test "$rc" -ne 0
  test "$rc" -lt 128
  ! grep -q "Caught signal" "${name}.out"
  grep -qi "$pat" "${name}.out"
}

expect_elab_or_init_err wo_hier_non_event "argument to wait_order must be a named event" <<'EOF'
module sub;
  int x = 32'hdeadbeef;
endmodule

module wo_hier_non_event;
  sub u();
  event b;
  initial wait_order(u.x, b);
endmodule
EOF

expect_elab_or_init_err wo_hier_event_arr "argument to wait_order must be a named event" <<'EOF'
module sub_arr;
  event ev_arr[2];
endmodule

module wo_hier_event_arr;
  sub_arr u();
  event b;
  initial wait_order(u.ev_arr, b);
endmodule
EOF
