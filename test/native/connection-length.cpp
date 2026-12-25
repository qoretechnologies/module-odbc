// Copyright 2026 Qore Technologies, s.r.o.; SPDX-License-Identifier: MIT
// Process-local stand-in for SQLDriverConnect(): shows the length that it gets; no driver is loaded.
#include <sql.h>
#include <sqlext.h>
#include <cstdio>

extern "C" SQLRETURN SQL_API SQLDriverConnectA(SQLHDBC, SQLHWND, SQLCHAR*, SQLSMALLINT length,
        SQLCHAR*, SQLSMALLINT, SQLSMALLINT*, SQLUSMALLINT) {
    std::fprintf(stderr, "CONNECT %d\n", static_cast<int>(length));
    return SQL_ERROR;
}
