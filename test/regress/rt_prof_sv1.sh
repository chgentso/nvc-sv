set -xe

cat > prof_sv_top.sv << 'EOF'
module dut_compute (
   input  logic        clk,
   input  logic        rst_n,
   output logic [31:0] acc
);
   always_ff @(posedge clk or negedge rst_n) begin
      if (!rst_n) begin
         acc <= 32'h12345678;
      end else begin
         logic [31:0] v;
         v = acc;
         for (int i = 0; i < 128; i++) begin
            v = (v << 1) ^ (v >> 3) ^ i[31:0];
         end
         acc <= acc + v;
      end
   end
endmodule

module prof_sv_top;
   logic clk = 0;
   logic rst_n = 0;
   logic [31:0] acc;

   dut_compute u_dut (
      .clk   (clk),
      .rst_n (rst_n),
      .acc   (acc)
   );

   always #5 clk = ~clk;

   initial begin
      logic [31:0] chk;
      chk = 32'h1;
      rst_n = 0;
      repeat (2) @(posedge clk);
      rst_n = 1;
      repeat (100000) begin
         @(posedge clk);
         for (int j = 0; j < 16; j++)
            chk = (chk << 1) ^ (chk >> 3) ^ acc ^ j[31:0];
      end
      if (acc === 32'h0 || chk === 32'h0)
         $fatal(1, "unexpected zero");
      $finish;
   end
endmodule
EOF

nvc -a prof_sv_top.sv -e prof_sv_top

# 1. Default text report to stderr
nvc -r --profile prof_sv_top > out.txt 2> prof_text.err
grep -q "==== nvc --profile ====" prof_text.err
grep -qiE "prof_sv_top|dut_compute" prof_text.err

# 2. JSON output
nvc -r --profile=prof.json prof_sv_top > out_json.txt 2> err_json.txt
test -s prof.json
grep -q '"hotspots"' prof.json
grep -qiE 'prof_sv_top|dut_compute' prof.json
if command -v python3 >/dev/null 2>&1; then
   python3 -c '
import json
d = json.load(open("prof.json"))
assert d["sample_hz"] == 1000, d
assert d["total_samples"] > 0, d
assert len(d["hotspots"]) > 0, d
assert any(("PROF_SV_TOP" in h["name"].upper() or "DUT_COMPUTE" in h["name"].upper()) for h in d["hotspots"]), d["hotspots"][:10]
'
fi

# 3. Folded flamegraph output
nvc -r --profile=prof.folded prof_sv_top > out_fold.txt 2> err_fold.txt
test -s prof.folded
grep -qiE 'prof_sv_top|dut_compute' prof.folded

# 4. Custom text file output
nvc -r --profile=prof_out.txt prof_sv_top > out_txt.txt 2> err_txt.txt
test -s prof_out.txt
grep -q "==== nvc --profile ====" prof_out.txt
