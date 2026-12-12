set -xe

# A subroutine which no enclosing instance declares is an error when the
# design is elaborated

nvc --work=w -a $TESTDIR/regress/vlog_upcall2.v

if nvc --work=w -e vlog_upcall2 2> err.txt; then
  exit 1
fi

grep -q "no visible declaration for 'missing'" err.txt
