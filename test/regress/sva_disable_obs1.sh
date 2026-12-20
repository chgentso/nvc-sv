set -e

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S NVC_SVSIM_SLCLK
unset NVC_2STATE NVC_SVSIM_RTSTATS NVC_WAVE_DIRECT NVC_SVCORE_WAVE_DIRTY

nvc -a $TESTDIR/regress/sva_disable_obs1.sv

for mode in "--sv-engine=auto" "--sv-engine=islands" "--sv-engine=fast" "--sv-engine=core" "--rtl-islands=off"; do
  tag=$(echo "$mode" | tr -c 'a-z0-9' '_')
  nvc -e $mode sva_disable_obs1 > elab_${tag}.log 2>&1
  nvc -r sva_disable_obs1 > out_${tag}.txt 2>&1
  grep -q '^PASSED$' out_${tag}.txt
done
