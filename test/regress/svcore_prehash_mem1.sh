set -xe

# prehash_vert_d2 must not index r->verts with CORE_OP_MEM_RD's mem_id (v->a)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=wc -a $TESTDIR/regress/svcore_prehash_mem1.sv \
    -e --sv-engine=core svcore_prehash_mem1 -r 2>&1 | tee out
grep -q "PASSED" out
if grep -qi "fail\|failure\|fatal\|segv" out; then exit 1; fi
