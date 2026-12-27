#!/usr/bin/env python3
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[3]


def main():
    if len(sys.argv) != 1:
        sys.exit("Usage: python3 .agents/shared/scripts/build.py")

    wait = [sys.executable, '.agents/skills/process-inbox/scripts/workspace.py',
            'build-wait']
    if sys.platform in ('darwin', 'win32'):
        build = ['cmake', '--build', 'out', '--config', 'Debug',
                 '--target', 'Telegram']
    else:
        build = ['Telegram/build/docker/centos_env/build_debug.sh']

    return subprocess.call(wait, cwd=ROOT) or subprocess.call(build, cwd=ROOT)


if __name__ == '__main__':
    sys.exit(main())
