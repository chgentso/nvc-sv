# TODO

Known limits of nvc-sv 0.26.0.  In each section the limits that can give a wrong result come first, then the
features that stop with a "sorry" message or are ignored with a warning.  Please report anything else you find
with a small example.

## SystemVerilog

- Sparse unpacked arrays (`--sparse-threshold` / `NVC_SPARSE_THRESHOLD`) currently support one-dimensional fixed-size unpacked arrays of integral elements up to 64 bits accessed from procedural code, `$readmem*`/`$writemem*`, VPI by-index/lazy-iterator access, and UVM HDL backdoor check/read/deposit; other uses (hierarchical element access from another module, continuous assignments, `@(mem[i])`, multi-dimensional/wide/real elements, whole-array operations) fall back to dense storage below 2^31 bits or stop with a "sorry" above it. Sparse arrays are not dumped to waveforms (`--wave` prints a warning), and VPI `cbValueChange` callbacks and force/release (`vpiForceFlag`/`vpiReleaseFlag`, `uvm_hdl_force`/`uvm_hdl_release`) on sparse arrays return a "sorry" error.
- `disable` of a named block from another process does not stop a process that waits inside the block in `get` of a
  semaphore or a mailbox: the wait goes on and the rest of the block runs when it returns (IEEE 1800-2017 9.6.2).  A
  process killed there (`disable fork`, `kill()`) does give its place in the queue back.
- The conditional operator with an x or z condition on unpacked unions, or on unpacked structures with a member of a
  class, dynamic array, queue or associative array type, chooses the second operand instead of giving the default
  value when they differ (IEEE 1800-2017 11.4.11).
- A method or constraint of a class defined outside of the class must come before the next module, interface, program or
  package that follows the class at compilation-unit scope: the class is stored when that description begins, so a later
  definition is rejected with a sorry.
- The initial value of a variable that calls a function which reads a hierarchical name in an instance created
  later (`int x = get();` with `get` returning `u.cnt`) stops with "u has not yet been elaborated": only a
  hierarchical name in the initialiser itself or in the class it constructs (a covergroup) delays the
  initialisation until the instances exist.
- A covergroup with a clocking event declared at compilation-unit scope (outside any module, interface or
  package) is rejected with a sorry, as in a package: its sampling process has no scope to go in.
- A concatenation as the output terminal of a single gate instance (`not ({y}, a);`) is rejected with a sorry:
  lowering has no gate target for a concatenation yet (an array of instances splits it and works).
- Assertions with more than one clocking event (multi-clock sequences and properties) are not supported: analysis stops with a "sorry" error.
- LLVM 18 (Ubuntu 24.04): `vlog_wide_inline4` aborts in the LLVM backend ("Do not know how to promote this operator's operand") on a wide-integer operation; it passes with LLVM 22. All other regress tests and unit checks pass with LLVM 18 and GCC 13.

- Parser gaps found by the compliance sweep of 2026-12-16, not fixed yet:
  - `defparam c = 2'd2;` with the simple name of a parameter of the enclosing module is rejected (the target must
    be a hierarchical name); needs a zero-length path in `elab_collect_defparams`.
  - `` `pragma protect begin_protected `` ... `end_protected` envelopes are not skipped (the encrypted data lines
    are parsed as source); the preprocessor has to drop the envelope.
  - `import pkg::*` of a package declared later in the same file is an error (declaration order).
  - A bind to a module declared later in the file is applied once the file is read, but an implicit `.*` port
    connection of that bind does not see the target's declarations because `elab.c` only accepts declarations
    that precede the connection in the file (t_bind2).
  - Clocking blocks: `##0` does not wait for the clocking event of the current time step, `input #0` samples in
    the Preponed region instead of the Observed region (the sampled value is one step old), and `cb.x <= ##1 v`
    with a clock that is a package variable, re-driving the same value after a procedural override, and the
    effect of `disable fork` on pending drives differ from IEEE 1800 14.4, 14.11 and 9.6.3.
- always_comb event deferral: an `@(posedge v)` or `@(negedge v)` waiter misses a pulse (0 -> 1 -> 0) that an
  always_comb/always_latch process makes within one activation, because the edge trigger is evaluated against
  the final value.  Plain `@(v)` waiters do resume (IEEE 1800-2017 9.4.2).  Pinned by test svcombposedge1.
