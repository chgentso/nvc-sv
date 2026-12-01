set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# The kernel copy of a large island-owned memory that nothing observes is
# given back after the reset (NVC_ISLAND_MEM_RELEASE, here for memories of
# 4 KiB: NVC_ISLAND_MEM_RELEASE_MIN) and refilled when an observer attaches.
# Memories of several shapes are written and read by flip-flops; one
# instance also has a process outside the island that reads its memory
# (it observes the memory from the start).  Output must be that of
# --rtl-islands=off with the pages released, with them inaccessible (=2)
# and with the switch off.

cat >memrel1.sv <<'SV_EOF'
module memrel1_ram #(parameter SEED = 1)
   (input logic clk, we, input logic [12:0] wa, ra, input logic [7:0] d,
    output logic [7:0] q, output logic [7:0] q2, output logic [31:0] q3,
    output logic [15:0] q4);
  logic [7:0]  mem [0:8191];     // x until written
  logic [7:0]  zmem [0:8191];    // Updated read-modify-write
  logic [31:0] wide [0:2047];
  bit   [15:0] two [0:4095];
  logic [7:0]  shadow [0:8191];

  always_ff @(posedge clk) begin
    if (we) begin
      mem[wa] <= d;
      wide[wa[10:0]] <= {d, d ^ 8'h55, d + 8'd3, 8'(SEED)};
      two[wa[11:0]] <= {d, 8'(SEED)};
      zmem[wa] <= (^zmem[wa] === 1'bx ? 8'(SEED) : zmem[wa]) + d;
    end
    q <= mem[ra];
    q2 <= zmem[ra];
    q3 <= wide[ra[10:0]];
    q4 <= two[ra[11:0]];
  end
endmodule

module memrel1_obs (input logic clk, we, input logic [12:0] wa, ra,
                    input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mem [0:8191];
  logic [7:0] last;
  always_ff @(posedge clk) begin
    if (we) mem[wa] <= d;
    q <= mem[ra];
  end
  // Same instance, not part of the island: observes the memory
  initial begin
    #3000 $display("%0t obs mem[37]=%h mem[74]=%h", $time, mem[37], mem[74]);
  end
endmodule

module memrel1;
  logic        clk = 1'b0;
  logic        we = 1'b0;
  logic [12:0] wa = 13'd0;
  logic [12:0] ra = 13'd0;
  logic [7:0]  d = 8'd0;
  logic [7:0]  q1, q1b, q2, q2b, qo;
  logic [31:0] q3, q3b;
  logic [15:0] q4, q4b;

  memrel1_ram #(.SEED(3)) u1 (.clk, .we, .wa, .ra, .d, .q(q1), .q2(q1b),
                              .q3, .q4);
  memrel1_ram #(.SEED(5)) u2 (.clk, .we, .wa, .ra, .d, .q(q2), .q2(q2b),
                              .q3(q3b), .q4(q4b));
  memrel1_obs u3 (.clk, .we, .wa, .ra, .d, .q(qo));

  always #5 clk = ~clk;

  initial begin
    for (int k = 0; k < 600; k++) begin
      @(negedge clk);
      we = (k % 4) != 3;
      wa = 13'((k * 37 + (k > 300 ? 11 : 0)) % 8192);
      ra = 13'(((k - 3) * 37 + (k > 300 ? 11 : 0)) % 8192);
      d  = 8'(k * 11 + 5);
      if (k % 75 == 0 || k == 299)
        $display("%0t k=%0d %h %h %h %h | %h %h %h %h | %h", $time, k,
                 q1, q1b, q3, q4, q2, q2b, q3b, q4b, qo);
    end
    we = 1'b0;
    ra = 13'd7;
    repeat (3) @(negedge clk);
    $display("%0t end %h %h %h", $time, q1, q2, qo);
    $finish;
  end
endmodule
SV_EOF

unset NVC_ISLAND_MEM_RELEASE NVC_ISLAND_MEM_RELEASE_MIN NVC_ISLAND_SPEC
unset NVC_RTL_ISLANDS
nodebug() { grep -v '^\*\* Debug' || true; }   # Debug builds: JIT footprint

nvc --work=w_off -a memrel1.sv
nvc --work=w_off --rtl-islands=off -e memrel1 -r 2>&1 | nodebug > off.log
grep -q ' end ' off.log

nvc --work=w_on -a memrel1.sv
nvc --work=w_on -e memrel1
export NVC_ISLAND_MEM_RELEASE_MIN=4096
for mode in "" NVC_ISLAND_MEM_RELEASE=2 NVC_ISLAND_MEM_RELEASE=0 \
            NVC_ISLAND_SPEC=0 "NVC_ISLAND_MEM_RELEASE=2 NVC_ISLAND_SPEC=0"; do
    env $mode nvc --work=w_on -r memrel1 2>&1 | nodebug > on.log
    diff -u off.log on.log
done

# The memories were released (the observed one stays)
nvc --dump-islands --work=w_on -r memrel1 2>&1 | grep -a '^ISLAND_MEM' \
    | tee mem.log
grep -q '^ISLAND_MEM: released=[1-9]' mem.log
NVC_ISLAND_MEM_RELEASE=0 nvc --dump-islands --work=w_on -r memrel1 2>&1 \
    | grep -a -c '^ISLAND_MEM' | grep -q '^0$'
