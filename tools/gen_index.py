#!/usr/bin/env python3
"""Generate the living project map for HexForge.

Outputs:
  docs/SYMBOLS.md          - symbol index (file, line range, purpose, callers)
  docs/ARCHITECTURE.md     - rewrites the generated file tree and dependency graph

Modes:
  --write   regenerate both outputs (default)
  --check   verify the checked-in outputs match; exit 1 with a list when stale

The script also verifies that backticked repository paths exist and that local
Markdown links resolve. It never touches anything outside docs/.
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOCS = ROOT / 'docs'
SYMBOLS = DOCS / 'SYMBOLS.md'
ARCH = DOCS / 'ARCHITECTURE.md'

TREE_BEGIN = '<!-- BEGIN GENERATED FILE TREE -->'
TREE_END = '<!-- END GENERATED FILE TREE -->'
DEP_BEGIN = '<!-- BEGIN GENERATED DEPENDENCY GRAPH -->'
DEP_END = '<!-- END GENERATED DEPENDENCY GRAPH -->'

SOURCE_ROOTS = ('include', 'src', 'tool')
SOURCE_EXT = {'.c', '.h', '.cpp', '.hpp'}
TREE_ROOTS = ('include', 'src', 'tool', 'tests', 'samples', 'tools', 'docs')
ROOT_FILES = ('AGENTS.md', 'README.md', 'CONTRIBUTING.md', 'ACCESSIBILITY.md',
              'CMakeLists.txt', 'CMakePresets.json', 'vcpkg.json', 'LICENSE')

EXCLUDE_DIRS = {
    '.git', '.github', '.kilo', '.vs', 'build', 'vcpkg_installed', 'vcpkg',
    'arch', 'logs', 'skill', 'out', 'x64', 'Debug', 'Release',
    'RelWithDebInfo', 'MinSizeRel', '__pycache__',
}
EXCLUDE_FILE_SUFFIX = {'.obj', '.pdb', '.dll', '.exe', '.lib', '.ilk', '.idb',
                       '.png', '.jpg', '.jpeg', '.ico', '.dmp', '.log', '.ini'}

CONTROL = {
    'if', 'for', 'while', 'switch', 'return', 'sizeof', 'catch', 'else', 'do',
    'case', 'default', 'static_assert', 'decltype', 'defined', 'alignof',
}
TYPE_WORDS = ('struct', 'class', 'enum', 'union', 'typedef')


def rel(path: Path) -> str:
    return path.relative_to(ROOT).as_posix()


def read_text(path: Path) -> str:
    try:
        return path.read_text(encoding='utf-8', errors='replace')
    except OSError:
        return ''


def source_files() -> list[Path]:
    files: list[Path] = []
    for root in SOURCE_ROOTS:
        base = ROOT / root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob('*')):
            if path.is_file() and path.suffix in SOURCE_EXT:
                files.append(path)
    return files


# ---------------------------------------------------------------- symbol scan

def purpose_before(lines: list[str], index: int) -> str:
    block: list[str] = []
    i = index - 1
    while i >= 0:
        line = lines[i].strip()
        if line.startswith('//'):
            block.append(line.lstrip('/').strip())
        elif line.startswith('*') or line.startswith('/*') or line.endswith('*/'):
            block.append(line)
        else:
            break
        i -= 1
    if not block:
        return ''
    block.reverse()
    if block[0].startswith('/*'):
        texts: list[str] = []
        for line in block:
            if line.startswith('/*'):
                line = line[2:]
            if line.endswith('*/'):
                line = line[:-2]
            line = line.lstrip('*').strip()
            if line:
                texts.append(line)
        return texts[0] if texts else ''
    return block[0]


def collapse(text: str) -> str:
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    text = re.sub(r'//.*', ' ', text)
    return re.sub(r'\s+', ' ', text).strip()


def is_definition_start(line: str) -> bool:
    stripped = line.rstrip()
    if not stripped or stripped[0].isspace():
        return False
    if stripped.startswith(('#', '//', '/*', '*', '}')):
        return False
    if stripped.startswith(TYPE_WORDS):
        return False
    if not re.search(r'[A-Za-z_]\w*\s*\(', stripped):
        return False
    name = re.findall(r'([A-Za-z_]\w*)\s*\(', stripped)[0]
    return name not in CONTROL


def definition_end(lines: list[str], start: int) -> int:
    depth = 0
    seen = False
    in_block = False
    for i in range(start, min(len(lines), start + 400)):
        line = lines[i]
        j = 0
        in_str = None
        while j < len(line):
            ch = line[j]
            if in_block:
                if line.startswith('*/', j):
                    in_block = False
                    j += 1
                j += 1
                continue
            if in_str:
                if ch == '\\':
                    j += 2
                    continue
                if ch == in_str:
                    in_str = None
                j += 1
                continue
            if line.startswith('//', j):
                break
            if line.startswith('/*', j):
                in_block = True
                j += 1
                continue
            if ch in ('"', "'"):
                in_str = ch
                j += 1
                continue
            if ch == '{':
                depth += 1
                seen = True
            elif ch == '}':
                depth -= 1
                if seen and depth == 0:
                    return i + 1
            j += 1
        if seen and depth == 0:
            return i + 1
    return start + 1


def scan_symbols() -> list[dict]:
    found: dict[tuple[str, str, int], dict] = {}

    for path in source_files():
        lines = read_text(path).splitlines()
        module_path = rel(path)
        i = 0
        while i < len(lines):
            line = lines[i]
            stripped = line.strip()

            # UMF_API declarations and local header prototypes.
            if stripped.startswith('UMF_API') or (
                path.suffix in ('.h', '.hpp') and is_definition_start(line)
            ):
                chunk = [line]
                j = i
                while (';' not in ''.join(chunk) and '{' not in ''.join(chunk)
                       and j + 1 < len(lines) and j - i < 10):
                    j += 1
                    chunk.append(lines[j])
                sig = collapse(' '.join(chunk))
                match = re.search(r'([A-Za-z_]\w*)\s*\(', sig)
                if match and '=' not in sig.split('(')[0]:
                    name = match.group(1)
                    if name not in CONTROL:
                        found.setdefault((module_path, name, i + 1), {
                            'file': module_path,
                            'name': name,
                            'kind': 'function',
                            'line': i + 1,
                            'end': j + 1,
                            'signature': sig.rstrip('{').strip(),
                            'purpose': purpose_before(lines, i),
                        })
                i = j + 1
                continue

            # Type definitions.
            type_match = re.match(
                r'^(?:typedef\s+)?(?:struct|class|enum(?:\s+class)?|union)\s+'
                r'(?:[A-Za-z_]\w*\s*)?([A-Za-z_]\w*)?', stripped)
            if type_match and stripped.startswith(TYPE_WORDS) and line[:1] not in (' ', '\t'):
                name = type_match.group(1)
                if not name and stripped.startswith('typedef'):
                    tail = re.findall(r'([A-Za-z_]\w*)\s*;', stripped)
                    name = tail[-1] if tail else None
                if name:
                    found.setdefault((module_path, name, i + 1), {
                        'file': module_path,
                        'name': name,
                        'kind': 'type',
                        'line': i + 1,
                        'end': i + 1,
                        'signature': stripped.rstrip('{').strip(),
                        'purpose': purpose_before(lines, i),
                    })

            # Function definitions in C/C++ sources.
            if path.suffix in ('.c', '.cpp') and is_definition_start(line):
                chunk: list[str] = []
                j = i
                while j < len(lines) and j - i < 8:
                    chunk.append(lines[j])
                    joined = ' '.join(chunk)
                    if '{' in joined or ';' in joined:
                        break
                    j += 1
                sig = collapse(' '.join(chunk))
                if '{' in sig or (j + 1 < len(lines) and lines[j + 1].strip() == '{'):
                    name = re.findall(r'([A-Za-z_]\w*)\s*\(', sig)[0]
                    if name not in CONTROL:
                        end = definition_end(lines, i)
                        found.setdefault((module_path, name, i + 1), {
                            'file': module_path,
                            'name': name,
                            'kind': 'function',
                            'line': i + 1,
                            'end': end,
                            'signature': sig.rstrip('{').strip(),
                            'purpose': purpose_before(lines, i),
                        })
                i += 1
                continue
            i += 1

    symbols = sorted(found.values(), key=lambda s: (s['file'], s['line'], s['name']))
    include_names = {s['name'] for s in symbols
                     if s['file'].startswith('include/') and s['kind'] == 'function'}
    symbols = [s for s in symbols
               if s['file'].startswith('include/') or s['kind'] != 'function'
               or s['name'] not in include_names]
    attach_callers(symbols)
    return symbols


def attach_callers(symbols: list[dict]) -> None:
    wanted = {s['name'] for s in symbols if len(s['name']) >= 4}
    owners: dict[str, set[str]] = defaultdict(set)
    for path in source_files():
        text = read_text(path)
        tokens = set(re.findall(r'[A-Za-z_]\w*', text))
        here = rel(path)
        for name in tokens & wanted:
            owners[name].add(here)
    for sym in symbols:
        callers = sorted(owners.get(sym['name'], set()) - {sym['file']})
        sym['caller_count'] = len(callers)
        sym['callers'] = callers[:3]


def render_symbols(symbols: list[dict]) -> str:
    out: list[str] = []
    out.append('# Symbol Index')
    out.append('')
    out.append('Generated by `tools/gen_index.py`. Do not edit by hand; run')
    out.append('`tools/update_map.ps1` after moving or adding code.')
    out.append('')
    out.append(f'{len(symbols)} exported or defined symbols across '
               '`include/`, `src/` and `tool/`.')
    out.append('')
    out.append('| File | Symbol | Kind | Lines | Purpose | Callers |')
    out.append('|---|---|---|---|---|---|')
    for sym in symbols:
        purpose = (sym['purpose'] or '').replace('|', '\\|')
        if len(purpose) > 120:
            purpose = purpose[:117].rstrip() + '...'
        callers = ''
        if sym['caller_count']:
            names = ', '.join(f'`{Path(c).name}`' for c in sym['callers'])
            more = '' if sym['caller_count'] <= len(sym['callers']) else \
                f' +{sym["caller_count"] - len(sym["callers"])}'
            callers = f'{names}{more}'
        span = str(sym['line']) if sym['end'] <= sym['line'] else \
            f'{sym["line"]}-{sym["end"]}'
        out.append(f'| `{sym["file"]}` | `{sym["name"]}` | {sym["kind"]} | '
                   f'{span} | {purpose} | {callers} |')
    out.append('')
    return '\n'.join(out)


# ------------------------------------------------------------ generated blocks

def dir_has_content(path: Path) -> bool:
    """True when the directory contains any file, recursively.

    Git does not track empty directories, so a local checkout can contain
    leftovers that a fresh clone (and CI) will not have. A directory is mapped
    when it holds files (even ones the tree does not list, such as images);
    truly empty directories are omitted so local and CI output stay identical.
    """
    try:
        entries = list(path.iterdir())
    except OSError:
        return False
    for entry in entries:
        if entry.name in EXCLUDE_DIRS:
            continue
        if entry.is_file() or dir_has_content(entry):
            return True
    return False


def walk_tree(base: Path, depth: int = 0, max_depth: int = 4) -> list[str]:
    lines: list[str] = []
    if depth > max_depth:
        return lines
    try:
        entries = sorted(base.iterdir(), key=lambda p: (p.is_file(), p.name.lower()))
    except OSError:
        return lines
    for entry in entries:
        if entry.name in EXCLUDE_DIRS:
            continue
        pad = '  ' * depth
        if entry.is_file():
            if entry.suffix.lower() in EXCLUDE_FILE_SUFFIX:
                continue
            lines.append(f'{pad}{entry.name}')
        elif dir_has_content(entry):
            lines.append(f'{pad}{entry.name}/')
            lines.extend(walk_tree(entry, depth + 1, max_depth))
    return lines


def render_tree() -> str:
    lines = ['```text', 'HexForge/']
    for name in ROOT_FILES:
        if (ROOT / name).is_file():
            lines.append(f'  {name}')
    for root in TREE_ROOTS:
        base = ROOT / root
        if not base.is_dir():
            continue
        lines.append(f'  {root}/')
        lines.extend(walk_tree(base, 2))
    lines.append('```')
    return '\n'.join(lines)


MODULE_OF_PREFIX = [
    ('include/', 'include'),
    ('src/core/', 'src/core'),
    ('src/mem/', 'src/mem'),
    ('src/sandbox/', 'src/sandbox'),
    ('src/ipc/', 'src/ipc'),
    ('src/overlay/', 'src/overlay'),
    ('src/mods/', 'src/mods'),
    ('src/proxy/', 'src/proxy'),
    ('src/launcher/', 'src/launcher'),
    ('src/util/', 'src/util'),
    ('src/discovery/', 'src/discovery'),
    ('src/mitigations/', 'src/mitigations'),
    ('src/', 'src/root'),
    ('tool/', 'tool'),
]


def module_of(path: str) -> str | None:
    for prefix, module in MODULE_OF_PREFIX:
        if path.startswith(prefix):
            return module
    return None


def resolve_include(including: Path, target: str) -> Path | None:
    candidates = [
        including.parent / target,
        ROOT / target,
        ROOT / 'include' / target,
        ROOT / 'tool' / target,
        ROOT / 'src' / target,
    ]
    for cand in candidates:
        try:
            resolved = cand.resolve()
            if resolved.is_file() and str(resolved).startswith(str(ROOT)):
                return resolved
        except OSError:
            continue
    return None


def render_dependencies() -> str:
    edges: dict[tuple[str, str], int] = defaultdict(int)
    for path in source_files():
        source = rel(path)
        source_module = module_of(source)
        if not source_module:
            continue
        text = read_text(path)
        for target in re.findall(r'^\s*#\s*include\s+"([^"]+)"', text, flags=re.M):
            resolved = resolve_include(path, target)
            if not resolved:
                continue
            target_module = module_of(rel(resolved))
            if target_module and target_module != source_module:
                edges[(source_module, target_module)] += 1

    nodes = sorted({n for edge in edges for n in edge})
    ids = {node: f'n{i}' for i, node in enumerate(nodes)}
    lines = ['```mermaid', 'flowchart LR']
    for node in nodes:
        lines.append(f'  {ids[node]}["{node}"]')
    for (src, dst), count in sorted(edges.items()):
        label = f'|{count}|' if count > 1 else ''
        lines.append(f'  {ids[src]} -->{label} {ids[dst]}')
    lines.append('```')
    return '\n'.join(lines)


def replace_block(text: str, begin: str, end: str, body: str) -> str:
    pattern = re.compile(re.escape(begin) + r'.*?' + re.escape(end), re.S)
    replacement = f'{begin}\n{body}\n{end}'
    if pattern.search(text):
        return pattern.sub(replacement, text)
    return text + '\n\n' + replacement + '\n'


def expected_architecture(text: str) -> str:
    text = replace_block(text, TREE_BEGIN, TREE_END, render_tree())
    text = replace_block(text, DEP_BEGIN, DEP_END, render_dependencies())
    return text


# --------------------------------------------------------------- verification

LINK_RE = re.compile(r'\[[^\]]*\]\(([^)]+)\)')
PATH_RE = re.compile(r'`((?:include|src|tool|tests|samples|tools|docs)/[A-Za-z0-9_./*-]+)`')


def markdown_files() -> list[Path]:
    files = [ROOT / n for n in ROOT_FILES if n.endswith('.md') and (ROOT / n).is_file()]
    if DOCS.is_dir():
        files.extend(sorted(DOCS.rglob('*.md')))
    return files


def verify_links() -> list[str]:
    problems: list[str] = []
    for path in markdown_files():
        text = read_text(path)
        for target in LINK_RE.findall(text):
            target = target.strip().split(' ', 1)[0].strip('<>')
            if not target or target.startswith(('http://', 'https://', 'mailto:', '#')):
                continue
            target = target.split('#', 1)[0]
            if not target:
                continue
            resolved = (path.parent / target).resolve()
            if not resolved.exists():
                problems.append(f'{rel(path)}: broken link -> {target}')
        for candidate in PATH_RE.findall(text):
            raw = candidate.rstrip('.,;:)')
            if '*' in raw or '?' in raw:
                if not glob.glob(str(ROOT / raw)):
                    problems.append(f'{rel(path)}: missing path -> {raw}')
            elif not (ROOT / raw).exists():
                problems.append(f'{rel(path)}: missing path -> {raw}')
    return problems


# ----------------------------------------------------------------------- main

def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--write', action='store_true', help='regenerate outputs')
    group.add_argument('--check', action='store_true', help='fail if outputs are stale')
    args = parser.parse_args()
    check = args.check

    symbols = scan_symbols()
    symbols_text = render_symbols(symbols)

    if not ARCH.is_file():
        print(f'error: {rel(ARCH)} is missing', file=sys.stderr)
        return 2
    arch_text = read_text(ARCH)
    arch_expected = expected_architecture(arch_text)

    stale: list[str] = []
    if not SYMBOLS.is_file() or read_text(SYMBOLS) != symbols_text:
        stale.append(rel(SYMBOLS))
    if arch_expected != arch_text:
        stale.append(rel(ARCH))

    link_problems = verify_links()

    if check:
        if stale:
            print('map is stale; run tools/update_map.ps1:', file=sys.stderr)
            for item in stale:
                print(f'  {item}', file=sys.stderr)
        for problem in link_problems:
            print(problem, file=sys.stderr)
        if stale or link_problems:
            return 1
        print(f'map is current: {len(symbols)} symbols, links resolve')
        return 0

    SYMBOLS.write_text(symbols_text, encoding='utf-8', newline='\n')
    ARCH.write_text(arch_expected, encoding='utf-8', newline='\n')
    for problem in link_problems:
        print(problem, file=sys.stderr)
    print(f'wrote {rel(SYMBOLS)} ({len(symbols)} symbols) and {rel(ARCH)}')
    return 1 if link_problems else 0


if __name__ == '__main__':
    sys.exit(main())
