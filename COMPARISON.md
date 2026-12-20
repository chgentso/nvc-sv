# nvc-sv compared with other free simulators

This file has the measurements behind the speed statement of the
[README](README.md), the comparison with Verilator in detail, and what
each of the two simulates or offers that the other does not.  All
numbers were taken on one desktop machine (Intel Core i7-12700KF,
Linux) that was also running other jobs, so they are rough: read the
orderings that hold by a wide margin, not small differences.

## Open-source simulators on open designs

Run time in seconds of fifteen test benches of open-source designs,
measured on a quiet Linux host on 2026-12-20: VHDL processors and
verification libraries, SystemVerilog processors (CV32E40P, and VeeR-EH1
and the XuanTie cores of the RTLMeter collection), and gate-level
netlists (with and without full SDF + timing checks) placed and routed
for an iCE40 FPGA with the open flow (Yosys, nextpnr) and simulated on
the Yosys cell models.  Best of three runs; lower is better.

| Design and workload                            | nvc-sv 0.30.0 | upstream nvc | GHDL | Icarus Verilog | xezim | JanusHDL |
|------------------------------------------------|--------------:|-------------:|-----:|---------------:|------:|---------:|
| NEORV32, VHDL, 2 ms                            |           3.5 |         13.7 | 34.3 |              - |     - |     77.6 |
| Microwatt, VHDL, 500 µs                        |           2.8 |         5.6≠ | 21.3 |              - |     - |    51.9≠ |
| CV32E40P, SV, 200k cycles                      |           0.7 |        fails |    - |          fails |   4.8 |   111.7≠ |
| XuanTie C906, SV, hello                        |           0.5 |        fails |    - |            3.7 |   1.6 |   119.6≠ |
| XuanTie C906, SV, CoreMark                     |          11.4 |        fails |    - |          > 300 |  39.9 |    > 300 |
| XuanTie C910, SV, hello                        |           1.6 |        fails |    - |           48.8 |   9.1 |    > 300 |
| VeeR-EH1, SV, hello                            |           0.1 |        fails |    - |          fails |   1.0 |    fails |
| hdl-modules divider, VHDL, exhaustive check    |           1.7 |          2.2 |  6.9 |              - |     - |    16.4≠ |
| UVVM UART VVC demo, VHDL, 250 repetitions      |          10.6 |        11.8≠ | 23.1 |              - |     - |    83.1≠ |
| OHWR CORDIC, VHDL, 300k samples, OSVVM         |           3.6 |         5.9≠ | 38.4 |              - |     - |  100.9≠† |
| PicoRV32 netlist, no SDF, 100k cycles          |           7.6 |        fails |    - |          wrong | wrong |    > 300 |
| PicoRV32 netlist, full SDF, 100k cycles        |         105.2 |       no SDF |    - |         no SDF | no SDF|    > 300 |
| NEORV32 (iCE40 config), RTL, VHDL, 40k cycles  |           0.4 |         0.6≠ |  1.4 |              - |     - |     2.4≠ |
| NEORV32 (iCE40 config), netlist, no SDF, 40k   |           2.4 |        fails |    - |          wrong | wrong |    > 300 |
| NEORV32 (iCE40 config), netlist + SDF, 40k     |          24.1 |       no SDF |    - |         no SDF | no SDF|    > 300 |

Versions: nvc-sv 0.30.0 (`629bd4fd`, `--sv-engine=auto`, primed JIT
cache), upstream nvc 1.24-dev (`71e0e043`), GHDL 7.0.0-dev with the LLVM
code generator (`--std=08 -frelaxed --ieee-asserts=disable
--max-stack-alloc=0`), Icarus Verilog 13.0 (`-g2012`, `vvp -n`), xezim
0.11.7, and JanusHDL 0.24.0.  "-": the language is not supported;
"fails": analysis, elaboration, or compile error; "wrong": ends with
`x` where the other simulators read defined values; "no SDF": no SDF
reader; "≠": output differs from nvc-sv 0.30.0 (extra or missing
messages, or different order; design results agree); "†": exits with
status 1 (ARCTANH domain error at start-up) although the testbench
verdict reports a pass.

