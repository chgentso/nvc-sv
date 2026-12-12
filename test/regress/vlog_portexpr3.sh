set -xe

# Aliasing two ports of a module is not supported yet: a clean message

nvc --work=w -a $TESTDIR/regress/vlog_portexpr3.v

if nvc --work=w -e vlog_portexpr3 2> err.txt; then
  exit 1
fi

grep -q "sorry, aliasing two ports together is not supported" err.txt
