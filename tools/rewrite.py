#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Rewrite an FM-1 firmware's C sources so they run on the virtual FM-1.

Two changes, and nothing else:
- every cast to a volatile pointer (memory-mapped I/O) gets its address through vfm1_io(), which maps the FM-1's
  hardware addresses into the virtual FM-1 and runs its peripheral models at each access; a cast of a hex literal
  to any pointer (flash read in place) goes through it too;
- the CPU's own instructions in inline assembly (cli, sti, csync, icfg...) become calls into the virtual FM-1.

Usage: rewrite.py SRC_DIR OUT_DIR   (prints what it could not rewrite)
"""
import re
import shutil
import sys
from pathlib import Path

TYPE_NAME = re.compile(r'\s*(?:const\s+|volatile\s+|unsigned\s+|signed\s+)*'
                       r'(?:u?int(?:8|16|32|64|ptr)_t|char|short|int|long(?:\s+long)?|void|size_t)\s*\**\s*')
C_EXT = {'.c', '.h', '.cc', '.cpp', '.inc', '.hpp'}

CAST = re.compile(r'\(\s*((?:const\s+)?volatile\s+(?:const\s+)?[A-Za-z_][\w\s]*?\*)\s*\)\s*')
LITERAL_CAST = re.compile(r'\(\s*((?:const\s+)?[A-Za-z_][\w\s]*?\*)\s*\)\s*(?=\(?\s*0x[0-9A-Fa-f]{5,})')
SECTION = re.compile(r'\bsection\s*\(\s*"[^"]*"\s*\)')
ASM = re.compile(r'\b(__asm__|asm)\s*(volatile|__volatile__)?\s*\(')


def primary(text, i):
    """The end of the primary expression starting at text[i] (a literal, an identifier, or a parenthesised one)."""
    while i < len(text) and text[i] in ' \t':
        i += 1
    if i < len(text) and text[i] == '(':
        depth = 0
        for j in range(i, len(text)):
            if text[j] == '(':
                depth += 1
            elif text[j] == ')':
                depth -= 1
                if depth == 0:
                    if TYPE_NAME.fullmatch(text[i + 1:j]):   # a cast: (uintptr_t)0x11838u is one operand
                        rest = primary(text, j + 1)
                        if rest:
                            return i, rest[1]
                    return i, j + 1
        return None
    m = re.match(r'[A-Za-z_0-9][\w]*', text[i:])
    if not m:
        return None
    end = i + m.end()
    if m.group(0)[0].isalpha() or m.group(0)[0] == '_':   # a function-like macro or a call: take its arguments
        k = end
        while k < len(text) and text[k] in ' \t':
            k += 1
        if k < len(text) and text[k] == '(':
            args = primary(text, k)
            if args:
                end = args[1]
    return i, end


def rewrite_casts(text, pattern):
    out, pos, n = [], 0, 0
    for m in pattern.finditer(text):
        if m.start() < pos:
            continue
        span = primary(text, m.end())
        if not span:
            continue
        a, b = span
        expr = text[a:b]
        if expr.startswith('VFM1_IO'):
            continue
        out.append(text[pos:m.start()])
        out.append(f'({m.group(1)})VFM1_IO({expr})')
        pos, n = b, n + 1
    out.append(text[pos:])
    return ''.join(out), n


def asm_parts(text, i):
    """(end, template, rest) of the asm statement whose '(' is at text[i-1]."""
    depth, j, in_str = 1, i, False
    while j < len(text) and depth:
        c = text[j]
        if in_str:
            if c == '\\':
                j += 1
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
        j += 1
    inner = text[i:j - 1]
    strings = re.match(r'\s*((?:"(?:[^"\\]|\\.)*"\s*)+)', inner)
    template = ''.join(re.findall(r'"((?:[^"\\]|\\.)*)"', strings.group(1))) if strings else ''
    rest = inner[strings.end():] if strings else inner
    return j, template, rest


def operands(rest):
    """The C expressions of the asm's output and input operands, in order."""
    return [m.group(1) for m in re.finditer(r'"[^"]*"\s*\(([^()]*(?:\([^()]*\)[^()]*)*)\)', rest)]


def asm_replacement(template, rest):
    ins = [s.strip() for s in template.replace('\\n', '\n').replace('\\t', ' ').split('\n') if s.strip()]
    ops = operands(rest)
    calls = []
    for s in ins:
        s = re.sub(r'\s+', ' ', s)
        if s in ('csync', 'ssync', 'nop', 'isync'):
            calls.append('VFM1_BARRIER()')
        elif s == 'cli':
            calls.append('vfm1_cli()')
        elif s == 'sti':
            calls.append('vfm1_sti()')
        elif s == 'idle':
            calls.append('vfm1_idle()')
        elif re.fullmatch(r'flushinv \[%0\]|flush \[%0\]|flushinv\[%0\]', s):
            calls.append('VFM1_BARRIER()')
        elif re.fullmatch(r'%0 ?= ?icfg', s) and ops:
            calls.append(f'({ops[0]}) = vfm1_icfg_get()')
        elif re.fullmatch(r'%0 ?= ?cnum', s) and ops:
            calls.append(f'({ops[0]}) = 0')                 # the core: always the first
        elif re.fullmatch(r'%0 ?= ?(reti|rets|rete)', s) and ops:
            calls.append(f'({ops[0]}) = 0')                 # a return address (crash and hang reports): none
        elif re.fullmatch(r'%0 ?= ?(sp|usp|ssp)', s) and ops:
            calls.append(f'({ops[0]}) = vfm1_sp()')
        elif re.fullmatch(r'icfg ?= ?%0', s) and ops:
            calls.append(f'vfm1_icfg_set({ops[0]})')
        elif s.startswith('.'):
            return None                                   # an assembler directive: leave it
        else:
            return f'vfm1_unsupported("asm: {s}")'
    return '(' + ', '.join(calls or ['VFM1_BARRIER()']) + ')'


def rewrite_asm(text, report, name):
    out, pos = [], 0
    for m in ASM.finditer(text):
        if m.start() < pos:
            continue
        end, template, rest = asm_parts(text, m.end())
        rep = asm_replacement(template, rest)
        if rep is None:
            continue
        if rep.startswith('vfm1_unsupported'):
            report.append(f'{name}: asm "{template}"')
        out.append(text[pos:m.start()])
        out.append(rep)
        pos = end
    out.append(text[pos:])
    return ''.join(out)


def strip_sections(text):
    """Code and data the firmware put in sections of its own (RAM code, pools, .noinit): ordinary ones here."""
    return SECTION.sub('__used__', text)


def rewrite_file(src, dst, report):
    text = src.read_text(errors='replace')
    text, n1 = rewrite_casts(text, CAST)
    text, n2 = rewrite_casts(text, LITERAL_CAST)
    text = rewrite_asm(text, report, src.name)
    if n1 or n2 or 'vfm1_' in text:
        text = '#include "vfm1_io.h"\n' + text
    dst.write_text(text)


def main(src_dir, out_dir):
    src_dir, out_dir = Path(src_dir), Path(out_dir)
    if out_dir.exists():
        shutil.rmtree(out_dir)
    report = []
    for src in src_dir.rglob('*'):
        if '.git' in src.parts or not src.is_file():
            continue
        dst = out_dir / src.relative_to(src_dir)
        dst.parent.mkdir(parents=True, exist_ok=True)
        if src.suffix in C_EXT:
            rewrite_file(src, dst, report)
        elif src.stat().st_size < 4_000_000:
            shutil.copyfile(src, dst)
    for line in report:
        print('not rewritten:', line)
    return report


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
