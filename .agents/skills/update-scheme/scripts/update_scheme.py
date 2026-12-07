#!/usr/bin/env python3
"""Fetch the in-development Telegram API scheme into api.tl.

The endpoint URL and its bearer token are secrets kept outside the
repository, one value per file:

    ~/.claude-secrets/api-scheme.url
    ~/.claude-secrets/api-scheme.token

Neither value is ever printed or passed on a command line. The requested
layer goes to the endpoint as the "layer" query parameter. It is always
explicit: the endpoint serves a scheme for any number, and a layer that is
already deployed must not change.

Exit codes: 0 updated or already current, 1 setup or fetch error,
2 the response is not a TL scheme of the requested layer.
"""

import argparse
import os
import pathlib
import re
import subprocess
import sys
import urllib.parse

SECRETS = pathlib.Path.home() / '.claude-secrets'
URL_FILE = SECRETS / 'api-scheme.url'
TOKEN_FILE = SECRETS / 'api-scheme.token'
SCHEME = pathlib.Path('Telegram/SourceFiles/mtproto/scheme/api.tl')
LAYER = re.compile(r'^// LAYER (\d+)[ \t]*$', re.MULTILINE)
ENTRY = re.compile(r'^([A-Za-z_][\w.]*)#[0-9a-f]+\b.*$', re.MULTILINE)


def read_secret(path):
    if not path.is_file():
        sys.exit(f'Missing {path}; create it as SKILL.md describes.')
    if os.name == 'posix' and path.stat().st_mode & 0o077:
        print(f'Warning: {path} is readable by other users; chmod 600 it.')
    value = path.read_text(encoding='utf-8-sig').strip()
    if not value:
        sys.exit(f'{path} is empty.')
    return value


def curl_quote(value):
    escaped = value.replace('\\', '\\\\').replace('"', '\\"')
    return f'"{escaped}"'


def with_layer(url, layer):
    parts = urllib.parse.urlsplit(url)
    query = [
        (key, value)
        for key, value in urllib.parse.parse_qsl(
            parts.query, keep_blank_values=True)
        if key != 'layer']
    query.append(('layer', str(layer)))
    return urllib.parse.urlunsplit(
        parts._replace(query=urllib.parse.urlencode(query)))


def fetch(base, token, layer):
    url = with_layer(base, layer)
    # Both secrets go through curl's config on stdin, so they never show
    # up in a command line, a process list or the transcript.
    config = (
        f'url = {curl_quote(url)}\n'
        f'header = {curl_quote("Authorization: Bearer " + token)}\n')
    result = subprocess.run(
        ['curl', '--fail', '--silent', '--show-error', '--location',
         '--max-time', '120', '--config', '-'],
        input=config.encode('utf-8'),
        capture_output=True)
    if result.returncode != 0:
        error = result.stderr.decode('utf-8', errors='replace').strip()
        host = urllib.parse.urlsplit(url).hostname
        secrets = [s for s in (url, base, token, host) if s]
        for secret in sorted(secrets, key=len, reverse=True):
            error = error.replace(secret, '<redacted>')
        sys.exit(f'Fetch failed (curl exit {result.returncode}): {error}')
    return result.stdout


def entries(text):
    return {m.group(1): m.group(0).strip() for m in ENTRY.finditer(text)}


def describe(body):
    head = body.lstrip()[:1]
    if head == b'<':
        return 'HTML or XML'
    if head in (b'{', b'['):
        return 'JSON'
    return 'unrecognized content'


def print_names(title, names):
    if names:
        print(f'{title} ({len(names)}): {", ".join(sorted(names))}')


def main():
    parser = argparse.ArgumentParser(
        description='Update api.tl from the in-development API scheme.')
    parser.add_argument(
        '--layer',
        type=int,
        required=True,
        help='layer to request; never lower than the one api.tl has now')
    parser.add_argument(
        '--check',
        action='store_true',
        help='fetch and compare without writing api.tl')
    parser.add_argument(
        '--save-response',
        type=pathlib.Path,
        help='also write the raw response to this path')
    args = parser.parse_args()

    if not SCHEME.is_file():
        sys.exit(f'Run from the repository root; {SCHEME} not found.')
    raw = SCHEME.read_bytes()
    eol = '\r\n' if b'\r\n' in raw else '\n'
    current = raw.decode('utf-8').replace('\r\n', '\n')
    old_layers = LAYER.findall(current)
    old_layer = int(old_layers[0]) if len(old_layers) == 1 else None
    layer = args.layer
    if old_layer and layer < old_layer:
        sys.exit(f'{SCHEME} is already on layer {old_layer}; '
                 f'refusing to go back to {layer}.')

    body = fetch(read_secret(URL_FILE), read_secret(TOKEN_FILE), layer)
    if args.save_response:
        args.save_response.write_bytes(body)
        print(f'Saved the raw response to {args.save_response}')

    try:
        fetched = body.decode('utf-8-sig')
    except UnicodeDecodeError:
        print(f'Response is not UTF-8 text ({len(body)} bytes).')
        return 2
    fetched = fetched.replace('\r\n', '\n').replace('\r', '\n').strip()
    if '---functions---' not in fetched:
        print('Response is not a TL scheme: no "---functions---" section '
              f'({len(body)} bytes, {describe(body)}).')
        return 2
    new_layers = LAYER.findall(fetched)
    if not new_layers:
        fetched += f'\n\n// LAYER {layer}'
    elif new_layers != [str(layer)]:
        print(f'Requested layer {layer}, the response says '
              f'{", ".join(new_layers)}.')
        return 2
    fetched += '\n'

    if current.strip() == fetched.strip():
        print(f'Already current: layer {layer}.')
        return 0

    old_entries = entries(current)
    new_entries = entries(fetched)
    print(f'Layer {old_layer or "?"} -> {layer}')
    print_names('Added', new_entries.keys() - old_entries.keys())
    print_names('Removed', old_entries.keys() - new_entries.keys())
    print_names('Changed', [
        name for name in new_entries.keys() & old_entries.keys()
        if new_entries[name] != old_entries[name]])

    if args.check:
        print('Check only; api.tl left unchanged.')
    else:
        SCHEME.write_bytes(fetched.replace('\n', eol).encode('utf-8'))
        print(f'Wrote {SCHEME}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
