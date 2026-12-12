# hdlfuzz case directory format (format 1)

Interface between the generator (`hdlfuzz.gen`, `emit_vhdl`, `casefile`)
and the runner/compare/reducer side.  Everything in a case directory is
generated from the seed by own code; nothing is copied from a test suite.

## Producing cases

```
cd test/fuzz
python3 -m hdlfuzz gen --cases 7 --out DIR            # seed 7 -> DIR/
python3 -m hdlfuzz gen --cases 0..99 --campaign 42 --out DIR
                                                     # DIR/c000000 ... c000099
python3 -m hdlfuzz emit DIR/case.json --out DIR2       # re-emit from the IR
python3 -m hdlfuzz check DIR/case.json                 # ir.check()
```

From Python: `gen.generate(seed, tier="V1", profile=None)` returns a
`ir.FuzzCase`; `casefile.write_case(case, dir)` checks it and writes the
directory; `casefile.load_case(dir)` reads it back; `casefile.render(case)`
returns `{file name: text}` without touching the disk (for a reducer cache).
Seeds: with `--campaign C`, case `k` has seed `prng.case_seed(C, k)`;
without it the seed is `k`.  Same seed, tier and profile give the same
bytes in every file.

## Files

| File | Content |
|---|---|
| `case.json` | `{"format": 1, "run": {...}, "ir": {...}}` (sorted keys, indent 1) |
| `dut.vhd` | all design entities in analysis order (children first) |
| `tb.vhd` | testbench entity `fz_tb` |

Analyse the `run.files` in order with VHDL-2008, elaborate `run.top`, run:

```
nvc --std=2008 --work=work:W/work -a dut.vhd tb.vhd -e [opts] fz_tb -r --stop-time=<stop_time_ns>ns
ghdl -a --std=08 --workdir=W dut.vhd tb.vhd
ghdl --elab-run --std=08 --workdir=W fz_tb --ieee-asserts=disable --stop-time=<stop_time_ns>ns
```

Only `std_logic_1164` and `numeric_std` are used (no `-fsynopsys`).

### `run` block

| Key | Meaning |
|---|---|
| `lang`, `std` | `"vhdl"`, `"2008"` |
| `files` | analysis order |
| `top` | testbench entity, always `fz_tb` |
| `dut_entity`, `dut_instance` | top design entity (`m0`) and its label in the testbench (`dut`), so DUT signals are `fz_tb.dut.*` in a VCD |
| `period_ns`, `cycles` | clock period and number of clock cycles |
| `end_time_ns` | time of the final dump and of `FZ END` (cycles*period + period/4) |
| `stop_time_ns` | guard for `--stop-time` ((cycles+2)*period); the testbench calls `std.env.finish` before it |
| `end_marker` | `"FZ END"`: the run is complete only if this report appears |
| `outputs` | top output port names, in sampler/final order |
| `monitors` | `"<entity>.<signal>"` of every monitor process |
| `observe` | `{"vcd", "monitors", "sampler", "final"}`; `vcd: false` means the case should be run without a wave dump (observers must not change results) |

The rest of `case.json` is `ir` (see `hdlfuzz/ir.py`; `ir.from_json` /
`ir.to_json` round-trip it exactly).  `ir.seed`, `ir.tier`, `ir.profile`
and `ir.features` (sorted tags such as `item:ccond`, `timing:delta`,
`wide`, `sw:mul`) are for the campaign records.

## Timing (period P, default 20 ns)

- `clk` starts at '0'; rising edge of cycle `c` (0-based) at `c*P + P/2`,
  falling edge at `(c+1)*P`.
- Reset (when present, port `rst`, active level in `ir.tb.reset.level`):
  active from time 0, released at `cycles_reset * P` (a falling edge).
  FF processes use a synchronous reset in tier V1.
- Inputs, per input `ir.tb.inputs[i].timing`, value `c` of the table:
  - `fall`: applied at `c*P` (time 0 and falling edges); the signal is
    'U' until the first assignment (time 0, delta 1);
  - `rise`: applied at `c*P + P/2`, in the same delta as the clock edge,
    so FFs clocked by that edge already see value `c`;
  - `delta`: as `rise`, then through `delta` (1-3) zero-delay signal
    stages in the testbench (`fz_<port>_d<k>`), so the DUT sees it `delta`
    deltas after the edge.
  `rise`/`delta` inputs start with value 0 of the table.
- Sampler: at `c*P + 3P/4` for every cycle.
- Final dump and end marker at `end_time_ns`, then `std.env.finish`.

## Observer report lines

