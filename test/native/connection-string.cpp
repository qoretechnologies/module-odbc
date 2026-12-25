// Copyright 2026 Qore Technologies, s.r.o.; SPDX-License-Identifier: MIT
// Writes the connection string of each connection to the file named by ODBC_TEST_STRING_FILE and refuses to connect.
#include <sql.h>
#include <sqlext.h>
#include <cstdio>
#include <cstdlib>
#include <string>

extern "C" SQLRETURN SQL_API SQLDriverConnectA(SQLHDBC, SQLHWND, SQLCHAR* str, SQLSMALLINT len,
        SQLCHAR*, SQLSMALLINT, SQLSMALLINT*, SQLUSMALLINT) {
    const char* path = std::getenv("ODBC_TEST_STRING_FILE");
    std::FILE* f = path ? std::fopen(path, "w") : nullptr;
    if (!f) {
        std::abort();
    }
    const char* s = reinterpret_cast<const char*>(str);
    std::string value = len == SQL_NTS ? std::string(s) : std::string(s, len);
    std::fwrite(value.data(), 1, value.size(), f);
    std::fclose(f);
    return SQL_ERROR;
}
