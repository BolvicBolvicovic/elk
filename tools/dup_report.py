#!/usr/bin/env python3
"""Reports repeated code: runs of lines that appear in two or more places.

    tools/dup_report.py [--window N] [--exact] [PATH ...]

Lines are compared after trimming; unless --exact is given identifiers, numbers and strings are
replaced by a placeholder too, so a copy with other names still matches (the usual case in this
code base: eight servers that differ in a prefix). Blank lines, comments, preprocessor lines and
lone braces are ignored. The default paths are src include python/elk tests python/tests tools.
Prints the longest runs and the files that carry the most repeated lines. Vendored code (vlib,
third_party) is skipped.
"""
import argparse
import collections
import re
import subprocess

KEYWORDS = {"if", "else", "for", "while", "switch", "case", "return", "break", "continue", "static", "const",
            "void", "bool", "char", "int", "struct", "enum", "typedef", "sizeof", "default", "goto", "NULL",
            "true", "false", "u8", "u16", "u32", "u64", "s32", "s64", "f64", "def", "class", "import", "from",
            "self", "None", "True", "False", "in", "not", "and", "or", "with", "raise", "try", "except"}


def shape(line):
    """The line with its strings, numbers and identifiers replaced."""
    line = re.sub(r'"(\\.|[^"\\])*"', "S", line)
    line = re.sub(r"\b0x[0-9a-fA-F]+\b|\b\d+\b", "N", line)
    return re.sub(r"\b[A-Za-z_]\w*\b", lambda m: m.group(0) if m.group(0) in KEYWORDS or m.group(0) in "NS" else "I", line)


def load(paths, exact):
    names = subprocess.check_output(["git", "ls-files", *paths], text=True).split()
    skip = ("vlib/", "third_party/")
    lines = {}
    for name in names:
        if not name.endswith((".c", ".h", ".py")) or name.startswith(skip):
            continue
        kept = []
        for number, text in enumerate(open(name, errors="replace"), 1):
            text = text.strip()
            if not text or text in ("{", "}", "};", "});", ")") or text.startswith(("//", "/*", "*", "#", '"""')):
                continue
            text = re.sub(r"\s+", " ", text)
            kept.append((number, text if exact else shape(text)))
        lines[name] = kept
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--window", type=int, default=10, help="shortest run to report, in lines (default 10)")
    parser.add_argument("--exact", action="store_true", help="compare the text, not its shape")
    parser.add_argument("--top", type=int, default=30, help="how many runs and files to print")
    parser.add_argument("paths", nargs="*", default=["src", "include", "python/elk", "tests", "python/tests", "tools"])
    args = parser.parse_args()
    window = args.window
    lines = load(args.paths, args.exact)

    where = collections.defaultdict(list)
    for name, kept in lines.items():
        for start in range(len(kept) - window + 1):
            where[tuple(text for _, text in kept[start:start + window])].append((name, start))
    covered = collections.defaultdict(set)
    for key, places in where.items():
        # a window of nothing but placeholders is boilerplate, not a copy
        if len(places) < 2 or len(set(key)) < 4:
            continue
        for name, start in places:
            covered[name].update(range(start, start + window))

    runs = []
    for name, rows in covered.items():
        ordered = sorted(rows)
        first = previous = ordered[0]
        for row in ordered[1:] + [None]:
            if row is None or row != previous + 1:
                runs.append((previous - first + 1, name, lines[name][first][0], lines[name][previous][0]))
                if row is not None:
                    first = row
            previous = row if row is not None else previous
    runs.sort(reverse=True)
    total = sum(len(rows) for rows in covered.values())
    print(f"{total} repeated lines in {len(covered)} files (window {window}, "
          f"{'exact' if args.exact else 'by shape'})\n")
    print("longest runs (lines, file, from, to):")
    for count, name, start, end in runs[:args.top]:
        print(f"  {count:4d}  {name}:{start}-{end}")
    print("\nfiles with the most repeated lines (repeated, of kept lines):")
    for name, rows in sorted(covered.items(), key=lambda item: -len(item[1]))[:args.top]:
        print(f"  {len(rows):4d} of {len(lines[name]):5d}  {name}")


if __name__ == "__main__":
    main()
