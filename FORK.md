# What nvc-sv adds over nvc

nvc-sv follows the development line of [nvc](https://github.com/nickg/nvc)
after release 1.23.0.  All upstream nvc features are present.  This file
lists what the fork adds.  The manual and [NEWS.md](NEWS.md) have the
details of each option.  Known limits are in [TODO.md](TODO.md).

## SystemVerilog and UVM

- A SystemVerilog front end: parsing, semantic checks, elaboration and
  simulation of modules, interfaces, programs, packages, classes,
  generate constructs, `bind`, `defparam`, hierarchical references and
  `final` procedures.
- The body of a `for` generate loop is compiled once for all of its
  iterations when the genvar is only used where its value can be computed
  as each iteration is created, and the generate blocks of a module are
  compiled once for all instances of the module with the same parameters.
  Each iteration keeps its own scope.  `NVC_GEN_SHARE` (`off`, `on`,
  `force`, `iter`) controls sharing and `NVC_GEN_SHARE_VERBOSE=1` reports
  the loops which are not shared and why.
- Classes with inheritance, virtual methods, parameterised classes,
  `rand` properties, `super`, `this` and `$cast`.
- Interfaces with modports, virtual interfaces, arrays of interface
  instances and clocking blocks.
- Queues, dynamic arrays, associative arrays (backed by a GC-safe
  pool-indexed AVL tree with O(log n) insert/delete/lookup for integral,
  class, wildcard and string keys), sparse page-table storage for large
  fixed-size unpacked arrays of integral elements up to 64 bits
  (`--sparse-threshold=BITS` / `NVC_SPARSE_THRESHOLD`, default 64 Mbit;
  `0` disables, `--stats` prints `sparse:<arrays>/<pages>p/<MB>`),
  strings, mailboxes, events, packed and unpacked structures and unions,
  enumerations with their methods, `type` parameters and `nettype`.
- `fork` with `join`, `join_any` and `join_none` (GC-boxed shared lifetimes
  for captured automatic/block variables), `wait fork`, `disable`,
  `ref` arguments, and `always_comb`, `always_ff` and `always_latch`.
- Hierarchical references inside `$unit` class methods and subroutines,
  local `defparam`, forward `import pkg::*` within the same file, and
  `input logic` / `input wire logic` ports treated as nets (`wire`) to
  preserve weak drive strength.
- IEEE 1735 v1 and v2 encrypted IP decryption for VHDL (`` `protect ``,
  `.vhdp`) and Verilog/SystemVerilog (`` `pragma protect `` / `` `protect ``,
  `.vp`/`.svp`), backed by optional static `libmbedcrypto` (mbedTLS 3.x,
  `--with-mbedtls` / `--enable-static-mbedtls`).  User-supplied keys are
  loaded via repeatable global `--protect-key=PATH` (`.pem`/`.key`,
  directory scan, or TOML key manifest), `NVC_PROTECT_KEYS`, and optional
  `NVC_PROTECT_PASSPHRASE`; no built-in keys are shipped.  Supports
  `aes128-cbc`, `aes192-cbc`, `aes256-cbc`, `3des-cbc`, `des-cbc`, `rsa`
  (PKCS#1 v1.5), `rsa-oaep` (SHA-256/SHA-1), `sha256`/`sha512`/`sha1`/`md5`
  digests, and `base64`/`uuencode`/`raw` encodings.  Decrypted buffers stay
  in memory and are zeroized on pop; `--preprocess` emits envelopes verbatim
  and `--dump` refuses protected units.  Black-box visibility (ports and
  explicit `viewport` entries visible, internals hidden unless permitted by
  `rights_block`) is enforced across diagnostics, waveforms, VPI
  (`vpiProtected == 1`), UVM HDL backdoor, VHPI, DAP/WCP, and coverage.
- `$error` counts as an error severity failure and `$fatal` ends the run
  with a non-zero status.  `--exit-severity` changes the threshold.
- The UVM 1.2 library compiles and runs: factory, phases, sequences,
  configuration database, TLM, objections and the command line
  processor.  The packages carry a precompiled UVM library on the library
  path, so `import uvm_pkg::*;` needs no recompilation.  The `uvm_hdl_*`
  and `uvm_re_*` DPI routines are built in.
- Packages, interfaces and virtual interface types from other libraries
  are found on the `-L` path.
- Functional coverage: `covergroup`, `coverpoint` and `cross` with bins,
  `iff`, `with`, clocking events, options, `sample()`, `get_coverage()`
  and `get_inst_coverage()`.
- `force` and `release` of SystemVerilog nets and variables (including
  concatenations) take effect immediately per IEEE 1800 10.6.2 across the
  kernel, RTL islands and the fast engine.
- `--relaxed` accepts some constructs that other tools accept.  An error
  that it would downgrade says so, and the JSON messages carry
  `"relaxable":true`.
- `--black-box-missing[=LIB,...]` elaborates an instance of a unit that
  cannot be found as an empty black box.  The design cannot be run, but
  `--netlist` draws the boxes.

## Mixed VHDL and Verilog

- VHDL entities can be instantiated from Verilog modules, with the usual
  port modes and types (`real` ports included) and generics set by
  parameter overrides.
- Verilog modules can be instantiated from VHDL as `entity work.name`,
  bound to components, or bound through VHDL configurations.  SystemVerilog
  `bind` can target VHDL entities.
- A component instantiated without a binding indication is bound to the
  entity of the same name in the work library, else in a library named in a
  library or use clause of the architecture or its entity, else in any other
  loaded library in name order; a Verilog module of that name is used only
  when there is no such entity (same search order, then every library). The
  result does not depend on which other top-level units or libraries are
  loaded.
- Types of a VHDL package can be imported into SystemVerilog.  VHDL
  record ports can be connected from Verilog.  Hierarchical references
  from Verilog can read VHDL signals, and VHDL external names can traverse
  Verilog scopes and generate blocks to read SystemVerilog signals (with
  `'event`) and Verilog parameters.
- Hierarchical names at the boundary have one level per instance:
  `'path_name`, `%m`, waveform scopes, coverage scopes and `--netlist`
  modules agree.
- `std_ulogic` / `std_logic` ports connected to Verilog nets preserve
  strength in both directions across `in`, `out`, and `inout` ports:
  VHDL `'0'`, `'1'`, `'Z'` map to strong `0`, strong `1`, and `z`;
  VHDL `'L'`, `'H'`, `'W'` map to weak `0`, weak `1`, and weak `x`;
  VHDL `'U'`, `'X'`, `'-'` map to strong `x`; and Verilog net values
  with strength below strong (`pull`, `weak`, etc.) map back to `'L'`,
  `'H'`, `'W'` while strong and supply values map to `'0'`, `'1'`, `'X'`.

## Constrained random

- `randomize()` and `randomize() with`, `rand` and `randc` (including
  struct members and static `rand` properties), `rand_mode`,
  `constraint_mode` (including static modes), `soft` constraints and
  conditional `disable soft`, `solve ... before`, `std::randomize`
  (including arrays, associative arrays and members), `inside`, per-value
  `dist` weights (including under `if`/`foreach` and over solver-sized
  arrays), implications, `<->`, `foreach`, `unique`, and array reductions
  (`sum`, `product`, `and`, `or`, `xor`) over solver-sized arrays.
- Exact uniform sampling via a staged solver (rejection sampler, BDD and
  SAT bit-blasting stages in front of finite-domain search) with
  per-component decomposition, incremental sums, soft-constraint
  relaxation, and per-process random streams (IEEE 1800 18.13-18.15).
- Variables and dynamic-array/queue elements wider than 64 bits, arrays
  of packed structures with random indexes, more than 64 constraint
  blocks, and staged solving for function calls with random arguments.
- `--check-crv` lowers all constraint code at elaboration;
  `NVC_CRV_STATS=1` prints solver statistics; `NVC_CRV_ENGINE` selects a
  stage (`auto`, `dfs`, `reject`, `bdd`, `sat`); `NVC_CRV_SKIP` ignores
  constraints by index to debug a failing randomisation.

## DPI, VPI and VHPI

- DPI-C: `import "DPI-C"` functions and tasks with scalar, string,
  `chandle`, packed vectors of arbitrary width, fixed unpacked arrays and
  open arrays.  Shared libraries are given with the repeatable `--sv-lib`
  option.  `export "DPI-C"` calls back into the design with the scope
  functions of `svdpi.h`.  `--dpi-stubs=FILE` generates C stubs for
  DPI-exported subroutines when linking foreign code on Windows.
- VPI: `cbValueChange` on values held in memory, the class model
  (`vpiClassVar`, `vpiClassObj`, ...), dynamic arrays, queues, associative
  arrays and enumeration typespecs.  Extensions are declared in
  `vpi_ext_nvc.h`: `vpi_nvc_connections` (what drives a signal),
  `vpi_nvc_set_diag_cb` (every assertion or report message),
  `vpi_nvc_set_stmt_cb` and `vpi_nvc_stmt_breakpoint_add` (statement
  breakpoints), `vpi_nvc_object_members`, `vpi_nvc_dynamic_type`,
  `vpi_nvc_object_valid`, `vpi_nvc_object_at` and `vpi_nvc_pin`.
- `--load` can be repeated to load several VHPI or VPI plugins.

## Assertions

- SystemVerilog concurrent and immediate assertions: sequences,
  properties, `assert`, `assume`, `cover`, `expect`, `disable iff`,
  default clocking, local variables, the sampled value functions,
  assertion modules attached with `bind`, and assertion control tasks.
  Not every form is accepted yet.
- PSL in VHDL-2008 and VHDL-2019: verification units bound to an entity,
  architecture or instance, parameterised sequences and properties,
  `forall` and `for` replication, SERE and LTL operators, and the
  built-in functions `prev`, `next`, `stable`, `rose`, `fell` and
  `nondet`.
- The VHDL-2019 `STD.ENV` PSL subprograms (`PslIsCovered`,
  `PslAssertFailed`, ...).

## VHDL

- Support for VHDL-2019 features such as nested packages, generic-mapped
  package headers, composite types of protected and file types, protected
  types with generics, anonymous types in interface declarations, range
  record expressions, and array-element mode views.
- Many parser, semantic and library conformance fixes found with the
  VHDL conformance suites, plus `force`/`release` on integer signals.
- `-e lib.unit` accepts a library qualified name.
- Large memories in VHDL testbenches: model them with a variable in a
  process or a protected type, not a signal (a signal keeps three copies
  of its value plus per-element state).  A dense array variable works up
  to 2 GiB; one above about 1 GiB needs a larger heap (`-H`, the error
  suggests a size), and the default initialisation touches every page,
  so a 512 MiB variable costs about 580 MB of memory.  For a larger or
  sparse address space use a model that allocates storage only for the
  locations written, such as the OSVVM MemoryPkg (`NewID`, `MemWrite`,
  `MemRead`): 20,000 random writes over a 2^32-word space run in under a
  second in about 400 MB.  An object above 2 GiB is a "sorry" error that
  names it.

## Lint

- `--lint[=RULES]` reports legal but suspicious VHDL and Verilog code as
  warnings tagged with the rule, such as `[lint:width]`.  Nothing is
  checked without the option.
- Rules: `unused`, `undriven`, `latch`, `width` (Verilog), `sensitivity`
  (VHDL), `partial`, and the Verilog rules `implicit-net`, `blocking`,
  `case-default`, `unconnected` and `multidriven`.  `--lint=list` prints
  them.  `--lint=all,-width` selects rules.
- A comment `// nvc lint_off RULE` (Verilog) or `-- nvc lint_off RULE`
  (VHDL) on the line or the line before suppresses a rule.
- Some rules offer a fix as text edits.  Lint carries on after a syntax
  error.
- `--messages=json` prints each message as a line of JSON with level,
  text, rule, range, related locations and fixes.  The language server
  reads it.

## Coverage

- `--cover` works for Verilog and SystemVerilog and for designs that mix
  them with VHDL.  Each module instance and generate block is a scope at
  its path, with statement and branch items.
- `--cover=assertion` (included in `all`) collects assertion coverage
  across VHDL `assert`, PSL `assert`/`assume`, and SystemVerilog
  concurrent (`assert property`, `assume property`, `expect`) and
  immediate (`assert`, `assume`, deferred `#0` and `final`) directives,
  recording attempts, passes, vacuous passes, failures, and disabled
  evaluations across the kernel, RTL islands, and the fast SystemVerilog
  engine.  SystemVerilog `cover property`, `cover sequence`, and
  immediate `cover` directives are recorded under `--cover=functional`
  alongside PSL `cover`.
- The HTML report adds an `Assertions` tab and summary column, and
  `--cover-export --format=json` exports structured JSON coverage
  totals, instances, assertions, and functional cover points (alongside
  `xml` and `cobertura`).
- The XML export marks module scopes with `kind="module"`.
- `toggle` counts each bit of the nets, variables and ports of a module or
  generate block as `name[i]`, with `count-from-undefined`,
  `count-from-to-z` and `include-mems` as for VHDL.
- `--cover=fsm-state` collects state coverage (`COV_ITEM_STATE`) for
  Verilog/SystemVerilog FSM state registers (`enum` and `localparam`
  binary/one-hot encodings) across all simulation engines, ignoring `x`/`z`
  states and exporting `BIN_STATE.<name>` bins to XML and HTML reports.
- The specification file (`--cover-spec`), the exclude file, `--cover-merge`
  and the HTML report work on Verilog names, which are compared without
  regard to case.  `// coverage off` and `// coverage on` turn coverage
  off and on for the lines between them.
- Expression and condition coverage (`--cover=expression`) covers
  Verilog/SystemVerilog logical, relational, equality, 1-bit bitwise, and
  reduction expressions across all simulation engines, respecting
  short-circuiting and 4-state `x`/`z` operands.
- Statement and branch coverage covers SystemVerilog packages, `$unit`, and
  class methods (including parameterised class specialisations) as well as
  modules and generate blocks, across all simulation engines.
  `covergroup` functional coverage works everywhere.

## Netlist, scan and tool interfaces

- `--netlist` writes a block schematic of an elaborated design as Yosys
  JSON, for netlistsvg and compatible viewers.  `--top-only` and
  `--depth=N` limit the levels.  Large arrays are written as `memories`.
  The output is the same from one build to the next.
- `--netlist --evidence` adds what a clock domain analysis needs: process
  class, clocks and edges, asynchronous controls, per-output dependencies
  and signal attributes (`async_reg`, `keep`, `cdc_*`).
- `--scan` prints, as one line of JSON per source file, the design units
  the file provides and requires, without needing any library.
  `--symbols` adds declarations and references, `--fsm` extracts
  enumeration state machines, and `--recover` enables error recovery for
  partial results.  All are meant for editors and language servers.
- Gate-level and post-synthesis netlists: `specify` module path delays
  (IEEE 1800 30: simple, edge sensitive and state dependent paths, `ifnone`,
  delay lists of 1, 2, 3, 6 or 12 values, `min:typ:max`, `specparam` values,
  `PATHPULSE$` reject limits) and timing checks (IEEE 1800 31) are
  evaluated by default.  A path delay replaces a shorter distributed delay
  at the output, the larger is used (30.6), and a pulse shorter than the
  reject limit (the delay unless `PATHPULSE$` says otherwise) is rejected.
  `--delay=min|typ|max` chooses the value of every `min:typ:max` expression
  (delays of gates, nets, assignments and statements, paths, parameters;
  default `typ`; widths use `typ` when a unit is analysed).
  `--no-timing-checks` skips the checks and their notifier updates
  and keeps the path delays; `--no-specify` ignores the whole block.  They
  are elaboration options (also accepted globally).  The delayed reference
  and data signals named by `$setuphold` and `$recrem` (31.9) are always
  driven: copies of the signals of the check, delayed by the least amounts
  that make the limits non-negative when a limit is negative (limits that
  need a module parameter are not examined; a one-bit signal or bit select
  with none named gets an implicit one, a vector does not), and plain copies with either
  option.  A check with a delayed signal runs on the delayed events with
  the same window (31.9.1): conditions are read, violations reported and the
  notifier toggled at the delayed time (31.9.2, 31.9.3).
  `$setuphold` and `$recrem` check one window around the reference
  event, `-setup < data - ref < hold` (31.4: open at the hold limit, and at
  the setup limit unless it is zero, so a negative limit gives a window exclusive of both end points, 31.9.1), and `$width`, `$period` and `$skew`
  are implemented (31.4.1, 31.4.4, 31.4.5); `$timeskew`, `$fullskew` and
  `$nochange` are ignored with a warning.  Such a signal passes any pulse and
  its driver stays in the
  kernel.  The first value a signal takes at time zero, out of the x or z
  it starts with, is not an event for a timing check, so an input tied to a
  constant does not report violations against changes just after time zero
  (a change from x to 1 is otherwise a posedge, 9.4.2).  The same holds for
  a change out of the zero a two-state variable starts with (a `bit`, or
  a variable with `--2state=all`); `--strict-timing-checks` at run time
  counts them as events.  The path delays of an
  instance are kept in its output port connection, not in the body shared
  by instances, and are applied by a kernel process of the instance:
  the RTL islands and svsim match the kernel because the delay of a path
  depends on the changes of its source inside a time step, zero-delay
  glitches included: the logic of a module with paths, of the modules
  beside it and of the combinational processes above it stays in the
  kernel (not in islands or svsim).
  A condition may read input ports, constants and the nets and
  variables of the module (a whole packed net or variable, not a memory).
  Not supported yet: paths to inout ports, in modules instantiated from
  VHDL, from sources that are not input ports and with a condition that
  reads anything else are ignored with a warning; an output port with paths connected to a variable or a
  concatenation, and an error limit different from the reject limit in
  `PATHPULSE$`, are reported as not supported (use `--no-specify`).
- SDF back-annotation (IEEE 1497): `--sdf=[SCOPE=]FILE` (repeatable) or
  `$sdf_annotate` in an `initial` block applies the delays and timing check
  limits of an SDF file to a netlist at elaboration, in every engine:
  `IOPATH` (with `COND`, `CONDELSE`, edges), `DEVICE`, `PATHPULSE`,
  `INCREMENT`/`ABSOLUTE`, `INTERCONNECT`/`PORT`/`NETDELAY` as inertial input
  delays, and the `SETUP`, `HOLD`, `SETUPHOLD`, `RECOVERY`, `REMOVAL`,
  `RECREM`, `WIDTH`, `PERIOD` and `SKEW` limits, negative ones included.
  `--sdf-log=FILE` keeps every diagnostic, `--sdf-strict` makes mismatches
  errors, `--no-sdf` ignores `$sdf_annotate`.  Guide with command lines,
  cell library requirements and testbench advice:
  [GATE-LEVEL.md](GATE-LEVEL.md).

## Debugging and waveforms

- Runtime hooks for debuggers: variables of subprogram frames, call
  stack, breakpoint sites, process-limited stepping and signal loads.
- `--debug-stmts` instruments statements for source line breakpoints and
  stepping.
- `--surfer` starts the Surfer waveform viewer connected to the
  simulation, using the nvc-surfer plugin.
- `--wave-flush` keeps the FST file written by `--wave` readable while
  the simulation runs.  FST value-change blocks are compressed on a writer
  thread and island signals are read directly.
- `--dump-arrays` also dumps SystemVerilog memories (unpacked arrays of
  vectors) in every engine, as FST scopes of SystemVerilog array type, within
  the size limits of `--dump-arrays-bits` (1M bits per array, 16M in total);
  an exact `--include` dumps one memory whatever its size.  Only the elements
  which changed are written.
- `--status-file=PATH` writes periodic JSON snapshots of the simulation
  time and wall time to PATH from a background thread while the
  simulation runs, for progress displays in editors and scripts.

## Simulation speed

- SystemVerilog simulation engines (`--sv-engine=auto`, default): for
  each SystemVerilog subtree, elaboration chooses among the static
  whole-design core engine (`core`, flattening qualifying synchronous
  subtrees into word-level 4-state/speculative-2-state dataflow
  partitions), the fast cone engine (`fast`, compiled chunks over flat
  state, skipping unchanged flip-flops), and RTL islands (`islands`),
  storing the choice with the elaborated design.  `--sv-engine=core`,
  `--sv-engine=fast` and `--sv-engine=islands` (or `NVC_SV_ENGINE`)
  force one of them.  Waveforms, VPI/VHPI plugins, DPI, `force`/`release`
  and the debugger work with all three.  `--stats` and `NVC_SVSIM_STATS`
  print engine statistics.  With `--wave` on very large designs `--sv-engine=fast` can be
  faster than the core engine; try both.
- Reduced signal visibility (`--access=auto`, default): signals that no
  process, VPI/DPI call, waveform or debugger request needs are not kept
  as separate kernel signals.  `--access=full` (or `NVC_ACCESS=full`)
  keeps every signal observable; `--load`, `--debug-stmts` and Tcl imply
  it.  `--access-file` reads visibility globs and `--access-report` lists
  each signal's visibility.
- RTL islands (`--rtl-islands=hier`, default): clocked and combinational
  processes of RTL code (VHDL and SystemVerilog) are fused into compiled
  functions per instance, with shared clock-copy leaders, huge-page arenas
  and post-reset kernel memory release (`NVC_ISLAND_MEM_RELEASE=0`
  disables it).  VHDL keeps exact delta-cycle semantics; SystemVerilog
  islands follow IEEE 1800 per time step.  `--rtl-islands=off` disables
  islands as the reference mode, `--dump-islands` prints the partition
  summary, and `--no-island-fast` (`NVC_ISLAND_FAST=0`) disables fast
  island dispatch.
- Speculative two-state islands, on by default: an island whose values
  are all `'0'`/`'1'` (0/1) switches to a packed two-state variant and
  goes back to the four-state code as soon as another value appears, with
  the same results.  `--no-island-spec` (elaboration or run) or
  `NVC_ISLAND_SPEC=0` turns them off.
- Opt-in two-state mode (`--2state=off|islands|all`, `NVC_2STATE`) and
  multi-threaded simulation (`--threads=N|auto`, `NVC_THREADS`).
  With two-state on, each plain `always @(...)` block that waits only on
  level events runs once at time zero in the kernel, the RTL islands and
  the fast engine, as the change from x does in four-state;
  `--no-2state-time0` (`NVC_2STATE_TIME0=0`) turns it off.
- Persistent relocatable AOT LLVM JIT cache (`--jit-cache={on,off,clear}`,
  `--no-jit-cache`, `--jit-cache-dir`, `NVC_JIT_CACHE_DIR`,
  `NVC_JIT_CACHE_LIMIT_MB`, `NVC_JIT_WORKERS`, `NVC_JIT_CACHE_DRAIN`) with MIR-based cache keys
  and hot-function persistence across runs, plus parallel lowering at
  elaboration with persisted lowered MIR (`NVC_LOWER_THREADS`,
  `NVC_ELAB_MIR`).
  `NVC_JIT_CACHE_DRAIN=<seconds>` (default off) makes the exit wait for the
  queued compiles, which are otherwise dropped, so one run warms the cache of
  a large design; use it to prime a cache or to benchmark a warm one.
- `--fast-compile` (`NVC_FAST_COMPILE=1`) lowers cold compile time for short
  tests by compiling JIT functions at LLVM `-O0`, disabling elaboration
  precompilation and Tier-2 superblocks, and isolating `-O0` MIR cache entries
  from `-O2` entries.  `--jit-tier2={auto,on,off}` (`NVC_JIT_TIER2`) controls
  lazy runtime Tier-2 two-state `svcore` superblock compilation (default `auto`
  after 2,000 active clock edges; `on` lowers the threshold to 4 edges; ignored
  when `--fast-compile` is active).
- Output of the processes of a delta cycle is written in a stable order
  by default (`--report-order=stable|immediate`, `NVC_REPORT_ORDER`).

## Windows

nvc-sv builds and runs on Windows x64 with MSYS2.

## Names, environment and folders

- The program is `nvc-sv`.  The files are in `lib/nvc-sv`,
  `libexec/nvc-sv`, `share/nvc-sv` and `include/nvc-sv`, with `nvc-sv(1)`
  and `nvc-sv.pc`, so nvc-sv and nvc can share a prefix.  The VHDL
  library `nvc`, the `nvc lint_off` comment, the plugin names and the
  `NVC_` variables keep their names.
- `NVC_SV_<NAME>` is read first and `NVC_<NAME>` as a fallback.
- Libraries installed with `nvc-sv --install` are in `~/.nvc-sv/lib`.
  `~/.nvc/lib` is not read.
- `nvc-sv --install libero` compiles the Microchip Libero simulation
  libraries of every family for each configured VHDL standard, from the
  vendor install found through `LIBERO` (or `ACTEL_SW_DIR`), so designs
  that instantiate those cells can be simulated.
- Started through a link called `nvc`, the program prints the upstream
  `--version` format, so VUnit and cocotb keep working.
- An installed tree can be moved: the libraries are found relative to the
  program, also through symlinks.

| What | Location |
|---|---|
| State of the extension and runner | `~/.local/state/nvc-sv/` (or `$XDG_STATE_HOME`) on Linux, `%LOCALAPPDATA%\nvc-sv` on Windows, one folder per project; `DIR/.nvc-sv` with `--state-in-project` |
| Libraries from `nvc-sv --install` | `~/.nvc-sv/lib` |
| Standard libraries and UVM in a package | `<package>/lib/nvc-sv` |
| Install scripts of `nvc-sv --install` | `<package>/libexec/nvc-sv` |
| Examples, UVM sources, recording packages | `<package>/share/nvc-sv` |

## Known limits

[TODO.md](TODO.md) has the full list.  The main ones:

- An `@(posedge v)` waiter can miss a 0, 1, 0 pulse made inside one
  activation of an `always_comb` or `always_latch` process.
- With `--access=auto` (the default), a signal that nothing in the design
  reads or writes may be optimised away and unavailable to VPI/VHPI or
  Tcl; use `--access=full` when full run-time visibility is needed.
- A VHDL object (variable, constant, protected type member) is limited
  to 2 GiB and a signal to 2^31 sub-elements; there are no sparse VHDL
  arrays (see "Large memories" under VHDL above).
- SystemVerilog RTL islands follow IEEE 1800 per time step rather than
  per delta cycle; `--rtl-islands=off` is the exact reference mode.
- SystemVerilog support is large but still evolving.  Report what you
  find with a small example.
