Native binding failure regression
=================================

Copyright 2026 Qore Technologies, s.r.o.

The native fixture first checks array allocation arithmetic at zero-width and
integer-overflow boundaries, without attempting oversized allocations. It then
injects one ``SQL_ERROR`` from ``SQLBindParameter`` when
binding the first NULL column. The test checks that Qore raises
``ODBC-BIND-ERROR``, that no later parameter is bound after that failure, and
that a new execution on the same statement succeeds.

Run it with a local module build and the private PostgreSQL fixture::

    export QORE_ODBC_BINARY_MODULE="$PWD/build-debug/odbc-api-$(qore --latest-module-api).qmod"
    rpm/test-postgres test --native

This runs the functional suites and the native regression together. It requires
a C++ compiler, unixODBC headers, PostgreSQL server tools, and the PostgreSQL ODBC
driver. The fixture creates and removes its own database cluster. RPM ``%check``
runs this regression against the newly built module. Installed runtime checks
run the functional suites without needing a compiler or development headers.

To run only the injected failure against an existing configured database::

    export QORE_DB_CONNSTR_ODBC='odbc:database connection string'
    python3 -B -W error test/native/run-bind-failure.py "$QORE_ODBC_BINARY_MODULE"

The helper builds the interposer in a temporary directory and preloads it only
into its test subprocess. It checks the exact binding trace as well as the
QUnit assertions; unexpected extra binding calls fail qualification.

Driver fault regressions
------------------------

``driver-faults.cpp`` is a second interposer, selected by environment variables:
``ODBC_FAULT_NEED_DATA=1`` binds a character parameter whose value is
``__need_data__`` for data at execution (a real ``SQL_DATA_AT_EXEC``
indicator), so the driver answers the execution with ``SQL_NEED_DATA``;
``ODBC_FAULT_DISCONNECT=1`` makes ``SQLDisconnect`` fail without disconnecting.
``run-driver-faults.py`` builds it and runs ``driver-faults.qtest`` once per
fault, each with a 60 second limit so that a hang fails, and checks how often
``SQLDisconnect`` is called: exactly once per closed connection. It runs with
any configured database::

    export QORE_DB_CONNSTR_ODBC='odbc:database connection string'
    python3 -B -W error test/native/run-driver-faults.py "$QORE_ODBC_BINARY_MODULE"

Connection string length
------------------------

``python3 test/native/run-connection-length.py build-debug/odbc-api-$(qore --latest-module-api).qmod``
checks that a connection string of more than 32767 bytes is refused before it is given to the driver manager.
``SQLDriverConnect()`` is a stand-in that shows the length that it gets, so no driver is loaded. ``--valgrind``
runs it under Memcheck.

Connection option failures
--------------------------

``python3 test/native/run-connection-options.py build-debug/odbc-api-$(qore --latest-module-api).qmod``
checks rejected and coerced transaction/timeout attributes before network access,
including zero and the maximum unsigned 32-bit timeout. ``--valgrind`` runs each
case under Memcheck. The interposer is private to each subprocess. See
``patches/README.rst`` for native psqlODBC connection fixes and their failover test.

Connection strings
------------------

``python3 test/native/run-connection-string.py build-debug/odbc-api-$(qore --latest-module-api).qmod`` checks the
connection string that the module gives to the driver manager, for connections of sandboxed code and others. The
interposer ``connection-string.cpp`` writes it to a file and refuses the connection, so no driver is needed;
``mariadb-client.cpp`` stands in for the client library of the MariaDB driver.
``../odbc-process-defaults.qtest`` checks with the real drivers of PostgreSQL and MariaDB which login arrives.
