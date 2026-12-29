# TODO

Known limits of nvc-sv 0.30.0.  In each section the limits that can give a wrong result come first, then the
features that stop with a "sorry" message or are ignored with a warning.  Please report anything else you find
with a small example.

## SystemVerilog

- IEEE 1735 encrypted IP: only user-supplied keys are supported (no built-in keys or external license-server checkouts). Legacy ciphers absent from mbedTLS 3.x (`blowfish-cbc`, `cast128-cbc`, `serpent-cbc`, `twofish-cbc`, `elgamal`) stop with a `"sorry"` diagnostic. External `rights_block` `license` directives stop with a `"sorry"` diagnostic.
- Sparse unpacked arrays (`--sparse-threshold` / `NVC_SPARSE_THRESHOLD`) support one- and multi-dimensional fixed-size unpacked arrays of integral elements (including >64-bit wide vectors and packed structs) and `real`/`shortreal` elements, `package` and `$unit` scope variables, constant `'{default: c}` declaration initialisers, procedural code, continuous assignments (RHS and undelayed LHS), `always_comb`/`always_latch`, `input` port actuals, `@(mem[i])`/`wait`, hierarchical element reads/writes, `$readmem*`/`$writemem*`, VPI by-index/lazy-iterator access, and UVM HDL backdoor check/read/deposit. Remaining disqualifiers (whole-array operations, partial slices, non-default initialisers, delayed continuous assigns, output/inout/ref ports and subroutine arguments, `force`/`release`/`assign`/`deassign`/`$deposit`, SVA/constraints, virtual interface members, dynamic/unpacked-struct/class elements) fall back to dense storage below 2^31 bits or stop with a "sorry" above it. Sparse arrays are not dumped to waveforms (`--wave` prints a warning), and VPI `cbValueChange` callbacks and force/release (`vpiForceFlag`/`vpiReleaseFlag`, `uvm_hdl_force`/`uvm_hdl_release`) on sparse arrays return a "sorry" error.
- A method or constraint of a class defined outside of the class must come before the next module, interface, program or
  package that follows the class at compilation-unit scope: the class is stored when that description begins, so a later
  definition is rejected with a sorry.
- The initial value of a variable that calls a function which reads a hierarchical name in an instance created
  later (`int x = get();` with `get` returning `u.cnt`) stops with "u has not yet been elaborated": only a
  hierarchical name in the initialiser itself or in the class it constructs (a covergroup) delays the
  initialisation until the instances exist.
- A covergroup with a clocking event declared at compilation-unit scope (outside any module, interface or
  package) is rejected with a sorry, as in a package: its sampling process has no scope to go in.
- LLVM 18 (Ubuntu 24.04): `vlog_wide_inline4` aborts in the LLVM backend ("Do not know how to promote this operator's operand") on a wide-integer operation; it passes with LLVM 22. All other regress tests and unit checks pass with LLVM 18 and GCC 13.

- always_comb event deferral: an `@(posedge v)` or `@(negedge v)` waiter misses a pulse (0 -> 1 -> 0) that an
  always_comb/always_latch process makes within one activation, because the edge trigger is evaluated against
  the final value.  Plain `@(v)` waiters do resume (IEEE 1800-2017 9.4.2).  Pinned by test svcombposedge1.
- A Verilog module whose ports alias each other (jumper, port expression or alias) cannot be connected to an inout
  port of a VHDL entity instantiated from Verilog: it stops with "sorry, aliasing two ports together is not
  supported when ...".  The value of such a port is the effective value of the Verilog net, which includes what
  the module itself drives onto the net, and the hub converters cannot exclude that echo.  Under a VHDL top level
  it works.  Diverges from the plain pure-Verilog case only in this one topology.
- Variable output port connected to a net (IEEE 1800-2017 23.3.3: a continuous driver of the net): the port is
  aliased to the net unless the parent also drives that net (including via a sibling assign, gate, or
  instance/inout connection).  When the other driver is a continuous assignment through a hierarchical name from
  another module (`assign top.w = ...`), a procedural write to the variable is lost as soon as that driver
  changes: the net is resolved again without it.
- The key of a class specialisation is made from the folded constant value of the parameters: unary,
  arithmetic, shift, bitwise, logical, comparison, cast, conditional (`?:`), `$clog2` and `$size` expressions of
  other parameters.  A parameter given by anything else, such as a function call (`localparam int A = f(2)`), gives
  a specialisation that depends on where it is written: `C#(A)` is then not the same type as `C#(3)` and does
  not share its static members.
