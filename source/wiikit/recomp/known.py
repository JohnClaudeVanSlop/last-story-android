"""SDK functions known by their code, for which the runtime has a version written by hand (runtime/ppc.h, sdk_*).

The generated function stays whole behind it: the version by hand says no where it does not hold (integer formats, the
hardware's addresses). It leaves every register and the memory as the generated code does (tools/isotest.py compares them),
so the analysis over calls (whole.py) goes by the generated code and is right for both.
"""
import re
import zlib


def _concat(text):
    hi = next(int(m[1], 16) for t in text if (m := re.match(r"lis r6, (-?0x[0-9a-f]+|-?\d+)$", t.strip().lower())))
    lo = next(int(m[1], 16) for t in text if (m := re.match(r"addi r6, r6, (-?0x[0-9a-f]+)$", t.strip().lower())))
    return f"if (PPC_LIKELY(sdk_mtx_concat(g, 0x{((hi << 16) + lo) & 0xFFFFFFFF:08X}u))) return;"


# (instructions, the sum over their text without what lis and addi of r6 add up to): the code in front
KNOWN = {(51, 4228812617): _concat}      # PSMTXConcat


def key(text):
    plain = [re.sub(r"^(lis r6|addi r6, r6),.*", r"\1", t.strip().lower()) for t in text]
    return len(plain), zlib.crc32("\n".join(plain).encode())


def by_hand(text):
    """The line to put before the generated code of a function with this text (an instruction a line), or None."""
    make = KNOWN.get(key(text))
    return make(text) if make else None