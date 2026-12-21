# CX Cpp2 language profile `cx.cpp2/1`

CX maintains this fork of [cppfront at 086c43d](https://github.com/hsutter/cppfront/tree/086c43db03c6654d079d8ef57947772789078145).
The fork retains the original license, authorship, parser and ISO C++ emitter.
CX defines the acceptance rules below and selects CXC Strict for Cpp2 builds.
The independent upstream executable is useful for regression comparisons.

## Build and test

Run the following from the repository root with a C++23 compiler. Substitute
a path to your CXC or GCC-compatible C++ compiler for `cxc`.

```sh
cxc -std=c++23 -O2 -DNDEBUG source/cppfront.cpp -o cppfront
./cppfront -cx-version
./cppfront -quiet -cx-map example.cpp2
cxc -std=c++23 -isystem include -fcx-safety=strict example.cpp -o example
python3 -I cx-tests/check.py ./cppfront --cxx "$(command -v cxc)"
```

Only the last command needs Python. The optional test arguments
`--upstream /path/to/original/cppfront --corpus` run the pinned upstream
compiler separately, compare emitted C++ byte for byte, categorize changes
in automatic moves, check line maps and identify acceptance differences. The upstream automatic
differentiation sample `pure2-autodiff.cpp2` passes the same objects as
exclusive arguments and as operands in a sibling expression. This is a
deliberate CX2001 rejection. Evaluate the nested call into a separate
local before taking exclusive arguments.

## Checks before C++ emission

| Code | Rule in the CX syntax tree |
| --- | --- |
| CX2007 | The first assignment to a deferred local or `out` evaluates its right-hand side before publishing a usable value. Reading that same declaration in the expression is invalid. Definite initialization must also hold at a branch join. |
| CX2001 | A named object passed via `out`, a resolved `inout` parameter or a known transfer cannot appear in a sibling argument, including nested reads. Named locals are identified by their declaration. |
| CX2002 | Passing a writable, explicitly typed `std::string` with `move` to an exact `copy std::string` parameter consumes the value. Subsequent reads need assignment or a completed `out` call. Ordinary scalar copies, casts and reference bindings alone have no transfer effect. |

The checker recognizes simple identifiers and unambiguous, same-scope Cpp2
functions with matching argument counts. It tracks conditional paths, early
returns and the structured exception exits below. C++ overload resolution,
nonlocal effects, general aliasing, indirect calls, loops and arbitrary
exception edges require additional analysis.
Run the full Strict toolchain on generated C++ and the other translation
units. Passing these source checks alone proves no general memory safety
claim. Keep one version of the support headers across the program.

## Transfers and exceptional exits

A branch ending in a direct `return` or a standalone `throw (value);` has no
normal successor. The other branch keeps its own incoming state. For example,
after `if flag { take(move s); throw (42); }`, a later `observe(s)` sees the
original string. A nested conditional closes both paths only when both arms
terminate. A possibly empty loop does not supply this evidence. A jump that
can bypass the final statement also prevents this inference.

A call can throw after constructing its by-value argument. A handler that can
continue must account for the consumed slots on entry to its `try` block and
all transfers recorded while visiting that block, including nested blocks.
In `try { take(move s); s = "ready"; } catch (code: int) { _ = code; }`,
the assignment is skipped when the callee throws. Reading `s` afterwards
requires another full write. A handler that always returns or throws cannot
supply such a continuing path.

The visitor does not resolve declarations inside handler bodies. It never
assumes that a handler restores an object from an unbound name. It can
conservatively reject a valid program with such a restoration. The rules do
not analyze exception type matching, arbitrary expression control flow,
hidden transfers in handlers or destructor effects. Run CXC Strict on all
translation units for the additional type-directed checks.

## Last use at a C++ call boundary

A plain named argument preserves its lvalue category even at last use.
For example, the last statement `update(a, b)` can bind two parameters of
type `int&`. An external overload pair taking `int&` and `int&&` sees an
lvalue in `probe(x)` and an rvalue in `probe(move x)`. A forwarded parameter
retains its caller's category. A known, unambiguous Cpp2 `copy` or `move`
sink can still infer a safe last-use move. For an unknown API taking a
move-only value, explicitly request the transfer with `move`.

[The regression](cx-tests/last_use.cpp2) exercises an ordinary C++ function,
an overload pair, a Cpp2 forwarder, default arguments and qualified calls.
The upstream counterexample generated `update(cpp2::move(a), cpp2::move(b))`,
which cannot bind mutable references. A last-use rewrite could also change
which ordinary overload would run without a compiler error.

## Output storage

The pointer tag in `cpp2::impl::out<T>` selects ordinary or deferred storage
for the entire lifetime of the wrapper. Constructing the referent never
changes that tag. The first write to empty storage starts the object
lifetime. Further writes use the same live object. Nested wrappers share
the flag that records whether the chain constructed a new object. On
exceptional exit the first wrapper seeing that flag destroys the fresh
object and clears the flag. An already live object keeps its assigned
value. A null parent fails the output target contract before inspecting
the parent. See [the executable regression](cx-tests/out.cpp).

## Tool contract

* `-cx-version` prints exactly one line, `cx.cpp2/1`, and exits with
  success. The original `-version` reports the upstream version.
* `-cx-map` implies `-clean-cpp1` and requires a named output. It writes
  `<output>.cxmap` with one pair of decimal line numbers per row separated
  by one tab. Both start at 1. Generated rows strictly increase. For
  example, `16<TAB>9` maps generated line 16 to input line 9.
* Only physically emitted lines with a located token are mapped. The first
  located token on that line wins. Generated boilerplate can be absent from
  the map. No columns are inferred. Each output has its own map, including
  split pure-mode headers. Consumers should use a fresh output directory,
  require successful translation and validate bounds before remapping.
* The emitter derives locations from source positions and physical output
  line counts. It emits no synthetic `#line` in map mode. Mixed C++ input
  remains subject to the compiler's Strict rules, including its restriction
  on user-specified line directives.

[CX language specification and proof scope](https://github.com/trotsky1997/CX/blob/main/docs/cpp2-language.md)

## 中文摘要

CX 维护 `cx.cpp2/1` 的语言规则。转译器先在 Cpp2 语法树按声明检查首次初始化、
独占借用和已知的按值转移，再输出标准 C++，由 CXC Strict 检查生成代码和混合编译单元。
`CX2007` 拒绝首次赋值右侧提前读取自身，`CX2001` 拒绝同一调用中与独占实参冲突的读写，
`CX2002` 拒绝已知转移后的读取。重新赋值或正常完成的 `out` 可以恢复值。
仅绑定右值引用不会自动转移资源。普通具名实参在最后一次使用时仍保持左值，
以便绑定 C++ 的可变引用并保留重载选择。已知按值或移动接收者可保留安全的末次移动。
复杂别名、重载和异常控制流需要下游分析。

`-cx-version` 输出方言号。`-cx-map` 启用干净输出，并在目标旁写入 `.cxmap`。
每行以制表符分隔从 1 开始的生成行号与原始行号。没有可信来源的生成行可省略。
上游版本仅用于独立对照。测试命令中的 Python 只用于开发者回归。