- SystemVerilog RTL islands (the default) follow IEEE 1800 per time step rather than per delta cycle: an
  `always_comb` block with a `unique`/`unique0`/`priority` `case` can re-report a violation when none of its inputs
  changed, an `always @*` whose only input event was a zero-width glitch can keep its initial X, and the time-0
  order of `always_comb` blocks can differ from `--rtl-islands=off` (the exact reference mode).
- `$fatal` (and a failed constant function) inside a function evaluated while elaborating, such as the value of a
  parameter, is shown as a warning ("ignored $fatal during elaboration") and evaluation carries on; IEEE
  1800-2017 13.4.3 does not allow system tasks in a constant function so a conforming program does not rely on
  either behaviour.
- A for-generate loop whose iterations share one compiled body: a parameter of the loop body that is read
  from outside through a hierarchical name (`g[3].Q`) and is computed with anything other than arithmetic,
  comparison and conditional expressions of the genvar (a function call, a concatenation, ...) is a sorry
  ("the value of this parameter of a generate block shared by the iterations of a loop cannot be found from
  outside the block").  `NVC_GEN_SHARE=off` compiles each iteration on its own and avoids it.
- Bidirectional pass switches `tran`, `rtran`, `tranif0`, `tranif1`, `rtranif0` and `rtranif1` (IEEE 1800-2017
  28.8) are a sorry ("switch primitives are not supported").  The MOS switches (`nmos`, `pmos`, `cmos` and the
  resistive forms) and `pullup`/`pulldown` are supported.  A MOS switch still accepts an optional drive strength,
  which the IEEE 1800 grammar does not allow.
- Conditional compilation with an expression (`` `ifdef (A && B) ``, IEEE 1800-2023 22.6) is a sorry.
- `--sv-engine=core` compile reuse: partition boundaries and state offsets are global, so a one-line edit in one module changes the cache key of about 40% of the units on C906 (583 of 917 keep their key) although 915 keep their shape; stable partitioning and a stable state layout are needed for incremental recompiles. Identical repeated subtrees (C910: 59% distinct by content, 46% by shape) would need a base-pointer argument per unit.
- `--sv-engine=core` remaining follow-ups:
  - compile pipeline and portability: emitted `core_bc` objects are now loaded through the standalone `LLVMOrcLLJIT` loader (`src/svcore/core-loader.c`, decoupled from `jit-code.c`), while cold compilation tuning for Windows targets remains open;
  - remaining whole-cell cut-outs for vendor netlist cells with mixed `initial` blocks (`SRL16E`, `DSP48E1`), `inout` pads, or unsupported gates (`OBUF`) (see Gate level and SDF below);
  - waveform dumping of ports connected to expression actuals (such as concatenations or slices): core regions
    currently dump extra expression-port names compared with the common dumper path.
- An associative array with an aggregate (struct, unpacked array, queue, dynamic array) or wide (>64-bit) key is still a sorted array; inserting a non-ascending key or deleting copies the array (integral, class, wildcard and string keys use a pool-indexed AVL tree with O(log n) insert/delete/lookup).
- randsequence: a recursive production and `rand join` of more than three productions are a sorry.
- VPI: an element of an array of interface ports with more than one unpacked dimension (`sv_if p[2][3]`)
  cannot be selected through the port (`vpi_handle_by_index`, `p[1][2]` in `vpi_handle_by_name`); the
  port's `vpiActual` and its IO declaration's range (first dimension) are available.
- VPI: a value put on a net (`vpi_put_value` with no delay or a delay, not a force) is kept while a continuous
  assignment without a delay runs again with the value it had, and the whole net takes the value of its
  drivers when one of them changes value (IEEE 1800-2017 38.34).  A driver with a delay (`assign #1 o = ...`, a
  gate with a delay) still takes the value put back when its transaction matures with the value it had, and
  then gives a value to its own bits only; the same in every engine.
- VPI: a zero-delay put in inertial or transport mode made before the time-zero processes start waits for the
  time-zero delta cycles to settle only on a SystemVerilog object (NVC_VPI_T0_SCHEDULE, on by default); on a
  VHDL object it is made at once as before.
- Covergroups: a sized array of transition bins (`bins t[2] = (1 => 2), (3 => 4);`) and a few other rare bin
  forms are a sorry naming the form.
- Limits found by the front-end crash fuzzer of 2026-12-16, not fixed yet:
  - A top-level module with interface ports is an error (IEEE 1800-2017 23.3.3.4); there is no option to
    create its interfaces implicitly.

## Constrained random

Own tests are in test/regress/svcrv* and test/regress/crv*.

- `rand real` and real operands in a constraint (IEEE 1800-2023): not supported; rejected with a diagnostic.
- `**` in a constraint: a constant exponent is expanded to multiplications (also a negative one), the power
  of two with a variable exponent is a shift; any other variable exponent, and `**` on a value wider than 64
  bits, is a sorry.
- A function called in a constraint with a random variable as an argument uses staged solving for up to 8 scalar
  integral non-`randc` non-`static` arguments; other forms (an array argument, for example) warn and evaluate
  the call with the current values before solving.
- A foreach constraint over a queue of queues or a dynamic array of dynamic arrays that is not a `rand` property
  of the object is a sorry.
- Non-integral or array `static` `rand` variables warn and are not randomized, so a constraint on them can make
  randomize() fail (scalar integral `static` `rand` properties are randomized and share `rand_mode()` across
  objects).

## Gate level and SDF

- `--sv-engine=core` on netlists: statement-level cut points now keep cells with delayed continuous assigns (`assign #100`), procedural `assign`/`deassign` or `force`/`release` (such as `glblGSR` blocks), or intra-assignment delays (`RAM64M`) inside their core region, ejecting only those statements to the kernel.  Cells with `initial` blocks that mix procedural assignments with delays or tasks (`SRL16E`, `DSP48E1`), `inout` pads, or unsupported gates (`OBUF`) are still cut out as a whole; in addition, per-instance kernel processes emitted for ejected `assign #100` / `glblGSR` statements still cross the boundary on every FF toggle and are not yet shared across identical primitive instances.
- Forced `--sv-engine=core` on a vendor-cell netlist where every remaining FF is a cut-out cell still crosses the region boundary on every clock edge for thousands of LUT outputs; under default `--sv-engine=auto` such 0-FF combinational-only regions are skipped so the netlist stays in `--sv-engine=fast`.

See GATE-LEVEL.md.

- Module path delays in a Verilog module instantiated from VHDL are ignored, with one warning for each module.
- A module path delay to an `inout` port, or with a condition that reads anything other than input ports,
  constants and whole nets and variables of the module (for example an element of a memory), is ignored with a
  warning.
- A `PATHPULSE$` specparam with an error limit different from its reject limit is a sorry (use `--no-specify`).
- Timing checks ignore the first value of a signal only at time zero: a tied input that reaches the check through a
  delay (an SDF interconnect or port delay, `assign #1`, a buffer cell with a path delay) still changes from x to
  its value after time zero and that change is an edge.  A rule of "the first known value of a bit is not an event"
  would cover it, at the cost of a flag per watched signal.  For a level event on a part of a packed variable the
  table-driven stage looks at every bit of the variable and the process fallback at the bits of the part.
- A two-state variable starts at zero, so at time zero a timing check cannot tell its first value from a real edge:
  a change away from zero at time zero is never an event, which also hides real ones, such as `r = 0` followed by
  `r = 1` at time zero or the second rise of 1, 0, 1.  A variable that only RTL processes write starts at zero with
  `--2state=islands` without being two-state, and its first change at time zero is still an event.  So is that of
  a four-state net that copies a two-state variable, such as `wire w = b;`, when the net takes the starting zero
  first and then follows the variable to 1 at time zero, which depends on the order of the processes and differs
  between the engines: for a variable or net `always_comb` copies from a variable another process sets at time
  zero, the RTL islands and svsim see one change from x, the kernel, the fast engine and the core engine two
  (the core engine agrees with the kernel).  `--strict-timing-checks` counts every change at time zero as an
  event.
- SDF back-annotation, remaining limits (each is a warning or a message, not a crash):
  - `NOCHANGE` and `BIDIRECTSKEW` entries are not applied (a warning); `$timeskew`, `$fullskew` and `$nochange`
    checks are not modelled (a warning each), so there is nothing to annotate.
  - The two ports of an SDF check are taken as data event first, reference event second (for `SKEW` and
    `RECREM` too); IEEE 1800-2017 Table 32-2 does not give the order and IEEE 1497 is not at hand, so
    this is unchecked.
  - `RETAIN` entries and pulse limits given with delay values (`PATHPULSE` inside a delay list) are ignored
    (one message with the counts); `PATHPULSE` entries of their own are applied.
  - `$sdf_annotate` calls outside an `initial` block or with a file name
    that is not a constant string are ignored with a warning (use `--sdf`).  Its `config_file` argument is not
    supported (a warning), one log is written for the whole run (`--sdf-log`, else the first `log_file`), and
    the instance is a hierarchical name looked up from the calling module outwards (a name starting with the
    calling module or an enclosing instance denotes it); a name that starts at another top level is not found.
  - SDF needs the paths and checks to exist in the cell library: it cannot create them, and it annotates
    SystemVerilog and Verilog instances only.

- `--sv-engine=core` with `--wave` feeds the nets which only the dump reads straight from the state of the engine to the waveform (no kernel signal write, no event, no watch callback) and marks changed state words directly at write sites (`NVC_SVCORE_WAVE_DIRTY=0` restores the producer-indexed scan when debugging).  On very large designs `--sv-engine=fast` can still be faster with `--wave`.
- The direct feed to the waveform (`NVC_WAVE_DIRECT=0` turns it off when debugging) is not used for: memories and arrays dumped with `--dump-arrays` and nets written by VPI/DPI/force (writable), ports and nets shared with a port, a net which a dump variable shows as a bit or part select, and any design simulated with `--threads` above one (the users of a signal may then run on any thread).  Those nets keep the kernel path.  A net which gains a reader at run time (a VPI value change callback, a VPI/Tcl read, a hierarchical name bound late) leaves the direct feed for good and is written to its kernel signal once first.
- Run variants of the lowered design (`--wave` with the static engine, `NVC_2STATE`, `--load`, `--access` given to `-r`): the first run with new options lowers the whole design the way the elaboration does and writes it, which costs about as much as the lowering it replaces and once more the load; `-e ... -r` in one command with such run options keeps nothing (the elaboration defers the lowering to the run).  The interactive commands (`-i`, `--do`) do not make variants.

## Mixed VHDL and SystemVerilog

- A VHDL external name (`<< signal .top.u.x : ... >>`, `<< constant ... >>`) can refer to a Verilog net or
  variable of an integral type and to a parameter; one that refers to a Verilog unpacked array, unpacked
  structure or union, class or subprogram is a sorry.
- A SystemVerilog hierarchical reference into VHDL can name a signal of type `std_logic`, `std_logic_vector` or
  `integer`, or such an element of a record signal (`u.r.b`); a whole record signal or a signal of another type
  is a sorry.
- Through VHPI, inside a Verilog module instantiated as a VHDL component, unpacked structures and unions, events,
  class and chandle variables and parameters are not visible (looking one up is a sorry), the value of a whole
  unpacked array of vectors or reals is only read and put through its elements, only the propagating put modes
  (deposit, force, release) are supported, and a cocotb write to a Verilog string cannot be longer than the
  string was when the handle was made (cocotb sees a VHDL `string`, which has a fixed length).
- Through VPI with a Verilog top level, a VHDL entity instantiated by a Verilog module is a `vpiForeignInst`
  (not a `vpiModule`): it is returned by `vpi_iterate()` with `vpiForeignInst`, `vpiInstance` or
  `vpiInternalScope` and by `vpi_handle_by_name()`, and Verilog instances below it are visible, while its
  VHDL ports and signals are only visible through VHPI.

## Formal synthesis

- `--emit-formal-rtlil` / `--emit-formal-sv` cover a subset of SystemVerilog SVA and VHDL PSL for SymbiYosys; unsupported constructs stop with a `"sorry"` diagnostic rather than emitting an approximate monitor.
- SVA local variables with finite bounded lifetimes up to `min(4, M)` (and fixed-delay cores up to `M`) use static K-slot duplication; general, sparse or unbounded overlapping local-variable cores use an `M`-slot pool selected by `--formal-lv-slots=M` (default 8, range 2..64) with V3 in-order circular FIFO for exact fixed-latency single-retire shapes or V1 lowest-free out-of-order slots for all general/unbounded/variable-latency shapes, and a mandatory `$assert(!lv_pool_overflow)` (never `$assume`). Overflow fails the assertion when more than `M` concurrent attempts are live. LV-free unbounded prefixes and suffixes are split into M4 automata. Unbounded local-variable sequences in implication/followed-by antecedents require `first_match` (or exact goto `[->m]`); unbounded repetition with branching local-variable updates or multi-match bodies, range/non-Boolean goto/non-consecutive repetition, and local variables combined with multi-clock `iff` or liveness still stop with a clean `"sorry"`.
- Multi-clock PSL properties are not supported and stop with a clean `"sorry"` (multi-clock SystemVerilog SVA is supported with global `$ff` edge-pulse promotion; more than 8 distinct clocks in one property is a `"sorry"`).
- A clocking event with `iff` is supported for safety/cover SVA monitors; it stops with a clean `"sorry"` when combined with SVA local variables or liveness properties.
- Procedural concurrent assertions are supported in `always`/`always_ff` blocks with a single top-level event control, module-scope expressions and static `if`/`else-if`/`else`/`case`/`casez`/`casex` path conditions (including inferred clocks and default/explicit `disable iff`). Assertions in loops, forks, `wait` blocks, nested timing controls, `case ... inside`, automatic/local variables or with an explicit clock different from the inferred procedure clock stop with a clean `"sorry"` in formal synthesis (simulation warns that the assertion is not checked).
- Formal wildcard equality (`==?`, used for `casez`/`casex` path guards) is synthesizable only when the right operand is a literal; other forms stop with a `"sorry"`.
- Bind-attached SVA is synthesizable only for pure-SVA, non-parameterized, unconditional top-level `bind` directives whose checker has no internal RTL or child-module assertions and whose SVA-referenced ports are connected (or have constant input defaults); selective, submodule, transitive, parameterized, RTL-bearing, child-module, or unconnected-port bind-attached SVA stops with a clean `"sorry"`.
- Immediate and deferred assertions inside multi-event, level-sensitive, delayed (including intra-assignment delays), `wait`, or nested timing controls stop with a clean `"sorry"` in formal synthesis.

## VHDL

- VHDL `svcore` dual-mode promotion requires every bound FF and memory bit to be strictly `'0'`/`'1'` and unforced, with no external-name interior observers attached; regions whose state contains uninitialized/unknown bits (including large uninitialized `std_logic_vector` RAMs whose full address space is never written during warmup) remain in exact 9-state Mode B (retried with bounded exponential backoff during reset warmup), because the 4-state core cannot reproduce VHDL 9-state metavalue warnings and `NUMERIC_STD` FALSE-on-metavalue results. Clocked process-local variables with persistent state, latches, and read undriven uninitialized `std_logic` nets also keep a region non-promotable. `--vhdl-engine=auto` currently enables `svcore` fusion only for mixed VHDL↔SV hierarchies (keeping pure-VHDL designs on `vhdl-island`; use `--vhdl-engine=core` to opt in for pure VHDL). Direct 64-bit VHDL inter-region arena bridges and surgical port/process cutouts are supported.
- A signal parameter of array type given by individual association of several elements inside a subprogram body, with non-static choices, with gaps in an unconstrained range, or with an unresolved `out`/`inout` actual also driven directly by the same process is not supported.

- VHDL-1987 (`--std=1987`) is not supported.
- No sparse or large-object storage for VHDL arrays: a variable, constant or protected type member above 2 GiB is a "sorry" error, a signal is limited to 2^31 sub-elements, and a dense array variable is allocated and initialised in full in the simulation heap (`-H`). Use a sparse memory model such as the OSVVM MemoryPkg for large address spaces. Storing large objects outside the heap in demand-zero memory would lift the 2 GiB limit and keep untouched pages free.
- Individual association of a subelement of an element or field of a port whose subtype is not fully constrained (`m(0).v => x` where the element of `m` has an unconstrained field `v`) is a sorry; associate the element as a whole.
- A string literal of an array type whose index type is a generic type (`type t is array (i range <>) of character;` with `generic (type i is (<>))`) is a sorry; an aggregate such as `('a', 'b')` works.
- IEEE package warnings are limited per call site (`--ieee-warn-limit`, default 10); `report` and `assert` statements of the design itself are not.
- PSL support is partial: a property without a clock is a sorry (declare a `default clock`), and the built-in
  function `next()` cannot be used directly in a property.
- A force with mode `in` acts on the driving value like a force with mode `out` (IEEE 1076-2008 10.5.2.1,
  14.7.3): on a port of mode `out`, `inout` or `buffer` it is also seen by the signal connected to the port, where
  only the effective value of the port should change. A `force out` through an external name on a port of mode
  `in` is not reported as an error.
- A port of mode `in` associated with a signal name shares the signal of its actual (`--no-collapse` keeps them
  apart): a `force in` through an external name that elaboration finds only after the port (in an instance bound
  by a configuration declaration or inside an `if` or `case` generate statement after the target, which gives a
  warning), and a force from VHPI or the simulator shell, also change the actual.
- The Quartus `*_pcie_hip` simulation libraries are installed for VHDL-93 only: their sources pass a bit string literal as the operand of `sll` to the overloaded `To_StdLogicVector`, which is ambiguous in VHDL-2008.
