#
#  Copyright (C) 2026  Nick Gasson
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

"""Greedy IR reducer for SV cases (a first cut of plan section 6).

    python3 -m hdlfuzz reduce CASEDIR --build B --a ref --b default --out DIR

Predicate: configurations a and b still show a difference of the same
level and kind as the original (class B "within-time" differences do not
count), both runs end normally, and every candidate passes svir.check().
Passes, coarse to fine, repeated while something shrinks: fewer cycles,
drop instances / items / monitors, drop statements, take one branch of
an if or case, replace expressions by a constant or by an operand of the
same type, constant inputs.  An undriven internal signal is legal SV (it
stays x), so dropping a driver keeps the design legal; outputs keep
their driver.
"""

import copy
import dataclasses
import os
import shutil
import time

from . import casefile, caseio, compare, run, svir


def _key(sig):
    """level-what/where/kind of a signature: what must survive."""
    p = sig.split("/")
    return tuple(p[:3])


def target_keys(verdict):
    return {_key(s) for s in verdict.signatures(True)
            if "within-time" not in s}


class Reducer:
    def __init__(self, tools, a, b, work, budget=600, log=None):
        self.tools, self.a, self.b = tools, a, b
        self.work = work
        self.deadline = time.monotonic() + budget
        self.n = 0
        self.cache = {}
        self.log = log or (lambda s: None)
        self.target = None

    def verdict(self, case):
        files = casefile.render(case)
        key = files["dut.sv"] + files["tb.sv"]
        if key in self.cache:
            return self.cache[key]
        self.n += 1
        d = os.path.join(self.work, "cand")
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        for n, t in files.items():
            with open(os.path.join(d, n), "w") as f:
                f.write(t)
        c = caseio.load_case(d)
        res = run.run_case(self.tools, c, [self.a, self.b],
                           os.path.join(self.work, "run%d" % (self.n % 2)))
        shutil.rmtree(os.path.join(self.work, "run%d" % (self.n % 2)),
                      ignore_errors=True)
        ok = all(r.outcome in ("ok", "failure") for r in res.values())
        v = compare.compare_case(res, ref=self.a,
                                 meta=dict(c.meta, lang="sv")) if ok else None
        self.cache[key] = v
        return v

    def holds(self, case):
        try:
            if svir.errors(case):
                return False
        except (ValueError, TypeError, KeyError, AttributeError):
            return False
        v = self.verdict(case)
        return v is not None and bool(target_keys(v) & self.target)

    def try_(self, case, mutate):
        if time.monotonic() > self.deadline:
            return None
        c = copy.deepcopy(case)
        try:
            if mutate(c) is False:
                return None
        except (IndexError, KeyError, ValueError, AttributeError):
            return None
        return c if self.holds(c) else None

    # ------------------------------------------------------------ passes

    def p_cycles(self, case):
        while case.tb.cycles > 4:
            n = max(4, case.tb.cycles // 2)

            def cut(c, n=n):
                c.tb.cycles = n
                for i in c.tb.inputs:
                    i.values = i.values[:n]
                c.tb.clean_from = min(c.tb.clean_from, n - 1)
            c = self.try_(case, cut)
            if c is None:
                break
            case = c
        return case

    def p_items(self, case):
        changed = True
        while changed:
            changed = False
            for name in [m.name for m in case.design.modules]:
                mods = {m.name: k for k, m in enumerate(case.design.modules)}
                if name not in mods:
                    continue
                m = case.design.modules[mods[name]]
                mi = mods[name]
                outs = {p.name for p in m.ports if p.dir == "out"}
                for ii in range(len(m.items) - 1, -1, -1):
                    mods = {x.name: k for k, x in
                            enumerate(case.design.modules)}
                    if name not in mods:
                        break
                    mi = mods[name]
                    if ii >= len(case.design.modules[mi].items):
                        continue
                    it = case.design.modules[mi].items[ii]
                    w = svir.item_rw(it)[1] if not isinstance(
                        it, (svir.SInst, svir.SGenFor, svir.SGenIf)) else set()
                    if isinstance(it, svir.SInst):
                        w = {pm.actual for pm in it.ports}
                        w &= outs
                    if w & outs:
                        continue

                    def drop(c, mi=mi, ii=ii):
                        del c.design.modules[mi].items[ii]
                        _prune_modules(c)
                    c = self.try_(case, drop)
                    if c is not None:
                        case, changed = c, True
        return case

    def p_stmts(self, case):
        for path in list(_stmt_list_paths(case)):
            try:
                lst = _get(case, path)
            except (IndexError, KeyError, AttributeError, TypeError):
                continue
            if not isinstance(lst, list):
                continue
            for k in range(len(lst) - 1, -1, -1):
                if k >= len(_get(case, path)):
                    continue
                def drop(c, path=path, k=k):
                    del _get(c, path)[k]
                c = self.try_(case, drop)
                if c is not None:
                    case = c
                    continue
                s = _get(case, path)[k] if k < len(_get(case, path)) else None
                alts = []
                if isinstance(s, svir.SIf):
                    alts = [s.then, s.els or []]
                elif isinstance(s, svir.SCase):
                    alts = [it.body for it in s.items] + [s.default or []]
                for body in alts:
                    def take(c, path=path, k=k, body=body):
                        lst2 = _get(c, path)
                        lst2[k:k + 1] = copy.deepcopy(body)
                    c = self.try_(case, take)
                    if c is not None:
                        case = c
                        break
        return case

    def p_exprs(self, case):
        for path in list(_expr_paths(case)):
            try:
                e = _get(case, path)
            except (IndexError, KeyError, AttributeError, TypeError):
                continue
            if not hasattr(e, "t") or isinstance(e, (svir.SConst,
                                                     svir.SGVar)):
                continue
            cands = []
            for f in ("a", "b", "c"):
                x = getattr(e, f, None)
                if x is not None and getattr(x, "t", None) == e.t:
                    cands.append(x)
            for p in getattr(e, "parts", None) or []:
                if getattr(p, "t", None) == e.t:
                    cands.append(p)
            t = e.t
            if isinstance(t, svir.SvT) and not (t.w == 32 and t.signed and
                                                t.bit):
                cands.append(svir.SConst(t, "0" * t.w))
                if not t.bit and not _in_index(path):
                    cands.append(svir.SConst(t, "x" * t.w))
            for x in cands:
                def rep(c, path=path, x=x):
                    _set(c, path, copy.deepcopy(x))
                c = self.try_(case, rep)
                if c is not None:
                    case = c
                    break
        return case

    def p_inputs(self, case):
        for k in range(len(case.tb.inputs)):
            def const(c, k=k):
                i = c.tb.inputs[k]
                i.values = [i.values[0]] * len(i.values)
            c = self.try_(case, const)
            if c is not None:
                case = c
                continue
            for j in range(1, len(case.tb.inputs[k].values)):
                v = case.tb.inputs[k].values[j]
                if not any(ch in "xz" for ch in v):
                    continue

                def clr(c, k=k, j=j):
                    i = c.tb.inputs[k]
                    i.values[j] = i.values[j].replace("x", "0").replace(
                        "z", "0")
                c = self.try_(case, clr)
                if c is not None:
                    case = c
        return case

    def p_tb(self, case):
        def nodump(c):
            c.tb.dump = []
        c = self.try_(case, nodump)
        return c or case

    def reduce(self, case):
        v = self.verdict(case)
        if v is None:
            raise SystemExit("the case does not run normally in both "
                             "configurations")
        self.target = target_keys(v)
        if not self.target:
            raise SystemExit("no class A/C difference between %s and %s" %
                             (self.a, self.b))
        self.log("target: %s" % sorted(self.target))
        size = None
        while time.monotonic() < self.deadline:
            for p in (self.p_cycles, self.p_items, self.p_tb, self.p_stmts,
                      self.p_exprs, self.p_inputs):
                case = p(case)
                self.log("%s: %d bytes, %d runs" % (
                    p.__name__, _size(case), self.n))
            s = _size(case)
            if s == size:
                break
            size = s
        return case


# ------------------------------------------------------------- helpers

def _size(case):
    f = casefile.render(case)
    return len(f["dut.sv"]) + len(f["tb.sv"])


def _prune_modules(case):
    """Drop modules no instance reaches any more."""
    mods = {m.name: m for m in case.design.modules}
    keep = set()

    def walk(n):
        keep.add(n)
        for it in svir.walk_items(mods[n].items):
            if isinstance(it, svir.SInst) and it.module not in keep:
                walk(it.module)
    walk(case.design.top)
    case.design.modules = [m for m in case.design.modules if m.name in keep]


def _get(root, path):
    x = root
    for p in path:
        x = x[p] if isinstance(p, int) else getattr(x, p)
    return x


def _set(root, path, v):
    parent = _get(root, path[:-1])
    if isinstance(path[-1], int):
        parent[path[-1]] = v
    else:
        setattr(parent, path[-1], v)


def _walk(x, path):
    yield path, x
    if dataclasses.is_dataclass(x) and not isinstance(x, type):
        for f in dataclasses.fields(x):
            v = getattr(x, f.name)
            if isinstance(v, list) or (dataclasses.is_dataclass(v) and
                                       not isinstance(v, type)):
                yield from _walk(v, path + (f.name,))
    elif isinstance(x, list):
        for k, v in enumerate(x):
            yield from _walk(v, path + (k,))


STMT_FIELDS = ("body", "then", "els", "default")


def _stmt_list_paths(case):
    for path, x in _walk(case.design, ("design",)):
        if isinstance(x, list) and path and path[-1] in STMT_FIELDS and \
           not (len(path) > 1 and path[-1] == "body" and
                isinstance(_get(case, path[:-1]), svir.SReset)):
            yield path


EXPR_FIELDS = ("value", "cond", "sel", "a", "b", "c", "parts")


def _expr_paths(case):
    """Paths of expression nodes, parents first (replacing a parent
    removes more)."""
    for path, x in _walk(case.design, ("design",)):
        if hasattr(x, "KIND") and x.KIND in _EXPR_KINDS and \
           not isinstance(x, svir.SRef):
            # not the target of an assignment
            if "target" in path:
                continue
            yield path


_EXPR_KINDS = {"sv_bsel", "sv_psel", "sv_ipsel", "sv_fsel", "sv_msel",
               "sv_cat", "sv_rep", "sv_un", "sv_bin", "sv_cond",
               "sv_cast"}


def _in_index(path):
    return any(p in ("idx", "start") for p in path if isinstance(p, str))


def reduce_case(tools, casedir, a, b, out, work, budget=600, log=print):
    case = casefile.load_case(casedir)
    os.makedirs(work, exist_ok=True)
    r = Reducer(tools, a, b, work, budget, log)
    small = r.reduce(case)
    casefile.write_case(small, out)
    log("reduced %d -> %d bytes in %d runs: %s" % (
        _size(case), _size(small), r.n, out))
    return small
