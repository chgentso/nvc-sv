set -xe

# Cone extraction and module descriptors of --sv-engine=fast: the dump of
# NVC_SVSIM_STATS=2 is compared with a golden file, and the simulation
# output is the same as with the default engine (the cones do not run yet)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_SVSIM_MERGE
export NVC_RTL_ISLANDS=hier

nvc --work=wd -a $TESTDIR/regress/svsim_desc1.sv -e svsim_desc1
NVC_SVSIM_STATS=2 nvc --work=wf -a $TESTDIR/regress/svsim_desc1.sv \
                   -e --sv-engine=fast svsim_desc1 > elab.raw
grep -E '^(SVSIM|  )' elab.raw > elab.txt
diff -u $TESTDIR/regress/gold/svsim_desc1.txt elab.txt

# Without merging every statement is its own cone
NVC_SVSIM_STATS=1 NVC_SVSIM_MERGE=0 nvc --work=wm \
  -a $TESTDIR/regress/svsim_desc1.sv -e --sv-engine=fast svsim_desc1 > nm.raw
grep -q '^SVSIM-DESC: WM.D_CHAIN#0 procs=3/3 cones=3 .* merged=0)' nm.raw
grep -q '^SVSIM-DESC: WF.D_CHAIN#0 procs=3/3 cones=1 .* merged=2)' elab.txt

# Debug builds report code sizes, which differ between libraries
nvc --work=wd -r svsim_desc1 2>&1 | grep -v '^\*\* Debug:' > d.txt
nvc --work=wf -r svsim_desc1 2>&1 | grep -v '^\*\* Debug:' > f.txt
diff -u d.txt f.txt
grep -q '^y1=' d.txt