The times above are simulation run time alone (xezim reads sources at
start-up, so its times include that step).  Compile plus elaboration
took nvc-sv 0.2 to 1.9 s per design (6.8 s for C910), upstream nvc 0.2
to 0.7 s, GHDL 5.6 to 16.1 s, Icarus 1.2 to 12.5 s, and JanusHDL 0.1 to
3.0 s.  Peak memory across phases was 89 to 573 MB for nvc-sv (1.7 GB
for C910).

Against upstream nvc, nvc-sv is 1.1 to 3.9 times as fast on the VHDL
benches.  Against GHDL it is 2.2 to 10.7 times as fast, against Icarus
Verilog 7.4 to 30.5 times (Icarus times out at 300 s on C906 CoreMark),
against xezim 3.2 to 10 times, and against JanusHDL 6 to 239 times (with
five timeouts).  Verilator is compared separately below in two-state
mode.

## Verilator (2-state SV) comparison

Single-threaded simulation run time on seven SystemVerilog designs,
measured on a quiet Linux host on 2026-12-20 with nvc-sv 0.30.0
(`629bd4fd`) and Verilator 5.055-dev (`12ce8608`).  Best of three runs;
lower is better.  Parentheses show `build/elab time · peak memory`.

| Design                                  | nvc-sv 0.30.0 4-state | nvc-sv 0.30.0 `--2state=all` | Verilator 5.055-dev 2-state |
|-----------------------------------------|----------------------:|-----------------------------:|----------------------------:|
| CV32E40P, SV, 200k cycles               |  0.7 s (0.2 s · 89 MB)|        0.7 s (0.2 s · 86 MB) |       0.2 s (3.8 s · 389 MB)|
| XuanTie C906, SV, hello                 | 0.5 s (1.4 s · 565 MB)|       0.4 s (1.3 s · 537 MB) |      0.1 s (45.9 s · 755 MB)|
| XuanTie C906, SV, CoreMark              |11.4 s (1.4 s · 573 MB)|       5.3 s (1.3 s · 537 MB) |      3.7 s (45.8 s · 754 MB)|
| XuanTie C910, SV, hello                 | 1.6 s (6.8 s · 1.7 GB)|       0.9 s (6.1 s · 1.4 GB) |     1.0 s (119.3 s · 2.8 GB)|
| VeeR-EH1, SV, hello                     | 0.1 s (0.7 s · 197 MB)|       0.1 s (0.6 s · 180 MB) |       0.1 s (8.8 s · 415 MB)|
| PicoRV32 netlist, no SDF, 100k cycles   | 7.6 s (1.9 s · 461 MB)|                 wrong result |               compile error |
| NEORV32 (iCE40 config), netlist, no SDF | 2.4 s (1.2 s · 350 MB)|                 wrong result |               compile error |

For nvc-sv, build time is single-job analysis and elaboration with the
JIT cache primed by one `NVC_JIT_CACHE_DRAIN` run; all five RTL rows
match four-state outputs bit-for-bit.  On the two iCE40 netlist rows,
`--2state=all` collapses X/uninitialised state and produces wrong empty
hashes.  For Verilator (`--cc --main --exe --timing --quiet-stats
-Wno-fatal`, `g++ -Os -j4`, `+verilator+quiet`), peak RSS shown is the
build peak (simulation RSS is 24 to 51 MB); both iCE40 netlists fail to
compile (`top-module`/`ASSIGNIN` errors).

On C906 CoreMark, Verilator runs 1.4 times as fast as nvc-sv in
two-state mode (3.7 s vs 5.3 s) and 3.1 times as fast as four-state
(11.4 s), after a 45.8 s build vs 1.3 to 1.4 s for nvc-sv.  On C910
hello, two-state nvc-sv is slightly faster than Verilator (0.9 s vs
1.0 s) with a 6.1 s build vs 119.3 s.

