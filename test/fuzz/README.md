# hdlfuzz: differential fuzzer for nvc

`hdlfuzz` generates random but legal VHDL designs with their own testbench,
simulates each one in several nvc configurations (and optionally GHDL), and
buckets every difference by a stable signature. Its main purpose is to keep the
RTL island optimisations exact: every island mode must give the same reports
and waveforms as `--rtl-islands=off`.

Python 3, standard library only. Nothing here is built by `make`; run it from
this directory (`test/fuzz`).

```
python3 -m hdlfuzz gen      --cases 0..9 --out /tmp/cases      # generate case directories
python3 -m hdlfuzz check    /tmp/cases/c*/case.json            # legality check of the IR
python3 -m hdlfuzz emit     case.json --out dir                # re-print sources from the IR
python3 -m hdlfuzz run      --build <nvc build dir> --work /tmp/w CASEDIR...
python3 -m hdlfuzz campaign --build <nvc build dir> --seeds 0..4999 --tier V1 \
                            --workers 2 --out /tmp/camp
python3 -m hdlfuzz buckets  /tmp/camp                          # bucket summary
python3 -m unittest discover -s tests -t .                     # unit tests (no simulator needed)
```

## Cases

A case is a directory with `case.json` (`format`, `run`, `ir`), `dut.vhd` and
`tb.vhd`; the top entity is `fz_tb`, the design instance `dut`. See
[FORMAT.md](FORMAT.md). The same seed always gives the same bytes. Hand-written
cases in the same layout live in `cases/`.

Tier V1 (`hdlfuzz/gen.py`): concurrent and selected assignments, combinational
processes (`process (all)` or full lists), flip-flop processes (both edges,
sync reset either polarity or none), `std_logic`, `unsigned`, `signed`,
`std_logic_vector` of 1 to 130 bits, `numeric_std` arithmetic, shifts,
reductions, slices, concatenation, hierarchy up to three levels, seven
profiles. Inputs change at the falling edge, in the clock-edge delta or one to
three deltas after it, so delta-timing bugs are exercised. Observers: per-signal
monitors (`FZ M`), a per-cycle sampler (`FZ S`), a final dump (`FZ F`), the end
marker (`FZ END`) and an optional VCD.

## Configurations (`--configs`, default all)

| name | what |
|---|---|
| `ref` | `--rtl-islands=off` (the reference) |
| `default` | islands with the default options (speculative 2-state islands on, promotion after 2^17 ticks) |
| `nospec` | elaborated with `NVC_ISLAND_SPEC=0` (no speculative 2-state islands) |
| `nofast` | `--no-island-fast` |
| `spec` | elaborated with `NVC_ISLAND_SPEC=1` (speculative 2-state islands), run with `NVC_ISLAND_SPEC_START=0` (promotion from the start) |
| `specA` | `spec` plus `NVC_ISLAND_SPEC_FORCE=A` (all eligible islands in 2-state from t=0) |
| `ghdl` | GHDL, when `--ghdl` points at a binary (`auto` searches `PATH`) |
| `pref`, `pdefault`, `pnospec`, `pnofast` | the `probe` group, see "Late-observer probe" |

A configuration whose option the build does not know is skipped with a note.
`--nvc-run-arg` adds arguments to every nvc run step (for triage, e.g.
`--ieee-warnings=off`); `--report-stable` tells the comparison that the build
orders reports itself (`--report-order=stable`, the default in nvc-sv), so
reports inside one delta are not sorted before comparing.

## Late-observer probe

A wave dump or a VPI/VHPI client attached from the start makes every signal it
sees published, so date-stripped VCD equality cannot test what an island does
for a signal that nobody observes (lazy publishing, pruned outputs, direct
wires) or for an observer that attaches in the middle of the run. The `probe`
configuration group (`--configs probe`, or `pref,pdefault,pnospec,pnofast`)
loads the late-observer probe, which lives in the test plug-ins of the build
(`test/vpi/vpi_probe.c` in `lib/vpi_test.so` for SystemVerilog,
`test/vhpi/vhpi_probe.c` in `lib/vhpi_test.so` for VHDL; the build needs
`make lib/vpi_test.so lib/vhpi_test.so`, the configurations are skipped
otherwise). At times taken from a per-case seed (a hash of the case name, so
a case always sees the same actions) the probe reads the value of nets,
registers and memory words, registers and removes value-change callbacks
(one signal, or the whole design as a waveform viewer does) and logs what it
sees. The same case runs with `--rtl-islands=off` (`pref`), with the default
islands (`pdefault`), with `NVC_ISLAND_SPEC=0` (`pnospec`) and with
`--no-island-fast` (`pnofast`), without a waveform, and the logs must be
equal: a difference is a read of a value an island did not keep current, an
observer attached without the current value, or an event reported in another
time step. Callbacks of one time step are logged sorted (the order in which
callbacks of different signals run inside a time step is not compared; set
`HDLFUZZ_PROBE_STRICT=1` to log the delta cycles and keep the order, which
also shows callbacks that run one delta cycle off).

