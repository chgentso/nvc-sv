#
#  Copyright (C) 2026  Christos Gentsos
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU General Public License as published by
#  the Free Software Foundation, either version 3 of the License, or
#  (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU General Public License for more details.
#
#  You should have received a copy of the GNU General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
#

"""Reduced visibility: access specs and the comparison of late-observer logs.

The simulator keeps a signal visible only if something known before time 0
needs it (--access=auto), or because it was asked to (--access=full,
--access=SPEC, --access-file=FILE); a late request on a hidden signal
fails with "... is not visible ...".  The late-observer probe
(test/vpi/vpi_probe.c, test/vhpi/vhpi_probe.c) logs that as the value
"<hidden>" (get, scan, final) or the status "hidden" (callback registration,
put, force, release).  What must hold, whatever is visible:

  1. a signal that is not hidden has the value of the reference run, line by
     line (never a stale value); in SystemVerilog the value-change callbacks
     of a signal in one time step count as one, with its last value, and a
     callback that the reference run has and the configuration has not is
     accepted (glitches, changes to the same value), but not the other way
     round and not another value;
  2. a signal is hidden in all its lines or in none (hidden is a property of
     the signal, not of the moment);
  3. nothing is hidden under --access=full, nothing the testbench itself
     reads or writes, nothing the access file asks for.

The access file has one spec per line, "[r:|rw:]GLOB" adds, "-GLOB" removes
what an earlier line added; GLOB is a hierarchical path with "." or ":" as
separators, case-insensitive, "*" within one level, "**" across levels.
"""

import re

from .signatures import Difference, mask_report

# probe log: "P <time> <kind> [<name> [<rest>]]"
_LINE = re.compile(r"^P (\S+) (\S+)(?: (\S+))?(?: (.*))?$")
NAMED = frozenset(("get", "scan", "final", "cb", "cbreg", "cbdel", "put",
                   "force", "release", "nosig"))
VALUED = frozenset(("get", "scan", "final", "cb"))     # last field is a value
STATUS = frozenset(("cbreg", "put", "force", "release"))
HIDDEN_VALUE = "<hidden>"
HIDDEN_STATUS = "hidden"


# ------------------------------------------------------------ access specs

def parse_specs(lines):
    """[(mode, glob)] of an access file, mode "r", "rw" or "-"; blank lines
    and comments are dropped."""
    out = []
    for raw in lines:
        s = raw.split("#", 1)[0].strip()
        if not s:
            continue
        if s.startswith("-"):
            out.append(("-", s[1:].strip()))
        elif s.lower().startswith("rw:"):
            out.append(("rw", s[3:].strip()))
        elif s.lower().startswith("r:"):
            out.append(("r", s[2:].strip()))
        else:
            out.append(("rw", s))
    return out


def _path(name):
    """Hierarchical path as a list of lower-case levels; a memory word
    index ("mem[3]") belongs to the memory."""
    name = re.sub(r"\[\d+\]$", "", name)
    return [x for x in re.split(r"[.:]", name.lower()) if x]


def glob_match(glob, name):
    """True if the hierarchical name matches the glob."""
    g, n = _path(glob), _path(name)

    def rec(i, j):
        if i == len(g):
            return j == len(n)
        if g[i] == "**":
            return any(rec(i + 1, k) for k in range(j, len(n) + 1))
        if j == len(n):
            return False
        if re.fullmatch(".*".join(re.escape(p) for p in g[i].split("*")),
                        n[j]):
            return rec(i + 1, j + 1)
        return False
    return rec(0, 0)


def requested(specs, name):
    """Mode ("r", "rw") the specs give a name, or None: the last matching
    line wins and "-" removes."""
    mode = None
    for m, g in specs:
        if glob_match(g, name):
            mode = None if m == "-" else m
    return mode


# ---------------------------------------------------------- probe logs

def parse_probe(text):
    """[(kind, name, rest, raw)] of the probe lines of a run; the digest
    line is not part of it (it follows from the others)."""
    out = []
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("P digest "):
            continue            # "P digest <lines> <hash>": no time field
        m = _LINE.match(line)
        if not m:
            continue
        kind, name, rest = m.group(2), m.group(3), m.group(4) or ""
        if kind not in NAMED:
            # header, end and error lines keep their text
            rest = " ".join(x for x in (name, rest) if x)
            name = None
        out.append((kind, name, rest, line))
    return out


def _is_hidden(kind, rest):
    if kind in VALUED:
        return rest == HIDDEN_VALUE
    if kind in STATUS:
        return rest == HIDDEN_STATUS
    return False


