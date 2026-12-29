set -xe

# Regression tests for R24-1, R24-2, R24-4, R24-7:
# - R24-1: `undefineall inside an expanding macro must retire, not UAF-free
# - R24-2: unterminated block comment in `define must diagnose and exit cleanly
# - R24-4: `include must close file descriptors after mapping
# - R24-7: `include of a directory must emit a clean error without fatal/mmap

# --- R24-1: `undefineall inside an expanding macro ---
cat > uaf.sv <<'SVEOF'
`define PAYLOAD 32'h12345678
`define A `undefineall `define X 32'hCAFEBABE
`define OUTER `A
module r24_1_top;
  `OUTER
  localparam logic [31:0] V = `X;
`ifdef A
  initial $fatal(1, "A should be undefined after undefineall");
`endif
`ifdef OUTER
  initial $fatal(1, "OUTER should be undefined after undefineall");
`endif
`ifdef PAYLOAD
  initial $fatal(1, "PAYLOAD should be undefined after undefineall");
`endif
  initial begin
    if (V !== 32'hCAFEBABE) $fatal(1, "unexpected V=%h", V);
    $display("R24_1_OK");
  end
endmodule
SVEOF

nvc --preprocess uaf.sv > uaf.pp 2> uaf.err
grep -q "32'hCAFEBABE" uaf.pp
nvc -a uaf.sv -e r24_1_top -r > uaf.out 2>&1
grep -q "R24_1_OK" uaf.out

# Long macro body with `undefineall (original heap-reuse UAF repro)
python3 - <<'PYEOF'
long_val = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" * 20
with open("uaf_long.sv", "w") as f:
    f.write("`define A `undefineall `define X \"" + long_val + "\"\n")
    f.write("module uaf_long;\n  `A\n  initial $display(\"%s\", `X);\nendmodule\n")
PYEOF

nvc --preprocess uaf_long.sv > uaf_long.pp 2> uaf_long.err
grep -q "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" uaf_long.pp
nvc -a uaf_long.sv -e uaf_long -r > uaf_long.out 2>&1
grep -q "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" uaf_long.out

# --- R24-2: unterminated block comment in `define ---
printf '`define M /* unclosed' > hang1.sv
rc=0
timeout 10 nvc --preprocess hang1.sv > /dev/null 2> hang1.err || rc=$?
test "$rc" -ne 0
test "$rc" -ne 124
test "$rc" -lt 128
grep -qi "unterminated block comment" hang1.err
lines=$(wc -l < hang1.err)
test "$lines" -lt 20

printf '`define M /*' > hang2.sv
rc=0
timeout 10 nvc --preprocess hang2.sv > /dev/null 2> hang2.err || rc=$?
test "$rc" -ne 0
test "$rc" -ne 124
test "$rc" -lt 128
grep -qi "unterminated block comment" hang2.err
lines=$(wc -l < hang2.err)
test "$lines" -lt 20

# --- R24-4: repeated `include must not leak file descriptors ---
printf 'localparam int H_DUMMY_%0d = 1;\n' 0 > h_inc.sv
python3 - <<'PYEOF'
with open("h_inc.sv", "w") as f:
    f.write("// empty include\n")
with open("many_inc.sv", "w") as f:
    for _ in range(400):
        f.write('`include "h_inc.sv"\n')
    f.write("module many_inc;\n  initial $display(\"R24_4_OK\");\nendmodule\n")
PYEOF

(ulimit -n 128; nvc --preprocess many_inc.sv > /dev/null 2> many_inc.err)
(ulimit -n 128; nvc -a many_inc.sv -e many_inc -r > many_inc.out 2>&1)
grep -q "R24_4_OK" many_inc.out

# --- R24-7: `include of a directory must fail cleanly without Fatal/mmap ---
cat > dirinc.sv <<'SVEOF'
`include "."
module dirinc;
endmodule
SVEOF

rc=0
nvc --preprocess dirinc.sv > dirinc.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -lt 128
! grep -q "Fatal:" dirinc.out
! grep -q "mmap failed" dirinc.out
grep -qi "is a directory" dirinc.out

# --- /dev/null (and symlink to /dev/null) accepted as empty 0-byte input ---
cat > nullinc.sv <<'SVEOF'
`include "/dev/null"
module nullinc;
  initial $display("DEV_NULL_OK");
endmodule
SVEOF

nvc --preprocess nullinc.sv > nullinc.pp 2> nullinc.err
nvc -a nullinc.sv -e nullinc -r > nullinc.out 2>&1
grep -q "DEV_NULL_OK" nullinc.out

ln -sf /dev/null null_link.svh
cat > nulllink.sv <<'SVEOF'
`include "null_link.svh"
module nulllink;
  initial $display("DEV_NULL_LINK_OK");
endmodule
SVEOF

nvc -a nulllink.sv -e nulllink -r > nulllink.out 2>&1
grep -q "DEV_NULL_LINK_OK" nulllink.out

# Direct /dev/null input succeeds cleanly
nvc --preprocess /dev/null > devnull.pp 2> devnull.err
nvc -a /dev/null > devnull_a.out 2>&1

# Non-null char devices like /dev/zero remain rejected cleanly (no hang/crash)
cat > zeroinc.sv <<'SVEOF'
`include "/dev/zero"
module zeroinc;
endmodule
SVEOF

rc=0
timeout 10 nvc --preprocess zeroinc.sv > zeroinc.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -ne 124
test "$rc" -lt 128
! grep -q "Fatal:" zeroinc.out
! grep -q "mmap failed" zeroinc.out
grep -qi "not a regular file" zeroinc.out

rc=0
timeout 10 nvc --preprocess /dev/zero > zerofile.out 2>&1 || rc=$?
test "$rc" -ne 0
test "$rc" -ne 124
test "$rc" -lt 128
grep -qi "not a regular file" zerofile.out