- fork ... join_none capture is a heuristic, not the shared-lifetime model of IEEE 1800-2017 6.21/9.3.2 (an
  automatic variable referenced by a forked process is shared and lives while referenced).  A subroutine local
  is shared with the children only if some fork in the subroutine assigns it (by name, element, slice or
  field) or the subroutine assigns it in the text after the fork; otherwise the child gets a copy made at spawn
  and does not see later changes.  Still wrong (the child sees the old value):
  - a loop variable the children use directly (`for (int i ...) fork ... i ... join_none` gives each child
    its own i instead of the final value), and a variable the parent assigns in a later loop iteration but
    before the fork in the text;
  - a variable the parent assigns on the same source line as the fork;
  - a variable written through a task `output`/`ref` argument or by a method call (queue `push_back`,
    associative `delete`) after the fork;
  - in a fork directly in an `initial` or `always` block (no enclosing subroutine), a variable the parent
    assigns after the fork (a write by a sibling forked process is shared).
- A Verilog module whose ports alias each other (jumper, port expression or alias) cannot be connected to an inout
  port of a VHDL entity instantiated from Verilog: it stops with "sorry, aliasing two ports together is not
  supported when ...".  The value of such a port is the effective value of the Verilog net, which includes what
  the module itself drives onto the net, and the hub converters cannot exclude that echo.  Under a VHDL top level
  it works.  Diverges from the plain pure-Verilog case only in this one topology.
- A SystemVerilog input net port with an explicit data type (`input logic p`, `input wire logic p`, `input var logic p`)
  connected to a VHDL `std_logic` signal at `'H'` or `'L'` shows strong drive (`St1`, `St0`) with `%v` and the
  M1 fuzz tier reports it against the all-SystemVerilog oracle (`sv.in/h-1`, `l-0`); without a data type
  (`input wire q`, `input p`) the weak drive is kept (`We1`), as in pure SystemVerilog.  0.26.0 showed `Hi1`.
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
  resistive forms) and `pullup`/`pulldown` are supported.
- Separate rise, fall and turn-off delays (`assign #(1, 2, 3) y = d;`) on a net wider than one bit are a sorry.
- An array of queues or dynamic arrays with more than one fixed-size unpacked dimension (`int q[2][2][$]`) is a
  sorry.
- Assertions with more than one clock (`@(posedge c1) a |=> @(posedge c2) b`, IEEE 1800-2017 16.13) are a sorry
  error and the assertion is not checked.