def cb_groups(lines):
    """{(time, name): last value} of the value-change callbacks of a log:
    the callbacks of one signal in one time step count as one."""
    g = {}
    for k, n, r, raw in lines:
        if k == "cb":
            g[(_LINE.match(raw).group(1), n)] = r
    return g


def hidden_names(lines):
    return {n for k, n, r, _ in lines if n is not None and _is_hidden(k, r)}


def _diff(cfg, ref, kind, shape, detail, rules=()):
    return Difference("L1", "probe", cfg, ref, kind, shape, detail,
                      list(rules))


def compare_probe_access(cfg_text, ref_text, cfg, ref, access="",
                         observed=(), specs=(), sv=False):
    """First difference of the late-observer log of configuration cfg
    against the reference run, or None.  access: "full" (nothing may be
    hidden), "auto" or "file"; observed: names that are always visible;
    specs: parsed access file lines (names they request must be visible);
    sv: SystemVerilog, callbacks compared per time step."""
    a, b = parse_probe(cfg_text), parse_probe(ref_text)
    rules = ["x-hidden-signal-accepted"]
    for k, n, r, raw in a:
        if k == "ERROR":
            return _diff(cfg, ref, "probe-error", "",
                         "probe reports: " + raw[:100], rules)
    hid = hidden_names(a)
    seen = {}
    for k, n, r, raw in a:
        if n is None:
            continue
        seen.setdefault(n, set()).add(_is_hidden(k, r))
    flip = sorted(n for n, v in seen.items() if len(v) == 2 and n in hid)
    if flip:
        return _diff(cfg, ref, "hidden-flips", "",
                     "%s is hidden in some lines only" % flip[0], rules)
    if hid and access == "full":
        return _diff(cfg, ref, "hidden-under-full", "",
                     "%s hidden with --access=full" % sorted(hid)[0], rules)
    obs = {x.lower() for x in observed}
    for n in sorted(hid):
        if n.lower() in obs:
            return _diff(cfg, ref, "hidden-observer", "",
                         "%s is read by the testbench but hidden" % n, rules)
        if requested(specs, n):
            return _diff(cfg, ref, "hidden-requested", "",
                         "%s is in the access file but hidden" % n, rules)
    keep_a = [x for x in a if x[1] not in hid]
    keep_b = [x for x in b if x[1] not in hid]
    if sv:
        # glitches may vanish and so may callbacks of changes to the value a
        # signal had: every callback of the configuration (one per signal
        # and time step, last value) must be one of the reference run, the
        # other lines are compared without callbacks
        ga, gb = cb_groups(keep_a), cb_groups(keep_b)
        for key in sorted(ga):
            if key not in gb:
                return _diff(cfg, ref, "extra-callback", "",
                             "callback of %s at %s is not in the reference "
                             "run" % (key[1], key[0]), rules)
            if ga[key] != gb[key]:
                return _diff(cfg, ref, "stale-value",
                             mask_report("P cb " + key[1] + " " + gb[key]),
                             "callback of %s at %s: config %s vs ref %s" %
                             (key[1], key[0], ga[key][:40], gb[key][:40]),
                             rules)
        keep_a = [x for x in keep_a if x[0] != "cb"]
        keep_b = [x for x in keep_b if x[0] != "cb"]
    n = min(len(keep_a), len(keep_b))
    i = next((k for k in range(n) if keep_a[k][3] != keep_b[k][3]), None)
    if i is None:
        if len(keep_a) == len(keep_b):
            return None
        longer, kind = (keep_a, "extra-line") \
            if len(keep_a) > len(keep_b) else (keep_b, "missing-line")
        x = longer[n]
        return _diff(cfg, ref, kind, mask_report(x[3]),
                     "%s: %s" % (kind, x[3][:100]), rules)
    x, y = keep_a[i], keep_b[i]
    raws_a, raws_b = [z[3] for z in keep_a], [z[3] for z in keep_b]
    if raws_a[i + 1:] == raws_b[i:]:
        return _diff(cfg, ref, "extra-line", mask_report(x[3]),
                     "extra line #%d: %s" % (i, x[3][:100]), rules)
    if raws_a[i:] == raws_b[i + 1:]:
        return _diff(cfg, ref, "missing-line", mask_report(y[3]),
                     "missing line #%d: %s" % (i, y[3][:100]), rules)
    kind = "stale-value" if (x[0], x[1]) == (y[0], y[1]) else "line-differs"
    return _diff(cfg, ref, kind, mask_report(y[3]),
                 "line #%d: config %s vs ref %s" % (i, x[3][:80], y[3][:80]),
                 rules)
