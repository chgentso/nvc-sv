set -x

# IEEE 1800-2017 9.4.1, 9.4.2, 9.4.3, 10.4.2, 13.4.3, 18.16, 18.17:
# - delay control expressions must have numeric type
# - wait conditions must be convertible to boolean
# - non-blocking assignments cannot target elements of dynamic arrays/queues
# - assignment expressions are disallowed inside event controls
# - randcase and randsequence are disallowed in constant functions

cat > ok_timing.sv <<'EOF'
module ok_timing;
  int fb[2][2];
  logic clk = 0;
  bit ready = 0;

  initial begin
    #2;
    #(1.5);
    fb[0][1] <= 42;
    ready = 1;
    wait (ready) begin
      clk = 1;
    end
    #1;
    if (fb[0][1] !== 42)
      $fatal(1, "fb mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_timing.sv
nvc -e ok_timing
nvc -r ok_timing

cat > bad_delay_arr.sv <<'EOF'
module bad_delay_arr;
  logic a[2];
  initial #a $display("bad");
endmodule
EOF
if nvc -a bad_delay_arr.sv > err1.out 2>&1; then
  echo "FAIL: unpacked array delay accepted"
  exit 1
fi
grep -q "numeric type" err1.out

cat > bad_wait_arr.sv <<'EOF'
module bad_wait_arr;
  int a[2];
  initial wait (a) $display("bad");
endmodule
EOF
if nvc -a bad_wait_arr.sv > err2.out 2>&1; then
  echo "FAIL: unpacked array wait condition accepted"
  exit 1
fi
grep -q "boolean predicate" err2.out

cat > bad_nba_dyn.sv <<'EOF'
module bad_nba_dyn;
  int d[];
  int q[$];
  initial begin
    d[0] <= 1;
    q[0] <= 2;
  end
endmodule
EOF
if nvc -a bad_nba_dyn.sv > err3.out 2>&1; then
  echo "FAIL: NBA to dynamic array element accepted"
  exit 1
fi
grep -q "dynamically sized array" err3.out

cat > bad_event_assign.sv <<'EOF'
module bad_event_assign;
  int x, y;
  always @((x = y)) ;
endmodule
EOF
if nvc -a bad_event_assign.sv > err4.out 2>&1; then
  echo "FAIL: assignment in event control accepted"
  exit 1
fi
grep -q "event control" err4.out

cat > bad_const_rand.sv <<'EOF'
module bad_const_rand;
  function automatic int f_rc();
    int r;
    randcase
      1: r = 1;
    endcase
    return r;
  endfunction
  localparam int P = f_rc();
endmodule
EOF
if nvc -a bad_const_rand.sv > err5.out 2>&1; then
  echo "FAIL: randcase in constant function accepted"
  exit 1
fi
grep -q "constant" err5.out

cat > bad_const_randseq.sv <<'EOF'
module bad_const_randseq;
  function automatic int f_rs();
    randsequence (top)
      top: leaf;
      leaf: {};
    endsequence
    return 1;
  endfunction
  localparam int P = f_rs();
endmodule
EOF
if nvc -a bad_const_randseq.sv > err6.out 2>&1; then
  echo "FAIL: randsequence in constant function accepted"
  exit 1
fi
grep -q "constant" err6.out
