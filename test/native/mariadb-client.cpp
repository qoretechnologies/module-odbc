// Copyright 2026 Qore Technologies, s.r.o.; SPDX-License-Identifier: MIT
// Stands in for a MariaDB driver with its client library: the login method that ODBC_TEST_LOADED_PLUGIN names is loaded.
// Each method that is looked for is added to the file named by ODBC_TEST_PLUGIN_FILE.
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
struct Handle {
    bool no_directory = false;
};
}

extern "C" void* mysql_init(void*) {
    return new Handle;
}

extern "C" int mysql_options(void* db, int option, const void* value) {
    // MYSQL_PLUGIN_DIR
    if (option != 22 || std::strcmp(static_cast<const char*>(value), "/dev/null/none")) {
        return 1;
    }
    static_cast<Handle*>(db)->no_directory = true;
    return 0;
}

extern "C" void* mysql_client_find_plugin(void* db, const char* name, int) {
    if (const char* path = std::getenv("ODBC_TEST_PLUGIN_FILE")) {
        if (std::FILE* f = std::fopen(path, "a")) {
            std::fprintf(f, "%s%s\n", name, static_cast<Handle*>(db)->no_directory ? ", no directory" : "");
            std::fclose(f);
        }
    }
    const char* loaded = std::getenv("ODBC_TEST_LOADED_PLUGIN");
    return loaded && !std::strcmp(loaded, name) ? db : nullptr;
}

extern "C" void mysql_close(void* db) {
    delete static_cast<Handle*>(db);
}
