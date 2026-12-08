set -xe

# The arguments of $sdf_annotate are positional (IEEE 1800-2017 32.9):
# sdf_file, module_instance, config_file, log_file, mtm_spec,
# scale_factors, scale_type.  An empty argument or an empty string is the
# default.  The log is the one --sdf-log writes, a configuration file is
# not supported, FROM_MINIMUM, FROM_TYPICAL, FROM_MAXIMUM and FROM_MTM name
# the member of each triple the scale factors apply to.

cat >call2.v <<'EOF2'
module bcell (output y, input a);
  assign y = a;
  specify
    (a => y) = 0;
  endspecify
endmodule

// The common call: instance, no configuration file, log, mtm_spec
module t_common;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("one.sdf", u1, , "common.log", "MAXIMUM");
endmodule

// Every argument; the file is relative to the call
module t_all;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", , , "all.log", "MAXIMUM", "2:3:4",
                        "FROM_MINIMUM");
endmodule

module t_min;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", , , , "MINIMUM", "2:3:4");
endmodule

module t_typ;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", , "", "", "TYPICAL", "2:3:4", "FROM_MAXIMUM");
endmodule

module t_mtm;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", , , , "MAXIMUM", "2:3:4", "FROM_MTM");
endmodule

// The scale type applies without factors, empty strings are defaults
module t_type;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", "", "", "", "", "", "FROM_TYPICAL");
endmodule

module t_cfg;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", , "my.cfg", , "MINIMUM");
endmodule

module t_bad;
  reg a = 0;
  wire y;
  bcell u1 (.y(y), .a(a));
  initial $sdf_annotate("cell.sdf", , , , "BOGUS", , "FROM_NOWHERE");
endmodule
EOF2

cat >cell.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (TIMESCALE 1ns)
 (CELL (CELLTYPE "bcell")
  (INSTANCE u1)
  (DELAY (ABSOLUTE (IOPATH a y (1:2:4) (10:20:40))))))
EOF2

# The same cell named from inside its own scope
cat >one.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (TIMESCALE 1ns)
 (CELL (CELLTYPE "bcell")
  (INSTANCE)
  (DELAY (ABSOLUTE (IOPATH a y (1:2:4) (10:20:40))))))
EOF2

nvc --work=w -a call2.v

dump() {
  nvc --work=w -e --dump-sdf-records "$@" >$1.out 2>$1.err
}

# Records are written for the 12 transitions of a => y: the first value
# is the rise, the second the fall.  Time in fs.
rec() { grep -E '^P ' $1.out | cut -d' ' -f6-7; }

dump t_common
test "$(rec t_common)" = "4000000 40000000"
diff -u - common.log <<'EOF2'
SDF: annotated 1 of 1 records, 0 warnings
EOF2

# MAXIMUM, FROM_MINIMUM: the minimum (1, 10) times the maximum factor (4)
dump t_all
test "$(rec t_all)" = "4000000 40000000"
diff -u - all.log <<'EOF2'
SDF: annotated 1 of 1 records, 0 warnings
EOF2

# MINIMUM scaled by the minimum factor
dump t_min
test "$(rec t_min)" = "2000000 20000000"

# TYPICAL from the maximum member, times the typical factor
dump t_typ
test "$(rec t_typ)" = "12000000 120000000"

# FROM_MTM is the default
dump t_mtm
test "$(rec t_mtm)" = "16000000 160000000"

# FROM_TYPICAL without factors, with the default selection of values
dump t_type
test "$(rec t_type)" = "2000000 20000000"

# Configuration files are not supported
dump t_cfg
test "$(rec t_cfg)" = "1000000 10000000"
grep -F 'the SDF configuration file my.cfg of $sdf_annotate in instance W.t_cfg is ignored: configuration files are not supported' t_cfg.err

# Unknown keywords are ignored with a warning
dump t_bad
grep -F "mtm_spec 'BOGUS' of \$sdf_annotate in instance W.t_bad is not MINIMUM, TYPICAL, MAXIMUM or TOOL_CONTROL and is ignored" t_bad.err
grep -F "scale_type 'FROM_NOWHERE' of \$sdf_annotate in instance W.t_bad is not FROM_MINIMUM, FROM_TYPICAL, FROM_MAXIMUM or FROM_MTM and is ignored" t_bad.err
