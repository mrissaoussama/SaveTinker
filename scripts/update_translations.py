#!/usr/bin/env python3
"""Collects tr/trf/trc/tr_noop strings from app/ and updates app/lang/<code>.json.

Existing translations are kept, new strings are added with an empty value (shown in English until
translated), and strings no longer used are dropped.

Usage: scripts/update_translations.py [--check] [language code ...]
  --check  change nothing; exit 1 if a language file has missing, untranslated or stale keys.
"""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CALL = re.compile(r'\btr(?:[fc]|_noop)?\(')
SIMPLE = {'n': 10, 't': 9, 'r': 13, 'a': 7, 'b': 8, 'f': 12, 'v': 11, '\\': 92, '"': 34, "'": 39, '?': 63}


def parse_literal(source, at):
    """Parses the C++ string literal starting at source[at] == '"'. Returns (bytes, end index)."""
    out = bytearray()
    i = at + 1
    while True:
        c = source[i]
        if c == '"':
            return bytes(out), i + 1
        if c == '\n':
            raise ValueError('unterminated string literal')
        if c != '\\':
            out += c.encode('utf-8')
            i += 1
            continue
        e = source[i + 1]
        i += 2
        if e in SIMPLE:
            out.append(SIMPLE[e])
        elif e == 'x':
            m = re.match(r'[0-9A-Fa-f]+', source[i:])
            out.append(int(m.group(0), 16) & 0xFF)
            i += len(m.group(0))
        elif e in 'uU':
            n = 4 if e == 'u' else 8
            out += chr(int(source[i:i + n], 16)).encode('utf-8')
            i += n
        elif e in '01234567':
            m = re.match(r'[0-7]{0,2}', source[i:])
            out.append(int(e + m.group(0), 8) & 0xFF)
            i += len(m.group(0))
        else:
            raise ValueError(f'unknown escape \\{e}')


def skip_space(source, i):
    while True:
        while i < len(source) and source[i].isspace():
            i += 1
        if source.startswith('//', i):
            i = source.find('\n', i)
            i = len(source) if i < 0 else i
        elif source.startswith('/*', i):
            i = source.find('*/', i) + 2
        else:
            return i


def strings_in(source):
    for match in CALL.finditer(source):
        i = skip_space(source, match.end())
        if i >= len(source) or source[i] != '"':
            continue  # not a literal, e.g. tr(name)
        text = b''
        while i < len(source) and source[i] == '"':
            part, i = parse_literal(source, i)
            text += part
            i = skip_space(source, i)
        yield text.decode('utf-8')


def collect():
    strings = set()
    for path in sorted((ROOT / 'app').rglob('*')):
        if path.suffix in ('.cpp', '.hpp'):
            strings.update(strings_in(path.read_text(encoding='utf-8')))
    return sorted(strings, key=str.casefold)


def update(code, strings, check):
    path = ROOT / 'app' / 'lang' / (code + '.json')
    existing = json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}
    merged = {text: existing.get(text, '') for text in strings}
    missing = [text for text, value in merged.items() if not value]
    stale = [text for text in existing if text not in merged]
    name = path.relative_to(ROOT).as_posix()
    if check:
        for text in missing:
            print(f'{name}: missing: {text!r}')
        for text in stale:
            print(f'{name}: stale: {text!r}')
        return not missing and not stale
    path.write_text(json.dumps(merged, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(f'{name}: {len(merged)} strings, {len(missing)} untranslated, {len(stale)} dropped')
    return True


def main():
    args = sys.argv[1:]
    check = '--check' in args
    codes = [a for a in args if a != '--check'] or sorted(p.stem for p in (ROOT / 'app' / 'lang').glob('*.json'))
    strings = collect()
    ok = all([update(code, strings, check) for code in codes])
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