All observer messages start with `FZ ` and are `report ... severity note`
(nvc prints `** Note: <time>+<delta>: FZ ...`, GHDL prints
`tb.vhd:L:C:@<time>:(report note): FZ ...`; both print the time in the
largest unit that divides it, e.g. `0ms`, `130ns`, so parse the unit).  Values are 9-valued strings:
vectors through `to_string` (MSB first, e.g. `01UX`), scalars through
`std_logic'image` (with the apostrophes, e.g. `'1'`).

| Message | Source | When |
|---|---|---|
| `FZ M <entity>.<signal> <value>` | monitor process `monN` inside the design entity (`process (sig) report`) | at time 0 (initialisation run) and on every event of the signal, deltas included |
| `FZ S <cycle> <o0>=<v> <o1>=<v> ...` | `fz_sample` in the testbench | once per cycle at `c*P + 3P/4` |
| `FZ F <output> <value>` | `fz_clock` | once per output at `end_time_ns` |
| `FZ END` | `fz_clock` | last line, at `end_time_ns` |

Each design entity is instantiated once in tier V1, so `<entity>.<signal>`
names one signal.  IEEE metavalue warnings (`numeric_std` arithmetic on
'U'/'X') are expected in cases without reset; they are not `FZ` lines.

## Naming (all generated)

Entities `m0` (top) .. `mN`; ports `clk`, `rst`, inputs `iK`, outputs
`oK`; internal signals `sK`; labels: processes `pK`, concurrent
assignments `aK`, instances `uK`, monitors `monK`.  Testbench helpers start
with `fz_` (never used by the design).

## Island statistics

Run the default elaboration with `--dump-islands` (or `NVC_DUMP_ISLANDS=1`)
and read `VHDL_ISLAND_ELAB: ... fused_procs=F/T`.  Monitor processes
(`monK`, no signal writes) and the testbench processes are never fused by
design; count the fused share over the DUT processes without monitors
(`VHDL_ISLAND_REJECT` lines name the rejected process keys).

## SystemVerilog cases (tier S1)

