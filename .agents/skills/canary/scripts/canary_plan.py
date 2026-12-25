#!/usr/bin/env python3
"""Plan and check a private-canary build-up.

Run from the repository root after `git fetch private --prune` and
`git fetch origin`.

  plan   prints the stack the canary is built from and writes the commits to
         cherry-pick, oldest first, to --out: the base, then the own commits
         of private/alpha, of every private/layer<K> with K <= --layer, and of
         every live, non-experimental project branch, one project after
         another. A commit counts as present when a commit with the same
         subject is already in the stack, because the stacked branches are
         rebased copies of one another.
  check  compares a new canary with the old one: every old commit must be in
         the new one, in the base, or in a branch the plan left out.
"""

import argparse
import os
import pathlib
import re
import subprocess
import sys

LAYER_BRANCH = re.compile(r'^layer(\d+)$')
SCHEME_COMMIT = re.compile(r'^Update API scheme (?:to|on) layer (\d+)\.$')


def git(*args, cwd=None, check=True):
    result = subprocess.run(
        ['git', *args],
        cwd=cwd,
        capture_output=True,
        text=True,
        encoding='utf-8',
        errors='replace')
    if check and result.returncode != 0:
        sys.exit(f'git {" ".join(args)} failed: {result.stderr.strip()}')
    return result.stdout


def commits(range_spec):
    result = []
    for line in git('log', '--reverse', '--no-merges', '--format=%H\t%s',
                    range_spec).splitlines():
        if line:
            sha, subject = line.split('\t', 1)
            result.append((sha, subject))
    return result


def subjects(ref):
    return set(git('log', '--format=%s', ref).splitlines())


def remote_branches(remote):
    prefix = f'refs/remotes/{remote}/'
    return {
        line[len(prefix):]
        for line in git('for-each-ref', '--format=%(refname)', prefix).splitlines()
    }


def ai_root():
    root = os.environ.get('AI_TDESKTOP_ROOT')
    if root:
        return pathlib.Path(root)
    top = pathlib.Path(git('rev-parse', '--show-toplevel').strip())
    return top.parent / 'ai-tdesktop'


def live_projects(root):
    projects = root / 'projects'
    result = {}
    for path in sorted(projects.iterdir()):
        if path.name == 'archive' or not (path / 'project.md').is_file():
            continue
        flags = path / 'project.yaml'
        experimental = flags.is_file() and re.search(
            r'^experimental:\s*true\s*$',
            flags.read_text(encoding='utf-8'),
            re.MULTILINE) is not None
        result[path.name] = experimental
    return result


def needed_layer(own):
    layers = [int(m.group(1)) for _, s in own
              for m in [SCHEME_COMMIT.match(s)] if m]
    return max(layers, default=0)


def gitlink_changes(sha):
    result = []
    for line in git('diff-tree', '--no-commit-id', '-r', sha).splitlines():
        meta, path = line.split('\t', 1)
        _, new_mode, _, new_sha, _ = meta.lstrip(':').split()
        if new_mode == '160000':
            result.append((path, new_sha))
    return result


def pin_relation(path, base, pin):
    old = git('ls-tree', base, path).split()
    if not old:
        return 'new submodule'
    old_pin = old[2]
    if old_pin == pin:
        return 'same as base'
    if not pathlib.Path(path, '.git').exists():
        return 'unknown (submodule not checked out)'
    git('fetch', '--quiet', 'origin', cwd=path, check=False)
    known = subprocess.run(
        ['git', 'cat-file', '-e', pin + '^{commit}'],
        cwd=path, capture_output=True).returncode == 0
    if not known:
        return 'unknown (commit not fetched)'
    def ancestor(a, b):
        return subprocess.run(
            ['git', 'merge-base', '--is-ancestor', a, b],
            cwd=path, capture_output=True).returncode == 0
    if ancestor(old_pin, pin):
        return 'fast-forward from base'
    if ancestor(pin, old_pin):
        return 'behind base: keep the base pin'
    return 'DIVERGED from base: needs a merge in the submodule'


