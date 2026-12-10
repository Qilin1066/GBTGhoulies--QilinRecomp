#!/usr/bin/env python3
"""The differential test's settings for the build being tested, derived
from what `qilin lift` and `qilin insns` write, never copied by hand.

`qilin lift` writes gen/conventions.json from recomp/src/game.hpp: the code
sections, the library ranges and the C runtime's hand-written conventions.
From those and the reachable-instruction listing this module works out:

  code        the code pages (read and execute in both emulators, everything
              else read and write), from the first code section to the last,
              page-rounded;
  crt         the library ranges inside .text (the C runtime and XAPI): after
              each x87 instruction there, a register outside double's range
              skips the trial (EmuFixups);
  glue_pops   for each of game.hpp's stack_glue entries that is a shared
              epilogue (pops, then ret, on every path), how many words of its
              caller's frame it pops before returning: a trial puts that many
              words under the return address;
  returns_past  game.hpp's returns_past_caller;
  x87_args    the library functions that read x87 registers they didn't
              load: walking every path from the entry, into direct callees,
              up to its ret or an indirect jump, the most registers read
              below what the function pushed. A trial always gives them that many.

Run on its own it prints them, to be read against the code before a run:
  settings.py --gen <work>/gen --insns <work>/insns.txt
It needs nothing but Python (no Unicorn), so it also runs where the
difftest itself doesn't.
"""
import argparse
import json
import os
import re
import sys

PAGE = 0x1000

LOADS = {"fld1", "fldz", "fldpi", "fldl2e", "fldl2t", "fldlg2", "fldln2", "fild", "fbld"}
ONE_OPERAND = {"fchs", "fabs", "fsqrt", "frndint", "fsin", "fcos", "ftst", "fxam", "f2xm1"}
PUSH_AFTER_READ = {"fsincos", "fptan", "fxtract"}
TWO_POP = {"fpatan", "fyl2x", "fyl2xp1"}
TWO_KEEP = {"fscale", "fprem", "fprem1"}
NO_STACK = {"fldcw", "fnstcw", "fstcw", "fnstsw", "fstsw", "fwait", "wait", "fnclex", "fclex", "ffree", "fnop", "fldenv",
            "fnstenv"}
RESETS = {"fninit", "finit", "fnsave", "fsave", "frstor", "fincstp", "fdecstp"}  # end the walk: the stack is replaced
ARITH = {"fadd", "fsub", "fsubr", "fmul", "fdiv", "fdivr", "fiadd", "fisub", "fisubr", "fimul", "fidiv", "fidivr"}
COMPARE = {"fcom", "fcomp", "fucom", "fucomp", "ficom", "ficomp", "fcomi", "fcomip", "fucomi", "fucomip"}
STORES = {"fst", "fstp", "fist", "fistp", "fisttp", "fbstp"}


def st_regs(ops):
    return [int(x) for x in re.findall(r"\bst(\d)\b", ops)]


def x87_effect(mnem, ops):
    """(x87 registers read, relative to the top before the instruction;
    values pushed, negative for pops), or None where the walk must stop."""
    regs = st_regs(ops)
    mem = "ptr [" in ops
    if mnem in RESETS:
        return None
    if mnem in NO_STACK:
        return [], 0
    if mnem == "ffreep":
        return [], -1
    if mnem == "fld":
        return (regs if not mem else []), 1
    if mnem in LOADS:
        return [], 1
    if mnem in STORES:
        return [0], -1 if mnem.endswith("p") else 0
    if mnem in ONE_OPERAND:
        return [0], 0
    if mnem in PUSH_AFTER_READ:
        return [0], 1
    if mnem in TWO_POP:
        return [0, 1], -1
    if mnem in TWO_KEEP:
        return [0, 1], 0
    if mnem == "fxch":
        return [0, regs[0] if regs else 1], 0
    if mnem in ("fcompp", "fucompp"):
        return [0, 1], -2
    if mnem in COMPARE:
        reads = [0] if mem else [0, *regs] if regs else [0, 1]
        return reads, -1 if mnem.endswith("p") else 0
    base = mnem[:-1] if mnem.endswith("p") and mnem[:-1] in ARITH else mnem
    if base in ARITH:
        if mem:
            return [0], 0
        reads = regs if regs else [0, 1]
        return reads, -1 if base != mnem else 0
    return None  # an x87 instruction this walk doesn't know: stop rather than guess


def read_listing(path):
    insns = {}
    for line in open(path):
        parts = line.split(None, 3)
        if len(parts) < 4:
            continue
        mnem, _, text = parts[3].rstrip("\n").partition("\t")
        ops = text.split(None, 1)[1] if " " in text else ""
        insns[int(parts[0], 16)] = (int(parts[1]), mnem, ops)
    return insns


def branch_target(ops):
    m = re.fullmatch(r"0x([0-9A-Fa-f]+)", ops.strip())
    return int(m.group(1), 16) if m else None