## Constrained random

Constrained random follows IEEE 1800 (18.4.1, 18.5.10): each call to
`randomize()` draws every legal combination with equal probability,
independently of earlier calls.  The built-in solver of nvc-sv samples
exactly in its rejection and BDD stages, which answered 99.96% of
667,658 randomize calls with a free variable on 49 OpenTitan and UVM
benches.  Verilator hands constraints to an external SMT solver (Z3,
installed separately).  In our test of six small constraint sets over
ten seeds, Verilator 5.055 with Z3 also spread its draws evenly over the
solutions, but it rarely repeated the previous solution: 1.2% of calls,
where 11.1% would be expected.  That pattern is closer to `randc` than
to `rand`.  nvc-sv repeated it in 11.4% of calls.

## What nvc-sv simulates that Verilator, by its documentation, does not

- Four-state values: `x` and `z` propagate as IEEE 1800 defines, so a
  missing reset, a bus with two drivers or an undriven input shows up
  as `x` in the waveforms and in `===` checks.  Verilator computes with
  0 and 1: an `x` is replaced by a constant or random value, `===`
  between two signals becomes `==`, and `z` is handled only in simple
  tristate structures (its four-state option is experimental and off by
  default).  nvc-sv runs four-state by default and two-state with
  `--2state=all` (the `--2state=all` rows of the tables above) when
  speed matters more.
- VHDL, and VHDL mixed with SystemVerilog in one hierarchy; Verilator
  reads Verilog and SystemVerilog.
- IEEE 1735 v1/v2 encrypted IP: nvc-sv decrypts protected VHDL (`.vhdp`)
  and Verilog/SystemVerilog (`.vp`, `.svp`) sources in memory with
  user-supplied keys (`--protect-key`, `NVC_PROTECT_KEYS`, optional
  `libmbedcrypto`) and enforces black-box visibility across diagnostics,
  waveforms, VPI/VHPI and coverage.
- Sparse large unpacked SystemVerilog arrays (`--sparse-threshold`),
  backing multi-gigabit testbench memories with on-demand pages instead
  of dense signal storage.

## What Verilator offers that nvc-sv does not

From the Verilator manual and our measurements:

- Speed on some designs: once built, Verilator runs the C906 CoreMark
  1.4 times as fast as nvc-sv in two-state mode and 3.1 times as fast as
  nvc-sv in four-state mode (tables above).
- Multithreaded simulation: `--threads` splits a design over several
  threads, which pays off on large designs.  The `--threads` option of
  nvc-sv only runs RTL islands and read-only assertions in parallel, is
  off by default and turns the fast SystemVerilog engine off.
- Models as C++ classes or SystemC modules (`--cc`, `--sc`) that a C++
  program, a SystemC platform or a virtual prototype can embed and
  drive.  nvc-sv runs a design in its own process; C code reaches it
  through DPI, VPI and VHPI.
- Protected libraries (`--protect-lib`): a compiled C++ wrapper model that
  others can simulate without seeing its source.  nvc-sv does not generate
  compiled wrapper libraries; instead it decrypts IEEE 1735 v1/v2 encrypted
  IP sources with user-supplied keys (`--protect-key`).
- Save and restore of the model state (`--savable`), for checkpoints of
  long runs.  nvc-sv cannot save a running simulation.
- Hierarchical verilation (`--hierarchical`): very large designs built
  block by block, which cuts the build time and memory.  nvc-sv
  elaborates the whole design at once.
- SAIF activity files for power estimation (`--trace-saif`).  nvc-sv
  writes FST and VCD.
- A larger lint rule set (`--lint-only`, over a hundred warning kinds);
  `--lint` of nvc-sv has eleven rules.
