# nvc-sv compared with other free simulators

This file has the measurements behind the speed statement of the
[README](README.md), the comparison with Verilator in detail, and what
each of the two simulates or offers that the other does not.  All
numbers were taken on one desktop machine (Intel Core i7-12700KF,
Linux) that was also running other jobs, so they are rough: read the
orderings that hold by a wide margin, not small differences.

## Open-source simulators on open designs

Run time in seconds of thirteen test benches of open-source designs,
measured on 2026-12-17: VHDL processors and verification libraries,
SystemVerilog processors (CV32E40P, and VeeR-EH1 and the XuanTie cores
of the RTLMeter collection) and two gate-level netlists placed and
routed for an iCE40 FPGA with the open flow (Yosys, nextpnr), simulated
on the Yosys cell models.  Medians of three runs; lower is better.

| Design and workload                         | nvc-sv | upstream nvc | GHDL | Icarus Verilog |     xezim |
|---------------------------------------------|-------:|-------------:|-----:|---------------:|----------:|
| NEORV32, VHDL, 2 ms                         |    3.5 |         13.8 | 36.2 |              - |         - |
| Microwatt, VHDL, 500 µs                     |    2.8 |          5.9 | 21.5 |              - |         - |
| hdl-modules divider, VHDL, VUnit bench      |    2.0 |          2.3 |  7.3 |              - |         - |
| UVVM UART VVC demo, VHDL, 250 repetitions   |   10.6 |         12.2 | 23.3 |              - |         - |
| general-cores CORDIC, VHDL, OSVVM bench     |    3.9 |          6.1 | 40.0 |              - |         - |
| NEORV32 (iCE40 configuration), VHDL         |    0.4 |          0.6 |  1.5 |              - |         - |
| CV32E40P, SystemVerilog, 200k cycles        |    0.7 |        fails |    - |          fails |       4.8 |
| VeeR-EH1, SystemVerilog, hello              |    0.1 |        fails |    - |          fails |       1.2 |
| XuanTie C906, Verilog, hello                |    0.6 |        fails |    - |            3.7 |       1.8 |
| XuanTie C906, Verilog, CoreMark (1 run)     |   11.2 |        fails |    - |          > 300 |      40.5 |
| XuanTie C910, Verilog, hello                |    1.5 |        fails |    - |           51.9 |      10.9 |
| PicoRV32 netlist, 100k cycles               |    7.8 |        fails |    - |          wrong |     wrong |
| NEORV32 netlist, 40k cycles                 |    2.5 |        fails |    - |          wrong |     wrong |

Versions: nvc-sv 0.27.0 (default options, its compiled code cache
primed by one earlier run), upstream nvc 1.24-devel (71e0e043), GHDL
7.0.0-dev with the LLVM code generator, Icarus Verilog 13.0, xezim
0.11.7.  "-": the language is not supported; "fails": the tool stops
with an error in analysis or elaboration; "wrong": the run ends with `x`
where the other simulators read defined values.  Every simulator that
completed a row reached the same result (the same pass message, trace
or checksum).

The times are of the simulation alone.  Analysis and elaboration took
nvc-sv 0.2 to 1.9 s per design (6.6 s for the C910), GHDL 6 to 16 s and
Icarus 1 to 13 s.  xezim reads the sources at the start of each run, so
its times include that step: counting the analysis and elaboration of
nvc-sv too, the two are level on the C906 hello and nvc-sv is 1.3 to 6
times as fast on the other rows.

Upstream nvc is the base of nvc-sv; on the VHDL library benches the two
are close (1.1 to 1.6 times), on the VHDL processors nvc-sv is 1.4 to 4
times as fast.  Against GHDL and Icarus Verilog the margin is 2.2 to 35
times.  Verilator was not run on these benches; it is compared below on
two of the larger cores.

## Verilator on two RISC-V cores

CoreMark on two RISC-V cores of the RTLMeter collection, measured on
2026-12-16 with nvc-sv 0.27.0 and Verilator 5.055, the reference for
speed among open simulators.  Wall-clock seconds, medians of three runs;
every simulation runs on one thread and all print the same CoreMark
result.

| XuanTie C906, 2.6 million clock cycles | build | first run | later runs |
|----------------------------------------|------:|----------:|-----------:|
| nvc-sv, four-state (default)           |     1 |       100 |         89 |
| nvc-sv, `--2state=all`                 |     1 |        42 |         39 |
| Verilator, two-state                   |    47 |        27 |         27 |

| XuanTie C910, 0.2 million clock cycles | build | first run | later runs |
|----------------------------------------|------:|----------:|-----------:|
| nvc-sv, four-state (default)           |     7 |        90 |         48 |
| nvc-sv, `--2state=all`                 |     6 |        44 |         26 |
| Verilator, two-state                   |   120 |        45 |         45 |

"Build" is analysis and elaboration for nvc-sv; for Verilator it is the
translation and the C++ compilation with four compiler jobs (101 s and
386 s with one job, 49 s and 89 s with fifteen), with the options of
RTLMeter (`--timing`) and the default compiler flags.  nvc-sv compiles
the design to native code during the first run, here on up to four
cores, and keeps the code for later runs.

Once built, Verilator runs the C906 1.5 times as fast as nvc-sv in
two-state mode; on the C910, two-state nvc-sv is 1.7 times as fast as
Verilator.  Four-state simulation takes nvc-sv 2.3 times as long as
two-state on the C906 and 1.8 times on the C910; what it buys is below.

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
  1.5 times as fast as nvc-sv in two-state mode and 3.3 times as fast as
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
