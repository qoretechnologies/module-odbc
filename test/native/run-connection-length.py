#!/usr/bin/env python3
# Copyright 2026 Qore Technologies, s.r.o.; SPDX-License-Identifier: MIT
"""Offline regression for connection strings that are too long for SQLDriverConnect(); no driver is loaded."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from ci_redact import redact, redacted_repr


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('module', type=Path)
    parser.add_argument('--valgrind', action='store_true')
    args = parser.parse_args()
    module = args.module.resolve(strict=True)
    root = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix='odbc-connect-length-') as temp:
        library = Path(temp) / 'connect.so'
        subprocess.run(['c++', '-std=c++17', '-g', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                        str(root / 'connection-length.cpp'), '-o', str(library)], check=True)
        (Path(temp) / 'odbcinst.ini').write_text('[PostgreSQL]\nDriver = /nonexistent/psqlodbcw.so\n')
        command = ['qore', '--exec-mode=ast', '-b', '--enable-debug', '-l', str(module),
                   str(root / 'connection-length.qtest')]
        if args.valgrind:
            command = ['valgrind', '--quiet', '--error-exitcode=99', '--leak-check=full',
                       '--errors-for-leak-kinds=definite,indirect'] + command
        result = subprocess.run(command, env=dict(os.environ, LD_PRELOAD=str(library), ODBCSYSINI=temp),
                                capture_output=True, text=True, errors='replace', timeout=240)
        if result.returncode:
            raise AssertionError(redact(result.stdout + result.stderr))
        # only the strings within the limit arrive, each with its own length
        trace = [line for line in result.stderr.splitlines() if line.startswith('CONNECT ')]
        assert trace == ['CONNECT 32767', 'CONNECT 32758', 'CONNECT 32767'], redacted_repr(trace)
        print(redact(result.stdout), end='')


if __name__ == '__main__':
    main()
