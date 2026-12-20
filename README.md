# nvc-sv

nvc-sv is a UVM-capable mixed-language VHDL and SystemVerilog compiler
and simulator. It is a fork of [nvc](https://github.com/nickg/nvc), and
uses [LLVM](https://llvm.org/) to compile designs to native code. It is
not a synthesis tool: it implements the simulation behaviour of IEEE
1076 (VHDL) and IEEE 1800 (SystemVerilog).

The simulator alone is on the
[releases page of this repository](https://github.com/chgentso/nvc-sv/releases).
The complete package has everything in one download, with nothing else
to install: the simulator with the precompiled UVM library, the Surfer
waveform viewer, the project runner `nvc-sv-project`, the language
server and the debugger.  It and the VS Code extension, which carries
the same tools, are on the
[nvc-sv-packaging releases page](https://gitlab.com/cgentsos/nvc-sv-packaging/-/releases).

![The nvc-sv IDE in VS Code after a run of a UVM test: benches and tests, coverage and waves](https://gitlab.com/cgentsos/nvc-sv-ide/-/raw/main/vscode/media/readme/waves.png)

*The [nvc-sv IDE](https://gitlab.com/cgentsos/nvc-sv-ide) for VS Code
after a run of a UVM test: its benches and tests, coverage and waves.*

## Main features

- Mixed VHDL and SystemVerilog in one hierarchy, instantiated in either
  direction.
- UVM 1.2 out of the box: precompiled UVM library, UVM's DPI routines
  built in.
- Constrained random (`randomize()`, `rand`/`randc`, `soft`, `dist`)
  with an exact uniform solver.
- PSL and SystemVerilog assertions (SVA).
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
- IEEE 1735 v1/v2 encrypted IP decryption with user-supplied keys
  (`--protect-key`, `NVC_PROTECT_KEYS`) and black-box visibility enforcement
  across diagnostics, waveforms, VPI/VHPI and coverage (optional
  `libmbedcrypto`).
- Sparse storage for large unpacked SystemVerilog arrays
  (`--sparse-threshold`) and pool-indexed AVL-tree associative arrays.
- Lint (`--lint`) and JSON output of design units, symbols and netlists
  for editors.

The full list is in [FORK.md](FORK.md), the changes of each release in
[NEWS.md](NEWS.md) and the known limits in [TODO.md](TODO.md).

## Why nvc-sv

**One simulator.**  VHDL, SystemVerilog and UVM test benches, mixed in
either direction, with the four-state, event-driven semantics of IEEE
1076 and IEEE 1800: `x` and `z` show a missing reset, a bus with two
drivers or an undriven input in the waveforms and in `===` checks.

**UVM as it is.**  UVM test benches run unchanged: `import uvm_pkg::*;`
finds the precompiled UVM library, and no define, C compiler or DPI
library is needed.  46 of the 50 OpenTitan UVM test benches we run pass
their smoke test.

**One download.**  Everything comes in one package, for Linux and
Windows: the simulator, a waveform viewer that controls the running
simulation, a debugger, a VS Code IDE and a command-line runner for CI,
all free software.

**Speed.**  Of the free and open-source simulators we know, only
Verilator was faster than nvc-sv on any of the designs we tested.  On
fifteen test benches of open-source VHDL and SystemVerilog processors,
verification libraries and gate-level netlists (with and without full
SDF), nvc-sv 0.30.0 simulated 2.2 to 10.7 times as fast as GHDL, 7.4
to 30.5 times as fast as Icarus Verilog, 3.2 to 10 times as fast as
xezim, 6 to 239 times as fast as JanusHDL, and 1.1 to 3.9 times as fast
as upstream nvc, on which it is based.  Verilator builds a two-state C++
model of the design: on XuanTie C906 CoreMark that took it 45.8 s with
four compiler jobs against 1.3 s for nvc-sv, and once built Verilator
ran 1.4 times as fast as nvc-sv with `--2state=all` (3.7 s vs 5.3 s;
11.4 s in four-state mode).  On XuanTie C910 hello, two-state nvc-sv
ran in 0.9 s vs 1.0 s for Verilator after a 6.1 s build vs 119.3 s.
The tables, versions and conditions are in [COMPARISON.md](COMPARISON.md).

**Uniform constrained random.**  Constrained random follows IEEE 1800
(18.4.1, 18.5.10): each call to `randomize()` draws every legal
combination with equal probability, independently of earlier calls, so
random tests cover the whole legal space instead of crowding into the
solutions a solver finds first.  The built-in solver samples exactly in
its rejection and BDD stages, which answered 99.96% of 667,658 randomize
calls with a free variable on 49 OpenTitan and UVM benches.  For
reference, Verilator 5.055 with Z3 also spread its draws evenly over the
solutions in our test of six constraint sets over ten seeds, but it
rarely repeated the previous solution: 1.2% of calls, where 11.1% would
be expected.  That pattern is closer to `randc` than to `rand`.

**Compared with Verilator.**  nvc-sv also simulates what Verilator, by
its documentation, does not: four-state values, VHDL and mixed-language
designs, and gate-level timing with SDF.  Verilator in turn has features
nvc-sv lacks, such as multithreaded simulation and models exported as
C++ or SystemC.  Both lists are in [COMPARISON.md](COMPARISON.md).

## Language support

- **VHDL** (`--std=1993`, `2000`, `2002`, `2008`; default `2008`): IEEE
  1076-1993 through 2008 (VHDL-1987 is not supported).
- **VHDL-2019** (`--std=2019`)
  - **Structure & packages:** interfaces with mode views, nested packages,
    generic-mapped package headers, sequential block statements, and
    conditional analysis.
  - **Types & environment:** generic and composite protected types,
    extended ranges, 64-bit `integer`, and `STD.ENV` additions (directories,
    date/time, call paths, assertion and PSL queries).
- **SystemVerilog & Verilog** (IEEE 1800-2017, Verilog-2001)
  - **Design & hierarchy:** modules, interfaces and modports, programs,
    packages, generate, `bind`, `config`, clocking blocks.
  - **Verification & types:** parameterized classes and virtual methods,
    `fork`/`join` variants (with GC-boxed `join_none`/`join_any` captures),
    clocking blocks, queues, dynamic arrays, AVL-backed associative arrays,
    sparse storage for large unpacked arrays (`--sparse-threshold`), structs,
    unions, enums, constrained random, and precompiled UVM 1.2.
  - **Encrypted IP:** IEEE 1735 v1 and v2 decryption for VHDL (`.vhdp`)
    and Verilog/SystemVerilog (`.vp`, `.svp`) with user-supplied keys
    (`--protect-key`, `NVC_PROTECT_KEYS`) and visibility enforcement
    across diagnostics, waveforms, VPI/VHPI and coverage.
  - **Gate-level:** user-defined primitives, `specify` blocks, timing
    checks, and SDF back-annotation ([GATE-LEVEL.md](GATE-LEVEL.md)).
- **Assertions**
  - **SVA:** concurrent and immediate assertions (sequences, properties,
    `assert`, `assume`, `cover`, `expect`).
  - **PSL (VHDL):** inline, `vunit`/`vprop`/`vmode` verification units, and
    `-- psl` comments (`--psl`), with clocked temporal operators (`always`,
    `never`, `eventually!`, `next`, `until`, `before`, `abort`, `|->`,
    `|=>`), SEREs, built-ins (`rose`, `fell`, `prev`, `stable`), and
    `assert`, `assume`, `cover`.
- **Coverage (`--cover`):** statement, branch, toggle, Verilog FSM state
  (`--cover=fsm-state`), and other code coverage for VHDL, Verilog, and mixed
  designs, plus assertion and functional coverage (`covergroup`, PSL and SVA
  `cover`). Databases can be merged, reported as HTML, or exported as XML,
  JSON, or Cobertura.
- **Foreign interfaces:** DPI-C (`--sv-lib`), a subset of VPI (including the
  SystemVerilog class model), and a subset of VHPI; plugins are loaded with
  `--load`.

SystemVerilog and VHDL-2019 support is still evolving; the known limits are
listed in [TODO.md](TODO.md).

## Quick start

The simulator archive for Linux x64 needs glibc 2.34 or newer and
nothing else.  It carries small examples in `share/nvc-sv/examples`.
Run them in an empty folder (nvc-sv writes its library `work` there):

    V=0.28.0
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
    nvc-sv -a $E/uvm/alu_fifo.vhd $E/uvm/alu_tb.sv -e tb_top -r +UVM_TESTNAME=demo_test

    # the same test again, writing its waveforms to tb_top.fst
    nvc-sv -r --wave tb_top +UVM_TESTNAME=demo_test

Each of these runs takes well under a second.  `$E/uvm/README.md`
describes the UVM bench; `+UVM_TESTNAME=demo_err_test` runs the same
test with one injected error.  The Windows zip has the same layout
(`bin\nvc-sv.exe`).  With the complete package, `surfer tb_top.fst` shows
the waves and `nvc-sv -r --surfer tb_top` runs the bench live in Surfer.

## Installing

Binary releases of the complete package (simulator, precompiled UVM,
Surfer, `nvc-sv-project`, language server and debugger) are on the
[nvc-sv-packaging releases page](https://gitlab.com/cgentsos/nvc-sv-packaging/-/releases):
a Linux AppImage and tarball, a Windows zip, and VS Code extension
packages (`.vsix`) for Linux and Windows.  Simulator-only archives are
on the [releases page of this repository](https://github.com/chgentso/nvc-sv/releases).

A container image is published as `ghcr.io/chgentso/nvc-sv` (tags
`latest` and the version); podman and nerdctl take the same arguments:

    docker run --rm -v "$PWD":/work ghcr.io/chgentso/nvc-sv:0.28.0 nvc-sv -a tb.vhd -e tb -r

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
`.sv`, `.svh`, `.vp` or `.svp` are read as Verilog (and `.vhdp` as VHDL).
IEEE 1735 encrypted sources are decrypted in memory using user-supplied keys
(`--protect-key=PATH` or `NVC_PROTECT_KEYS`; see [FORK.md](FORK.md)).

    nvc-sv -a alu.vhd alu_tb.sv -e alu_tb -r

The default VHDL standard is VHDL-2008; `--std=2019` (or `1993`, `2000`,
`2002`) selects another.

In the release packages, a UVM test bench finds both the precompiled
`uvm_pkg` library and the UVM macro include directory
(`share/nvc-sv/uvm-src`) automatically:

    nvc-sv -a tb.sv -e top -r +UVM_TESTNAME=my_test

No `-I` option or define is needed (custom or source builds that keep
the UVM sources elsewhere still pass `-I/path/to/uvm-src`).  UVM prints
its errors as text, so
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
packages bundle those Tcllib modules in `share/nvc-sv/tcllib` and add
them to `TCLLIBPATH` automatically.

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

The complete package and the VS Code extension contain `nvc-sv-project`,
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

## Reporting bugs

Please report bugs on the
[nvc-sv issue tracker](https://github.com/chgentso/nvc-sv/issues), with
the output of `nvc-sv --version` and, ideally, a small test case that
shows the problem.

## Contributing

Issues and pull requests on this repository are welcome.  Code follows
[contrib/STYLE.md](contrib/STYLE.md).  Existing copyright headers are
preserved, and new or substantially modified files carry their author's
copyright notice under the GNU GPL version 3 or later; contributors are
listed in [THANKS.md](THANKS.md).

## Licence

nvc-sv is free software under the GNU General Public License version 3
or later (see [COPYING](COPYING)).

The IEEE standard library sources are under the Apache 2.0 licence, as
are the libraries under `lib/nvc` and `lib/std`; see the individual
files.  The VITAL libraries under `lib/vital` were derived from draft
copies of the packages and their licence status is unclear: packagers
with strict free software requirements can remove them and configure
with `--disable-vital`.