- Conditional compilation with an expression (`` `ifdef (A && B) ``, IEEE 1800-2023 22.6) is a sorry.
- `--sv-engine=core` compile reuse: partition boundaries and state offsets are global, so a one-line edit in one module changes the cache key of about 40% of the units on C906 (583 of 917 keep their key) although 915 keep their shape; stable partitioning and a stable state layout are needed for incremental recompiles. Identical repeated subtrees (C910: 59% distinct by content, 46% by shape) would need a base-pointer argument per unit.
- `--sv-engine=core` remaining follow-ups:
  - compile pipeline and portability: cold compilation still uses the existing per-unit MIR/LLVM pipeline and
    has not yet been tuned for Windows targets;
  - statement-level cut points for `#delay` / `assign`/`deassign` GSR blocks inside vendor netlist FF and DSP
    cells (see Gate level and SDF below);
  - waveform dumping of ports connected to expression actuals (such as concatenations or slices): core regions
    currently dump extra expression-port names compared with the common dumper path.
- An associative array is a sorted array of its entries.  A key above every other key is appended in place
  (amortised constant time), but inserting any other key or deleting a key copies the whole array, so building
  a large array in descending or random key order takes time quadratic in its size.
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
- `--2state=all` with RTL islands: a fused island can publish a value at time zero that the kernel does not (an
  extra time-zero event and a different `$display` of the net); differential fuzz S1T under `--2state=all`, seed
  332, present since at least 2026-12-09.
- Limits found by the front-end crash fuzzer of 2026-12-16, not fixed yet:
  - A constant function whose loop never ends (`for (i = 0; ; i = i + 'z)`) used in a parameter hangs
    analysis: the constant evaluator has no step limit.
  - The string result of `$typename` or `$sformatf` used in arithmetic stops elaboration with a fatal error.
  - An unused `event` formal of a checker bound to an edge expression (`c c1(posedge x)`) asserts in the
    lowering.
  - A class specialised with parameters taken from an interface port crashes elaboration.
  - The initial value of a non-ANSI output port variable that reads a net of the module (`output bar; wire
    foo = 1; logic bar = foo;`) stops elaboration: ports are lowered before the other declarations.
  - A real operand in a concatenation (`reg [32:0] a = {1.0};`, not legal by IEEE 1800-2017 table 11-1) is not
    reported and asserts in the lowering.
  - The first port of an ANSI port list without a direction is an input, not an inout as IEEE 1800-2017
    23.2.2.3 says.
  - A top-level module with interface ports is an error (IEEE 1800-2017 23.3.3.4); there is no option to
    create its interfaces implicitly.
- Analysing Verilog files again over an existing work library: the files named on the command line (not those read from an `@file` list or `--files`) are registered before the first is parsed, so a forward reference from an earlier file to a unit of a later file in a list can still find the copy of the previous run and report `depends on an obsolete version`.

## Constrained random

Own tests are in test/regress/svcrv* and test/regress/crv*.

- A class may have more than 64 rand properties, but only the first 64 have a rand_mode bit: the others are
  always random and rand_mode() on one of them is a sorry ("rand_mode of the property ... which is not among
  the first 64 rand properties of its class").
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

- `--sv-engine=core` on netlists: a cell with a delayed assign (`assign #100`), procedural assign/deassign or force/release (the `glblGSR` blocks of the vendor FF, SRL and DSP models), an intra-assignment delay (RAM64M), a `tri0` net or an `inout` pad is cut out of its core region as a whole, so the flip-flops of a vendor netlist stay in svsim and a netlist made only of such cells (nl-dsp) has no region at all. Keeping those cells in a region needs statement-level cut points: the `assign`/`deassign` process as a writable cut point on the FF variable and the delayed assign as a kernel driver of the port.
- Forced `--sv-engine=core` on a vendor-cell netlist where every FF is a cut-out cell (such as the picorv32 LUT netlist) still crosses the region boundary on every clock edge for thousands of LUT outputs; under default `--sv-engine=auto` such 0-FF combinational-only regions are skipped so the netlist stays in `--sv-engine=fast`.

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
  - `$sdf_annotate` is collected at elaboration only (a call after a delay or event control is annotated at
    time zero, with a warning): a call outside an `initial` block or with a file name
    that is not a constant string is ignored with a warning (use `--sdf`).  Its `config_file` argument is not
    supported (a warning), one log is written for the whole run (`--sdf-log`, else the first `log_file`), and
    the instance is a hierarchical name looked up from the calling module outwards (a name starting with the
    calling module or an enclosing instance denotes it); a name that starts at another top level is not found.
  - SDF needs the paths and checks to exist in the cell library: it cannot create them, and it annotates
    SystemVerilog and Verilog instances only.

- A port connected to a select of a member of a packed structure or union (`.din(s.f[7:0])`) is not dumped to the waveform by the fast engine (a note is printed once); the core engine dumps it, and the nets are dumped where they are declared.
- `--sv-engine=core` with `--wave` feeds the nets which only the dump reads straight from the state of the engine to the waveform (no kernel signal write, no event, no watch callback).  The remaining cost is the scan of the nets of a step: about eight nets are compared for every one that changes, because the compiled comb units are shared between regions and address the state through a slot map, so they cannot mark the nets they write.  A publish with no scan at all (measured with a recorded list of the nets that change) would be another 1.2-1.4x.  On very large designs `--sv-engine=fast` can still be faster with `--wave`.
- The direct feed to the waveform (`NVC_WAVE_DIRECT=0` turns it off when debugging) is not used for: memories and arrays dumped with `--dump-arrays` and nets written by VPI/DPI/force (writable), ports and nets shared with a port, a net which a dump variable shows as a bit or part select, and any design simulated with `--threads` above one (the users of a signal may then run on any thread).  Those nets keep the kernel path.  A net which gains a reader at run time (a VPI value change callback, a VPI/Tcl read, a hierarchical name bound late) leaves the direct feed for good and is written to its kernel signal once first.
- A hierarchical reference inside a class method (`return top.s.v;`) stops the simulation with "unbound hierarchical reference".
- Run variants of the lowered design (`--wave` with the static engine, `NVC_2STATE`, `--load`, `--access` given to `-r`): the first run with new options lowers the whole design the way the elaboration does and writes it, which costs about as much as the lowering it replaces and once more the load; `-e ... -r` in one command with such run options keeps nothing (the elaboration defers the lowering to the run).  The interactive commands (`-i`, `--do`) do not make variants.
- `--sv-engine=core` with `--wave` still visits about eight nets for every one that changes: the compiled comb units are shared between regions and address the state through a slot map, so they cannot mark the nets they write, and the change groups of a step do not separate the dump-only nets.  The scan is a compare loop over one-word entries; a publish with no scan at all (measured with a recorded list of the nets that change) would be another 1.2-1.4x.  On very large designs `--sv-engine=fast` is faster with `--wave`.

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
- Known bugs found by the mixed-language fuzz tier M1 (`test/fuzz`, not fixed yet): a Verilog `x` read from VHDL
  is `'U'` instead of `'X'` (weak `x`: `'U'` instead of `'W'`); a weak value (`'H'`/`'L'`, a pull) crossing a vector
  port of a Verilog module, an `out` port of a VHDL entity or an `in` port of a VHDL entity below a Verilog module
  arrives strong; a module that drives bits of an `inout` vector port from other bits of the same port never leaves
  the time step (delta-cycle limit) when a VHDL entity above it passes the vector through an `inout` port.
  In pure Verilog, a vector port bit seen from inside a module loses the weak strength of its net (`%v` shows
  `St1` where the parent sees `We1`), and `bufif0`/`bufif1` with a `z` data input and an active control drive
  nothing instead of `x` (IEEE 1800-2017 28.5).
- Through VPI with a Verilog top level, a VHDL entity instantiated by a Verilog module is not a VPI object: VPI
  does not list it as a module and its ports and signals are not found, although Verilog objects below it are
  found by full name.

## VHDL
- A signal parameter of array type given by individual association of several elements is not supported (reported at analysis).

- VHDL-1987 (`--std=1987`) is not supported.
- No sparse or large-object storage for VHDL arrays: a variable, constant or protected type member above 2 GiB is a "sorry" error, a signal is limited to 2^31 sub-elements, and a dense array variable is allocated and initialised in full in the simulation heap (`-H`). Use a sparse memory model such as the OSVVM MemoryPkg for large address spaces. Storing large objects outside the heap in demand-zero memory would lift the 2 GiB limit and keep untouched pages free.
- A record field whose subtype is a resolved array subtype (`type rec_t is record f : word; end record;` with `subtype word is resolve_word bit_vector(3 downto 0)`) driven by two processes gets the value of one driver, not the resolved value; a resolved array signal that is not in a record is resolved correctly.
- Individual association of a subelement of an element or field of a port whose subtype is not fully constrained (`m(0).v => x` where the element of `m` has an unconstrained field `v`) is a sorry; associate the element as a whole.
- A relative external name in the port map of an instance (`port map (d => <<signal s : bit>>)`) is looked up from the instance, not from the enclosing architecture (IEEE 1076-2008 8.7), so a signal of that architecture is "not found"; an absolute path works.
- A name through two levels of package generics (`q.plus_one` where `q` is a generic package whose own declarations use its generic package, or `p.p.x`) stops elaboration with "variable ... not found" or "missing variable for generic".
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
  warning) or not at all (in a subprogram of a package), and a force from VHPI or the simulator shell, also change
  the actual.
- The Quartus `*_pcie_hip` simulation libraries are installed for VHDL-93 only: their sources pass a bit string literal as the operand of `sll` to the overloaded `To_StdLogicVector`, which is ambiguous in VHDL-2008.
