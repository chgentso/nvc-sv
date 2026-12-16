# crashfuzz: crash fuzzer for the front ends

`crashfuzz.py` mutates VHDL and (System)Verilog sources and gives every
mutant to `nvc -a` and, when the analysis succeeds, to `nvc -e` for each top
unit of the file.  The goal is that no input crashes the parser, the semantic
checks, elaboration or lowering: a mutant must be accepted or rejected with a
diagnostic (`sorry, ... not supported` included).

Python 3, standard library only, one file.  Nothing here is built by `make`.

```
python3 crashfuzz.py selftest                                  # checks the tool itself, no nvc needed
python3 crashfuzz.py corpus --out C --exclude REGEX DIR...     # seed corpus from source trees
python3 crashfuzz.py run --nvc BUILD/bin/nvc --corpus C --seeds 0..49999 --out R --jobs 8 [--max-minutes 25]
python3 crashfuzz.py triage --nvc BUILD/bin/nvc --out CLUSTERS R [R2 ...]
python3 crashfuzz.py min --nvc BUILD/bin/nvc crash.sv --out small.sv
python3 crashfuzz.py mutant --corpus C 1234                    # print the mutant of one seed
```

Use a debug build with the address sanitizer (`--enable-debug --enable-asan`):
assertions and sanitizer reports find far more than signals alone.

## What counts as a crash

| kind | detected by |
|---|---|
| `asan`, `ubsan` | a sanitizer report in the output |
| `assert` | `Assertion ... failed` |
| `signal` | `*** Caught signal`, or the process died from a signal |
| `fatal` | a fatal error with a stack trace (`fatal_trace`), "internal error" |
| `hang` | no result within `--timeout` seconds (default 30) per command |
| `mem` | more memory than `--rss-mb` (default 2048), or an allocation failure |

Everything else, whatever the exit status, is a clean result.  nvc runs with
`-H 64m` (under ASan the default simulation heap costs more than 1 GB of
shadow memory per process) and, for an uninstalled build, with `-L` pointing
at the `lib` directory of the build.

Each crash gets a signature: the kind, the assertion or normalised message
text, and the first two distinct functions of the stack that are not error
reporting or libc frames (recursion collapses to one frame).  A process that
hangs is sent `SIGABRT` first so that its stack names where it was.

## Corpus

`corpus` copies files with the extensions `.v .sv .vh .svh .vhd .vhdl` up to
`--max-bytes` (default 6000) into `C/sv` and `C/vhdl`, without duplicates.
Small files keep the runs short and the reproducers readable.  Use sources
whose licence allows it (this repository's `test/` directory, open test
suites); `--exclude` leaves out directories by path.

## Mutators

A mutant is a corpus file with one to four of these applied, chosen by the
seed (the same corpus and seed always give the same bytes):

| name | what it does |
|---|---|
| `delete`, `dup`, `swap` | delete, duplicate or exchange tokens or short token runs |
| `keyword` | another keyword, mostly of the same family (`always`/`always_comb`, `signal`/`variable`, `to`/`downto`, ...) |
| `truncate`, `cutout` | cut the file at a token boundary, or cut a run out of the middle |
| `rename` | identifiers: a use names another object, a declaration disappears, two names become one, a name gets a predefined meaning |
| `number` | literal edge cases: huge values and widths, zero widths, x/z, signed, based and real literals, divisions by zero |
| `range` | bounds of a range swapped, zero, negative, huge, or its direction reversed |
| `snippet` | a hand-written declaration, statement or expression at a statement boundary or in place of an operand, tied to names of the file |
| `splice` | a construct (design unit, subprogram, process, block, statement) of another corpus file or of this one moved into a different context, or exchanged with a construct here |
| `bracket` | brackets and `begin`/`end` removed, doubled or inserted |
| `nest` | very deep nesting of an operand or of a statement |

## Triage

`run` keeps up to `--keep` inputs per signature under `R/crashes/<id>/` with
the command and the output, and counts the rest in `R/stats.json`.  `triage`
makes one cluster per signature: it reduces the smallest input (delta
debugging over lines, then over tokens, as long as the signature stays the
same) and writes `CLUSTERS/<id>/{min.sv|min.vhd, output.txt, cluster.json}`
and `CLUSTERS/clusters.tsv`.  Running `triage` again with more run directories
adds their counts and only minimises new signatures.

Different signatures can share a root cause; group them by hand from the
reduced inputs.  A reduced input that came from a GPL or LGPL suite may become
a regression test only after it has been reduced to a minimal own test.
