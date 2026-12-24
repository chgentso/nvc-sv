set -x

# IEEE 1800-2017 9.2.2, 12.8, 13.4, 16.4, 16.14.6, 17.2, 17.3, 17.5:
# - simple immediate assertions only in procedural contexts
# - concurrent assertions disallowed in tasks/functions
# - procedural checker instantiations disallowed in functions/fork
# - deferred assertion actions must be single subroutine calls without output/ref
# - break/continue cannot cross fork..join or appear outside loops
# - timing controls disallowed in functions, always_ff, always_comb, and checker initial
# - nettype declarations disallowed in checkers

cat > ok_stmt_ctx.sv <<'EOF'
module ok_stmt_ctx;
  logic clk = 0;
  logic a = 0, b = 0;
  always_ff @(posedge clk)
    a <= #1 1'b1;
  always_comb
    b = a;
  initial begin
    for (int i = 0; i < 4; i++) begin
      if (i == 2) break;
    end
    assert (1'b1);
    #2;
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_stmt_ctx.sv
nvc -e ok_stmt_ctx
nvc -r ok_stmt_ctx

cat > bad_imm_mod.sv <<'EOF'
module bad_imm_mod;
  wire b;
  assert(b);
endmodule
EOF
if nvc -a bad_imm_mod.sv > err1.out 2>&1; then
  echo "FAIL: module-level immediate assert accepted"
  exit 1
fi
grep -q "procedural contexts" err1.out

cat > bad_conc_task.sv <<'EOF'
module bad_conc_task(input logic clk, a);
  task t();
    assert property (@(posedge clk) a);
  endtask
endmodule
EOF
if nvc -a bad_conc_task.sv > err2.out 2>&1; then
  echo "FAIL: concurrent assert in task accepted"
  exit 1
fi
grep -q "always and initial" err2.out

cat > bad_def_act.sv <<'EOF'
module bad_def_act;
  int i;
  initial assume #0 (i < 0) i++;
endmodule
EOF
if nvc -a bad_def_act.sv > err3.out 2>&1; then
  echo "FAIL: non-call deferred assertion action accepted"
  exit 1
fi
grep -q "subroutine call" err3.out

cat > bad_fork_break.sv <<'EOF'
module bad_fork_break;
  initial begin
    for (int i = 0; i < 4; i++) begin
      fork
        break;
      join
    end
  end
endmodule
EOF
if nvc -a bad_fork_break.sv > err4.out 2>&1; then
  echo "FAIL: break inside fork accepted"
  exit 1
fi
grep -q "inside a loop" err4.out

cat > bad_fn_delay.sv <<'EOF'
module bad_fn_delay;
  function void f();
    #5;
  endfunction
endmodule
EOF
if nvc -a bad_fn_delay.sv > err5.out 2>&1; then
  echo "FAIL: delay in function accepted"
  exit 1
fi
grep -q "pass time" err5.out

cat > bad_ff_delay.sv <<'EOF'
module bad_ff_delay;
  logic clk, a;
  always_ff @(posedge clk)
    #1 a <= 1'b0;
endmodule
EOF
if nvc -a bad_ff_delay.sv > err6.out 2>&1; then
  echo "FAIL: blocking delay in always_ff accepted"
  exit 1
fi
grep -q "always_ff" err6.out

cat > bad_comb_task.sv <<'EOF'
module bad_comb_task;
  task t();
    #5;
  endtask
  always_comb
    t();
endmodule
EOF
if nvc -a bad_comb_task.sv > err7.out 2>&1; then
  echo "FAIL: blocking task called from always_comb accepted"
  exit 1
fi
grep -q "always_comb" err7.out

cat > bad_chk_init.sv <<'EOF'
checker bad_c;
  initial forever #1 $display("x");
endchecker
EOF
if nvc -a bad_chk_init.sv > err8.out 2>&1; then
  echo "FAIL: forever in checker initial accepted"
  exit 1
fi
grep -q "inside a checker" err8.out
