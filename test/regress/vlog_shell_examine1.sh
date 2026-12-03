set -xe

# The shell command examine prints the value of Verilog signals (it used to
# crash on the Verilog declaration) with and without RTL islands.

cat >shexam1.sv <<'SV'
module shexam1;
  logic [7:0] v = 8'hA5;
  logic [3:0] x = 4'b1x0z;
  bit b = 1;
  logic [3:0] mem [0:1];
  real r = 1.5;
  initial begin
    #1 v = 8'h3c;
    #100000;
  end
endmodule
SV

cat >shexam1.tcl <<'TCL'
run 2 ns
puts "v=[examine /v]"
puts "x=[examine /x]"
puts "b=[examine /b]"
puts "hex=[examine -hex /v /x]"
puts "mem=[catch {examine /mem} msg] $msg"
puts "r=[catch {examine /r} msg] $msg"
puts "force=[catch {force /v 0} msg] $msg"
puts "desc=[describe /v]"
exit
TCL

for isl in hier off; do
   rm -rf work
   nvc -a shexam1.sv -e --rtl-islands=$isl shexam1 -i --do shexam1.tcl >out.$isl 2>&1
   cat out.$isl
   grep -qF 'v="00111100"' out.$isl
   grep -qF 'x="1X0Z"' out.$isl
   grep -qF 'b="1"' out.$isl
   grep -qF 'hex=0x3C 0xX' out.$isl
   grep -qF 'mem=1 sorry' out.$isl
   grep -qF 'r=1 sorry' out.$isl
   grep -qF 'force=1 sorry' out.$isl
   grep -qF 'type logic' out.$isl
done
