/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    ODBCProcessDefaults.h

    Qore Programming Language

    Copyright (C) 2026 Qore Technologies, s.r.o.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#ifndef _QORE_ODBC_PROCESS_DEFAULTS_H
#define _QORE_ODBC_PROCESS_DEFAULTS_H

/** @file ODBCProcessDefaults.h ODBC connections that take no login from the process

    An ODBC driver completes a login with values that belong to whoever runs the process: the user name and password
    stored in a DSN, the environment variables and files of its client library (passwords, client certificates), a
    Kerberos ticket, and the system user, which a server can read from a local socket.

    A connection does not get them if sandboxed code, or code acting for it, configured it, or if the datasource has
    the no-process-defaults option.  Code that no sandbox governs is not limited, also if it is parsed with restricting
    parse options (PO_NO_*).

    The connection string of such a connection is written by qore_odbc_targets::ConnectionKeys; what the client library
    of each driver needs beside that is determined here.
*/

#include <qore/Qore.h>
#include <qore/QoreSandboxManager.h>

#include "ODBCOptions.h"

#ifndef _WIN32
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <strings.h>
#include <vector>

namespace qore_odbc_defaults {

//! a path that cannot exist: a client library looks for a file in the user's home directory if an option is empty
constexpr const char* NoFile = "/dev/null/none";

//! Reads a value of the no-process-defaults option
/** An option in a datasource string is text, which the conversions of Qore do not read as a boolean, so the text is
    read here; a value with no clear meaning is an error, as it would otherwise decide which login is used.

    @param v the value: a boolean, 0 or 1, or one of these texts in any case: true, false, yes, no, on, off, 1, 0
    @param on set to the value of the option
    @param xsink exception sink

    @return 0 for OK, -1 if an exception was raised
*/
static inline int parse_no_process_defaults(const QoreValue& v, bool& on, ExceptionSink* xsink) {
    switch (v.getType()) {
        case NT_NOTHING:
            on = false;
            return 0;
        case NT_BOOLEAN:
            on = v.getAsBool();
            return 0;
        case NT_INT: {
            int64 i = v.getAsBigInt();
            if (i == 0 || i == 1) {
                on = i;
                return 0;
            }
            break;
        }
        case NT_STRING: {
            QoreStringDataHelper value(v);
            QoreString str(value.c_str(), value.size(), value.getEncoding());
            str.trim();
            static const char* const on_text[] = {"true", "yes", "on", "1"};
            static const char* const off_text[] = {"false", "no", "off", "0"};
            for (const char* t : on_text) {
                if (!strcasecmp(str.c_str(), t)) {
                    on = true;
                    return 0;
                }
            }
            for (const char* t : off_text) {
                if (!strcasecmp(str.c_str(), t)) {
                    on = false;
                    return 0;
                }
            }
            break;
        }
        default:
            break;
    }
    // the value is not shown, as it can be a part of a datasource string that was split in another way than intended
    xsink->raiseException("ODBC-OPTION-ERROR", "the value of the '" OPT_NO_PROCESS_DEFAULTS "' option must be a "
        "boolean or one of the texts true, false, yes, no, on, off, 1 and 0");
    return -1;
}

//! Determines if the options of a datasource ask for a connection that takes no login from the process
/** The name of the option is compared without regard to case, as setOption() and the DBI layer do.  If it is given more
    than once in different spellings, one true value is enough.

    @param opts the options of the datasource; can be nullptr
    @param on set to true if the connection must not take a login from the process
    @param xsink exception sink

    @return 0 for OK, -1 if an exception was raised
*/
static inline int wants_no_process_defaults(const QoreHashNode* opts, bool& on, ExceptionSink* xsink) {
    on = false;
    if (opts) {
        ConstHashIterator hi(opts);
        while (hi.next()) {
            if (!strcasecmp(hi.getKey(), OPT_NO_PROCESS_DEFAULTS)) {
                bool value;
                if (parse_no_process_defaults(hi.get(), value, xsink)) {
                    return -1;
                }
                on = on || value;
            }
        }
    }
    return 0;
}

#ifdef _QORE_HAS_DATASOURCE_CHOOSER_CALLER_DOMAINS
//! Returns true if sandboxed code, or code acting for it, made an entry of the record of a datasource
/** Code of a library module that sandboxed code called is recorded with the sandbox of its caller.  A sandbox that
    permits uncontrolled APIs does not count, as its code can read the values of the process itself, unless the code (or
    the code that it acted for) is restricted from them.

    Trusted code in a system-policy call (SandboxManager::callWithSystemPolicy()) acts as the system and is not
    sandboxed, so the policy of the entry decides: QoreModuleCommandRestrictions::isSandboxed() sees the caller beyond
    such a call.
*/
static inline bool is_sandboxed_chooser(const QoreDatasourceConnectChoosers& choosers, size_t i,
        ExceptionSink* xsink) {
    // a record that cannot be read is never a permission
    QoreModuleCommandRestrictions r;
    QoreParseOptions caller;
    if (!choosers.getRestrictions(i, r) || !choosers.getCallerDomainRestrictions(i, caller)
        || !choosers.allowsUncontrolledApis(i)) {
        return true;
    }
    ReferenceHolder<QoreSandboxManager> sm(choosers.getPolicyManagerRef(i), xsink);
    if (!sm) {
        return false;
    }
    // the driver manager and the drivers read the environment and files
    QoreParseOptions restricting(PO_NO_EXTERNAL_INFO);
    restricting |= QoreParseOptions(PO_NO_FILESYSTEM);
    return r.hasAny(restricting) || caller.hasAny(restricting);
}
#endif

//! Determines if the connection may use a login of the process
/** @param ds the datasource
    @param host_values set to false if the connection must not take a login from the process
    @param xsink exception sink

    @return 0 for OK, -1 if an exception was raised
*/
static inline int check_chooser(const Datasource* ds, bool& host_values, ExceptionSink* xsink) {
    host_values = false;
    {
        // the code that configured the connection can also say so; Datasource::getOptionHash() has another form when
        // the datasource is open, as it is when the driver connects again
        bool on;
        if (wants_no_process_defaults(ds->getConnectOptions(), on, xsink)) {
            return -1;
        }
        if (on) {
            return 0;
        }
    }
#if defined(_QORE_HAS_DATASOURCE_CONNECT_CHOOSERS) && defined(_QORE_HAS_DATASOURCE_CHOOSER_CALLER_DOMAINS)
    QoreDatasourceConnectChoosers choosers;
    if (ds->getConnectChoosers(choosers, xsink)) {
        return -1;
    }
    size_t num = choosers.size();
    for (size_t i = 0; i < num; ++i) {
        if (is_sandboxed_chooser(choosers, i, xsink)) {
            return 0;
        }
    }
    // a datasource always has a creator
    host_values = num > 0;
#elif defined(_QORE_HAS_SANDBOX_UNCONTROLLED_API_POLICY)
    // a Qore library without the record: the code that opens the connection decides
    host_values = qore_sandbox_allows_uncontrolled_apis(QoreSandboxManagerHelper::Policy);
#else
    host_values = true;
#endif
    return 0;
}

//! The library of an ODBC driver, loaded to ask its client library what it supports
/** The driver manager loads the same library for the connection.  This object must exist until the connection has been
    made, so that what was loaded into the client library stays there.
*/
class DriverLibrary {
public:
    DriverLibrary() = default;
    DriverLibrary(const DriverLibrary&) = delete;
    DriverLibrary& operator=(const DriverLibrary&) = delete;

