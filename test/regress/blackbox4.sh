set -xe

# --black-box-missing: Verilog-2001 reg actuals, const variables, concats
# with constants, and mixed wire/reg instances infer input ports

which nvc

nvc -a $TESTDIR/blackbox/vlog2.v -e --black-box-missing vlog2 2> v2.txt
grep -q 'black box for missing unit MISSING_CORE' v2.txt
grep -q 'black box for missing unit MISSING_PAIR' v2.txt

nvc --netlist vlog2 --output=vlog2.json
grep -q '^"type":"missing_core"' vlog2.json
grep -q '^"type":"missing_pair"' vlog2.json
# reg, reg part-select, concat with constant, and mixed wire/reg port -> input
grep -q '^"io_jtag_tck":"input"' vlog2.json
grep -q '^"io_sel":"input"' vlog2.json
grep -q '^"io_cat":"input"' vlog2.json
grep -q '^"io_out":"inout"' vlog2.json
grep -q '^"d":"input"' vlog2.json
grep -q '^"q":"inout"' vlog2.json

# SystemVerilog const variables and concats containing const -> input
nvc -a $TESTDIR/blackbox/vlog3.sv -e --black-box-missing vlog3 2> v3.txt
grep -q 'black box for missing unit MISSING_SV' v3.txt
grep -q 'black box for missing unit MISSING_SV2' v3.txt

nvc --netlist vlog3 --output=vlog3.json
grep -q '^"en":"input"' vlog3.json
grep -q '^"cat":"input"' vlog3.json
grep -q '^"d":"inout"' vlog3.json
grep -q '^"p":"input"' vlog3.json
