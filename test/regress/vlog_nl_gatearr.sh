set -xe

# The template of an array of gate instances is not elaborated, so it must
# not count as a kernel writer of the output vector it names: the process
# of the cell runs in svsim and the elements of the array are gates

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_SVSIM_MERGE
export NVC_RTL_ISLANDS=hier

nvc --work=wd -a $TESTDIR/regress/vlog_nl_gatearr.sv -e vlog_nl_gatearr
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/vlog_nl_gatearr.sv \
                   -e --sv-engine=fast vlog_nl_gatearr > elab.raw
grep -E '^SVSIM-DESC: WF.NL_BUF8#0 procs=9/9 ' elab.raw

nvc --work=wd -r vlog_nl_gatearr 2>&1 | grep -v '^\*\* Debug:' > d.txt
nvc --work=wf -r vlog_nl_gatearr 2>&1 | grep -v '^\*\* Debug:' > f.txt
diff -u d.txt f.txt
grep -E "^[0-9]+: q0" d.txt | diff -u $TESTDIR/regress/gold/vlog_nl_gatearr.txt -
