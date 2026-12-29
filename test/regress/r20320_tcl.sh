set -xe

# Regression test for Tcl shell argument bounds in `find` and closed-stdout
# handling in `echo` and `copyright`.

cat > e.vhd <<'EOF'
entity e is end entity;
architecture a of e is
  signal s1, s2, s3 : bit := '0';
begin
end architecture;
EOF

nvc -a e.vhd -e e

# 1. Caught checks for `find` missing/extra arguments (including stale objv slot)
cat > test_find_caught.tcl <<'EOF'
proc expect_syntax {cmd} {
    set rc [catch {uplevel 1 $cmd} err]
    if {$rc != 1} {
        error "expected error for {$cmd}, got rc=$rc err=$err"
    }
    if {![string match "*syntax error*help find*" $err]} {
        error "unexpected error for {$cmd}: $err"
    }
}

eval {examine /s1 /s2 /s3}
expect_syntax {find signals -r}
expect_syntax {find -signals}
expect_syntax {find signals}
expect_syntax {find signals -recursive}
expect_syntax {find regions -r}
expect_syntax {find regions -recursive}
expect_syntax {find signals -r -r}
expect_syntax {find signals /s1 extra}
expect_syntax {find signals -r /s1 extra}

set sigs [find signals -r /s*]
if {[llength $sigs] != 3} {
    error "expected 3 signals, got {$sigs}"
}
set regs [find regions /]
if {$regs ne "/"} {
    error "expected {/}, got {$regs}"
}
EOF

nvc --do e test_find_caught.tcl

# 2. Uncaught `find signals -r` after 4-word command must exit 1, not crash
cat > test_find_uncaught.tcl <<'EOF'
eval {examine /s1 /s2 /s3}
eval {find signals -r}
EOF

rc=0
nvc --do e test_find_uncaught.tcl > find_uncaught.out 2>&1 || rc=$?
test "$rc" -eq 1
grep -q "syntax error, enter help find for usage" find_uncaught.out

# 3. Interactive mode `find signals -r` after 4-word command must not crash
printf 'examine /s1 /s2 /s3\nfind signals -r\n' | nvc -i e > find_i.out 2>&1
grep -q "syntax error, enter help find for usage" find_i.out

# 4. Caught `echo` and `copyright` after `close stdout`
cat > test_closed_caught.tcl <<'EOF'
close stdout
foreach cmd {{echo hi} {echo} {copyright}} {
    set rc [catch $cmd err]
    if {$rc != 1} {
        error "expected error for {$cmd} after close stdout, got rc=$rc err=$err"
    }
    if {$err ne {can not find channel named "stdout"}} {
        error "unexpected error for {$cmd}: $err"
    }
}
EOF

nvc --do e test_closed_caught.tcl

# 5. Uncaught `echo` after `close stdout` must exit 1 cleanly, not crash
cat > test_echo_closed.tcl <<'EOF'
close stdout
echo hi
EOF

rc=0
nvc --do e test_echo_closed.tcl > echo_closed.out 2>&1 || rc=$?
test "$rc" -eq 1
grep -q 'can not find channel named "stdout"' echo_closed.out

# 6. Uncaught `copyright` after `close stdout` must exit 1 cleanly, not crash
cat > test_copy_closed.tcl <<'EOF'
close stdout
copyright
EOF

rc=0
nvc --do e test_copy_closed.tcl > copy_closed.out 2>&1 || rc=$?
test "$rc" -eq 1
grep -q 'can not find channel named "stdout"' copy_closed.out

# 7. Interactive mode `close stdout` + `echo` / `copyright` must not crash
printf 'close stdout\necho hi\ncopyright\n' | nvc -i e > closed_i.out 2>&1
grep -q 'can not find channel named "stdout"' closed_i.out