`gen.generate(seed, tier="S1")` (or `gen_sv.generate(seed, profile,
observers)`) returns an `svir.SvCase`; `casefile` writes `case.json`,
`dut.sv` (all modules, children first, `` `timescale 1ns/1ns``) and
`tb.sv` (module `fz_tb`, DUT instance `dut`).  The IR nodes are in
`hdlfuzz/svir.py` (kinds `sv_*`, same JSON machinery as `ir.py`);
`svir.check()` re-verifies legality and race freedom.

```
nvc -a dut.sv tb.sv -e [opts] fz_tb -r --stop-time=<stop_time_ns>ns
iverilog -g2012 -o sim.vvp dut.sv tb.sv && vvp -n sim.vvp [+fzvcd]
verilator --binary --timing --x-assign 0 --x-initial 0 --no-assert-case \
          --top-module fz_tb dut.sv tb.sv        # clean cases only
```

`+fzvcd` makes the testbench call `$dumpfile("fz.vcd")` / `$dumpvars`
(Icarus); nvc writes its VCD with `--wave`.

Extra `run` keys: `lang` = `"sv"`, `std` = `"1800-2017"`, `seed`,
`observers` (`full`, `sparse` or `reduced`), `observed` (names the
testbench itself reads or writes, always visible: the top ports as
testbench variables and the nets of the final dump), `access_file`
(`"access.txt"` or null) and `access` (its lines), `clean` (no x/z by construction: every
register reset, memories initialised, division guarded, indexes in
range, no x/z inputs or constants) and `clean_from` (first sampler cycle
of the 2-state projection, after reset).  `end_time_ns` is
`cycles*period + 9`.

### SV timing (period P = 20 ns)

Every kind of event has its own residue of the time modulo 10 ns, so no
two of them share a time step unless the LRM orders them:

| time mod 10 | events |
|---|---|
| 0 | `clk` edges (rising at `c*P + 10`, falling at `c*P`); inputs of mode `fall`/`rise` (NBA at the falling / rising edge of cycle `c`) |
| 1 | at 1 ns only: every clock goes from x to 0 (the falling edge happens where all processes wait, not at time 0) |
| 2-4, 6-8 | value 0 of every input (blocking, at 2 ns); inputs of mode `offset` (blocking at the rising edge + 2..8 ns); reset assertion (3 ns) and release (`3 + k*P`) |
| 5 | `clk2` edges (first toggle at 5/15/25 ns, half period 10/20/30 ns); the gated clock `gclk = clk2 & gen_l` (`gen_l` changes at the falling edge of `clk2`); the divided clock `cdiv` (toggles at the rising edge of `clk2`) |
| 9 | sampler (`FZ S`, at `c*P + 19`) and final dump (`FZ F`, `FZ END`, then `$finish`) |

Rules the generator keeps (and `svir.check()` verifies with the facts
`rank`, `quiet` and `times` recorded on every signal): one driver per
variable; combinational drivers read lower ranks, registers or inputs;
`always @*` reads only names without an event at time 0 (it does not run
at time 0 by itself); flip-flops on `cdiv` (they run in a later NBA
iteration of the `clk2` time step) read no name that changes at the
`clk2` rising edge; reset values are constants.

### SV observers

| Line | Source | When |
|---|---|---|
| `FZ M <time> <module>.<signal> <value>` | `always @(sig) $display` in the design module (`full` profile) | on every event the process sees |
| `FZ S <cycle> <o>=<v> ...` | testbench | at `c*P + 19` |
| `FZ F <name> <value>` | testbench | outputs, and in the `full` profile up to 12 internal signals of the top module (`dut.<name>`) |
| `FZ END` | testbench | last line before `$finish` |

The `reduced` profile (tier S1R) is `sparse` plus a final dump of one to
six nets anywhere below the DUT (`FZ F dut.u0.u1.s3 <value>`, a
hierarchical read from the testbench), so most nets are unobserved and the
dumped ones are observers by construction.  `access.txt`, when present, has
one spec per line (`r:GLOB`, `rw:GLOB`, `-GLOB`, `#` comments) over paths
like `fz_tb.dut.u0.*`.

### SV whole-design cases (tier S1W)

Profile `wdo`: modules may have parameters (`SModule.params`, printed
`module m #(parameter int par0 = 5)`), set per instance (`SInst.params`,
`m #(.par0(7)) u0 (...)`) and read like constants (generate-if
conditions, nets computed from them); nets driven by a constant
(`assign k0 = 5'b11000;`) wired to instance ports; a small module
instantiated two to four times in one parent; dead logic (nets and
registers nothing reads) and unread instance outputs.  One clock domain.

Values are `%b` (MSB first, `x`/`z` in lower case), times in ns.  The
`sparse` profile has no monitors and no VCD: monitors make every
observed net a published boundary net and would hide bugs in nets
nobody watches.

### SDF cases (tiers S1D, S1E, S1C)

The netlist is a tier S1P (seed odd or S1E: S1Q) netlist, with the cells of
`hdlfuzz/gen_sdf.py` (module paths, and in S1C flip-flops with timing checks
whose notifiers go to extra monitored outputs) and `m0` in picoseconds (so
`FZ M <time>` is in ps for these tiers).  Besides `dut.sv` and `tb.sv` the case
directory has

| File | Content |
|---|---|
| `sdf.sdf` | the SDF file; instance paths `dut/<label>` (or `dut.<label>` with `(DIVIDER .)`), or relative to `fz_tb.dut` when `run.sdf_arg` has a scope |
| `baked.sv` | `dut.sv` with the SDF values written into per-instance copies of the annotated cells (`<cell>_b<n>`, `specify` literals, `$setuphold` limits) and one `fz_ic<n>` buffer cell with a one-path `specify` in front of every load port with a net delay |
| `records.gold` | the records of `--dump-sdf-records` (`I fz_tb.dut.<label>` blocks, `W.` stands for the library name, blocks in any order) |

`run` adds `sdf_arg` (the `--sdf` value, file name relative to the case),
`sdf_delay` (`--delay` selection min, typ or max: triples with a missing
member give no value for that selection), `baked_files`, `records_gold` and
`sdf_tier`.  Tiers:

* S1D: IOPATH on the paths of `fz_lut2p`, `fz_lutdp`, `fz_lut4p`, `fz_dffp`
  (edges `posedge`, `01`, a non matching edge; whole vector or bit select of the
  two-bit output; `COND` in four spellings, `CONDELSE`, a condition that
  matches nothing), 1, 2, 3, 6 or 12 delay values with empty `()` and
  `min:typ:max` with missing members, ABSOLUTE and INCREMENT (single value
  or 12 values, negative increments that keep the delay at or above zero),
  `INSTANCE *` for every instance of a cell type, PATHPULSE (reject = error)
  and PATHPULSEPERCENT after the delays (percent only on single uniform paths).
* S1E: the same without pulses, plus `PORT`, `INTERCONNECT` (driver and load
  are an instance output and the input of a path cell; the driver may be a
  bit of a concatenation), `NETDELAY` and `DEVICE` (one output or all).  Only
  loads other than a clock take a net delay.
* S1C: `SETUP`, `HOLD`, `SETUPHOLD`, `RECOVERY`, `REMOVAL`, `RECREM`, `WIDTH`,
  `PERIOD` and `SKEW` on the checks of `fz_dffc`, `fz_dffk`, `fz_dffr` and
  `fz_dffn`; `fz_dffn` clocks on the delayed signals of `$setuphold`, and its
  negative limits are 7 ps off the 50 ps grid of the other delays, so the
  delayed edge never meets another event.

  S1C also has `fz_dffm` (checks on the other edge of clk, `&&&` conditions on
  the data and on the reference event, notifiers `n0`/`n3` that the cell reads:
  its output goes x on a violation) and `fz_dffz` (every check kind with a limit
  of zero in the netlist, set by the SDF file); a case has five to thirteen more
  instances of one check cell (shared shape, limits of their own per instance).
  Limits at the boundary: for SETUP, HOLD and SETUPHOLD of a cell whose data comes
  from a flip-flop (or a buffer of one) of known delay (`gen_sdf.nominal_offsets`),
  the limit is the distance of the data event from the reference edge, one
  picosecond either way; WIDTH and PERIOD get 10 ns and 20 ns, one picosecond
  either way.  Violation notes are compared without their indent (it follows
  the width of the line number in baked.sv).

  Shapes for hosted path and net stages (S1D, S1E, and S1P without SDF):
  "near" cells (`near_pairs`: two flip-flops of clk on one data net with
  different delays of 100 to 250 ps feed a path cell, so source events come a
  few picoseconds apart; more zero delays and pulse limits on them), multi-source
  INTERCONNECT (`fz_msrc`: two buffers drive one net, records from
  `<label>/a/o` and `<label>/b/o`, the later absolute record wins as for any two
  records of one pin), equal delays across many stages (one delay list for 80%
  of the records of a file, up to 23 loads), a zero delay on one transition of a
  net delay, and in S1E the glitching cell `fz_glt_p` (its outputs are
  INTERCONNECT sources, its input is never a load; no zero delays on the
  cells it drives, the result would depend on the order of the events of the
  glitch, IEEE 1800 4.7).  `sdf_hostoff` and `bk_hostoff` run svsim with
  `NVC_SVSIM_STAGE=0` (all stages in the kernel; an extra engine pair for triage:
  `FUZZ_CONFIGS=sdf_ref,sdf_default,sdf_svsim,sdf_hostoff,bk_ref,sdf_records`).

Configurations: `sdf_ref` (`--rtl-islands=off --sdf=... --delay=...`),
`sdf_default`, `sdf_svsim`, `bk_ref` (baked, islands off), `bk_default`,
`bk_svsim`, `sdf_records` (elaborate with `--dump-sdf-records`, compare with
`records.gold`: signature `l0-sdf-records`).  The comparison with reference
`sdf_ref` is the engine differential (`sdf_default`, `sdf_svsim`) and the
baked oracle (`bk_ref`); `HDLFUZZ_REF=bk_ref` with the `bk_*` configurations
is the differential of the baked design alone.  `HDLFUZZ_SDF_BUG=records-swap01`
or `baked-swap01` swaps the 01 and 10 values of the gold records or of the
baked cells (a seeded bug: the matching check must fail).

`HDLFUZZ_SDF_PROFILE=icarus` narrows S1D and S1E to what Icarus Verilog applies
from an SDF file, for the comparison harness (IOPATH ABSOLUTE with one or two
whole delay values, plain COND, `posedge`/`negedge`, scalar outputs,
INTERCONNECT; no INCREMENT, CONDELSE, wildcards, pulses, DEVICE, PORT,
NETDELAY, vector paths).  The baked cells write each delay list as short as
its expansion allows (1, 2, 3, 6 or 12 values).

## Mixed-language cases (tier M1)

`run.lang` is `mixed`.  `files` lists the mixed design (`m<k>.vhd` or
`m<k>.sv`, children first), `oracle_files` the same design in
SystemVerilog (`or_m<k>.sv`); `top` is `m0` in both.  `probes` is a list of
`[module, [[signal, bit, role, language], ...]]`: the order of the values on
that module's sampler line, `role` one of `in`, `out`, `inout` (ports),
`bus`, `onet` (net of a child's out port), `reg`, `cmb`, `stim`.
`end_ps` is the time of the last sample; `features` names what the
generator used (`top:vhdl`, `depth:3`, `port:sv:inout`, `item:bufif`,
`net:tri1`, `short`, `slice`, `vecfb`, ...).  `case.json` keeps the IR
(`ir`), from which `gen_mx.render()` prints both designs again.

Sampler lines, one per module and nanosecond from 500 ps:

    FZS <time in ps> <module> <value> <value> ...

Verilog values are `%v` (`St0`, `We1`, `HiZ`, `StX`, ...), VHDL values the
`std_logic` character.  Comparison maps both to `0 1 X L H W Z U` (see the
README); `Hi0` / `Hi1` (a net collapsed onto an initialised variable, an nvc
`%v` quirk) count as `0` / `1` and are counted in the info key
`<cfg>.hi_strength_tokens`.

