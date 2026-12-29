#!/bin/sh
set -e

# Regression: modules with >= 65535 live scalar wires lowered with
# --sv-engine=islands used to wrap mir_vreg_t.first (uint16_t) in MIR
# linear-scan RA, clobbering the resolution function register and crashing
# in JIT_EXIT_RESOLVE_SIGNAL.

awk 'BEGIN {
  L = 33001
  print "module dut(input a, input b, output p);"
  for (i = 0; i < L; i++)
    printf "  wire w%d = %s;\n", i, (i % 2 == 0) ? "a ^ b" : "a & b"
  idx = L
  start = 0
  count = L
  while (count > 1) {
    next_start = idx
    for (j = 0; j + 1 < count; j += 2) {
      printf "  wire w%d = w%d ^ w%d;\n", idx, start + j, start + j + 1
      idx++
    }
    if (count % 2 == 1) {
      printf "  wire w%d = w%d;\n", idx, start + count - 1
      idx++
    }
    start = next_start
    count = idx - next_start
  }
  printf "  assign p = w%d;\n", idx - 1
  print "endmodule"
  print "module vlog_many_wires;"
  print "  reg a, b;"
  print "  wire p;"
  print "  dut u(.a(a), .b(b), .p(p));"
  print "  initial begin"
  print "    a = 1'\''b1; b = 1'\''b0; #1;"
  print "    if (p !== 1'\''b1) $fatal(1, \"mismatch1: %b\", p);"
  print "    a = 1'\''b1; b = 1'\''b1; #1;"
  print "    if (p !== 1'\''b0) $fatal(1, \"mismatch2: %b\", p);"
  print "    a = 1'\''b0; b = 1'\''b1; #1;"
  print "    if (p !== 1'\''b1) $fatal(1, \"mismatch3: %b\", p);"
  print "    $display(\"PASSED\");"
  print "    $finish;"
  print "  end"
  print "endmodule"
}' > vlog_many_wires.v

nvc --sv-engine=islands -a vlog_many_wires.v
nvc --sv-engine=islands -e vlog_many_wires
nvc --sv-engine=islands -r vlog_many_wires | grep -q "PASSED"