def build_plan(args):
    remote = args.remote
    branches = remote_branches(remote)
    present = subjects(args.base)
    stack = []
    excluded = []

    def take(name, range_spec):
        own = [(sha, s) for sha, s in commits(range_spec) if s not in present]
        for _, s in own:
            present.add(s)
        stack.append((name, own))

    if 'alpha' in branches:
        take('alpha', f'{args.base}..{remote}/alpha')
    layers = sorted(
        (int(m.group(1)), b) for b in branches
        for m in [LAYER_BRANCH.match(b)] if m)
    below = [b for n, b in layers if n <= args.layer]
    if below:
        take(below[-1], f'{args.base}..{remote}/{below[-1]}')
    for branch in reversed(below[:-1]):
        extra = [s for _, s in commits(f'{args.base}..{remote}/{branch}')
                 if s not in present]
        if extra:
            excluded.append((branch, f'{len(extra)} commits missing from '
                             f'{below[-1]}, which should stack on it'))
    for number, branch in layers:
        if number > args.layer:
            excluded.append((branch, f'layer above {args.layer}'))

    projects = live_projects(ai_root())
    experimental_subjects = {}
    candidates = {}
    for slug, experimental in projects.items():
        if slug not in branches or LAYER_BRANCH.match(slug):
            continue
        own = [(sha, s) for sha, s in commits(f'{args.base}..{remote}/{slug}')
               if s not in present]
        if not own:
            continue
        if experimental:
            experimental_subjects[slug] = {s for _, s in own}
            excluded.append((slug, 'experimental project'))
            continue
        layer = needed_layer(own)
        if layer > args.layer:
            excluded.append((slug, f'needs layer {layer}'))
            continue
        candidates[slug] = own
    for slug in sorted(candidates, key=lambda s: (len(candidates[s]), s)):
        own = candidates[slug]
        names = {s for _, s in own}
        on = [e for e, ss in experimental_subjects.items() if names & ss]
        if on:
            excluded.append((slug, 'builds on experimental ' + ', '.join(on)))
            continue
        own = [(sha, s) for sha, s in own if s not in present]
        if not own:
            continue
        for _, s in own:
            present.add(s)
        stack.append((slug, own))
    return stack, excluded


def command_plan(args):
    stack, excluded = build_plan(args)
    total = 0
    links = []
    print(f'Base: {args.base} ({git("rev-parse", "--short", args.base).strip()})')
    for name, own in stack:
        if not own:
            continue
        total += len(own)
        print(f'\n## {name}: {len(own)}')
        for sha, subject in own:
            print(f'{sha[:10]} {subject}')
            for path, pin in gitlink_changes(sha):
                links.append((name, sha, path, pin))
    print(f'\nTotal: {total} commits')
    if excluded:
        print('\nLeft out:')
        for name, reason in excluded:
            print(f'- {name}: {reason}')
    if links:
        print('\nSubmodule pins:')
        for name, sha, path, pin in links:
            relation = pin_relation(path, args.base, pin)
            print(f'- {name} {sha[:10]} {path} {pin[:10]}: {relation}')
    if args.out:
        with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
            f.writelines(f'{sha}\n' for _, own in stack for sha, _ in own)
        print(f'\nWrote {args.out}')


def command_check(args):
    stack, excluded = build_plan(args)
    left_out = set()
    for name, _ in excluded:
        if LAYER_BRANCH.match(name) or name in remote_branches(args.remote):
            left_out |= subjects(f'{args.base}..{args.remote}/{name}')
    old_base = git('merge-base', args.old, args.base).strip()
    new = subjects(args.new)
    missing = []
    dropped = []
    for sha, subject in commits(f'{old_base}..{args.old}'):
        if subject in new:
            continue
        (dropped if subject in left_out else missing).append((sha, subject))
    for sha, subject in dropped:
        print(f'left out: {sha[:10]} {subject}')
    for sha, subject in missing:
        print(f'MISSING:  {sha[:10]} {subject}')
    markers = git('grep', '-n', '-I', '-E', '^(<<<<<<<|>>>>>>>) ', args.new,
                  '--', 'Telegram', 'cmake', check=False).strip()
    if markers:
        print('Conflict markers:\n' + markers)
    if missing or markers:
        sys.exit(1)
    print(f'OK: {len(dropped)} old commits left out on purpose, none missing')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest='command', required=True)
    for name in ('plan', 'check'):
        p = sub.add_parser(name)
        p.add_argument('--layer', type=int, required=True,
                       help='highest API layer whose branch is included')
        p.add_argument('--base', default='origin/dev')
        p.add_argument('--remote', default='private')
        if name == 'plan':
            p.add_argument('--out', help='file for the commits to cherry-pick')
        else:
            p.add_argument('--old', default='private/private-canary')
            p.add_argument('--new', default='HEAD')
    args = parser.parse_args()
    if args.command == 'plan':
        command_plan(args)
    else:
        command_check(args)


if __name__ == '__main__':
    main()
