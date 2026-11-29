# Shared by the probe_*.sh shell tests (not a test of its own).
#
# probe_modes PLUGIN TOP FILE...  analyses and elaborates FILE... in each of
# four island modes, runs TOP with the late-observer probe PLUGIN (vpi_probe,
# vhpi_probe or none; the name of the test must start with the same word) and requires the output of every mode to be the same as
# that of --rtl-islands=off:
#
#   ref      --rtl-islands=off (the reference)
#   default  islands with the default options
#   nospec   elaborated with NVC_ISLAND_SPEC=0 (no speculative 2-state islands)
#   nofast   --no-island-fast
#   svsim    elaborated with --sv-engine=fast, NVC_SVSIM_STRICT=1 (a
#            fallback of the whole design to the islands is an error);
#            only for Verilog sources, and not with NVC_RTL_ISLANDS=off or
#            module in the environment (svsim needs the hierarchical islands)
#
# The logs are ref.log, default.log, nospec.log and nofast.log, with the debug
# lines of the JIT (their sizes differ between runs) and the plug-in path
# removed.  PROBE_SEEDS="1 2 3" runs the plug-in once for each seed
# (NVC_PROBE_SEED) after one elaboration.  Set PROBE_STD (e.g. --std=2008) before the call for VHDL.

probe_modes() {
  _plugin=$1; _top=$2; shift 2
  _modes="ref default nospec nofast"
  case "$*" in
    *.vhd*) ;;   # svsim is for Verilog only
    *) _modes="$_modes svsim" ;;
  esac
  for _m in $_modes; do
    case $_m in
      ref)     _eenv="PROBE_X=1"; _earg="--rtl-islands=off"; _rarg="" ;;
      default) _eenv="PROBE_X=1 NVC_RTL_ISLANDS=hier"; _earg=""; _rarg="" ;;
      nospec)  _eenv="NVC_ISLAND_SPEC=0 NVC_RTL_ISLANDS=hier"; _earg=""; _rarg="" ;;
      nofast)  _eenv="PROBE_X=1 NVC_RTL_ISLANDS=hier"; _earg=""; _rarg="--no-island-fast" ;;
      svsim)   _eenv="NVC_SVSIM_STRICT=1 NVC_RTL_ISLANDS=hier"; _earg="--sv-engine=fast"; _rarg="" ;;
    esac
    # The probes are part of the vpi_test and vhpi_test plug-ins, which
    # select them by the test name (TEST_NAME, vpi_probe* and vhpi_probe*)
    case $_plugin in
      none)       _load="" ;;
      vpi_probe)  _load="--load=vpi_test" ;;
      vhpi_probe) _load="--load=vhpi_test" ;;
      *)          _load="--load=$_plugin" ;;
    esac
    env $_eenv nvc ${PROBE_STD:-} --work=work_$_m -a "$@"
    env $_eenv nvc ${PROBE_STD:-} --work=work_$_m -e $_earg $_top
    : >$_m.raw
    for _seed in ${PROBE_SEEDS:-none}; do
      # One run per seed of the plug-in (PROBE_SEEDS="1 2 3"), else one run
      echo "=== seed $_seed" >>$_m.raw
      if [ "$_seed" = none ]; then _senv="PROBE_X=1"; else _senv="NVC_PROBE_SEED=$_seed"; fi
      env $_eenv $_senv nvc ${PROBE_STD:-} --work=work_$_m -r $_rarg $_load \
        $_top >>$_m.raw 2>&1
    done
    grep -v -e '^\*\* Debug:' -e 'loading plugin' $_m.raw >$_m.log
  done
  # Every mode is compared (in the condition of probe_modes_xfail set -e
  # does not stop at the first difference)
  _rc=0
  for _m in $_modes; do
    [ $_m = ref ] || diff -u ref.log $_m.log || _rc=1
  done
  return $_rc
}

# probe_modes_xfail NOTE PLUGIN TOP FILE...  is probe_modes for a known
# difference: the test passes while at least one island mode still differs
# from --rtl-islands=off and fails when all four agree, so whoever fixes the
# bug sees it and turns the test into a plain probe_modes test.  NOTE says
# what differs.  With NVC_RTL_ISLANDS=off in the environment (a gate mode that
# runs the suite without islands) there is nothing to differ and the test
# passes.
probe_modes_xfail() {
  _note=$1; shift
  case ${NVC_RTL_ISLANDS:-hier} in
    off|0)
      # Islands are off for the whole run (a gate mode): nothing differs
      echo "islands are off: no difference to pin ($_note)"
      return 0 ;;
  esac
  if (probe_modes "$@" >xfail.diff 2>&1); then
    echo "now identical in every mode: $_note" >&2
    echo "use probe_modes instead of probe_modes_xfail in this test" >&2
    return 1
  fi
  echo "known difference: $_note"
  grep -E "^[-+](P |\*\* Note)" xfail.diff | head -20
  grep -q -E "^[-+](P |\*\* Note)" xfail.diff
}
