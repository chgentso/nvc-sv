set -xe

# Regression tests for R3-1-02, R3-1-03, R3-1-05, R3-1-07, and R3-1-10:
# Formal SVA immediate timing controls, hierarchical/interface references,
# bind-attached assertions, escaped identifiers, and reserved port names.

python3 - <<'PYEOF'
import re
import subprocess

def run(args):
    return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

# 1. R3-1-02: immediate assertion with @(posedge clk iff en) gates on en
with open("imm_iff.sv", "w") as f:
    f.write(
        "module imm_iff(input bit clk, input bit en, input bit a);\n"
        "  always @(posedge clk iff en) begin\n"
        "    a0: assert (a);\n"
        "  end\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "imm_iff.sv", "--emit-formal-rtlil=imm_iff.il", "imm_iff"])
assert p.returncode == 0, p.stderr
il = open("imm_iff.il").read()
assert "cell $assert" in il, il
assert "connect \\A \\en" in il or "connect \\B \\en" in il, il
assert "formal_fail_0" in il, il

# 2. R3-1-02: deferred assertion with iff also gates on en
with open("def_iff.sv", "w") as f:
    f.write(
        "module def_iff(input bit clk, input bit en, input bit a);\n"
        "  always @(posedge clk iff en) begin\n"
        "    a0: assert #0 (a);\n"
        "  end\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "def_iff.sv", "--emit-formal-rtlil=def_iff.il", "def_iff"])
assert p.returncode == 0, p.stderr
il = open("def_iff.il").read()
assert "cell $assert" in il, il
assert "connect \\A \\en" in il or "connect \\B \\en" in il, il

# 3. R3-1-02: multi-event / level-sensitive / delayed / wait / nested @* timing with assertion -> clean sorry
for name, body in [
    ("imm_async", "always @(posedge clk or negedge rst_n) a0: assert (a);"),
    ("imm_lvl", "always @(a) a0: assert (a);"),
    ("imm_dly", "always @(posedge clk) begin #1; a0: assert (a); end"),
    ("imm_dly_stmt", "logic x; always @(posedge clk) begin #1 x = a; a0: assert (a); end"),
    ("imm_dly_blk", "always @(posedge clk) begin begin #1; end a0: assert (a); end"),
    ("imm_intra_b", "logic x; always @(posedge clk) begin x = #1 a; a0: assert (a); end"),
    ("imm_intra_nb", "logic x; always @(posedge clk) begin x <= #1 a; a0: assert (a); end"),
    ("imm_wait", "always @(posedge clk) begin wait (rst_n); a0: assert (a); end"),
    ("imm_nested_star", "always @* begin @* a0: assert (a); end"),
    ("def_async", "always @(posedge clk or negedge rst_n) a0: assert #0 (a);"),
]:
    with open(f"{name}.sv", "w") as f:
        f.write(f"module {name}(input bit clk, input bit rst_n, input bit a);\n  {body}\nendmodule\n")
    p = run(["nvc", "-a", "--no-save", f"{name}.sv", f"--emit-formal-rtlil={name}.il", name])
    assert p.returncode != 0, (name, p.stdout, p.stderr)
    assert "sorry," in p.stderr.lower(), (name, p.stderr)

# Assertion-free always_ff @(posedge clk or negedge rst_n) is unaffected
with open("rtl_async.sv", "w") as f:
    f.write(
        "module rtl_async(input bit clk, input bit rst_n, input bit d, output logic q);\n"
        "  always_ff @(posedge clk or negedge rst_n) begin\n"
        "    if (!rst_n) q <= 1'b0;\n"
        "    else q <= d;\n"
        "  end\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "rtl_async.sv", "--emit-formal-rtlil=rtl_async.il", "rtl_async"])
# No assertions: falls through to emit_vlog_module which rejects V_ALWAYS cleanly,
# NOT with the immediate-assertion timing error.
assert "immediate assertions inside" not in p.stderr, p.stderr

# @* and always_comb with immediate assertion are accepted as combinational
with open("imm_star.sv", "w") as f:
    f.write(
        "module imm_star(input bit a);\n"
        "  always @* a0: assert (a);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "imm_star.sv", "--emit-formal-rtlil=imm_star.il", "imm_star"])
assert p.returncode == 0, p.stderr
assert "cell $assert" in open("imm_star.il").read()

with open("imm_acomb.sv", "w") as f:
    f.write(
        "module imm_acomb(input bit a);\n"
        "  logic x;\n"
        "  always_comb begin\n"
        "    x = a;\n"
        "    a0: assert (x);\n"
        "  end\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "imm_acomb.sv", "--emit-formal-rtlil=imm_acomb.il", "imm_acomb"])
assert p.returncode == 0, p.stderr
assert "cell $assert" in open("imm_acomb.il").read()

# 4. R3-1-03: interface member reference uses full hierarchical bind path
with open("ifsva2.sv", "w") as f:
    f.write(
        "interface ifc(input logic clk);\n"
        "  logic gnt;\n"
        "endinterface\n"
        "module ifsva2(input logic clk, output logic y);\n"
        "  ifc i(clk);\n"
        "  logic gnt;\n"
        "  assign i.gnt = 1'b1;\n"
        "  assign gnt = 1'b0;\n"
        "  assign y = i.gnt;\n"
        "  a0: assert property (@(posedge clk) not i.gnt);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "ifsva2.sv", "--emit-formal-sv=ifsva2_bind.sv", "ifsva2"])
assert p.returncode == 0, p.stderr
bind = open("ifsva2_bind.sv").read()
assert ".\\i.gnt (i.gnt)" in bind, bind
assert ".gnt(gnt)" not in bind, bind

# Escaped port \i.gnt alongside hierarchical ref i.gnt get distinct wires
with open("ifsva_col.sv", "w") as f:
    f.write(
        "interface ifc2(input logic clk);\n"
        "  logic gnt;\n"
        "endinterface\n"
        "module ifsva_col(input logic clk, input logic \\i.gnt );\n"
        "  ifc2 i(clk);\n"
        "  assign i.gnt = 1'b1;\n"
        "  a0: assert property (@(posedge clk) \\i.gnt && i.gnt);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "ifsva_col.sv", "--emit-formal-sv=ifsva_col_bind.sv", "ifsva_col"])
assert p.returncode == 0, p.stderr
bind = open("ifsva_col_bind.sv").read()
assert ".\\i.gnt (\\i.gnt )" in bind, bind
assert ".\\hier$i.gnt (i.gnt)" in bind, bind

# 5. R3-1-05: bind-attached pure SVA assertions (named, positional, wildcard)
with open("bindonly.sv", "w") as f:
    f.write(
        "module t(input bit clk, input bit a, input bit b);\n"
        "endmodule\n"
        "bind t t_chk u_chk(.clk(clk), .a(a), .b(b));\n"
        "module t_chk(input bit clk, input bit a, input bit b);\n"
        "  b0: assert property (@(posedge clk) a |-> b);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindonly.sv", "--emit-formal-rtlil=bindonly.il", "t"])
assert p.returncode == 0, p.stderr
il = open("bindonly.il").read()
assert "module \\t_formal" in il, il
assert "cell $assert" in il, il
assert "formal_fail_0" in il, il

with open("bindwild.sv", "w") as f:
    f.write(
        "module tw(input bit clk, input bit a, input bit b);\n"
        "endmodule\n"
        "bind tw tw_chk u_chk(.*);\n"
        "module tw_chk(input bit clk, input bit a, input bit b);\n"
        "  b0: assert property (@(posedge clk) a |-> b);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindwild.sv", "--emit-formal-rtlil=bindwild.il", "tw"])
assert p.returncode == 0, p.stderr
assert "cell $assert" in open("bindwild.il").read()

with open("bindpos.sv", "w") as f:
    f.write(
        "module tp(input bit clk, input bit x, input bit y);\n"
        "endmodule\n"
        "bind tp tp_chk u_chk(clk, x, y);\n"
        "module tp_chk(input bit c, input bit a, input bit b);\n"
        "  b0: assert property (@(posedge c) a |-> b);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindpos.sv", "--emit-formal-rtlil=bindpos.il", "tp"])
assert p.returncode == 0, p.stderr
il = open("bindpos.il").read()
assert "cell $assert" in il, il
assert "\\x" in il and "\\y" in il, il
assert not re.search(r"\\[ab]\b", il), il
p = run(["nvc", "-a", "--no-save", "bindpos.sv", "--emit-formal-sv=bindpos_bind.sv", "tp"])
assert p.returncode == 0, p.stderr
bsv = open("bindpos_bind.sv").read()
assert ".x(x)" in bsv and ".y(y)" in bsv, bsv
assert ".a(" not in bsv and ".b(" not in bsv, bsv

# Port swap: .a(b), .b(a) with distinct widths must bind swapped target ports cleanly
with open("bindswap.sv", "w") as f:
    f.write(
        "module tsw(input bit clk, input bit [2:0] a, input bit [1:0] b);\n"
        "endmodule\n"
        "bind tsw tsw_chk u_chk(.clk(clk), .a(b), .b(a));\n"
        "module tsw_chk(input bit clk, input bit [1:0] a, input bit [2:0] b);\n"
        "  b0: assert property (@(posedge clk) (a == 2'd1) |-> (b == 3'd2));\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindswap.sv", "--emit-formal-sv=bindswap_bind.sv", "tsw"])
assert p.returncode == 0, p.stderr
bsv = open("bindswap_bind.sv").read()
assert ".a(a)" in bsv and ".b(b)" in bsv, bsv

# Non-ANSI checker ports
with open("bindnansi.sv", "w") as f:
    f.write(
        "module tna(input bit clk, input bit x, input bit y);\n"
        "endmodule\n"
        "bind tna tna_chk u_chk(clk, x, y);\n"
        "module tna_chk(c, a, b);\n"
        "  input bit c;\n"
        "  input bit a;\n"
        "  input bit b;\n"
        "  b0: assert property (@(posedge c) a |-> b);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindnansi.sv", "--emit-formal-rtlil=bindnansi.il", "tna"])
assert p.returncode == 0, p.stderr
il = open("bindnansi.il").read()
assert "cell $assert" in il, il
assert "\\x" in il and "\\y" in il, il
assert not re.search(r"\\[ab]\b", il), il

# Unconnected checker port (omitted / empty) -> clean sorry; constant default -> ok
for name, conn in [
    ("bindunconn_omit", ".clk(clk), .a(a)"),
    ("bindunconn_empty", ".clk(clk), .a(a), .b()"),
    ("bindwc_empty_first", ".b(), .*"),
    ("bindwc_empty_last", ".*, .b()"),
]:
    with open(f"{name}.sv", "w") as f:
        f.write(
            f"module {name}(input bit clk, input bit a, input bit b);\n"
            "endmodule\n"
            f"bind {name} {name}_chk u_chk({conn});\n"
            f"module {name}_chk(input bit clk, input bit a, input bit b);\n"
            "  b0: assert property (@(posedge clk) a |-> b);\n"
            "endmodule\n"
        )
    p = run(["nvc", "-a", "--no-save", f"{name}.sv", f"--emit-formal-rtlil={name}.il", name])
    assert p.returncode != 0, (name, p.stdout, p.stderr)
    assert "sorry," in p.stderr.lower(), (name, p.stderr)

with open("binddef.sv", "w") as f:
    f.write(
        "module tdef(input bit clk, input bit a, input bit b);\n"
        "endmodule\n"
        "bind tdef tdef_chk u_chk(.clk(clk), .a(a));\n"
        "module tdef_chk(input bit clk, input bit a, input bit b = 1'b1);\n"
        "  b0: assert property (@(posedge clk) a |-> b);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "binddef.sv", "--emit-formal-rtlil=binddef.il", "tdef"])
assert p.returncode == 0, p.stderr
il = open("binddef.il").read()
assert "cell $assert" in il, il
assert "connect \\S 1'1" in il, il
assert not re.search(r"connect\s+\\[ABS]\s+\\b\b", il), il

# Package-qualified actual must not be retargeted to target module port of same name
with open("bindpkg.sv", "w") as f:
    f.write(
        "package bp_pkg;\n"
        "  localparam bit P = 1'b1;\n"
        "endpackage\n"
        "module tpkg(input bit clk, input bit P);\n"
        "endmodule\n"
        "bind tpkg tpkg_chk u_chk(.clk(clk), .p(bp_pkg::P));\n"
        "module tpkg_chk(input bit clk, input bit p);\n"
        "  b0: assert property (@(posedge clk) p);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindpkg.sv", "--emit-formal-rtlil=bindpkg.il", "tpkg"])
assert p.returncode == 0, p.stderr
il = open("bindpkg.il").read()
assert "cell $assert" in il, il
assert not re.search(r"connect\s+\\[ABS]\s+\\P\b", il), il
assert not re.search(r"connect\s+\\[ABS]\s+\\p\b", il), il

# Escaped dotted module and checker names preserved in bind_sv_key and --emit-formal-sv
with open("bindesc.sv", "w") as f:
    f.write(
        "module \\chk.m (input bit clk, input bit a);\n"
        "endmodule\n"
        "bind \\chk.m  \\chk.c  u_chk(.clk(clk), .a(a));\n"
        "module \\chk.c (input bit clk, input bit a);\n"
        "  b0: assert property (@(posedge clk) a);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindesc.sv", "--emit-formal-sv=bindesc_bind.sv", "chk.m"])
assert p.returncode == 0, p.stderr
bsv = open("bindesc_bind.sv").read()
assert "bind \\chk.m  \\chk.m_formal  u_formal" in bsv, bsv

# Transitive bound-module SVA and child-of-checker SVA -> clean sorry
with open("bindtrans.sv", "w") as f:
    f.write(
        "module top_tr(input bit clk, input bit a);\n"
        "endmodule\n"
        "module mid_tr(input bit clk, input bit a);\n"
        "endmodule\n"
        "module leaf_tr(input bit clk, input bit a);\n"
        "  b0: assert property (@(posedge clk) a);\n"
        "endmodule\n"
        "bind top_tr mid_tr u_m(.clk(clk), .a(a));\n"
        "bind mid_tr leaf_tr u_l(.clk(clk), .a(a));\n"
    )
p = run(["nvc", "-a", "--no-save", "bindtrans.sv", "--emit-formal-rtlil=bindtrans.il", "top_tr"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

with open("bindcc.sv", "w") as f:
    f.write(
        "module top_cc(input bit clk, input bit a);\n"
        "endmodule\n"
        "module mid_cc(input bit clk, input bit a);\n"
        "  leaf_cc u_l(.clk(clk), .a(a));\n"
        "endmodule\n"
        "module leaf_cc(input bit clk, input bit a);\n"
        "  b0: assert property (@(posedge clk) a);\n"
        "endmodule\n"
        "bind top_cc mid_cc u_m(.clk(clk), .a(a));\n"
    )
p = run(["nvc", "-a", "--no-save", "bindcc.sv", "--emit-formal-rtlil=bindcc.il", "top_cc"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

# Selective / submodule / stateful RTL bind with SVA -> clean sorry
with open("bindsub.sv", "w") as f:
    f.write(
        "module sub(input bit clk, input bit a);\n"
        "endmodule\n"
        "module top_s(input bit clk, input bit a);\n"
        "  sub u(clk, a);\n"
        "endmodule\n"
        "bind sub sub_chk u_chk(.clk(clk), .a(a));\n"
        "module sub_chk(input bit clk, input bit a);\n"
        "  b0: assert property (@(posedge clk) a);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindsub.sv", "--emit-formal-rtlil=bindsub.il", "top_s"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

with open("bindrtl.sv", "w") as f:
    f.write(
        "module tr(input bit clk, input bit a);\n"
        "endmodule\n"
        "bind tr tr_chk u_chk(.clk(clk), .a(a));\n"
        "module tr_chk(input bit clk, input bit a);\n"
        "  bit r;\n"
        "  always_ff @(posedge clk) r <= a;\n"
        "  b0: assert property (@(posedge clk) r);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "bindrtl.sv", "--emit-formal-rtlil=bindrtl.il", "tr"])
assert p.returncode != 0, p.stderr
assert "sorry," in p.stderr.lower(), p.stderr

# 6. R3-1-07: escaped identifiers with dots and SV keywords preserved without truncation or collision
with open("escf2.sv", "w") as f:
    f.write(
        "module escf2(input logic \\a.b , input logic clk, output logic y);\n"
        "  logic b;\n"
        "  assign b = 1'b0;\n"
        "  assign y = \\a.b ;\n"
        "  a0: assert property (@(posedge clk) \\a.b );\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "escf2.sv", "--emit-formal-sv=escf2_bind.sv", "escf2"])
assert p.returncode == 0, p.stderr
bind = open("escf2_bind.sv").read()
assert ".\\a.b (\\a.b )" in bind, bind
assert ".b(b)" not in bind, bind

with open("esckw.sv", "w") as f:
    f.write(
        "module \\top.dut (input logic clk, input logic \\wire , input logic \\iff );\n"
        "  a0: assert property (@(posedge clk) \\wire && \\iff );\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "esckw.sv", "--emit-formal-sv=esckw_bind.sv", "top.dut"])
assert p.returncode == 0, p.stderr
bind = open("esckw_bind.sv").read()
assert "bind \\top.dut  \\top.dut_formal  u_formal" in bind, bind
assert ".\\wire (\\wire )" in bind, bind
assert ".\\iff (\\iff )" in bind, bind

with open("escf3.sv", "w") as f:
    f.write(
        "module escf3(input logic \\a.b , input logic b, output logic y);\n"
        "  assign y = b;\n"
        "  a0: assert property (@(posedge b) \\a.b );\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "escf3.sv", "--emit-formal-rtlil=escf3.il", "escf3"])
assert p.returncode == 0, p.stderr
il = open("escf3.il").read()
assert "wire input" in il and "\\a.b" in il and "\\b" in il, il

# 7. R3-1-10: reserved formal output/internal port names are disambiguated cleanly
with open("cl.sv", "w") as f:
    f.write(
        "module cl(input bit clk, input bit formal_fail_0, input bit formal_fair_0,\n"
        "          input bit tnfa_0, input bit buchi_0, input bit m4_0, input bit sva_0);\n"
        "  a0: assert property (@(posedge clk)\n"
        "    formal_fail_0 & formal_fair_0 & tnfa_0 & buchi_0 & m4_0 & sva_0);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "cl.sv", "--emit-formal-sv=cl_bind.sv", "cl"])
assert p.returncode == 0, p.stderr
bind = open("cl_bind.sv").read()
assert ".in$formal_fail_0(formal_fail_0)" in bind, bind
assert ".formal_fail_0()" in bind, bind
for rn in ("formal_fair_0", "tnfa_0", "buchi_0", "m4_0", "sva_0"):
    assert f".in${rn}({rn})" in bind, (rn, bind)

print("PASSED")
PYEOF
