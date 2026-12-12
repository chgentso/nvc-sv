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
python3 -m hdlfuzz gen --tier S1 --cases 0..9 --out /tmp/svcases  # SystemVerilog cases
python3 -m hdlfuzz gen --tier S1R --cases 0..9 --out /tmp/svr      # SV, reduced visibility
python3 -m hdlfuzz gen --tier S1W --cases 0..9 --out /tmp/svw      # SV, whole-design optimisation targets
python3 -m hdlfuzz gen --tier S1N --cases 0..9 --out /tmp/svn      # SV, netlists of small leaf cells
python3 -m hdlfuzz gen --tier S1T --cases 0..9 --out /tmp/svt      # SV, clocks an always_comb drives at time zero
python3 -m hdlfuzz gen --tier M1 --cases 0..9 --out /tmp/mx       # mixed VHDL + Verilog designs
python3 -m hdlfuzz run --build <dir> --baseline <ref build> --work W CASEDIR...  # also compare with a reference build
python3 -m hdlfuzz probe   CASE --build <dir> --work W --a ref --b icarus  # SV triage
python3 -m hdlfuzz reduce  CASE --build <dir> --work W --a ref --b default --out DIR
```

## Cases

A case is a directory with `case.json` (`format`, `run`, `ir`), `dut.vhd` and
`tb.vhd` (tier V1) or `dut.sv` and `tb.sv` (tier S1); the top entity is `fz_tb`, the design instance `dut`. See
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

Tier S1T (`--tier S1T`, profile `t0c` of `hdlfuzz/gen_sv.py`): the S1 designs
with, in every module, one or two clock nets that an `always_comb` block
drives with a constant and counters clocked by them on either edge.  The
only event on such a net is the change from x when the block runs once at
time zero, after the other processes have started (IEEE 1800-2017 9.2.2.2),
so the counters, the monitors and the outputs show whether an engine sees
that event (a rising edge for x -> 1, a falling edge for x -> 0, none for
the other edge).  Run it with `ot-work/tools/fuzz-run.sh <build> <out> S1T N
test/fuzz`; the `gate` tool runs only S1 and S1W.

Tier S1N (`hdlfuzz/gen_nl.py`, `--tier S1N`): netlists of small leaf cells
written in the generator in the shape of post-synthesis primitives (table
lookups on an INIT copy with X pessimism, one with a mux function that sets
its result by name; flip-flops with a delayed output held by a procedural
assign while a global reset, read by hierarchical reference, is active; a
carry cell; delay buffers with one and with rise/fall delays; a RAM with
delayed writes), connected at random with the observers of tier S1.  The
delays and the reset release are placed so that the designs stay race free.
Tier S1P (`--tier S1P`) is S1N with module path delays (`specify` paths: parallel,
full, state dependent with `ifnone`, edge sensitive) on most table cells and
some flip-flops, reading and driving any net; S1Q is the same with the paths
only on nets that change once per time step.  Some of the cells have a two-bit output
connected to a concatenation of two nets.  Run them with
`ot-work/tools/fuzz-run.sh <build> <out> S1P N test/fuzz`.

M1 shapes (S1N, S1P, S1Q; not the SDF tiers; a separate random stream, so the
other shapes of a seed do not move): clocks derived in a cell (`fz_clkd`: xor
with a parameter, buffer, inverter, `not`/`buf` primitives, also one derived
from another derived clock), two flip-flops on one derived clock
(`polarized_clk = c ^ neg_clk` in `fz_dfx`, buffer/inverter/primitive in
`fz_dfy`, whose second flip-flop may be on the other edge), plain flip-flops
of other cells on a derived clock, and logic cells made only of net
declaration assignments (`fz_lcx`: `wire x = (a === 1'bz) ? 1'b0 : a;`,
a mux chain, a carry).  All clock derivation is zero delay and every
flip-flop output is delayed, so the designs stay race free.

M3 shapes (S1P and S1Q only; their own random stream): path cells with delays of
50, 100 or 150 ps only (frequent coincidences): an unbalanced mux tree of
net declaration assignments with pull normalisation (`fz_lutu`), a single
assign (`fz_luta`), a single `always @*` (`fz_lutal`), a combinational UDP
(`fz_udpm`), a reconvergent gate cone whose inputs reach the output through
paths of different depth (`fz_recon`, a glitch at the output), paths from only
two of the three inputs (`fz_lutps`), constant inputs (events at time zero),
and flip-flops clocked by a gated clock through a cell with paths
(`fz_clkand`, the enable from a falling-edge flip-flop so the gated clock does
not glitch).  Near-simultaneous sources (S1P, S1Q, S1D, S1E): two flip-flops of
clk on one data net with delays 50 to 150 ps apart feed a path cell.

Tiers S1D, S1E and S1C (`hdlfuzz/gen_sdf.py`) annotate such a netlist with an
SDF file, see FORMAT.md "SDF cases": the case directory also holds the SDF
file, the baked design (the SDF values written into the cells) and the
expected annotation records.  Run them with `FUZZ_SDF_MODE=baked
ot-work/tools/fuzz-run.sh <build> <out> S1D N test/fuzz` (baked design in three
engines and the records check) or without it (the annotated design against
the baked one and the engines; needs the runtime to apply SDF values).

Tier S1 (`hdlfuzz/gen_sv.py`, `--tier S1`; `S1R` and `S1W` in "Reduced visibility and whole-design optimisation"): SystemVerilog RTL. `assign`,
`always_comb`, `always @*`, `always_ff` / `always` flip-flops on both edges
with sync or async reset, blocking and non-blocking assignments, if, case,
casez (unique, unique0, priority), logic and bit vectors of 1 to 130 bits,
signed and unsigned, `* / %` (x on division by zero), shifts, reductions,
concatenation, replication, constant, dynamic and indexed part selects (in
and out of range), `?:` with x conditions, casts, packed structs, memories
with read and write ports, generate for / if, three levels of hierarchy, a
second clock, a gated and a divided clock, x/z on inputs; nine profiles
and two observer profiles (`full`: monitors in every module, VCD, internal
final dump; `sparse`: sampled and final outputs only).  The designs are
race free by construction (a time grid per event kind, FORMAT.md "SV
timing"), so every difference between simulators is either a bug or one
of the named class B rules below.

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
| `stress` | `NVC_ISLAND_SPEC_STRESS=2` (promotion check every delta, deopt of every Mode A island each 2 deltas), from the start |
| `icarus` | Icarus Verilog (`iverilog -g2012`), SV cases; `--icarus auto` searches `PATH`, then `$OSS_CAD_SUITE/bin` |
| `verilator` | Verilator `--binary --timing`, clean SV cases only, 1 in `--verilator-every` (default 3) by seed |
| `svsim`, `svsim_arm0`, `svsim_2s0`, `svsim_2s1` | the SV engine (`--sv-engine=fast`, with `NVC_SVSIM_ARM=0` / `NVC_SVSIM_2S=0` / `NVC_SVSIM_2S=1`, the 2-state cone variants that are off by default); skipped while the build lacks the option; see "svsim configurations" |
| `ref2s`, `default2s`, `svsim2s` | `--2state=all` (the whole design 2-state) with `--rtl-islands=off`, the islands and the SV engine; compare against `ref2s` (`HDLFUZZ_REF=ref2s`) |
| `isl2s`, `svsimisl2s`, `refisl2s` | `--2state` (the RTL nets 2-state) with the islands, the SV engine and `--rtl-islands=off`; compare against `refisl2s` or `isl2s` (`HDLFUZZ_REF`) |
| `ref2sn`, `default2sn`, `svsim2sn` | as `ref2s`, `default2s`, `svsim2s` with `--no-2state-time0` (the `2s` configurations run level-sensitive always blocks once at time zero, the default); compare against `ref2sn` (`HDLFUZZ_REF=ref2sn`) |

Default list: VHDL `ref default nospec nofast spec specA ghdl`; SV `ref
default nospec nofast specA stress icarus verilator`.  A configuration is a
named entry in `run.CONFIGS` (elaboration and run arguments and
environment, capabilities it needs), so new ones need no generator change.
| `pref`, `pdefault`, `pnospec`, `pnofast` | the `probe` group, see "Late-observer probe" |
| `acc_auto`, `acc_full`, `acc_file`, `svsim_auto`, `svsim_full`, `svsim_file` | the `vis` group, see "Reduced visibility" |
| `paref`, `padefault`, `paauto`, `pafull`, `pafile` | the `pvis` group (late requests by name), see "Reduced visibility" |

A configuration whose option the build does not know is skipped with a note.
`--nvc-run-arg` adds arguments to every nvc run step (for triage, e.g.
`--ieee-warnings=off`); `--report-stable` tells the comparison that the build
orders reports itself (`--report-order=stable`, the default in nvc-sv), so
reports inside one delta are not sorted before comparing.

## svsim configurations

A configuration with `--sv-engine=fast` (`Config.svsim`) runs the SV engine
only if nothing makes the whole design fall back to the RTL islands.  A
waveform (`--wave`), a VPI/VHPI plug-in (`--load`, the probe) and
`--no-island-fast` do (`nvc.c`, `run_args_need_islands`), and the fall back is
silent, so a run that looks like svsim can test the islands.  Therefore:

- svsim configurations run **without a waveform and without a plug-in**
  (`waves=False`, never `probe`); they are compared with the reference by
  the report text, the sampler and the final lines (the monitor lines of the
  `full` profile as well), not by VCD.  There is no svsim probe
  configuration.
- every svsim run sets `NVC_SVSIM_STRICT=1`: a design-wide fallback is a
  fatal error, which the comparison reports as
  `l0-svsim-fallback/<config>/<reason>` (class C).
- every svsim run sets `NVC_SVSIM_STATS=1`; the `SVSIM:` lines of the run
  are parsed and removed from the text (`RunResult.engine`, `svsim_bodies`,
  `svsim_fallbacks`).  A run in which no body was run by the engine
  (every body fell back for its own reason, such as `no cones`) is reported
  as `l0-svsim-not-used/<config>/<reasons>`, so it cannot count as evidence
  for svsim.  `verdict.info["<config>.svsim_bodies"]` and the campaign's
  `cases.jsonl` keep the number of bodies per run (`hdlfuzz svsimuse <out>`
  summarises it).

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
| `NVC_PROBE_BYNAME=1` | resolve the signal of every action by name at the time of the action (the `pa*` configurations set it), see "Reduced visibility" |

The probe has its own regression tests (`vpi_probe_*`, `vhpi_probe_*` in
`test/regress`): each runs a small design in the four modes and compares the
logs, scripts are written as `NVC_PROBE_SCRIPT="time:kind:signal[:value];..."`
(the header of the source files lists the actions). Tests that call `probe_modes_xfail`
(`test/regress/probe_common.sh`) pin a known island difference and start
failing when it is fixed. `NVC_ISLAND_LAZY_POISON=1`
(island.c) overwrites the kernel copy of every unpublished island signal, so a
read that bypasses the sync hooks fails loudly: run the probe configurations
and the regression suite with it set.

## Reduced visibility and whole-design optimisation

Two SV tiers and two configuration groups test an engine that keeps most
signals hidden (`--access=auto`) and optimises the design as a whole
(constants through ports, inlining of small instances, dead logic removed).
Nothing in them depends on the optimisation: every result must equal the
reference run, so they find an optimisation that changes a visible value, a
report or the time of an event, and a hidden signal that answers a late
request with a stale value.

Tiers (`--tier`, also `hdlfuzz gen --tier`):

| tier | content |
|---|---|
| `S1R` | the S1 designs with the `reduced` observer profile: no monitors, no VCD, the sampler and the final dump of the outputs, plus a final dump (`FZ F dut.<scope>.<net>`, hierarchical reads from the testbench) of one to six nets picked anywhere in the hierarchy, live or not. About 65% of the cases carry an access file (`access.txt`, random `r:` / `rw:` / `-` specs over scopes and nets) |
| `S1W` | the `wdo` design profile with observers drawn from `reduced` 60%, `sparse` 30%, `full` 10%: constant tie-offs (`assign k = <constant>`) feeding ports, module parameters (`#(parameter int par0 = 5)`) set per instance and used in generate-if conditions and constant nets, small modules instantiated two to four times with differing constant ports and parameter overrides (shared bodies, so a body-wide fact must hold in every instance), dead logic (combinational cones and registers nobody reads) and instance outputs that nobody reads; one clock domain |

The `S1` tier and its seeds are unchanged (same `dut.sv` and `tb.sv` for
every seed); `wdo` is never drawn by its profile weights.

Configurations (`--configs ref,default,svsim,vis`; each is skipped with a
note while the build lacks `--access` or `--access-file`, and `*_file`
also when the case has no access file):

| name | what |
|---|---|
| `acc_auto`, `acc_full`, `acc_file` | `-r --access=auto`, `--access=full`, `--access-file=<case>/access.txt`, default engine |
| `svsim_auto`, `svsim_full`, `svsim_file` | the same with `--sv-engine=fast` at elaboration (svsim configurations, no waveform) |
| `paref` | probe run by name, `--rtl-islands=off` (reference of the group) |
| `padefault`, `paauto`, `pafull`, `pafile` | probe run by name with the default engine and the access setting (there is no svsim variant: the probe is a VPI plug-in and svsim falls back to the islands with one) |

The access option goes on the run step (`-r`).  The first group is compared
with `ref` like every nvc configuration (reports, end-of-step sampler and
final lines; class B rules as usual).

Late requests by name: with `NVC_PROBE_BYNAME=1` (set by the `pa*`
configurations) the probe resolves the signal of every action again with
`vpi_handle_by_name` / `vhpi_handle_by_name` at the time of the action, as
a client that attaches late does, and a script may name signals the
discovery did not list.  A request on a signal the simulator reports as not
visible (error text containing "not visible") is logged as the value
`<hidden>` (get, scan, final) or the status `hidden` (callback
registration, put, force, release).  `hdlfuzz/access.py` compares the log
with the reference run:

- a signal that is not hidden has the reference's value, line by line, so a
  stale value is a difference (`l1-probe/.../stale-value`); in SV the
  callbacks of a signal in one time step count as one (its last value), a
  callback the reference has and the configuration lacks is accepted (the
  islands do not report glitches or x-to-x changes) and one only the
  configuration has is `extra-callback`;
- hidden is a property of the signal: hidden in some lines and readable in
  others is `hidden-flips`;
- nothing is hidden under `--access=full` (`hidden-under-full`), nothing the
  testbench reads (`hidden-observer`: the `observed` list of case.json) and
  nothing the access file asks for (`hidden-requested`, the last matching
  line wins and `-` removes);
- when the VPI header defines `vpiNvcAccess` the probe also logs a line
  `P <t> ERROR ...` if the property and the read disagree.

Smoke run (500 seeds, two workers):

```
HDLFUZZ_ALLOW_CAMPAIGN=1 HDLFUZZ_SLOT_SH=<slot script> python3 -m hdlfuzz campaign \
  --build <build> --tier S1W --seeds 0..499 --workers 2 --out <dir> \
  --configs ref,default,svsim,vis,pvis --icarus none --verilator none --ghdl none
```

## Comparison levels

- L0: outcome class (ok, failure, crash, timeout, unsupported, reject,
  deltalimit, incomplete).
- L1: reports parsed to (severity, time, delta, text), and the VCD as a
  canonical hash with a first-difference search; IEEE package warnings are a
  separate comparison (`l1-ieee/...`).
- L2: nvc reports against GHDL as a multiset per time, without deltas.
- L3: nvc VCD against GHDL VCD on common names, nine values reduced to four,
  last value per time.

SV cases:

- L1 (nvc configurations against `ref`): output lines in order and the
  VCD, exactly.  Class B, deterministic, not rerun: `order-within-time`
  (only the order of lines inside one time step differs) and
  `glitch-within-time` (also the number of changes a monitor sees inside a
  time step, or whether it saw the time-0 event, while every end-of-step,
  sampler and final value agrees and the other reports are the same in
  every time step, in any order and delta cycle) and `reports-within-time`
  (as that, but a unique or priority violation report repeats a different
  number of times inside a time step: the report is made by every evaluation
  of the case statement, also by one at a transient value).  The contract is
  that a glitch may vanish.  `glitch-within-time` and `reports-within-time`
  are that case (the run under test has a subsequence of the reference's
  monitor lines, and repeats a report no more often); `extra-glitch-within-time`
  and `extra-reports-within-time` are the run under test showing a monitor
  line or a repeat the reference does not (a zero-width glitch that the
  reference coalesced, for instance a process that writes a variable twice
  and is evaluated twice): still class B, but counted apart so that it is
  seen.  `reports-within-time` holds only when all of this is true: every report
  that repeats differently, or is made in one run only, is a violation
  report; and after time 0 the monitors show a glitch in that time step (a different raw line sequence for some signal;
  with no monitors, the `sparse` profile, there is no witness and the repeat
  is accepted; at time 0 the order of the initial evaluations is open, LRM
  9.2.2.2.2, so the count is not checked).  Anything else is a class A
  candidate such as `extra-record` or `missing-record`).  In the per-signal
  monitor series an all-x first value is taken as the initial value of the
  variable when the other run printed nothing for it at or before that time
  (a monitor prints on events only, so the unchanged initial x appears in one
  run only after a glitch); the VCD form is
  `l1-vcd/.../glitch-within-time` (rule `B-sv-order-within-time`; process
  order in the active region is open, LRM 4.6/4.7).
