# Gate-level and timing simulation

nvc-sv simulates post-synthesis and post-route Verilog netlists with the
timing of their cell library (`specify` blocks) and can back-annotate it
with an SDF file (IEEE 1497).  This page is the guide; the options are
listed in `nvc.1` (`man nvc`), the limits in [TODO.md](TODO.md).

## What a timing simulation needs

1. A **netlist** in Verilog or SystemVerilog: Yosys `write_verilog`, or the
   netlist an FPGA tool writes after place and route.
2. A **cell library** in Verilog with the timing in it:
   - `specify` blocks with module paths (`(a => y) = (1, 2);`, edge
     sensitive and state dependent paths, `ifnone`) and timing checks
     (`$setup`, `$hold`, `$setuphold`, `$recovery`, `$removal`, `$recrem`,
     `$width`, `$period`, `$skew`);
   - `specparam` values, which SDF overrides.

   SDF only changes values that exist.  An entry for a path or a check
   that the cell does not have is reported as a warning ("no module path",
   "no timing check") and ignored.  Libraries from FPGA vendors usually put
   the `specify` blocks under a define (often `` `ifdef TIMING `` or the
   name of the library's timing mode): compile them with that define,
   `-DNAME` on the `nvc -a` command line.
3. Optionally an **SDF file** with the delays of one corner, written by
   the place and route or synthesis tool.
4. A **testbench** that instantiates the netlist.

Some flows also need a global module that the cells refer to by a
hierarchical name (a `glbl`-style module holding global reset and tristate
nets).  It is not instantiated anywhere, so add it to the command line as a
top-level unit: `nvc -e tb glbl`.  nvc-sv suggests this when a
hierarchical reference names a module of the library that is not part of
the design.

## Command lines

Post-synthesis, delays from the `specify` blocks of the cell library only:

    nvc --std=2019 -a -DTIMING tb.v netlist.v cells.v
    nvc --std=2019 -e tb
    nvc --std=2019 -r tb

Post-route, with an SDF file whose top cell stands for `tb.dut`:

    nvc --std=2019 -a -DTIMING tb.v routed.v cells.v
    nvc --std=2019 -e --sdf=tb.dut=routed.sdf --sdf-log=sdf.log tb
    nvc --std=2019 -r tb

`--sdf=[SCOPE=]FILE` can be repeated (files are applied in order).  The
scope may be written from the top level (`tb.dut`) or relative to the single
top-level unit (`dut`); without a scope the file applies at the top level.
The same can be written in the testbench:

    initial $sdf_annotate("routed.sdf", dut);

The call must be in an `initial` block with a constant file name; it is
collected when the design is elaborated and does nothing at run time, and
its scope is relative to the calling module.  `--no-sdf` ignores such calls.
The arguments are those of IEEE 1800-2017 32.9, in this order, and an empty
argument or an empty string is the default:

    $sdf_annotate("file", instance, "config_file", "log_file",
                  "mtm_spec", "scale_factors", "scale_type");

so the common `$sdf_annotate("f.sdf", dut, , "f.log", "MAXIMUM")` selects
the maximum values and writes the log of `--sdf-log`.  A `config_file` is
not supported (a warning).  `scale_factors` is `"min:typ:max"` and
`scale_type` (`FROM_MTM`, the default, `FROM_MINIMUM`, `FROM_TYPICAL`,
`FROM_MAXIMUM`) says which member of each triple of the file the selected
factor multiplies.  One log is written per run: `--sdf-log`, else the first
`log_file`.
Because the values are saved with the elaborated design, the corner is
chosen at `-e`: another corner needs another `-e` (or another `--delay`).

`--delay=min|typ|max` selects the member of every `min:typ:max` value, in
the SDF file and in the library.  `--no-timing-checks` keeps the path
delays and drops the checks, and `--no-specify` ignores all `specify`
blocks (a functional run of the netlist).

### Reading the report

At the end of elaboration one line summarises the annotation:

    SDF: annotated 5120 of 5184 records, 64 warnings

The first ten warnings of each kind are shown (all of them with
`--sdf-log=FILE`), then a count.  "K matched but not applied" counts
records that found their instance but had nothing to change, for example an
`INTERCONNECT` to a pin that no path reaches.  `--sdf-strict` makes all of
these errors, which suits a regression flow.  A file that ends in the
middle (only its last closing parentheses are missing) is read with a
warning, and with `--sdf-strict` it is refused.

What is annotated: `IOPATH` (with `COND`, `CONDELSE`, edges, bit selects),
`DEVICE`, `PATHPULSE`/`PATHPULSEPERCENT`, `INCREMENT`/`ABSOLUTE`,
`INTERCONNECT`/`PORT`/`NETDELAY` (a delayed, inertial input net) and the
limits of `SETUP`, `HOLD`, `SETUPHOLD`, `RECOVERY`, `REMOVAL`, `RECREM`,
`WIDTH`, `PERIOD` and `SKEW`, negative limits included.  A condition and
an edge on a port of an entry (`COND`, `posedge`, `negedge`) must be the
`&&&` condition and the edge of the event of that port in the check (IEEE
1800-2017 32.4.2: `(SETUPHOLD data (posedge clk) ...)` annotates
`$setuphold(posedge clk &&& mode, data, ...)` but not `edge clk`, and a
port without them annotates all the checks).  `SCOND` and `CCOND` are the
conditions of the timestamp event and of the timecheck event: they must be
the same expression as the `timestamp_condition` and `timecheck_condition`
of a `$setuphold` or `$recrem`, and as the `&&&` condition of the timestamp
or timecheck event of the other checks.  An entry without them annotates
every check on its ports, and an entry whose conditions match no check is
reported as a condition mismatch.  Details and what is ignored are in the
manual page.

The `timestamp_condition` and `timecheck_condition` of `$setuphold` and
`$recrem` (IEEE 1800-2017 31.9.2) are honoured: an event is only stored as
the timestamp while the condition of the event that occurs first holds, a
check is only made when the condition of the event that occurs second
holds, and both must hold when the events are simultaneous.  When a limit
is negative the check runs on the delayed reference and data signals (31.9.1)
with the same window, so the conditions are read, the violation is reported
and the notifier toggles at the time of the later delayed event (31.9.2,
31.9.3), after a flop built on the delayed clock has seen its clock edge.  The
conditions are read at the end of that time step, so a condition that is a
function of the delayed signals (`assign c = (dTE !== 1'b0);`) has followed
them if they changed in the same step.

## Engines

The default `--sv-engine=auto` picks the fast engines for a netlist
whenever it can, and the cells with module paths stay in the kernel where
the exact rules of IEEE 1800 clause 30 apply.  All engines
(`--sv-engine=fast|islands`, `--rtl-islands=off`) give the same values in
every time step, with and without SDF, so there is no need to change engine
to get trustworthy timing.

## Testbench advice

Zero-delay RTL testbenches mostly work on netlists, but a few habits cause
spurious violations and mismatches that real hardware would show as well.

- **Drive the inputs of the design a little after the clock edge**, or from
  a delayed copy of the clock.  Inputs that change at the very instant of
  the clock edge violate hold checks, because the clock tree inside the
  netlist is delayed and the register sees the new data before its own
  clock edge.  `always @(posedge clk) #1 din <= next;` is enough for most
  designs; use a delay larger than the clock tree skew.
- **Start the clock at 0** (`initial clk = 0;`).  A clock that starts at X
  or at 1 gives pad and clock models an edge at time 0 that real hardware
  does not have.
- **Do not assign inputs at exactly time 0**, from an `initial` block or
  with a declaration initialiser (`reg rst = 1;`): that races with the cell
  models' `always @*` blocks, which have not run yet, and a net with an
  annotated delay then keeps X.  The symptom is outputs that are X with the
  SDF file and fine without it.  Delay the first assignment
  (`initial #1 rst = 1;`) or give the cells time to evaluate first.
- **RAM and register models may start with X.**  Block RAM models of
  FPGA vendors often have unknown contents until written, and the
  read-during-write behaviour can differ from the RTL: the RTL describes one
  behaviour and the RAM primitive another.
- **A design that relies on zeroed memory** may behave differently after
  place and route when the model starts at X.  That is the behaviour of the
  hardware (without an initialisation); initialise the memory in the design
  or in the testbench if the design needs it.
- Check the netlist with the library timing first (`--no-sdf` or no SDF
  option): the `specify` paths of the cells already carry delays, and
  timing checks then report any hold violation of the testbench.

## An open example: Yosys and nextpnr-ice40

The flow below uses only open tools.  `design.v` is the design (module
`mydesign`, any name), `tb.v` the testbench.  nextpnr names the top module
of its netlist and the top cell of its SDF file `top` whatever the design is
called, so the testbench instantiates `top` as `dut`.

    # synthesise and place and route; write the SDF
    yosys -q -p "read_verilog design.v; synth_ice40 -top mydesign -json syn.json"
    nextpnr-ice40 --hx8k --package ct256 --json syn.json --freq 20 \
        --pcf-allow-unconstrained --sdf routed.sdf --write routed.json

    # write the routed netlist back as Verilog (module top)
    yosys -q -p "read_json routed.json; write_verilog -noattr -norename routed.v"

    # the ice40 cell models with their specify blocks (path of your Yosys)
    CELLS=$(yosys-config --datdir)/ice40/cells_sim.v

    nvc --std=2019 -a -DTIMING --timescale=1ns/1ps tb.v routed.v $CELLS
    nvc --std=2019 -e --sdf=tb.dut=routed.sdf --sdf-log=sdf.log tb
    nvc --std=2019 -r tb

The scope of `--sdf` is the instance of the netlist in the testbench
(`tb.dut`, or `dut`): the name of the SDF top cell is not compared, so a
design called something else needs no renaming of the SDF file.  Without
the scope nothing is annotated (every entry is reported as an instance that
is not in the design).  To give the netlist the name of the design, rename
it in Yosys (`rename top mydesign` before `write_verilog`) and instantiate
that name; the SDF file is still read with the same `--sdf` scope.
`--timescale` gives `routed.v`, which has none, the unit of the testbench;
`-DTIMING` selects the delays of the cell models.  A warning
`missing port connection` for each cell port that nextpnr leaves open is
normal.

nextpnr writes instance names with dots (`mem.0.0_RAM`) and a `(DIVIDER /)`
entry, which nvc-sv reads as part of a name.  The testbench drives its
inputs after time 0 (see the advice above): a declaration `reg rst = 1;` or an `initial` assignment at time 0
leaves the net of `rst` at X under the SDF delays.  Comparing the run with
the same netlist without `--sdf` shows the effect of routing delays on the
clock period and on the outputs.
