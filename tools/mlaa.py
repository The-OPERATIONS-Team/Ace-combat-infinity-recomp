"""Specialize register-only computation around ordered SPU local-store accesses."""
import re

# NPUB31347 spu_task_a. Each tuple gives entry, conditional back edge and counter.
TASK_SHA1 = "6cf624cfdbd2c46021038b9f4ac9d3878080625b"
LOOPS = ((0x7f48, 0x80fc, 33), (0x82d0, 0x8444, 20), (0x98e0, 0x9954, 21))
ENTRY = "void spu_task_a(SPUContext* c){"


def specialize(source):
    """Keep the full dispatcher intact for resumes inside a loop."""
    if source.count(ENTRY) != 1 or "spu_task_a_full(" not in source:
        return source
    head, body = source.split(ENTRY)
    for start, end, counter in LOOPS:
        first = f"loc_{start:x}: "
        last = f"loc_{end:x}: if(c->r[{counter}].w[0]!=0){{ goto loc_{start:x}; }}"
        if body.count(first) != 1 or body.count(last) != 1:
            return source
        begin, stop = body.index(first), body.index(last)
        loop = body[begin:stop]
        # Only a single-entry loop is eligible. Refuse new branches, channel
        # operations, dynamic register references or other context accesses.
        labels = re.findall(r"^loc_([0-9a-f]+): ", loop, re.M)
        if [int(pc, 16) for pc in labels] != list(range(start, end, 4)):
            return source
        targets = re.findall(r"(?:&&|goto )loc_([0-9a-f]+)", body)
        if any(start < int(pc, 16) <= end for pc in targets):
            return source
        ops = re.sub(r"^loc_[0-9a-f]+: ", "", loop, flags=re.M)
        registers = sorted(set(re.findall(r"c->r\[(\d+)\]", ops)), key=int)
        native = re.sub(r"c->r\[(\d+)\]", r"r\1", ops)
        rest = native.replace("spu_lq(c,", "").replace("spu_stq(c,", "")
        if re.search(r"\b(?:c|goto|return)\b", rest) or str(counter) not in registers:
            return source

        # Local values let Clang retain vectors across iterations even when
        # local-store writes would otherwise alias the register file.
        name = f"mlaa_{start:x}"
        head += f"static __attribute__((noinline)) void {name}(SPUContext* c){{\n"
        head += "".join(f"    SpuReg r{i} = c->r[{i}];\n" for i in registers)
        head += "    do {\n" + native + f"    }} while(r{counter}.w[0]);\n"
        head += "".join(f"    c->r[{i}] = r{i};\n" for i in registers)
        head += "}\n"
        body = body[:begin] + first + name + "(c);" + body[stop + len(last):]
    return head + ENTRY + body