- L1, class B `port-glitch-within-time` (rule `B-sv-port-glitch`): a
  variable written two or more times by blocking assignments in one
  execution of a combinational process can change and change back without
  the process suspending; a port is a continuous assignment (LRM 23.3.3,
  4.9.1) that may see only the final value (no event on the sink) or, with
  interleaving (LRM 4.7), the transient one.  An `always @*` that reads the
  sink in another module (it does not run at time 0) is then woken in one
  legal execution only, and its first run leaves state.  The case must have
  such a reader (`port_glitch` in the run block, computed from the IR by
  `svir.port_glitch_readers` when the case is loaded) and the run under
  test may differ only by x where the reference has a value, in every
  sampler, final, monitor and waveform value, with the same reports (fuzz
  S1 seed 343; test/regress/vlog_port_glitch1).
- L2 against Icarus: `FZ` lines only (`x-sv-fz-lines-only`); sampler and
  final values one by one; monitors as per-signal series of the last value
  per time with equal neighbours merged, starting from the value at the
  first input application (`x-sv-monitor-last-per-time`,
  `x-sv-drop-t0-monitor`).
- L3 against Icarus: VCD on common names from 2 ns on
  (`x-sv-from-first-input`: Icarus runs `always @*` blocks at time 0).
- Against Verilator (2-state): sampler lines from `clean_from` and final
  lines, bits where `ref` has x/z masked (`x-sv-2state-mask`,
  `x-sv-after-reset`); no monitors, no VCD.

