#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Offline checks for cx.cpp2/1. A C++ compiler and an upstream oracle are optional."""
import argparse
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = "main: () -> int = {\n%s\n    return 0;\n}\n"
FILL = "fill: (out x: int, out y: int) = { x = 1; y = 2; }\n"
UPDATE = "adjust: (inout x: int, inout y: int) = { x += 1; y += 1; }\n"
COPY = "#include <string>\ntake: (copy s: std::string) = { _ = s.size(); }\n"
TAKE = '    s: std::string = "old";\n    take(move s);\n    _ = s.size();'
REPLACE = 'replace: (out s: std::string) = { s = "new"; }\n'
EXIT = (COPY + 'branch: (flag: bool) -> int = {\n    s: std::string = "old";\n'
        '    %s\n    _ = s.size();\n    return 0;\n}\n')
MAPPING = """// #line 987654321 "invented.cpp"
#include <string>


id: (x: int) -> int = {
    // source comment


    return x + 45;
}

main: () -> int = {
    return id(1);
}
"""

CASES = {
    "delayed": ("CX2007", MAIN % "    x: int; x = x + 1;"),
    "out": ("CX2007", "f: (out x: int) = { x = x + 1; }\n"),
    "partial": ("CX2007", "f: (out x: int, cond: bool) = { if cond { x = 1; } }\n"),
    "full": ("ok", "f: (out x: int, cond: bool) = { if cond { x = 1; } else { x = 2; } x += 1; }\n"),
    "alias": ("CX2001", FILL + MAIN % "    x: int = 1; fill(out x, out x);"),
    "unaliased": ("ok", FILL + MAIN % "    x: int; y: int; fill(out x, out y);"),
    "later": ("CX2001", MAIN % "    x: int = 1; adjust(x, x);" + UPDATE),
    "nested": ("CX2001", "read: (out x: int, n: int) = { x = n; }\n" +
               MAIN % "    x: int = 1; read(out x, x + 1);"),
    "transfer": ("CX2002", COPY + MAIN % TAKE),
    "assignment": ("ok", COPY + MAIN % TAKE.replace("_ = s.size()", 's = "new"; _ = s.size()')),
    "replacement": ("ok", COPY + REPLACE + MAIN % TAKE.replace("_ =", "replace(out s); _ =")),
    "rvalue": ("ok", COPY.replace("copy s", "move s") + MAIN % TAKE),
    "readonly": ("ok", COPY.replace("copy s", "in_ref s") + MAIN % TAKE),
    "scalar": ("ok", "take: (copy n: int) = { _ = n + 1; }\n" +
               MAIN % "    n: int = 1; take(move n); _ = n + 1;"),
    "maybe": ("CX2002", COPY + MAIN % TAKE.replace("take(move s);", "if true { take(move s); }")),
    "early": ("ok", COPY + MAIN % TAKE.replace("take(move s);", "if true { take(move s); return 0; }")),
    "throw_true": ("ok", EXIT % "if flag { take(move s); throw (42); }"),
    "throw_false": ("ok", EXIT % "if flag { _ = s.size(); } else { take(move s); throw (42); }"),
    "throw_nested": ("ok", EXIT % (
        "if flag { take(move s); if flag { throw (1); } else { return 0; } }")),
    "throw_handler_exit": ("ok", EXIT % (
        "try { if flag { take(move s); throw (1); } } catch (n: int) { return n; }")),
    "throw_handler_normal": ("CX2002", EXIT % (
        "try { if flag { take(move s); throw (1); } } catch (n: int) { _ = n; }")),
    "throw_before_reset": ("CX2002", EXIT % (
        'try { take(move s); s = "new"; } catch (n: int) { _ = n; }')),
    "throw_after_reset": ("ok", EXIT % (
        'try { take(move s); throw (1); } catch (n: int) { _ = n; } s = "new";')),
    "throw_inner_resume": ("CX2002", EXIT % (
        "try { try { if flag { take(move s); throw (1); } } catch (n: int) { throw (n); } } "
        "catch (outer: int) { _ = outer; }")),
    "throw_loop": ("CX2002", EXIT % (
        "if flag { take(move s); while false { throw (1); } }")),
    "return_loop": ("CX2002", EXIT % (
        "if flag { take(move s); while false { return 1; } }")),
    "return_inside_loop": ("ok", EXIT % (
        "while flag { if flag { take(move s); return 42; } break; }")),
    "throw_inside_loop": ("ok", EXIT % (
        "while flag { if flag { take(move s); throw (42); } break; }")),
    "break_before_throw": ("CX2002", EXIT % (
        "while flag { if flag { take(move s); if flag { break; } throw (42); } break; }")),
    "mapping": ("ok", MAPPING),
}


def require(value, *details):
    if not value:
        raise AssertionError(details)


def categories(content):
    # Differential test only. Permit removal of auto-move wrappers around
    # plain names or their deferred value, redundant forwarding under an
    # explicit move, and the corresponding output-padding adjustment.
    plain = re.sub(rb"cpp2::move\((\w+(?:\.value\(\))?)\)", rb"\1", content)
    plain = re.sub(rb"std::move\(CPP2_FORWARD\((\w+)\)\)", rb"std::move(\1)", plain)
    return re.sub(rb"[ \t]+", b"", plain)


