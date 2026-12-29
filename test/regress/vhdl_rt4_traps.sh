set -xe

src=$TESTDIR/regress/vhdl_rt4_traps.vhd

for eng in off islands core; do
  nvc --work=w_$eng --std=2008 -a $src
  for mode in 0 1 2 3 4 5 6 7 8 9 10; do
    # Core engine lowers ** via fallback if unsupported; verify all 3 engines
    # fail cleanly (non-zero, not SIGFPE/SIGSEGV)
    nvc --work=w_$eng -e --vhdl-engine=$eng -gMODE=$mode vhdl_rt4_traps
    set +e
    nvc --work=w_$eng -r vhdl_rt4_traps > out_${eng}_${mode}.txt 2>&1
    rc=$?
    set -e
    if [ "$rc" -eq 0 ] || [ "$rc" -ge 128 ]; then
      echo "FAIL eng=$eng mode=$mode rc=$rc"
      cat out_${eng}_${mode}.txt
      exit 1
    fi
  done
done
