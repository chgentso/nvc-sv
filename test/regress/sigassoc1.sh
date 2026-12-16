set -xe

! nvc -a $TESTDIR/regress/sigassoc1.vhd 2>err
grep -q "sorry, individual association of several elements of signal parameter O is not yet supported" err
