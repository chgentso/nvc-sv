set -xe

# Regression tests for R3-1-01, R3-1-06, and R3-1-09:
# --netlist collision-free escaped port/pin naming and SV string parameter escaping.

python3 - <<'PYEOF'
import json
import subprocess

def run(args):
    return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

# 1. R3-1-01: colliding escaped port names on child instance must not crash
with open("esc_min.sv", "w") as f:
    f.write(
        "module child(input logic \\a.b , input logic \\a/b , input logic \\a/b#2 , output logic y);\n"
        "  assign y = \\a.b & \\a/b & \\a/b#2 ;\n"
        "endmodule\n"
        "module top(input logic a, input logic b, input logic c, output logic y);\n"
        "  child u(a, b, c, y);\n"
        "endmodule\n"
    )

p = run(["nvc", "-a", "--no-save", "esc_min.sv", "-e", "top"])
assert p.returncode == 0, p.stderr
p = run(["nvc", "--netlist", "top"])
assert p.returncode == 0, p.stderr
d = json.loads(p.stdout)
child_ports = list(d["modules"]["top.u"]["ports"].keys())
inst_dirs = list(d["modules"]["top"]["cells"]["u"]["port_directions"].keys())
inst_conns = list(d["modules"]["top"]["cells"]["u"]["connections"].keys())
assert len(child_ports) == 4, child_ports
assert len(set(child_ports)) == 4, child_ports
assert child_ports == inst_dirs == inst_conns, (child_ports, inst_dirs, inst_conns)

# 2. R3-1-06: colliding top-level port names must produce unique JSON keys
with open("topport.sv", "w") as f:
    f.write(
        "module topport(input logic \\a.b , input logic \\a/b , output logic y);\n"
        "  assign y = \\a.b & \\a/b ;\n"
        "endmodule\n"
    )

p = run(["nvc", "-a", "--no-save", "topport.sv", "-e", "topport"])
assert p.returncode == 0, p.stderr
p = run(["nvc", "--netlist", "topport"])
assert p.returncode == 0, p.stderr
pairs = []
def hook(ps):
    pairs.append(ps)
    return dict(ps)
d = json.loads(p.stdout, object_pairs_hook=hook)
ports_obj = d["modules"]["topport"]["ports"]
assert len(ports_obj) == 3, ports_obj
for ps in pairs:
    ks = [k for k, _ in ps]
    assert len(ks) == len(set(ks)), f"duplicate JSON keys: {ks}"
bits = [tuple(v["bits"]) for k, v in ports_obj.items() if v["direction"] == "input"]
assert len(bits) == 2 and bits[0] != bits[1], ports_obj

# 3. R3-1-06: colliding process pins must not be merged into one multi-bit pin
with open("proc_col.sv", "w") as f:
    f.write(
        "module proc_col(input logic a, input logic b, output logic y);\n"
        "  logic \\x.y , \\x/y ;\n"
        "  assign \\x.y = a;\n"
        "  assign \\x/y = b;\n"
        "  assign y = \\x.y ^ \\x/y ;\n"
        "endmodule\n"
    )

p = run(["nvc", "-a", "--no-save", "proc_col.sv", "-e", "proc_col"])
assert p.returncode == 0, p.stderr
p = run(["nvc", "--netlist", "proc_col"])
assert p.returncode == 0, p.stderr
d = json.loads(p.stdout)
cells = d["modules"]["proc_col"]["cells"]
found_xor = False
for cname, cell in cells.items():
    conns = cell["connections"]
    if len(conns) == 3:
        found_xor = True
        for pin, pbits in conns.items():
            assert len(pbits) == 1, (cname, conns)
assert found_xor, cells

# 4. R3-1-09: SV string parameter control characters and escapes round-trip (incl. embedded NUL)
with open("strp.sv", "w") as f:
    f.write(
        'module child #(parameter string S = "def") ();\n'
        "endmodule\n"
        "module top;\n"
        '  child #(.S("a\\nb\\t\\r\\v\\f\\a\\"c\\\\d\\x01\\177\\000z\\x00w")) u();\n'
        "endmodule\n"
    )

p = run(["nvc", "-a", "--no-save", "strp.sv", "-e", "top"])
assert p.returncode == 0, p.stderr
p = run(["nvc", "--netlist", "top"])
assert p.returncode == 0, p.stderr
d = json.loads(p.stdout)
u = d["modules"]["top"]["cells"]["u"]
expected = 'a\nb\t\r\v\f\a"c\\d\x01\x7f\x00z\x00w'
assert u["generics"][0]["value"] == expected, repr(u["generics"][0]["value"])
assert u["parameters"]["S"] == '"a\\nb\\t\\r\\v\\f\\a\\"c\\\\d\\001\\177\\000z\\000w"', repr(u["parameters"]["S"])

print("PASSED")
PYEOF
