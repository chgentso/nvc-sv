set -xe

# Regression tests for R3-1-02, R3-1-03, R3-1-05, R3-1-07, and R3-1-10:
# Formal SVA immediate timing controls, hierarchical/interface references,
# bind-attached assertions, escaped identifiers, and reserved port names.

python3 - <<'PYEOF'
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

# 3. R3-1-02: multi-event / level-sensitive / delayed timing with assertion -> clean sorry
for name, body in [
    ("imm_async", "always @(posedge clk or negedge rst_n) a0: assert (a);"),
    ("imm_lvl", "always @(a) a0: assert (a);"),
    ("imm_dly", "always @(posedge clk) begin #1; a0: assert (a); end"),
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

# @* with immediate assertion is accepted as combinational
with open("imm_star.sv", "w") as f:
    f.write(
        "module imm_star(input bit a);\n"
        "  always @* a0: assert (a);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "imm_star.sv", "--emit-formal-rtlil=imm_star.il", "imm_star"])
assert p.returncode == 0, p.stderr
assert "cell $assert" in open("imm_star.il").read()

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

# 6. R3-1-07: escaped identifiers with dots preserved without truncation or collision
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

# 7. R3-1-10: input port named formal_fail_0 is disambiguated cleanly
with open("cl.sv", "w") as f:
    f.write(
        "module cl(input bit clk, input bit formal_fail_0);\n"
        "  a0: assert property (@(posedge clk) formal_fail_0);\n"
        "endmodule\n"
    )
p = run(["nvc", "-a", "--no-save", "cl.sv", "--emit-formal-sv=cl_bind.sv", "cl"])
assert p.returncode == 0, p.stderr
bind = open("cl_bind.sv").read()
assert ".in$formal_fail_0(formal_fail_0)" in bind, bind
assert ".formal_fail_0()" in bind, bind

print("PASSED")
PYEOF