Every normalisation is a named rule recorded with the difference.

## Signatures and buckets

`<level>-<what>/<cfg>-vs-<ref>/<kind>/<shape>`, lower case, with no numbers,
names or paths (monitor values are masked), so one bug gives one bucket. The
island configurations (`default`, `nospec`, `nofast`, `spec`, `specA`) share one bucket
(`islands-vs-ref`) and keep per-configuration counts. A differing case is rerun
once and kept only if the difference reproduces; a bucket keeps its five
smallest cases on disk. Results: `<out>/cases.jsonl`, `<out>/buckets.json`,
`<out>/fail/<bucket>/<case>`.

## Mixed-language tier M1

`gen_mx.py` writes designs of two or three levels whose languages alternate
(a VHDL top with Verilog children with VHDL grandchildren, or the reverse):
`in`, `out` and `inout` ports of `std_logic` / `std_logic_vector` against
`wire` / `logic`, scalars and vectors, whole and sliced actuals, buses with
several tri-state drivers on both sides, continuous assigns of `z`, `pullup` /
`pulldown`, `tri0` / `tri1` nets, `(pull1, pull0)` and `(weak1, weak0)`
assigns, VHDL `'H'` / `'L'` drivers, `bufif0` / `bufif1`, drivers of mixed
strength, VHDL resolved signals driven from processes, registers clocked on
both edges across the boundary, and a short-circuit module
(`module m(.a(w), .b(w))`).  Every module prints its probes every nanosecond
(`FZS <ps> <module> <value>...`, `%v` in Verilog, `std_logic'image` in VHDL).

