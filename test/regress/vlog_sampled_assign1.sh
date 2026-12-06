set -xe

# $sampled in a continuous assignment (vlog_sampled_assign1.sv) gives the
# same result in every engine, including separate -a / -e / -r invocations

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_UNMARKED

nvc --work=wd -a $TESTDIR/regress/vlog_sampled_assign1.sv
nvc --work=wd -e vlog_sampled_assign1
nvc --work=wd -r vlog_sampled_assign1 2>&1 | tee d.txt
grep -q '^PASSED' d.txt

nvc --work=woff -a $TESTDIR/regress/vlog_sampled_assign1.sv
nvc --work=woff -e --rtl-islands=off vlog_sampled_assign1
nvc --work=woff -r vlog_sampled_assign1 2>&1 | tee off.txt
grep -q '^PASSED' off.txt

nvc --work=wf -a $TESTDIR/regress/vlog_sampled_assign1.sv
nvc --work=wf -e --sv-engine=fast vlog_sampled_assign1
nvc --work=wf -r vlog_sampled_assign1 2>&1 | tee f.txt
grep -q '^PASSED' f.txt
