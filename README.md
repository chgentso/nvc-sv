# nvc-sv

nvc-sv is a VHDL and SystemVerilog compiler and simulator that runs UVM
test benches and mixed-language designs.  It is a fork of
[nvc](https://github.com/nickg/nvc) by Nick Gasson and keeps all of its
VHDL support; this README describes nvc-sv.

nvc-sv uses [LLVM](https://llvm.org/) to compile designs to native code.
It is not a synthesis tool: it implements the simulation behaviour of
IEEE 1076 (VHDL) and IEEE 1800 (SystemVerilog).

## Main features

- SystemVerilog and UVM 1.2 out of the box: precompiled UVM library, UVM's DPI routines built in.
- Mixed VHDL and SystemVerilog in one hierarchy, instantiated in either direction.
- Constrained random (`randomize()`, `rand`/`randc`, `soft`, `dist`) with an exact uniform solver.
- SystemVerilog assertions (concurrent and immediate) and PSL.
- Functional coverage (`covergroup`) and code coverage for VHDL, Verilog and mixed designs.
- Fast simulation: compiled RTL islands and a fast SystemVerilog engine, chosen automatically.
- Gate-level netlists with `specify` path delays, timing checks and SDF back-annotation.
- VHDL-1993 to VHDL-2019, including VHDL-2019 interfaces, nested packages and generic protected types.
- DPI-C, VPI and VHPI for C models and frameworks such as cocotb; VUnit, OSVVM and UVVM work too.
- Live waveforms and debugging with the Surfer fork and the nvc-sv IDE for VS Code.
- Lint (`--lint`) and JSON output of design units, symbols and netlists for editors.

The full list is in [FORK.md](FORK.md), the changes of each release in
[NEWS.md](NEWS.md) and the known limits in [TODO.md](TODO.md).

## Installing

Binary releases of the full toolchain (simulator, precompiled UVM,
Surfer, language server and debugger) are on the
[nvc-sv-packaging releases page](https://gitlab.com/cgentsos/nvc-sv-packaging/-/releases):
a Linux AppImage and tarball, a Windows zip, and VS Code extension
packages (`.vsix`) for Linux and Windows.  Simulator-only archives are
on the [releases page of this repository](https://github.com/chgentso/nvc-sv/releases).

A container image is published as `ghcr.io/chgentso/nvc-sv`:

    docker run --rm -v "$PWD":/work ghcr.io/chgentso/nvc-sv nvc-sv -a tb.vhd -e tb -r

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
`share/nvc-sv/uvm-src` in the release packages:

    nvc-sv -a -I<package>/share/nvc-sv/uvm-src my_uvm_tb.sv -e top -r +UVM_TESTNAME=my_test

`--wave` writes the waveforms of a run to an FST file (`--format=vcd`
for VCD):

    nvc-sv -a counter_tb.vhd -e counter_tb -r --wave

The manual is installed as `man nvc-sv`; `nvc-sv --help` lists the
options.

### Libraries

`nvc-sv --install NAME` compiles verification frameworks and the
simulation libraries of FPGA vendors into `~/.nvc-sv/lib`: `osvvm`,
`uvvm`, `vunit`, `fmf` ([Free Model Foundry](https://freemodelfoundry.com/)),
`vivado` and `xpm_vhdl` (Xilinx Vivado), `ise` (Xilinx ISE), `quartus`,
`icecube2` and `libero`.

## Waveforms and the IDE

The [Surfer fork](https://gitlab.com/cgentsos/surfer) (branch `nvc-sv`)
is the waveform viewer made for nvc-sv.  Besides FST and VCD files it can
connect to a running simulation: `nvc-sv -r --surfer TOP` starts Surfer
attached to the run.  From Surfer you can run, pause, step by time step
or delta cycle, run until a time or condition, restart after a rebuild,
set breakpoints, force and release signals, see the drivers and loads of
a signal, and view transaction recordings next to the waves.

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
patch it wants; contributors are listed in [THANKS.md](THANKS.md).

## Licence

nvc-sv is free software under the GNU General Public License version 3
or later (see [COPYING](COPYING)).

The IEEE standard library sources are under the Apache 2.0 licence, as
are the libraries under `lib/nvc` and `lib/std`; see the individual
files.  The VITAL libraries under `lib/vital` were derived from draft
copies of the packages and their licence status is unclear: packagers
with strict free software requirements can remove them and configure
with `--disable-vital`.