The oracle does not ask the engines to agree with each other: the same IR is
also printed as an all-SystemVerilog design (`or_m<k>.sv`), run by nvc with
`--rtl-islands=off` (`or_ref`) and by Icarus (`or_icarus`).  `mx_ref`,
`mx_default` and `mx_fast` run the mixed design and are compared with
`or_ref` sample by sample after mapping both to one alphabet (St/Su 0/1/X ->
`0 1 X`; Pu/La/We/Me/Sm 0/1/X -> `L H W`; HiZ -> `Z`).  A difference where
Icarus shows the value of the mixed run is marked `disputed` (the oracle side
is suspect).  The oracle prints vector ports as one scalar port per bit:
nvc loses the weak strength of a net across vector ports.

The generator only builds designs whose meaning is the same in both forms
(`gen_mx.check()` recomputes the rules from the IR, `python3 -m hdlfuzz check`):

- no `U`, `W` or `-` is driven; nets start at `Z`, registers at `0`;
- all weak drivers of one net have one polarity (a pull and a weak driver of
  opposite value resolve differently in VHDL and Verilog);
- weak and mixed-strength drivers drive constants or clean (0/1) data;
  enables, resets and clocks are clean; VHDL reads a net that may carry `Z`,
  `X`, `H` or `L` through `to_x01z`, so a VHDL expression and its Verilog
  print agree;
