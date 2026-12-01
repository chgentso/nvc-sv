set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# One island copies two different clocks (assign a_clk = clk and
# assign b_clk = sclk), so it leads two clock copy groups whose members
# it keeps after time zero.  Each leader output must update the members
# of its own group: a single group per leader island once gave the
# members of one clock the value of the other.  Forcing a member of one
# group dissolves that group only.  Results and waves must equal
# NVC_RTL_ISLANDS=off and NVC_ISLAND_CLK_COPY=0.

cat >clkcopy2.sv <<'EOF'
module clkcopy2_gate (input clk_in, output clk_out);
  assign clk_out = clk_in;
endmodule

module clkcopy2_cnt #(parameter INC = 1) (input clk, output logic [7:0] q = 0);
  always @(posedge clk) q <= q + INC;
endmodule

module clkcopy2_gen (input clk, output a_clk, output b_clk,
                     output ca1, ca2, cb1, cb2, output logic sclk);
  logic div = 0;
  always @(posedge clk) div <= ~div;
  always @(div) sclk = div;       // A clock made by logic
  assign a_clk = clk;
  assign b_clk = sclk;
  clkcopy2_gate ga1 (.clk_in(clk), .clk_out(ca1));
  clkcopy2_gate ga2 (.clk_in(clk), .clk_out(ca2));
  clkcopy2_gate gb1 (.clk_in(sclk), .clk_out(cb1));
  clkcopy2_gate gb2 (.clk_in(sclk), .clk_out(cb2));
endmodule

module clkcopy2;
  logic clk = 0;
  wire a_clk, b_clk, ca1, ca2, cb1, cb2, sclk;
  wire [7:0] qa1, qa2, qb1, qb2, qa, qb;

  clkcopy2_gen gen (.clk, .a_clk, .b_clk, .ca1, .ca2, .cb1, .cb2, .sclk);
  clkcopy2_cnt #(1) ua1 (.clk(ca1), .q(qa1));
  clkcopy2_cnt #(2) ua2 (.clk(ca2), .q(qa2));
  clkcopy2_cnt #(3) ub1 (.clk(cb1), .q(qb1));
  clkcopy2_cnt #(4) ub2 (.clk(cb2), .q(qb2));
  clkcopy2_cnt #(5) ua (.clk(a_clk), .q(qa));
  clkcopy2_cnt #(6) ub (.clk(b_clk), .q(qb));

  // Kernel processes read the copies: they are published
  int na1 = 0, na2 = 0, nb1 = 0, nb2 = 0, ns = 0;
  initial forever @(posedge ca1) na1++;
  initial forever @(posedge ca2) na2++;
  initial forever @(posedge cb1) nb1++;
  initial forever @(posedge cb2) nb2++;
  initial forever @(posedge sclk) ns++;

  always #5 clk = ~clk;

  task show(input string tag);
    $display("%0t %s qa=%0d/%0d/%0d qb=%0d/%0d/%0d na=%0d/%0d nb=%0d/%0d ns=%0d",
             $time, tag, qa1, qa2, qa, qb1, qb2, qb, na1, na2, nb1, nb2, ns);
  endtask

  initial begin
    #42 show("a");
    #40 show("b");
    if ($test$plusargs("forceb"))
      force cb1 = 1'b1;           // Dissolves the group of sclk
    else
      force ca1 = 1'b1;           // Dissolves the group of clk
    #40 show("c");
    release ca1;
    release cb1;
    #40 show("d");
    $finish;
  end
endmodule
EOF

strip_date() {
   sed '/^\$date/,/^\$end/d' "$1" > "$2"
}

run_mode() {
   mkdir -p $1
   ( cd $1
     export NVC_RTL_ISLANDS=$2 NVC_ISLAND_CLK_COPY=$3
     nvc -a ../clkcopy2.sv -e clkcopy2
     for p in forcea forceb; do
        NVC_DUMP_ISLANDS=1 nvc -r clkcopy2 +$p >$p.txt 2>$p.err
        grep -v '^ISLAND' $p.txt > $p.out
        nvc -r --wave=$p.vcd --format=vcd clkcopy2 +$p >$p.wout 2>/dev/null
        strip_date $p.vcd $p.norm
     done )
}

run_mode hier hier 1
run_mode nocopy hier 0
run_mode off off 1

grep -q 'ISLAND_CLK_COPY: copies=6 grouped=6 groups=2 domains=6 kept=4' \
     hier/forcea.err

for m in hier nocopy; do
   for p in forcea forceb; do
      diff -u off/$p.out $m/$p.out
      diff -u off/$p.out $m/$p.wout
      diff -u off/$p.norm $m/$p.norm
   done
done
