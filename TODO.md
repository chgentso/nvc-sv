# TODO

- always_comb event deferral: an `@(posedge v)` or `@(negedge v)` waiter misses a pulse (0 -> 1 -> 0) that an
  always_comb/always_latch process makes within one activation, because the edge trigger is evaluated against
  the final value. Plain `@(v)` waiters do resume (IEEE 1800-2017 9.4.2). Pinned by test svcombposedge1.
- fork ... join_none: a variable the parent assigns on the same source line as the fork, or in an earlier loop
  iteration before the fork in the text (for example a loop variable the children use directly), is captured by
  value; only assignments in the text after the fork are shared with children that just read the variable.
- fork ... join_none capture is a heuristic, not the shared-lifetime model of IEEE 1800-2017 6.21/9.3.2 (an
  automatic variable referenced by a forked process is shared and lives while referenced).  A subroutine local
  is shared with the children only if some fork in the subroutine assigns it (by name, element, slice or
  field) or the subroutine assigns it in the text after the fork; otherwise it is copied at spawn.  Still
  wrong: a variable the parent assigns after the fork but outside the text order (loop back-edge), one written
  through a task output/ref argument or by a method call (queue push_back, associative delete) and read by the
  forked process, and forks directly in an initial/always block (no enclosing subroutine to scan), where a
  variable written by a sibling fork is not shared.
- Variable output port connected to a net (IEEE 1800-2017 23.3.3: a continuous driver of the net): the port is
  aliased to the net unless the parent also drives that net (including via a sibling assign, gate, or instance/inout
  connection).  A procedural write to the aliased variable is a deposit, so it is still lost when the net is
  resolved again if the other driver is not visible in the parent text: a hierarchical assignment from
  elsewhere (`top.w = ...` via assign), a force, or a tran/inout path.
- A class may have more than 64 rand properties, but only the first 64 have a rand_mode bit: the others are
  always random and rand_mode() on one of them is rejected at lowering ("sorry, rand_mode of the property ...").
  The bits are held in one 64-bit hidden property; a wider mask needs more than one word.
- $fatal (and a failed constant function) inside a function evaluated while elaborating, such as the value of a
  parameter, is shown as a warning and evaluation carries on; 1800-2017 13.4.3 does not allow system tasks in a
  constant function so a conforming program does not rely on either behaviour.  OpenTitan's lc_ctrl_dv_utils_pkg
  calls $fatal on a path its own parameter initialisers take.
- The key of a class specialisation is made from the folded constant value of the parameters.  `spec_eval` evaluates
  unary, arithmetic, shift, bitwise, logical, comparison, cast, conditional (`?:`), `$clog2` and `$size` expressions
  of other parameters; a parameter given by anything else (such as an arbitrary function call) still gets a key that
  depends on where it is written.
- vlog_get_const / vlog_is_const evaluate an element of a parameter array (positional '{...} patterns of one
  dimension) and a member of a structure in one (named or positional); keyed '{0: ..}' items, default items
  and multidimensional arrays are not evaluated, so an index taken from them is not a static prefix.
- A constraint can look up a member of an element of a parameter array of packed structures with a random
  index; the table is passed to the solver as an array each time randomize() is called.  Unpacked structures
  in a parameter array have not been tried with a random index.
- Signed constants and unsigned operands (IEEE 1800-2017 11.8.2): a comparison with a constant such as `t <= -1` where t is an
  unsigned 64 bit variable is true although -1 is a 32 bit signed value that is converted to unsigned before it is extended,
  and `u inside {s}` with a signed 32 bit s compares the sign extended value; the same comparison of two variables is
  right.  The dist of a constraint is converted correctly since vlog_crv_dist_bound, the other constraint operators
  are not checked for this.
- A for-generate loop is compiled once for all iterations only when a whitelist allows it
  (`NVC_GEN_SHARE_VERBOSE=1` prints the reason for each loop that is not): loops with assertions, sampled-value
  functions, subprograms, classes, hierarchical names, defparams, coverage enabled, or the genvar in a width,
  dimension, part-select bound, replication count, cast, instance parameter, instance array, inout port or
  event control keep one body for each iteration and the memory of that.  Each iteration still has its own
  scope and block function, about 7-11 kB at run time.  A parameter of a shared iteration read through a
  hierarchical name is evaluated from the genvar values only for arithmetic, comparison and conditional
  expressions; anything else is a "sorry" (NVC_GEN_SHARE=off avoids it).