- port modes: the mixed design passes an `in` port inward and an `out` port
  outward only, the oracle has one net, so with that connection cut every
  driver of the net is on the side the port reads from;
- no zero-delay loop through the drivers;
- a register clocked on one edge never reads, in another module, a register
  clocked on the same edge (the order of two edge processes in different
  modules is not defined); stimulus changes at 2, 3, 7, 8 ns of the 10 ns
  period, edges at 0 and 5 ns, samples at +500 ps;
- Verilog edge processes ignore time 0 (an edge from the initial `z` of a
  net at time 0 is a race in Verilog).

Known nvc bugs found by the tier are listed with their repros in
`tools/fuzz-known-M1.txt` of the gate tools; cases where a Verilog module
under a VHDL parent drives bits of an inout vector port from other bits of
the same port carry the feature `vecfb`, and an outcome difference of theirs
the hint `vecfb` (that construct hangs nvc 0.26.0).

## Baseline mode (every tier)

`--baseline <build>` (`run`, `campaign`, `worker`) also runs every case on a
reference build, in the reference configuration of the tier (`ref`, or
`mx_ref`, `mx_default`, `mx_fast` for M1; `--baseline-configs a,b` picks
others).  Each result `base.<cfg>` is compared with the current build's
`<cfg>` at the same levels as the engines (signature
`.../<cfg>-vs-base.<cfg>/...`), so a behaviour change between two builds
shows up even where all engines of the new build agree with each other.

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
4. SV cases: `python3 -m hdlfuzz probe <case> --build <build> --work <dir>
   --a ref --b icarus` prints the signals where two configurations first
   differ (every signal `$strobe`d every nanosecond); add `--times <ns>
   --isolate dut.<path>.<signal>` to evaluate that signal's combinational
   driver alone with the probed values and see which subexpression differs.