def x87_args(insns, entry, limit=2000, nest=3):
    """How many x87 registers a function reads before loading them, over
    every path from its entry to a ret or indirect jump. A direct call is
    followed into the callee (up to `nest` deep) and its ret back to the
    call's next instruction: a C runtime entry such as pow's loads its
    argument in a helper and then reads the exponent its caller pushed."""
    need = 0
    seen = set()
    work = [(entry, 0, ())]
    steps = 0
    while work and steps < limit:
        a, depth, rets = work.pop()
        while (a, depth, rets) not in seen and a in insns and steps < limit:
            seen.add((a, depth, rets))
            steps += 1
            n, mnem, ops = insns[a]
            if mnem.startswith("f"):
                eff = x87_effect(mnem, ops)
                if eff is None:
                    break
                reads, push = eff
                for r in reads:
                    need = max(need, r + 1 - depth)
                depth = max(-8, min(8, depth + push))
            if mnem == "call":
                t = branch_target(ops)
                if t is None or len(rets) >= nest:
                    break
                rets = rets + (a + n,)
                a = t
                continue
            if mnem == "ret":
                if not rets:
                    break
                a, rets = rets[-1], rets[:-1]
                continue
            if mnem in ("int3", "hlt", "ud2"):
                break
            if mnem == "jmp":
                t = branch_target(ops)
                if t is None:
                    break
                a = t
                continue
            if mnem.startswith("j") or mnem.startswith("loop"):
                t = branch_target(ops)
                if t is not None:
                    work.append((t, depth, rets))
            a += n
    return need


def glue_pops(insns, entry, limit=200):
    """Words of its caller's frame a shared epilogue pops before its ret, if
    every path from entry reaches a ret with the same count, through pushes,
    pops, esp moved by a constant, direct calls (taken as balanced) and
    instructions that don't write esp; None otherwise (a frame helper such
    as __SEH_prolog, or glue that returns through a register)."""
    results = set()
    seen = set()
    work = [(entry, 0)]
    steps = 0
    while work:
        a, words = work.pop()
        while (a, words) not in seen:
            if a not in insns or steps >= limit:
                return None
            seen.add((a, words))
            steps += 1
            n, mnem, ops = insns[a]
            operands = [o.strip() for o in ops.split(",")] if ops else []
            dst = operands[0] if operands else ""
            if mnem == "ret":
                results.add(words)
                break
            if mnem in ("push", "pushfd"):
                words -= 1
            elif mnem in ("pop", "popfd"):
                if dst == "esp":
                    return None
                words += 1
            elif mnem in ("add", "sub") and dst == "esp":
                if len(operands) != 2 or not re.fullmatch(r"0x[0-9A-Fa-f]+|\d+", operands[1]) or int(operands[1], 0) % 4:
                    return None
                words += (1 if mnem == "add" else -1) * int(operands[1], 0) // 4
            elif mnem in ("leave", "enter", "pushad", "popad") or (mnem == "xchg" and "esp" in operands):
                return None
            elif dst == "esp" and mnem not in ("cmp", "test"):
                return None  # esp from a register or memory: not a plain epilogue
            elif mnem == "call":
                if branch_target(ops) is None:
                    return None
            elif mnem == "jmp":
                a = branch_target(ops)
                if a is None:
                    return None
                continue
            elif mnem.startswith("j"):
                t = branch_target(ops)
                if t is None:
                    return None
                work.append((t, words))
            a += n
    if len(results) != 1:
        return None
    w = results.pop()
    return w if w > 0 else None


def lifted_functions(gen):
    out = []
    for line in open(os.path.join(gen, "table.cpp")):
        m = re.search(r"\{0x([0-9A-Fa-f]{8})u, fn_", line)
        if m:
            out.append(int(m.group(1), 16))
    return out


def derive(gen, insns_path):
    conv = json.load(open(os.path.join(gen, "conventions.json")))
    insns = read_listing(insns_path)
    code = conv["code"]
    if not code:
        sys.exit("settings: the executable has no code section")
    text = next((s for s in code if s["name"] == ".text"), code[0])
    code_lo = min(s["lo"] for s in code) & ~(PAGE - 1)
    code_hi = (max(s["hi"] for s in code) + PAGE - 1) & ~(PAGE - 1)
    crt = [(lo, hi) for lo, hi in conv["libraries"] if text["lo"] <= lo < text["hi"]]
    if not crt:  # nothing recorded (another build): all of .text
        crt = [(text["lo"], text["hi"])]
    pops = {}
    for g in conv["stack_glue"]:
        w = glue_pops(insns, g)
        if w:
            pops[g] = w
    args = {}
    for f in lifted_functions(gen):
        if any(lo <= f < hi for lo, hi in crt):
            k = x87_args(insns, f)
            if k:
                args[f] = k
    return {"code": (code_lo, code_hi), "crt": crt, "glue_pops": pops, "returns_past": set(conv["returns_past_caller"]),
            "x87_args": args}


def describe(s):
    hexes = lambda d: "{" + ", ".join(f"0x{a:X}: {v}" for a, v in sorted(d.items())) + "}"
    return "\n".join([
        f"code pages      0x{s['code'][0]:X}-0x{s['code'][1]:X}",
        "C runtime       " + ", ".join(f"0x{lo:X}-0x{hi:X}" for lo, hi in s["crt"]),
        f"glue pops       {hexes(s['glue_pops'])}",
        "returns past    {" + ", ".join(f"0x{a:X}" for a in sorted(s["returns_past"])) + "}",
        f"x87 arguments   {hexes(s['x87_args'])} ({len(s['x87_args'])})",
    ])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gen", required=True, help="the folder `qilin lift --out` wrote")
    ap.add_argument("--insns", required=True, help="`qilin insns <game> -o` (reachable instructions)")
    a = ap.parse_args()
    print(describe(derive(a.gen, a.insns)))


if __name__ == "__main__":
    main()