- Writing an X or Z value into an element of a fixed-size unpacked array of a 2-state type (`bit`, `int`, `byte`, ...)
  keeps the X/Z instead of converting it to 0.  Queues and dynamic arrays are not affected.
- `%t` formatting of values wider than 64 bits (`%0t` can be off by one, plain `%t` prints a negative number), and the
  `%v` (net strength) format specifier (gives a warning and prints the value only).
- SystemVerilog RTL islands (the default) follow IEEE 1800 per time step rather than per delta cycle: an `always_comb`
  block with a `unique`/`unique0`/`priority` `case` can re-report a violation when none of its inputs changed, an
  `always @*` whose only input event was a zero-width glitch can keep its initial X, and the time-0 order of
  `always_comb` blocks can differ from `--rtl-islands=off` (the exact reference mode).
- Constrained random, remaining limits (own tests in test/regress/svcrv* and test/regress/crv*; none of these
  is a crash, each is a sorry, a warning or a diagnostic):
  - `rand real` and real operands in a constraint (1800-2023): not supported; rejected with a diagnostic.
  - `**` in a constraint: a constant exponent is expanded to multiplications (also a negative one), the power
    of two with a variable exponent is a shift; any other variable exponent, and `**` on a value wider than 64
    bits, is a sorry.
  - A function called in a constraint with a random variable as an argument uses staged solving for up to 8 scalar
    integral non-`randc` non-`static` arguments; other forms warn and evaluate the call before solving.
  - A constraint over a queue of queues or a dynamic array of dynamic arrays that is not a `rand` property is a
    sorry or a warning.
  - Non-integral or array `static` `rand` variables warn and are not randomized (scalar integral `static` `rand`
    properties are randomized and share `rand_mode()` across objects).
  - A `local::` function call inside `randomize() with` is made on the object that called `randomize()` only when
    the function is not also a method of the randomized class.
- Timing checks ignore the first value of a signal only at time zero: a tied input that reaches the check through a
  delay (an SDF interconnect or port delay, `assign #1`, a buffer cell with a path delay) still changes from x to
  its value after time zero and that change is an edge.  A rule of "the first known value of a bit is not an event"
  would cover it, at the cost of a flag per watched signal.  For a level event on a part of a packed variable the
  table-driven stage looks at every bit of the variable and the process fallback at the bits of the part.
- A two-state variable starts at zero, so at time zero a timing check cannot tell its first value from a real edge:
  a change away from zero at time zero is never an event, which also hides real ones, such as `r = 0` followed by
  `r = 1` at time zero or the second rise of 1, 0, 1.  A variable that only RTL processes write starts at zero with
  `--2state=islands` without being two-state, and its first change at time zero is still an event.  So is that of
  a four-state net that copies a two-state variable, such as `wire w = b;` or the delayed signals of `$setuphold`
  and `$recrem`, when the net takes the starting zero first and then follows the variable to 1 at time zero, which
  depends on the order of the processes and differs between the engines.
- SDF back-annotation, remaining limits (see GATE-LEVEL.md; each is a warning or a message, not a crash):
  - `NOCHANGE` and `BIDIRECTSKEW` entries are not applied (a warning); `$timeskew`, `$fullskew` and `$nochange`
    checks are not modelled (a warning each), so there is nothing to annotate.
  - The two ports of an SDF check are taken as data event first, reference event second (for `SKEW` and
    `RECREM` too); IEEE 1800-2017 Table 32-2 does not give the order and IEEE 1497 is not at hand, so
    this is unchecked.
  - `RETAIN` entries and pulse limits given with delay values (`PATHPULSE` inside a delay list) are ignored
    (one message with the counts); `PATHPULSE` entries of their own are applied.
  - `$sdf_annotate` is collected at elaboration only: a call outside an `initial` block or with a file name
    that is not a constant string is ignored with a warning (use `--sdf`).  Its `config_file` argument is not
    supported (a warning), one log is written for the whole run (`--sdf-log`, else the first `log_file`), and
    the instance is relative to the calling module: a hierarchical name that starts with the calling module's
    own name is not taken from the top level.
  - SDF needs the paths and checks to exist in the cell library: it cannot create them, and it annotates
    SystemVerilog and Verilog instances only.