    ~DriverLibrary() {
#ifndef _WIN32
        if (handle) {
            dlclose(handle);
        }
#endif
    }

    //! Loads the library
    /** @param path the library as it is given in odbcinst.ini: without a directory, it is found as the driver manager
            finds it
        @param manager any function of the driver manager
    */
    void open(const std::string& path, void* manager) {
#ifndef _WIN32
        if (handle || path.empty()) {
            return;
        }
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        Dl_info info;
        if (!handle && path.find('/') == std::string::npos && dladdr(manager, &info) && info.dli_fname) {
            // the directory of the drivers that some distributions build into the driver manager
            std::string dir = info.dli_fname;
            size_t pos = dir.rfind('/');
            if (pos != std::string::npos) {
                handle = dlopen((dir.substr(0, pos) + "/odbc/" + path).c_str(), RTLD_NOW | RTLD_LOCAL);
            }
        }
#endif
    }

    //! Returns a function of the driver or of one of its libraries, or nullptr if it is not there
    template <typename T>
    T get(const char* name) const {
#ifndef _WIN32
        return handle ? reinterpret_cast<T>(dlsym(handle, name)) : nullptr;
#else
        return nullptr;
#endif
    }

private:
    void* handle = nullptr;
};

//! PQconninfoOption of libpq-fe.h, which the module is not built with
struct PqOption {
    char* keyword;
    char* envvar;
    char* compiled;
    char* val;
    char* label;
    char* dispchar;
    int dispsize;
};

//! Returns the connection options that the libpq of the driver knows; none if that cannot be determined
static inline std::set<std::string> get_libpq_options(const DriverLibrary& lib) {
    std::set<std::string> rv;
    // this function reads nothing of the process, unlike PQconndefaults()
    auto parse = lib.get<PqOption* (*)(const char*, char**)>("PQconninfoParse");
    auto release = lib.get<void (*)(PqOption*)>("PQconninfoFree");
    if (parse && release) {
        if (PqOption* options = parse("", nullptr)) {
            for (const PqOption* p = options; p->keyword; ++p) {
                rv.insert(p->keyword);
            }
            release(options);
        }
    }
    return rv;
}

//! Determines the login methods that a libpq connection without a login of the process can use
/** @param rv set to the value of the option: the methods that the process demands, without those that need a login of
        the process
    @param err set to the reason if there is none

    @return false if there is none
*/
static inline bool get_require_auth(std::string& rv, std::string& err) {
    static const char* const methods[] = {"gss", "sspi", "password", "md5", "scram-sha-256", "oauth", "none"};
    constexpr size_t num = sizeof methods / sizeof *methods;
    constexpr size_t num_process = 2;
    const char* v = getenv("PGREQUIREAUTH");
    if (!v || !*v) {
        rv = "!gss,!sspi";
        return true;
    }
    bool given[num] = {};
    bool negated = *v == '!';
    std::string text(v);
    for (size_t start = 0; start <= text.size();) {
        size_t end = std::min(text.find(',', start), text.size());
        std::string word = text.substr(start, end - start);
        start = end + 1;
        // libpq accepts either methods or excluded methods, each once
        size_t pos = num;
        if ((!word.empty() && word[0] == '!') == negated) {
            for (pos = 0; pos < num && word.compare(negated ? 1 : 0, std::string::npos, methods[pos]); ++pos) {
            }
        }
        if (pos == num || given[pos]) {
            err = "the PGREQUIREAUTH environment variable has a value that is not known, so it is not known what the "
                "process demands of its connections";
            return false;
        }
        given[pos] = true;
    }
    rv.clear();
    for (size_t i = 0; i < num; ++i) {
        // the methods of the process are always excluded
        if (i < num_process ? negated : given[i]) {
            rv += rv.empty() ? "" : ",";
            rv += negated ? "!" : "";
            rv += methods[i];
        }
    }
    if (rv.empty()) {
        err = "the PGREQUIREAUTH environment variable demands a login of the process";
        return false;
    }
    return true;
}

//! Adds the libpq options for a connection of psqlODBC that takes no login from the process
/** psqlODBC gives the server, port, database, user name, password and TLS mode to libpq, but not the other values that
    libpq completes from the environment and the files of the user.  Only the ones that can give a login are set here,
    as the driver passes on a limited number of options.  Other values of the environment, which can also make a
    connection stricter, keep applying to every connection.

    @param lib the driver
    @param pinned true if the address of the server is given
    @param pqopt the options are added here
    @param err set to the reason if the connection cannot be made in this way

    @return false if the connection cannot be made in this way
*/
static inline bool add_libpq_options(const DriverLibrary& lib, bool pinned, std::string& pqopt, std::string& err) {
    // libpq reads the service file whenever this variable is set, and no option prevents it
    if (getenv("PGSERVICE")) {
        err = "the PGSERVICE environment variable is set, which the PostgreSQL client library applies to every "
            "connection of the process";
        return false;
    }
    // libpq ignores an empty option, so the variable cannot be switched off
    const char* v = getenv("PGHOSTADDR");
    if (v && *v && !pinned) {
        err = "the PGHOSTADDR environment variable is set, which replaces the server of the connection";
        return false;
    }
    v = getenv("PGGSSENCMODE");
    if (v && strcmp(v, "disable") && strcmp(v, "prefer")) {
        err = strcmp(v, "require") ? "the PGGSSENCMODE environment variable has a value that is not known, so it is "
            "not known what the process demands of its connections"
            : "the PGGSSENCMODE environment variable demands a login of the process";
        return false;
    }
    std::string auth;
    if (!get_require_auth(auth, err)) {
        return false;
    }
    std::set<std::string> known = get_libpq_options(lib);
    auto add = [&known, &pqopt](const char* name, const std::string& value) {
        // the driver refuses an option that its libpq does not know; if the options cannot be determined, all are
        // given, so that the connection fails instead of being made without one of them
        if (known.empty() || known.count(name)) {
            pqopt += pqopt.empty() ? "" : " ";
            pqopt += name;
            pqopt += "='" + value + "'";
        }
    };
    add("passfile", NoFile);
    add("sslcert", NoFile);
    add("sslkey", NoFile);
    add("sslcertmode", "disable");
    add("gssencmode", "disable");
    add("require_auth", auth);
    // client libraries before PostgreSQL 16 do not have the option above: no ticket is issued for this service
    add("krbsrvname", "none");
    v = getenv("PGOPTIONS");
    if (v && *v) {
        // an empty value would be ignored
        add("options", " ");
    }
    return true;
}

//! Loads the login methods that use only the user name and password into the client library of MariaDB
/** They are plugins, and the connection gets a plugin directory that cannot exist, so that the server cannot name a
    method that uses a login of the process.  A method that cannot be loaded here is not available.

    The client library uses a plugin that is loaded already whatever the directory is, so there must be none that uses a
    login of the process.  Nothing is loaded or checked if the client library is a hidden part of the driver.

    @param lib the driver
    @param err set to the reason if the connection cannot be made in this way

    @return false if the connection cannot be made in this way
*/
static inline bool load_mariadb_plugins(const DriverLibrary& lib, std::string& err) {
    auto init = lib.get<void* (*)(void*)>("mysql_init");
    auto options = lib.get<int (*)(void*, int, const void*)>("mysql_options");
    auto find = lib.get<void* (*)(void*, const char*, int)>("mysql_client_find_plugin");
    auto close = lib.get<void (*)(void*)>("mysql_close");
    if (!init || !options || !find || !close) {
        return true;
    }
    std::unique_ptr<void, void (*)(void*)> db(init(nullptr), close);
    if (!db) {
        err = "the client library of the driver could not be initialized";
        return false;
    }
    // MYSQL_CLIENT_AUTHENTICATION_PLUGIN
    constexpr int authentication = 2;
    for (const char* name : {"caching_sha2_password", "sha256_password", "client_ed25519", "mysql_clear_password",
            "parsec"}) {
        // finds the plugin or loads it
        find(db.get(), name, authentication);
    }
    // MYSQL_PLUGIN_DIR: from here, only a plugin that is loaded already is found
    constexpr int plugin_dir = 22;
    if (options(db.get(), plugin_dir, NoFile)) {
        err = "the plugin directory of the client library could not be set";
        return false;
    }
    for (const char* name : {"auth_gssapi_client", "dialog", "authentication_kerberos_client",
            "authentication_ldap_sasl_client", "authentication_oci_client", "authentication_openid_connect_client",
            "authentication_webauthn_client", "authentication_fido_client", "authentication_windows_client"}) {
        if (find(db.get(), name, authentication)) {
            err = std::string("the process has loaded the login method '") + name + "' into the client library of the "
                "driver, where the server could ask for it";
            return false;
        }
    }
    return true;
}

}  // namespace qore_odbc_defaults

#endif