def check(args, work):
    def run(*cmd, status=0):
        proc = subprocess.run(list(map(str, cmd)), cwd=work, capture_output=True, timeout=240)
        if status is not None:
            require(proc.returncode == status, cmd, proc.returncode, proc.stdout[:500], proc.stderr[:1500])
        return proc

    version = run(args.frontend, "-cx-version")
    require(version.stdout in (b"cx.cpp2/1\n", b"cx.cpp2/1\r\n") and not version.stderr, version)
    flags = ["-quiet", "-format-colon-errors", "-clean-cpp1"]
    stats = {"dialect": "cx.cpp2/1", "accepted": 0, "rejected": 0}
    if args.upstream:
        require(run(args.upstream, "-cx-version", status=None).stdout.strip() != b"cx.cpp2/1", "same dialect")

    def mappings(source, output):
        origins = source.read_bytes().splitlines()
        generated = output.read_bytes().splitlines()
        result, last = {}, 0
        for record in Path(str(output) + ".cxmap").read_bytes().splitlines():
            generated_line, source_line = map(int, record.split(b"\t"))
            require(last < generated_line <= len(generated), record)
            require(0 < source_line <= len(origins), record)
            require(generated[generated_line - 1].strip(), record)
            result[generated_line] = source_line
            last = generated_line
        return result

    for label, (expected, source) in CASES.items():
        file = work / (label + ".cpp2")
        file.write_text(source, encoding="utf-8")
        output = file.with_suffix(".cpp")
        proc = run(args.frontend, "-cx-map", *flags, file.name, status=0 if expected == "ok" else 1)
        if expected == "ok":
            stats["accepted"] += 1
            table = mappings(file, output)
            require(table, file, "empty source map")
            if label == "mapping":
                generated = output.read_text().splitlines()
                for needle, origin in (("#include <string>", 2), ("return x + 45", 9), ("return id(1)", 13)):
                    line = next(n for n, text in enumerate(generated, start=1) if needle in text)
                    require(table.get(line) == origin, table, needle)
                require(all(not text.lstrip().startswith("#line") for text in generated), generated)
        else:
            stats["rejected"] += 1
            require(not output.exists() and ("[" + expected + "]").encode() in proc.stderr, file, proc.stderr)
        if args.upstream and expected != "ok" and label != "partial":
            run(args.upstream, *flags, file.name)

    header = work / "shared.h2"
    header.write_text("shared: (x: int) -> int = {\n    return x + 1;\n}\n")
    run(args.frontend, "-cx-map", "-quiet", header.name, "mapping.cpp2")
    require(2 in mappings(header, work / "shared.h").values(), "header origin")
    require(9 in mappings(work / "mapping.cpp2", work / "mapping.cpp").values(), "second unit")
    reference = ROOT / "cx-tests/last_use.cpp2"
    output = work / "last_use.cpp"
    if args.upstream:
        run(args.upstream, *flags, reference)
        require("update(cpp2::move(a), cpp2::move(b))" in output.read_text(), "missing original counterexample")
    run(args.frontend, "-cx-map", *flags, reference)
    lowered = output.read_text()
    for snippet in ("update(a, b)", "external_update(n)", "probe(x)", "probe(std::move(x))",
                    "relay(x)", "probe(CPP2_FORWARD(v))", "native::increment(z)"):
        require(snippet in lowered, snippet, lowered)
    mappings(reference, output)
    if args.cxx:
        exe = work / ("out.exe" if os.name == "nt" else "out")
        run(args.cxx, "-std=c++23", "-O2", "-DNDEBUG", "-isystem", ROOT / "include",
            ROOT / "cx-tests/out.cpp", "-o", exe)
        run(exe)
        require(b"out requires a non-null target" in run(exe, "null", status=1).stderr, "null target")
        run(args.cxx, "-std=c++23", "-O2", "-DNDEBUG", "-isystem", ROOT / "include",
            output, "-o", exe)
        run(exe)
        stats["runtime"] = "passed"
        stats["lastUse"] = "passed"
    if args.corpus:
        same, categories_changed, rejected, different = 0, 0, 0, []
        for original in sorted((ROOT / "regression-tests").glob("*.cpp2")):
            a = run(args.upstream, *flags, original, status=None)
            output = work / original.name[:-1]
            content = output.read_bytes() if a.returncode == 0 else None
            output.unlink(missing_ok=True)
            b = run(args.frontend, "-cx-map", *flags, original, status=None)
            if a.returncode == b.returncode == 0:
                integrated = output.read_bytes()
                if integrated == content:
                    same += 1
                else:
                    require(categories(content) == categories(integrated), original)
                    require(content.count(b"cpp2::move(") > integrated.count(b"cpp2::move(") or
                            content.count(b"std::move(CPP2_FORWARD(") >
                            integrated.count(b"std::move(CPP2_FORWARD("), original)
                    categories_changed += 1
                mappings(original, output)
            elif a.returncode == b.returncode == 1:
                rejected += 1
            else:
                require(a.returncode == 0 and b.returncode == 1 and b"[CX2001]" in b.stderr,
                        original, a.returncode, b.returncode, b.stderr[:1500])
                different.append(original.name)
        require(different == ["pure2-autodiff.cpp2"], different)
        stats["upstream"] = {"identical": same, "categories": categories_changed,
                             "bothRejected": rejected, "stricter": different}
    print(json.dumps(stats, sort_keys=True))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("frontend", type=Path)
    parser.add_argument("--cxx", type=Path, help="CXC or other GCC-compatible host C++ compiler")
    parser.add_argument("--upstream", type=Path, help="independently built upstream cppfront")
    parser.add_argument("--corpus", action="store_true", help="compare the upstream regression corpus")
    options = parser.parse_args()
    if options.corpus and not options.upstream:
        parser.error("--corpus requires --upstream")
    for option in ("frontend", "cxx", "upstream"):
        if getattr(options, option):
            setattr(options, option, getattr(options, option).resolve(strict=True))
    with tempfile.TemporaryDirectory(prefix="cx-cpp2-") as tmp:
        check(options, Path(tmp))
