#!/usr/bin/env python3
"""spcasm: a small assembler for the SNES's sound processor (SPC700).

usage: spcasm.py SOURCE OUTPUT [--symbols FILE]

Writes the bytes from the first .org on (the program is loaded there), and with --symbols the
labels as "name address" lines (hex).

Syntax, one statement a line (';' starts a comment):
  name:                 a label (a name starting with '.' is local to the last global label)
  name = expression     a constant
  .org expression       where the following bytes go (only forwards)
  .db expr, ...         bytes; .dw expr, ...: little-endian words; .ds count: zero bytes
  .incbin "file"        the bytes of a file
  instruction operands  as in Sony's manual, with these operand spellings:
    #expr   immediate        expr    direct page (0-255)      !expr   absolute
    expr+x, expr+y, !expr+x, !expr+y     indexed
    (x), (x)+, (y)   indirect through X / Y      [expr+x], [expr]+y   indirect
    expr.bit         a bit of a direct page byte (set1, clr1, bbs, bbc)
    a, x, y, ya, sp, psw, c    registers
Expressions are Python expressions over numbers ($hex, %bin, decimal) and labels; 'lo(e)' and
'hi(e)' give the low and high byte.
"""
import re
import sys

ALU = {"or": 0x00, "and": 0x20, "eor": 0x40, "cmp": 0x60, "adc": 0x80, "sbc": 0xA0}
BRANCH = {"bra": 0x2F, "beq": 0xF0, "bne": 0xD0, "bcs": 0xB0, "bcc": 0x90, "bvs": 0x70,
          "bvc": 0x50, "bmi": 0x30, "bpl": 0x10}
IMPLIED = {"nop": 0x00, "clrc": 0x60, "setc": 0x80, "notc": 0xED, "clrv": 0xE0, "clrp": 0x20,
           "setp": 0x40, "di": 0xC0, "ei": 0xA0, "ret": 0x6F, "reti": 0x7F, "sleep": 0xEF,
           "stop": 0xFF, "xcn": 0x9F, "das": 0xBE, "daa": 0xDF}


class Error(Exception):
    pass


def split_operands(text):
    """Operands separated by commas (none inside brackets)."""
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def classify(op):
    """An operand's kind and its expression text."""
    o = op.strip()
    low = o.lower()
    if low in ("a", "x", "y", "ya", "sp", "psw", "c"):
        return low, None
    if low == "(x)":
        return "(x)", None
    if low == "(x)+":
        return "(x)+", None
    if low == "(y)":
        return "(y)", None
    if o.startswith("#"):
        return "imm", o[1:]
    m = re.fullmatch(r"\[(.*)\+\s*x\s*\]", o, re.I)
    if m:
        return "[dp+x]", m.group(1)
    m = re.fullmatch(r"\[(.*)\]\s*\+\s*y", o, re.I)
    if m:
        return "[dp]+y", m.group(1)
    if o.startswith("!"):
        m = re.fullmatch(r"!(.*)\+\s*([xy])", o, re.I)
        if m:
            return "abs+" + m.group(2).lower(), m.group(1)
        return "abs", o[1:]
    m = re.fullmatch(r"(.*)\+\s*([xy])", o, re.I)
    if m:
        return "dp+" + m.group(2).lower(), m.group(1)
    m = re.fullmatch(r"(.*)\.([0-7])", o)
    if m:
        return "bit", (m.group(1), int(m.group(2)))
    return "dp", o


