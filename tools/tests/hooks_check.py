"""The hooks on the game's functions, checked without a disc or a build.

A hook is an address in three places: a k...Hooks list in recomp/src/game.hpp,
which `qilin lift` has the lifted function call the runtime for; the loop in
recomp/src/main.cpp that reads the list; and the ..._begin and ..._end in
recomp/runtime/host/ that know the address (rt::before_entry and
rt::after_return in aspect.cpp ask them in turn; for a function done whole, the
..._instead that rt::instead_of asks). One left out was found only
in the game: "unknown game entry hook" the first time the function ran, or
nothing at all where only the list lacked it.
"""
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parents[2]
if len(sys.argv) == 2:  # another tree, for trying the check itself
    root = pathlib.Path(sys.argv[1])
problems = []


def code(path):
    """A source without its comments (strings stay)."""
    text = path.read_text(encoding="utf-8")
    return re.sub(r'("(?:\\.|[^"\\\n])*")|//[^\n]*|/\*.*?\*/', lambda m: m.group(1) or "", text, flags=re.S)


game = code(root / "recomp/src/game.hpp")
lift = code(root / "recomp/src/main.cpp")
listed = {}  # address: the list it is in
lists = re.findall(r"\b(k\w*Hooks)\s*=\s*\{(.*?)\};", game, re.S)
if not lists:
    problems.append("game.hpp: no k...Hooks list found (has its shape changed? this check reads it)")
for name, body in lists:
    if not re.search(rf"\b{name}\b", lift):
        problems.append(f"game.hpp's {name} isn't read in recomp/src/main.cpp: none of its functions is hooked")
    for text in re.findall(r"0x[0-9A-Fa-f]+", body):
        address = int(text, 16)
        if address in listed:
            problems.append(f"0x{address:05X} is in {listed[address]} and in {name}: only the first ..._begin that knows it would run")
        listed.setdefault(address, name)

handled = {}  # address: where a ..._begin or ..._end names it
literals = set()
begins, ends, insteads = [], [], []
whole = set()  # addresses an ..._instead names
for path in sorted((root / "recomp/runtime/host").glob("*.cpp")):
    if path.stem.endswith(("_test", "_tests")):
        continue
    text = code(path)
    bodies = re.findall(r"^bool (\w+)_(begin|end|instead)\(rt::Context& \w+, uint32_t fn\) \{\n(.*?)^\}", text, re.S | re.M)
    if not bodies:
        continue
    literals |= {int(x, 16) for x in re.findall(r"\b0x[0-9A-Fa-f]+\b", text)}
    constants = {name: int(value, 16) for name, value in re.findall(r"\b(k\w+)\s*=\s*(0x[0-9A-Fa-f]+)\b", text)}
    for name, kind, body in bodies:
        {"begin": begins, "end": ends, "instead": insteads}[kind].append(name)
        for constant in re.findall(r"\bcase (k\w+)\s*:|\bfn [!=]= (k\w+)\b", body):
            constant = constant[0] or constant[1]
            if constant in constants:
                handled.setdefault(constants[constant], f"{path.name}, {name}_{kind} ({constant})")
                if kind == "instead":
                    whole.add(constants[constant])

for address, name in listed.items():
    if address not in literals:
        problems.append(f"0x{address:05X} is in game.hpp's {name}, but no file with a ..._begin in recomp/runtime/host/ names it: "
                        "the game would stop with \"unknown game entry hook\"")
for address, name in listed.items():
    if (name == "kInsteadHooks") != (address in whole):
        problems.append(f"0x{address:05X} is in {name}, " + ("but no ..._instead names it: the lifted function would always run" if name == "kInsteadHooks" else
                        "but an ..._instead names it: only kInsteadHooks has the lifted function ask"))
for address, where in handled.items():
    if address not in listed:
        problems.append(f"0x{address:05X} is handled in {where}, but is in no k...Hooks list of game.hpp: it would never run")

asks = code(root / "recomp/runtime/host/aspect.cpp")
called = {kind: re.findall(rf"\bhost::(\w+)_{kind}\(c, fn\)", asks) for kind in ("begin", "end", "instead")}
for kind, names in (("begin", begins), ("end", ends), ("instead", insteads)):
    for name in names:
        if name not in called[kind]:
            problems.append(f"{name}_{kind} isn't asked in aspect.cpp's {dict(begin='before_entry', end='after_return', instead='instead_of')[kind]}")
if sorted(called["begin"]) != sorted(called["end"]):
    problems.append("aspect.cpp's before_entry and after_return don't ask the same files: " +
                    ", ".join(sorted(set(called["begin"]) ^ set(called["end"]))))

for problem in problems:
    print("hooks:", problem)
print(f"{len(listed)} hooked functions in {len(lists)} lists, {len(begins)} files that act on them: {'failed' if problems else 'all in place'}")
sys.exit(1 if problems else 0)
