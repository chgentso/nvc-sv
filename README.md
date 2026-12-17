# nvc-sv

nvc-sv is a UVM-capable mixed-language VHDL and SystemVerilog compiler
and simulator. It is a fork of [nvc](https://github.com/nickg/nvc), and
uses [LLVM](https://llvm.org/) to compile designs to native code. It is
not a synthesis tool: it implements the simulation behaviour of IEEE
1076 (VHDL) and IEEE 1800 (SystemVerilog).

The simulator alone is on the
[releases page of this repository](https://github.com/chgentso/nvc-sv/releases).
The full toolchain (simulator, Surfer waveform viewer, project runner
`nvc-sv-project`, language server and debugger) and the VS Code
extension are on the
[nvc-sv-packaging releases page](https://gitlab.com/cgentsos/nvc-sv-packaging/-/releases).

![The nvc-sv IDE in VS Code after a run of a UVM test: benches and tests, coverage and waves](https://gitlab.com/cgentsos/nvc-sv-ide/-/raw/main/vscode/media/readme/waves.png)

*The [nvc-sv IDE](https://gitlab.com/cgentsos/nvc-sv-ide) for VS Code
after a run of a UVM test: its benches and tests, coverage and waves.*

## Quick start

The simulator archive for Linux x64 needs glibc 2.34 or newer and
nothing else.  It carries small examples in `share/nvc-sv/examples`.
Run them in an empty folder (nvc-sv writes its library `work` there):

    V=0.27.0
    curl -LO https://github.com/chgentso/nvc-sv/releases/download/$V/nvc-sv-sim-$V-linux-x64.tar.gz
    tar xzf nvc-sv-sim-$V-linux-x64.tar.gz
    P=$PWD/nvc-sv-sim-$V-linux-x64        # the unpacked package
    export PATH=$P/bin:$PATH
    E=$P/share/nvc-sv/examples

    # VHDL: a counter that stops itself after 1 us
    nvc-sv -a $E/cnt.vhd -e cnt -r

    # VHDL, Verilog and SystemVerilog in one hierarchy
    nvc-sv -a $E/mixed/logic9.vhd $E/mixed/counter.v $E/mixed/fsm.v $E/mixed/top.sv -e top -r

    # UVM: a UVM test bench on a VHDL ALU, with the precompiled UVM library
    nvc-sv -a -I$P/share/nvc-sv/uvm-src $E/uvm/alu_fifo.vhd $E/uvm/alu_tb.sv -e tb_top -r +UVM_TESTNAME=demo_test

    # the same test again, writing its waveforms to tb_top.fst
    nvc-sv -r --wave tb_top +UVM_TESTNAME=demo_test

Each of these runs takes well under a second.  `$E/uvm/README.md`
describes the UVM bench; `+UVM_TESTNAME=demo_err_test` runs the same
test with one injected error.  The Windows zip has the same layout
(`bin\nvc-sv.exe`).  With the full toolchain, `surfer tb_top.fst` shows
the waves and `nvc-sv -r --surfer tb_top` runs the bench live in Surfer.

## Why nvc-sv

- One simulator for VHDL, SystemVerilog and UVM test benches, mixed in
  either direction, with the four-state, event-driven semantics of IEEE
  1076 and IEEE 1800.
- No C or C++ build step: designs are compiled to native code
  in-process; change a file and run again.
- A waveform viewer that controls the running simulation, a debugger, a
  VS Code IDE and a command-line runner for CI, all free software.

How fast: CoreMark on two RISC-V cores of the RTLMeter collection,
measured on 2026-12-16 on one desktop machine (Intel Core i7-12700KF,
Linux) with nvc-sv 0.27.0 and Verilator 5.055, the reference for speed
among open simulators.  Wall-clock seconds, medians of three runs; every
simulation runs on one thread and all print the same CoreMark result.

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

What nvc-sv simulates that Verilator, by its documentation, does not:

- Constrained random with uniform sampling, as IEEE 1800 requires
  (18.5.10): every legal combination of values is equally likely, so
  random tests cover the whole legal space instead of crowding into the
  solutions a solver finds first.  The solver is built in and samples
  exactly uniformly in its rejection and BDD stages, which answered
  99.96% of 674,133 randomize calls on 48 OpenTitan and UVM benches.
  Verilator hands constraints to an external SMT solver (Z3, installed
  separately) and does not document the distribution of its solutions.
- Four-state values: `x` and `z` propagate as IEEE 1800 defines, so a
  missing reset, a bus with two drivers or an undriven input shows up
  as `x` in the waveforms and in `===` checks.  Verilator computes with
  0 and 1: an `x` is replaced by a constant or random value, `===`
  between two signals becomes `==`, and `z` is handled only in simple
  tristate structures (its four-state option is experimental and off by
  default).  nvc-sv runs four-state by default and two-state with
  `--2state=all`, the second row of each table, when speed matters more.
- VHDL, and VHDL mixed with SystemVerilog in one hierarchy; Verilator
  reads Verilog and SystemVerilog.
- Gate-level timing: `specify` path delays, timing checks and SDF
  back-annotation, which Verilator ignores.

## Main features

- Mixed VHDL and SystemVerilog in one hierarchy, instantiated in either
  direction.
- UVM 1.2 out of the box: precompiled UVM library, UVM's DPI routines
  built in.
- Constrained random (`randomize()`, `rand`/`randc`, `soft`, `dist`)
  with an exact uniform solver.
- PSL and SystemVerilog assertions (SVA)
- Functional coverage (`covergroup`) and code coverage for VHDL, Verilog
  and mixed designs.
- Fast simulation: compiled RTL islands and a fast SystemVerilog engine,
  chosen automatically.
- Gate-level netlists with `specify` path delays, timing checks and SDF
  back-annotation.
- VHDL-1993 to VHDL-2019, including VHDL-2019 interfaces, nested
  packages and generic protected types.
- DPI-C, VPI and VHPI for C models and frameworks such as cocotb (VHDL
  top levels with released cocotb, Verilog top levels with a branch, see
  [cocotb](#cocotb)); VUnit, OSVVM and UVVM work, too.
- Live waveforms and debugging with a
  [Surfer fork](https://gitlab.com/cgentsos/surfer) and a
  [nvc-sv IDE for VS Code](https://gitlab.com/cgentsos/nvc-sv-ide).
- Lint (`--lint`) and JSON output of design units, symbols and netlists
  for editors.

The full list is in [FORK.md](FORK.md), the changes of each release in
[NEWS.md](NEWS.md) and the known limits in [TODO.md](TODO.md).

## Installing

Binary releases of the full toolchain (simulator, precompiled UVM,
Surfer, `nvc-sv-project`, language server and debugger) are on the
[nvc-sv-packaging releases page](https://gitlab.com/cgentsos/nvc-sv-packaging/-/releases):
a Linux AppImage and tarball, a Windows zip, and VS Code extension
packages (`.vsix`) for Linux and Windows.  Simulator-only archives are
on the [releases page of this repository](https://github.com/chgentso/nvc-sv/releases).

A container image is published as `ghcr.io/chgentso/nvc-sv` (tags
`latest` and the version); podman and nerdctl take the same arguments:

    docker run --rm -v "$PWD":/work ghcr.io/chgentso/nvc-sv:0.27.0 nvc-sv -a tb.vhd -e tb -r

### Building from source

nvc-sv needs a C and C++ compiler, autotools, pkg-config, Flex, LLVM
(8 or later; development uses LLVM 23), zlib, libffi and libzstd.
libdw (stack traces), check (unit tests) and Tcl with readline
(`--enable-tcl`) are optional.  SystemVerilog support is always built.

On Debian or Ubuntu:

    sudo apt-get install build-essential automake autoconf flex check \
      llvm-dev pkg-config zlib1g-dev libdw-dev libffi-dev libzstd-dev

On Fedora or other `rpm` based distributions:

    sudo dnf install autoconf automake flex check llvm-devel libffi-devel \
      zlib-ng-compat-devel libzstd-devel elfutils-devel

On Windows use the MSYS2 "Clang x64" environment:

    pacman -S base-devel mingw-w64-clang-x86_64-{llvm,ncurses,libffi,check,pkgconf,zstd,autotools,clang,readline,libsystre}

Then build in a separate directory (in-tree builds are not supported):

    ./autogen.sh
    mkdir build && cd build
    ../configure
    make
    make install      # optional; bin/nvc-sv also runs from the build tree

Use `--with-llvm=/path/to/llvm-config` to pick an LLVM version.
`make check` runs the regression tests.  A source build does not include
the precompiled UVM library; the release packages do.

### Names and folders

The program is `nvc-sv`, so it can be installed next to upstream nvc.
Its files are in `lib/nvc-sv`, `libexec/nvc-sv`, `share/nvc-sv` and
`include/nvc-sv`; libraries installed with `nvc-sv --install` go to
`~/.nvc-sv/lib`.  Every environment variable `NVC_<NAME>` can also be set
as `NVC_SV_<NAME>`, which takes precedence.  For tools that look for a
program called `nvc` (VUnit, cocotb), the build tree has a link
`bin/nvc` and the release archives a link `compat/nvc`; started under
that name, `--version` prints the upstream format.

## Usage

Simulation has three steps: analyse (`-a`) the sources, elaborate (`-e`)
the top-level unit and run (`-r`) it.  They can be given as one command:

    nvc-sv -a counter.vhd counter_tb.vhd -e counter_tb -r

SystemVerilog and mixed designs work the same way; files ending in `.v`,
`.sv` or `.svh` are read as Verilog:

    nvc-sv -a alu.vhd alu_tb.sv -e alu_tb -r

The default VHDL standard is VHDL-2008; `--std=2019` (or `1993`, `2000`,
`2002`) selects another.

A UVM test bench imports `uvm_pkg` from the precompiled library and only
needs the include path of the UVM macros, which is
`share/nvc-sv/uvm-src` in the release packages (`$P` is the unpacked
package, as in the quick start):

    nvc-sv -a -I$P/share/nvc-sv/uvm-src tb.sv -e top -r +UVM_TESTNAME=my_test

No other option or define is needed.  UVM prints its errors as text, so
the exit status of a plain run is 0 even after a `UVM_ERROR` or
`UVM_FATAL`; in CI check the UVM report summary, or use
`nvc-sv-project test` (below), which gives every test a verdict and
exits with a non-zero status when one fails.

`--wave` writes the waveforms of a run to an FST file (`--format=vcd`
for VCD):

    nvc-sv -a counter_tb.vhd -e counter_tb -r --wave

The manual is installed as `man nvc-sv`; `nvc-sv --help` lists the
options.

### Libraries

`nvc-sv --install NAME` compiles verification frameworks and the
simulation libraries of FPGA vendors into `~/.nvc-sv/lib`: `osvvm`,
`uvvm`, `vunit`, `fmf` ([Free Model Foundry](https://github.com/nickg/fmf-packages)),
`vivado` and `xpm_vhdl` (Xilinx Vivado), `ise` (Xilinx ISE), `quartus`,
`icecube2` and `libero`.  The frameworks are fetched with `git`, and
`osvvm` also needs `tclsh` with Tcllib's `fileutil` package.  The release
packages carry those Tcl modules in `share/nvc-sv/tcllib`; in 0.27.0,
without a Tcllib installed, point Tcl at them:

    TCLLIBPATH=$P/share/nvc-sv/tcllib nvc-sv --install osvvm

### cocotb

[cocotb](https://www.cocotb.org/) uses nvc-sv as `SIM=nvc` when the
`compat/` folder of a package (a program named `nvc`) is on the `PATH`:

    export PATH=$P/compat:$P/bin:$PATH

- VHDL top levels work with released cocotb (`pip install cocotb`):
  `make SIM=nvc TOPLEVEL_LANG=vhdl`.
- Verilog and SystemVerilog top levels need cocotb from the
  `nvc-sv-support` branch of
  [chgentso/cocotb](https://github.com/chgentso/cocotb/tree/nvc-sv-support)
  until upstream cocotb accepts that change; released cocotb skips them
  with `Verilog is not supported on simulator=nvc` and exit status 0.
  Installing that branch builds cocotb's libraries, so it needs a C++
  compiler and the Python headers:

      pip install "cocotb @ git+https://github.com/chgentso/cocotb@nvc-sv-support"
      make SIM=nvc TOPLEVEL_LANG=verilog

## Projects, tests and CI: nvc-sv-project

The full toolchain and the VS Code extension contain `nvc-sv-project`,
the runner the IDE uses, for the command line and CI.  It finds the
sources, libraries, benches and UVM tests of a folder by itself (or
reads its FuseSoC, Bender, hdlmake, Hog or VUnit files, or an
`nvc-sv.toml`), rebuilds only what changed, and gives every test a
verdict.  It writes nothing into the folder: build products and runs go
to a state folder under your home (`nvc-sv-project state` prints it).

    cp -r $P/share/nvc-sv/examples/uvm alu
    nvc-sv-project -C alu targets                    # the benches and design units it found
    nvc-sv-project -C alu test                       # every UVM test; demo_err_test fails on purpose
    nvc-sv-project -C alu test --junit results.xml   # the same, with JUnit XML for CI
    nvc-sv-project doctor                            # check the installation

The exit status is non-zero when a test fails.  Lint, clock domain
crossing checks, coverage and debugging are commands of the same
program; see its
[README](https://gitlab.com/cgentsos/nvc-sv-ide/-/blob/main/project/README.md).

## Waveforms and the IDE

The [Surfer fork](https://gitlab.com/cgentsos/surfer) (branch `nvc-sv`)
has been extensively adapted for nvc-sv. Besides FST and VCD files it
can connect to a running simulation: `nvc-sv -r --surfer TOP` starts
Surfer attached to the run. From Surfer you can run, pause, step by time
step or delta cycle, run until a time or condition, restart after a
rebuild, set breakpoints, force and release signals, see the drivers and
loads of a signal, and view transaction recordings next to the waves.

The [nvc-sv IDE](https://gitlab.com/cgentsos/nvc-sv-ide) is a VS Code
extension that bundles the simulator and Surfer with a language server,
a debugger and a project runner: projects, tests, waves, lint, coverage
and schematics inside VS Code.  Its `.vsix` packages are on the
[releases page](https://gitlab.com/cgentsos/nvc-sv-packaging/-/releases).

Any other FST or VCD viewer can read the files written by `--wave`.

## Language support

**VHDL.**  The 1993, 2000, 2002, 2008 and 2019 revisions are supported
(`--std`; VHDL-2008 is the default).  VHDL-2019 support includes
interfaces with mode views, conditional analysis, generic and composite
protected types, nested packages, generic-mapped package headers,
sequential block statements, extended ranges, 64-bit `integer`, and the
`STD.ENV` additions (directories, date and time, call paths, assertion
and PSL queries).  PSL is supported in VHDL-2008 and VHDL-2019, as
verification units and as comments with `--psl`.

**SystemVerilog.**  The front end follows IEEE 1800-2017: modules,
interfaces and modports, programs, packages, classes with parameters and
virtual methods, generate, `bind`, `config`, clocking blocks, `fork` and
`join` variants, queues, dynamic and associative arrays, structures and
unions, enumerations and constrained random.  Verilog-2001 sources,
user-defined primitives, `specify` blocks and SDF annotation of
gate-level netlists are supported ([GATE-LEVEL.md](GATE-LEVEL.md)).  UVM
1.2 compiles and runs, and is shipped precompiled in the release
packages.

**Assertions.**  SystemVerilog concurrent and immediate assertions
(sequences, properties, `assert`, `assume`, `cover`, `expect`) and PSL
in VHDL.

**Coverage.**  `--cover` collects statement, branch, toggle and other
code coverage for VHDL, Verilog and mixed designs, plus assertion and
functional coverage (`covergroup`, PSL and SVA `cover`).  Databases can
be merged, reported as HTML or exported as XML, JSON or Cobertura.

**Foreign interfaces.**  DPI-C (`--sv-lib`), a subset of VPI including
the SystemVerilog class model, and a subset of VHPI.  Plugins are loaded
with `--load`.

SystemVerilog support is large but still evolving.  The known limits are
listed in [TODO.md](TODO.md).

## Reporting bugs

Please report bugs on the
[nvc-sv issue tracker](https://github.com/chgentso/nvc-sv/issues), with
the output of `nvc-sv --version` and, ideally, a small test case that
shows the problem.

## Contributing

Issues and pull requests on this repository are welcome.  Code follows
[contrib/STYLE.md](contrib/STYLE.md).  The copyright headers of files
under `src/` stay with Nick Gasson, so that upstream nvc can take any
patch it may choose; contributors are listed in [THANKS.md](THANKS.md).

## Licence

nvc-sv is free software under the GNU General Public License version 3
or later (see [COPYING](COPYING)).

The IEEE standard library sources are under the Apache 2.0 licence, as
are the libraries under `lib/nvc` and `lib/std`; see the individual
files.  The VITAL libraries under `lib/vital` were derived from draft
copies of the packages and their licence status is unclear: packagers
with strict free software requirements can remove them and configure
with `--disable-vital`.