class Assembler:
    def __init__(self):
        self.symbols = {}
        self.final = False

    def value(self, expr):
        text = re.sub(r"\$([0-9a-fA-F]+)", lambda m: str(int(m.group(1), 16)), expr)
        text = re.sub(r"%([01]+)", lambda m: str(int(m.group(1), 2)), text)
        text = re.sub(r"(?<![\w.])\.(\w+)", lambda m: self.scope + "__" + m.group(1), text)
        env = dict(self.symbols)
        env["lo"] = lambda v: v & 0xFF
        env["hi"] = lambda v: (v >> 8) & 0xFF
        try:
            return int(eval(text, {"__builtins__": {}}, env))
        except NameError:
            if self.final:
                raise Error("unknown name in '%s'" % expr)
            return 0
        except Exception as e:
            raise Error("bad expression '%s': %s" % (expr, e))

    def dp(self, expr):
        v = self.value(expr)
        if self.final and not 0 <= v <= 0xFF:
            raise Error("direct page address out of range: %s = %d" % (expr, v))
        return v & 0xFF

    def word(self, expr):
        v = self.value(expr)
        if self.final and not 0 <= v <= 0xFFFF:
            raise Error("address out of range: %s = %d" % (expr, v))
        return [v & 0xFF, (v >> 8) & 0xFF]

    def rel(self, expr, after):
        target = self.value(expr)
        d = target - after
        if self.final and not -128 <= d <= 127:
            raise Error("branch too far (%d)" % d)
        return d & 0xFF

    def encode(self, mn, ops, pc):
        k = [classify(o) for o in ops]
        kinds = tuple(x[0] for x in k)
        e = [x[1] for x in k]
        if mn in IMPLIED and not ops:
            return [IMPLIED[mn]]
        if mn in ALU:
            b = ALU[mn]
            if kinds[0] == "a":
                t = kinds[1]
                if t == "imm":
                    return [b | 0x08, self.value(e[1]) & 0xFF]
                if t == "(x)":
                    return [b | 0x06]
                if t == "dp":
                    return [b | 0x04, self.dp(e[1])]
                if t == "dp+x":
                    return [b | 0x14, self.dp(e[1])]
                if t == "abs":
                    return [b | 0x05] + self.word(e[1])
                if t == "abs+x":
                    return [b | 0x15] + self.word(e[1])
                if t == "abs+y":
                    return [b | 0x16] + self.word(e[1])
                if t == "[dp+x]":
                    return [b | 0x07, self.dp(e[1])]
                if t == "[dp]+y":
                    return [b | 0x17, self.dp(e[1])]
            if kinds == ("dp", "dp"):
                return [b | 0x09, self.dp(e[1]), self.dp(e[0])]
            if kinds == ("dp", "imm"):
                return [b | 0x18, self.value(e[1]) & 0xFF, self.dp(e[0])]
            if kinds == ("(x)", "(y)"):
                return [b | 0x19]
            if mn == "cmp" and kinds[0] in ("x", "y"):
                table = {("x", "imm"): 0xC8, ("x", "dp"): 0x3E, ("x", "abs"): 0x1E,
                         ("y", "imm"): 0xAD, ("y", "dp"): 0x7E, ("y", "abs"): 0x5E}
                op = table.get(kinds)
                if op is not None:
                    if kinds[1] == "imm":
                        return [op, self.value(e[1]) & 0xFF]
                    if kinds[1] == "dp":
                        return [op, self.dp(e[1])]
                    return [op] + self.word(e[1])
        if mn == "mov":
            table = {
                ("a", "imm"): 0xE8, ("a", "(x)"): 0xE6, ("a", "(x)+"): 0xBF, ("a", "dp"): 0xE4,
                ("a", "dp+x"): 0xF4, ("a", "abs"): 0xE5, ("a", "abs+x"): 0xF5, ("a", "abs+y"): 0xF6,
                ("a", "[dp+x]"): 0xE7, ("a", "[dp]+y"): 0xF7,
                ("x", "imm"): 0xCD, ("x", "dp"): 0xF8, ("x", "dp+y"): 0xF9, ("x", "abs"): 0xE9,
                ("y", "imm"): 0x8D, ("y", "dp"): 0xEB, ("y", "dp+x"): 0xFB, ("y", "abs"): 0xEC,
                ("(x)", "a"): 0xC6, ("(x)+", "a"): 0xAF, ("dp", "a"): 0xC4, ("dp+x", "a"): 0xD4,
                ("abs", "a"): 0xC5, ("abs+x", "a"): 0xD5, ("abs+y", "a"): 0xD6,
                ("[dp+x]", "a"): 0xC7, ("[dp]+y", "a"): 0xD7,
                ("dp", "x"): 0xD8, ("dp+y", "x"): 0xD9, ("abs", "x"): 0xC9,
                ("dp", "y"): 0xCB, ("dp+x", "y"): 0xDB, ("abs", "y"): 0xCC,
                ("a", "x"): 0x7D, ("a", "y"): 0xDD, ("x", "a"): 0x5D, ("y", "a"): 0xFD,
                ("x", "sp"): 0x9D, ("sp", "x"): 0xBD,
            }
            if kinds == ("dp", "dp"):
                return [0xFA, self.dp(e[1]), self.dp(e[0])]
            if kinds == ("dp", "imm"):
                return [0x8F, self.value(e[1]) & 0xFF, self.dp(e[0])]
            op = table.get(kinds)
            if op is not None:
                out = [op]
                for kind, ex in zip(kinds, e):
                    if kind in ("imm",):
                        out.append(self.value(ex) & 0xFF)
                    elif kind in ("dp", "dp+x", "dp+y", "[dp+x]", "[dp]+y"):
                        out.append(self.dp(ex))
                    elif kind in ("abs", "abs+x", "abs+y"):
                        out += self.word(ex)
                return out
        if mn in ("movw", "addw", "subw", "cmpw"):
            code = {"movw": None, "addw": 0x7A, "subw": 0x9A, "cmpw": 0x5A}[mn]
            if mn == "movw" and kinds == ("ya", "dp"):
                return [0xBA, self.dp(e[1])]
            if mn == "movw" and kinds == ("dp", "ya"):
                return [0xDA, self.dp(e[0])]
            if code and kinds == ("ya", "dp"):
                return [code, self.dp(e[1])]
        if mn in ("incw", "decw") and kinds == ("dp",):
            return [0x3A if mn == "incw" else 0x1A, self.dp(e[0])]
        if mn in ("inc", "dec"):
            inc = mn == "inc"
            if kinds == ("a",):
                return [0xBC if inc else 0x9C]
            if kinds == ("x",):
                return [0x3D if inc else 0x1D]
            if kinds == ("y",):
                return [0xFC if inc else 0xDC]
            if kinds == ("dp",):
                return [0xAB if inc else 0x8B, self.dp(e[0])]
            if kinds == ("dp+x",):
                return [0xBB if inc else 0x9B, self.dp(e[0])]
            if kinds == ("abs",):
                return [0xAC if inc else 0x8C] + self.word(e[0])
        if mn in ("asl", "lsr", "rol", "ror"):
            base = {"asl": 0x00, "rol": 0x20, "lsr": 0x40, "ror": 0x60}[mn]
            if kinds == ("a",):
                return [base | 0x1C]
            if kinds == ("dp",):
                return [base | 0x0B, self.dp(e[0])]
            if kinds == ("dp+x",):
                return [base | 0x1B, self.dp(e[0])]
            if kinds == ("abs",):
                return [base | 0x0C] + self.word(e[0])
        if mn == "xcn" and kinds == ("a",):
            return [0x9F]
        if mn == "mul" and kinds == ("ya",):
            return [0xCF]
        if mn == "div" and kinds == ("ya", "x"):
            return [0x9E]
        if mn in BRANCH and kinds == ("dp",):
            return [BRANCH[mn], self.rel(e[0], pc + 2)]
        if mn == "cbne" and kinds == ("dp", "dp"):
            return [0x2E, self.dp(e[0]), self.rel(e[1], pc + 3)]
        if mn == "cbne" and kinds == ("dp+x", "dp"):
            return [0xDE, self.dp(e[0]), self.rel(e[1], pc + 3)]
        if mn == "dbnz" and kinds == ("y", "dp"):
            return [0xFE, self.rel(e[1], pc + 2)]
        if mn == "dbnz" and kinds == ("dp", "dp"):
            return [0x6E, self.dp(e[0]), self.rel(e[1], pc + 3)]
        if mn in ("bbs", "bbc") and kinds == ("bit", "dp"):
            addr, bit = e[0]
            return [(0x03 if mn == "bbs" else 0x13) | bit << 5, self.dp(addr), self.rel(e[1], pc + 3)]
        if mn in ("set1", "clr1") and kinds == ("bit",):
            addr, bit = e[0]
            return [(0x02 if mn == "set1" else 0x12) | bit << 5, self.dp(addr)]
        if mn in ("jmp", "call") and kinds in (("abs",), ("dp",)):   # (a plain label: absolute)
            return [0x5F if mn == "jmp" else 0x3F] + self.word(e[0])
        if mn == "jmp" and len(ops) == 1 and re.fullmatch(r"\[!.*\+\s*x\s*\]", ops[0], re.I):
            inner = re.fullmatch(r"\[!(.*)\+\s*x\s*\]", ops[0], re.I).group(1)
            return [0x1F] + self.word(inner)
        if mn in ("push", "pop") and len(kinds) == 1:
            table = {("push", "a"): 0x2D, ("push", "x"): 0x4D, ("push", "y"): 0x6D, ("push", "psw"): 0x0D,
                     ("pop", "a"): 0xAE, ("pop", "x"): 0xCE, ("pop", "y"): 0xEE, ("pop", "psw"): 0x8E}
            op = table.get((mn, kinds[0]))
            if op is not None:
                return [op]
        raise Error("cannot encode: %s %s" % (mn, ", ".join(ops)))

    def run(self, lines, final):
        self.final = final
        self.scope = ""
        pc = None
        start = None
        out = bytearray()
        for number, raw in lines:
            line = raw.split(";", 1)[0].strip()
            if not line:
                continue
            try:
                m = re.match(r"^([A-Za-z_.][\w.]*):\s*(.*)$", line)
                if m:
                    name = m.group(1)
                    if name.startswith("."):
                        name = self.scope + "__" + name[1:]
                    else:
                        self.scope = name
                    if pc is None:
                        raise Error("a label before .org")
                    if not final and name in self.symbols and self.symbols[name] != pc and self.pass1:
                        raise Error("label defined twice: " + name)
                    self.symbols[name] = pc
                    line = m.group(2).strip()
                    if not line:
                        continue
                m = re.match(r"^([A-Za-z_]\w*)\s*=\s*(.+)$", line)
                if m:
                    self.symbols[m.group(1)] = self.value(m.group(2))
                    continue
                parts = line.split(None, 1)
                mn = parts[0].lower()
                rest = parts[1] if len(parts) > 1 else ""
                if mn == ".org":
                    new = self.value(rest)
                    if pc is None:
                        pc = start = new
                    elif new < pc:
                        raise Error(".org backwards")
                    else:
                        out += bytes(new - pc)
                        pc = new
                    continue
                if pc is None:
                    raise Error("code before .org")
                if mn == ".db":
                    data = []
                    for o in split_operands(rest):
                        if o.startswith('"'):
                            data += list(o.strip('"').encode())
                        else:
                            data.append(self.value(o) & 0xFF)
                elif mn == ".dw":
                    data = []
                    for o in split_operands(rest):
                        data += self.word(o)
                elif mn == ".ds":
                    data = [0] * self.value(rest)
                elif mn == ".incbin":
                    data = list(open(rest.strip().strip('"'), "rb").read())
                else:
                    data = self.encode(mn, split_operands(rest), pc)
                out += bytes(data)
                pc += len(data)
            except Error as err:
                raise Error("line %d: %s\n  %s" % (number, err, raw.rstrip()))
        return start, bytes(out)

    def assemble(self, text):
        lines = list(enumerate(text.splitlines(), 1))
        self.pass1 = True
        self.run(lines, False)
        self.pass1 = False
        self.run(lines, False)   # (labels settle: sizes do not depend on values)
        return self.run(lines, True)


def main():
    args = sys.argv[1:]
    symbols = None
    if "--symbols" in args:
        i = args.index("--symbols")
        symbols = args[i + 1]
        del args[i:i + 2]
    if len(args) != 2:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    a = Assembler()
    try:
        start, data = a.assemble(open(args[0]).read())
    except Error as err:
        print("spcasm: %s: %s" % (args[0], err), file=sys.stderr)
        sys.exit(1)
    open(args[1], "wb").write(data)
    if symbols:
        with open(symbols, "w") as f:
            for name, value in sorted(a.symbols.items(), key=lambda x: x[1]):
                f.write("%s %04x\n" % (name, value & 0xFFFF))
    print("spcasm: %d bytes at $%04x" % (len(data), start))


if __name__ == "__main__":
    main()
