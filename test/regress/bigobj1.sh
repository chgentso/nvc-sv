set -xe

nvc --std=2019 -a $TESTDIR/regress/bigobj1.vhd

check() {
  ! nvc --std=2019 -e $1 -r 2>err
  cat err
  grep -q "$2" err
}

check bigobj1_var "sorry, variable MEM has a size of 4294967296 bytes (134217728 elements of 32 bytes) which is larger than the maximum supported object size of 2147483647 bytes"
grep -q "OSVVM MemoryPkg" err
check bigobj1_int "sorry, variable MEM has a size of 2147483648 bytes (268435456 elements of 8 bytes)"
check bigobj1_pt "sorry, variable MEM has a size of 4294967296 bytes"
check bigobj1_proc "sorry, variable MEM has a size of 4294967296 bytes"
check bigobj1_const "sorry, constant C has a size of 4294967296 bytes"
check bigobj1_rec "sorry, variable R has a size of 3221225488 bytes"
check bigobj1_sig "signal MEM has 4294967296 sub-elements"
grep -q "a variable in a process or a protected type" err
check bigobj1_new "attempting to allocate 4294967336 byte object"
grep -q "OSVVM MemoryPkg" err
check bigobj1_heap "out of memory attempting to allocate 10737418"
grep -qE "for example -H (2[1-9][0-9][0-9]|[3-9][0-9][0-9][0-9])m" err
