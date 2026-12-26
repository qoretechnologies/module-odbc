#!/usr/bin/env python3
# Copyright 2026 Qore Technologies, s.r.o.; SPDX-License-Identifier: MIT
"""Offline regression for the connection string that the module gives to the driver manager."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from ci_redact import redact


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('module', type=Path)
    parser.add_argument('--mode', default='ast', help='the execution mode')
    args = parser.parse_args()
    module = args.module.resolve(strict=True)
    root = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix='odbc-connection-string-') as temp:
        library = Path(temp) / 'string.so'
        # the module recognizes a driver by the name of its library
        client = Path(temp) / 'libmaodbc.so'
        for source, target in (('connection-string.cpp', library), ('mariadb-client.cpp', client)):
            subprocess.run(['c++', '-std=c++17', '-g', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
                            str(root / source), '-o', str(target)], check=True)
        env = dict(os.environ, LD_PRELOAD=str(library), ODBC_TEST_MARIADB_LIBRARY=str(client))
        result = subprocess.run([os.environ.get('QORE_BINARY', 'qore'), '--exec-mode=' + args.mode, '-b',
                                 '--enable-debug', '-l', str(module), str(root / 'connection-string.qtest')],
                                env=env, capture_output=True, text=True,
                                errors='replace', timeout=240)
        if result.returncode:
            raise AssertionError(redact(result.stdout + result.stderr))
        print(redact(result.stdout), end='')


if __name__ == '__main__':
    main()