| variable | meaning |
|---|---|
| `HDLFUZZ_PROBE_COUNT` | number of actions per case (default 40) |
| `HDLFUZZ_PROBE_DRIVE=1` | the probe also puts, forces and releases random values (default: it only observes; puts and forces on islands are known to differ, see the `vhpi_probe_put1`, `vpi_probe_force2` and `vpi_probe_release2` regression tests) |
| `HDLFUZZ_PROBE_STRICT=1` | log delta cycles, keep callback order |

The probe has its own regression tests (`vpi_probe_*`, `vhpi_probe_*` in
`test/regress`): each runs a small design in the four modes and compares the
logs, scripts are written as `NVC_PROBE_SCRIPT="time:kind:signal[:value];..."`
(the header of the source files lists the actions). Tests that call `probe_modes_xfail`
(`test/regress/probe_common.sh`) pin a known island difference and start
failing when it is fixed. `NVC_ISLAND_LAZY_POISON=1`
(island.c) overwrites the kernel copy of every unpublished island signal, so a
read that bypasses the sync hooks fails loudly: run the probe configurations
and the regression suite with it set.

## Comparison levels

- L0: outcome class (ok, failure, crash, timeout, unsupported, reject,
  deltalimit, incomplete).
- L1: reports parsed to (severity, time, delta, text), and the VCD as a
  canonical hash with a first-difference search; IEEE package warnings are a
  separate comparison (`l1-ieee/...`).
- L2: nvc reports against GHDL as a multiset per time, without deltas.
- L3: nvc VCD against GHDL VCD on common names, nine values reduced to four,
  last value per time.

Every normalisation is a named rule recorded with the difference.

## Signatures and buckets

`<level>-<what>/<cfg>-vs-<ref>/<kind>/<shape>`, lower case, with no numbers,
names or paths (monitor values are masked), so one bug gives one bucket. The
island configurations (`default`, `nospec`, `nofast`, `spec`, `specA`) share one bucket
(`islands-vs-ref`) and keep per-configuration counts. A differing case is rerun
once and kept only if the difference reproduces; a bucket keeps its five
smallest cases on disk. Results: `<out>/cases.jsonl`, `<out>/buckets.json`,
`<out>/fail/<bucket>/<case>`.

## Campaigns and resources

- A campaign refuses more than 20 cases unless `HDLFUZZ_ALLOW_CAMPAIGN=1` is set.
- `HDLFUZZ_SLOT_SH=<script>` runs every worker through a slot script (a lock
  that limits concurrent heavy jobs and applies a memory cap); without it,
  workers use `systemd-run --user --scope -p MemoryMax=<cap>`.
- Every tool call has a timeout (`--timeout`, default 60 s) in its own process
  group, with core dumps off; JIT cache, `TMPDIR` and `XDG_CACHE_HOME` are
  private per worker and per binary.
- Throughput: about 6,700 cases per hour with two workers (six configurations
  each, cases of under a second).
- `--dry-run` prints the worker commands.

## Triage

1. `python3 -m hdlfuzz buckets <out>` lists buckets with counts and classes.
2. Rerun one case: `python3 -m hdlfuzz run --build <build> --work /tmp/t <out>/fail/<bucket>/<case>`.
3. Class A: a real bug (islands differ from `ref`, or nvc differs from GHDL
   where the LRM is clear). Class B: an order the LRM leaves open (needs a
   named normalisation rule). Class C: a generator or harness bug.
4. Reduce the case by hand (the reducer is planned) and add it as a regression
   test under `test/regress`; name the test after the root cause.

## Recall check

A build from before the VHDL island delta-timing fix (`c22a0917`) shows the
comb-chain delta collapse in 16 of the first 500 V1 seeds (signature
`l1-report/.../delta-shift/note:fz m #`, first at seed 181). Rerunning this on a
pre-fix build is the quick check that the fuzzer still finds that class.

## Status and plan

First campaign (5,000 V1 seeds): zero differences against GHDL; found the
island slice-wake, a GVN crash, a missing evaluation, extra metavalue warnings
from islands, report-order differences, and two speculative 2-state value bugs
(`resize(signed, 1)`, a wide signed multiply). After those fixes, 1,000 seeds
are exact in `default` and `nofast`; the remaining differences are in `spec` /
`specA` only. Planned next: the reducer (C4/C5), tier V2 (RAMs, generate,
functions, records, resets) and an SV tier, more configurations (threads, JIT
vs interpreter, `-O0`) and a fixed-seed smoke run for the light gate.
