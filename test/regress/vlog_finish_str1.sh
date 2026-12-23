set -xe

# String argument to $finish (e.g. $finish("DONE")) exits cleanly with status 0
# instead of interpreting ASCII bytes as an exit code, while numeric $finish(1)
# preserves existing non-zero exit status behavior.

cat > t_str_lit.sv <<'EOF'
module t_str_lit;
  initial $finish("DONE");
endmodule
EOF

cat > t_str_var.sv <<'EOF'
module t_str_var;
  string msg = "ALL_OK";
  initial $finish(msg);
endmodule
EOF

cat > t_int1.sv <<'EOF'
module t_int1;
  initial $finish(1);
endmodule
EOF

nvc --work=w1 -a t_str_lit.sv -e t_str_lit -r t_str_lit 2>&1 | grep -q '\$finish called: DONE'
nvc --work=w2 -a t_str_var.sv -e t_str_var -r t_str_var 2>&1 | grep -q '\$finish called: ALL_OK'

set +e
nvc --work=w3 -a t_int1.sv -e t_int1 -r t_int1 >/dev/null 2>&1
rc=$?
set -e
[ "$rc" -eq 1 ]