5. SV cases: `python3 -m hdlfuzz reduce <case> --build <build> --work <dir>
   --a ref --b default --out <dir>` shrinks the case (greedy, on the IR,
   every candidate legal) while the same kind of difference stays; then
   finish by hand.
6. Reduce the case by hand (the reducer is planned) and add it as a regression
   test under `test/regress`; name the test after the root cause.

## Recall check

A build from before the VHDL island delta-timing fix (`c22a0917`) shows the
comb-chain delta collapse in 16 of the first 500 V1 seeds (signature
`l1-report/.../delta-shift/note:fz m #`, first at seed 181). Rerunning this on a
pre-fix build is the quick check that the fuzzer still finds that class.

Tier S1: a build from before `a22b8a04` (SV islands lost the time-0 value
changes of always_comb outputs) shows island VCD differences at time 0
(`l1-vcd/islands-vs-ref/.../t0`) in 15 of the first 200 S1 seeds; the fixed
build shows none.

## Status and plan

Tier S1, first campaign (2,000 seeds, about 5,700 cases per hour with two
workers): no crash, reject or timeout in any nvc configuration; the five
island configurations always agree with each other (166 cases differ from
`ref` beyond class B, 883 only in class B); 673 cases differ from Icarus
and 8 of 178 from Verilator, mostly through a few 4-state expression bugs
of nvc-sv that both open simulators agree on.  The triage notes and
reduced repros live with the campaign results, not here.

First campaign (5,000 V1 seeds): zero differences against GHDL; found the
island slice-wake, a GVN crash, a missing evaluation, extra metavalue warnings
from islands, report-order differences, and two speculative 2-state value bugs
(`resize(signed, 1)`, a wide signed multiply). After those fixes, 1,000 seeds
are exact in `default` and `nofast`; the remaining differences are in `spec` /
`specA` only. Planned next: the VHDL reducer (C4/C5; `reduce` covers SV
only), tier V2 (RAMs, generate, functions, records, resets), tier S2/S3
(intended loops, latches, tasks/functions, force/release, VPI observer),
the `svsim` configurations once the engine exists, more configurations
(threads, JIT vs interpreter, `-O0`), an observer plugin for VPI/VHPI, and
a fixed-seed smoke run for the light gate.
`specA` only. Planned next: the reducer (C4/C5), tier V2 (RAMs, generate,
functions, records, resets) and an SV tier, more configurations (threads, JIT
vs interpreter, `-O0`) and a fixed-seed smoke run for the light gate.
