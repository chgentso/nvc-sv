set -xe

# Compile threshold of one call and synchronous code generation: the
# recursive function is native before the interpreter depth guard fires
export NVC_JIT_ASYNC=0
export NVC_JIT_THRESHOLD=1

nvc --std=2008 -a $TESTDIR/regress/eval_recurse1.vhd
nvc --std=2008 -e eval_recurse1
