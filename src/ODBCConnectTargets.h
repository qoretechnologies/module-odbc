/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    ODBCConnectTargets.h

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

#ifndef _QORE_ODBC_CONNECT_TARGETS_H
#define _QORE_ODBC_CONNECT_TARGETS_H

/** @file ODBCConnectTargets.h the network destinations of an ODBC connection, for the sandbox of the code that chose
    it (QDBI_METHOD_GET_CONNECT_TARGETS)

    Where an ODBC connection goes depends on its driver, so the destinations are determined only for the drivers
    known here, from the keys of the connection string merged with those of its DSN, which are read through the
    driver manager (SQLGetPrivateProfileString(), never parsed here), so that the resolution cannot differ from the
    driver manager's:
    - PostgreSQL (psqlODBC): \c Servername or \c Server, \c Port (5432); the connection is pinned to the checked
      address with <tt>pqopt={hostaddr=...}</tt>, which keeps the host name for TLS;
    - MySQL and MariaDB (Connector/ODBC): \c Server, \c Port (3306); pinned by replacing the server, so a mode that
      verifies the server's host name (\c SSLMODE=VERIFY_IDENTITY, \c SSL_VERIFY_SERVER_CERT) is refused.

    The drivers use the last occurrence of a key and have several names for some keys, so the connection string that the
    code gave is never passed on: ConnectionKeys writes a new one with the driver first and each key once, and the
    destination is determined from the same keys.  Only keys that are known for the driver are written; any other key is
    refused, as it could change where the driver connects or what it loads.

    The Microsoft ODBC Driver for SQL Server is refused: the server can route the connection to another server
    during the login (TDS routing), which the driver follows without a check, so the destination is not known
    beforehand.

    Everything else is refused with \c NETWORK-ACCESS-DENIED and the reason: another driver (named in the message),
    the Microsoft ODBC Driver for SQL Server and the FreeTDS driver (TDS routing), the SQLite driver, a DSN that is
    not found, a connection string with both \c DSN and \c DRIVER, a file DSN, a local socket or an empty host, a
    host list, and libpq options (\c pqopt) set by the connection itself.

    The connection string of a connection that takes no login from the process (see ODBCProcessDefaults.h) is written in
    the same way, whether its destination is checked or not.  If it is not checked, the drivers for SQL Server are
    accepted too, and a list of servers is.
*/

#include <odbcinst.h>

#include "ODBCConnectionString.h"
#include "ODBCProcessDefaults.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace qore_odbc_targets {

using odbc_connstr::keyval_t;
using odbc_connstr::upper;
using odbc_connstr::trim;
using odbc_connstr::parse_connection_string;

static inline std::string lower(std::string s) {
    for (char& c : s) {
        c = tolower(static_cast<unsigned char>(c));
    }
    return s;
}

//! returns the value of the first occurrence of the key; the list of keys must not have a key more than once
static inline const std::string* find_key(const std::vector<keyval_t>& kv, const char* key) {
    for (const keyval_t& p : kv) {
        if (p.first == key) {
            return &p.second;
        }
    }
    return nullptr;
}

//! reads a value from odbc.ini or odbcinst.ini through the driver manager
static inline std::string profile_value(const std::string& section, const char* key, const char* file) {
    char buf[1024];
    // the 8-bit function (UNICODE maps the name to the UTF-16 one): the names and values here are ASCII
#pragma push_macro("SQLGetPrivateProfileString")
#undef SQLGetPrivateProfileString
    int len = SQLGetPrivateProfileString(section.c_str(), key, "", buf, sizeof buf, file);
#pragma pop_macro("SQLGetPrivateProfileString")
    return len > 0 ? std::string(buf, std::min<size_t>(len, sizeof buf - 1)) : std::string();
}

//! calls \a f with the name (in upper case) and the value of each key of the DSN's entry in odbc.ini
template <typename F>
static inline void each_dsn_key(const std::string& dsn, F f) {
    if (dsn.empty()) {
        return;
    }
#pragma push_macro("SQLGetPrivateProfileString")
#undef SQLGetPrivateProfileString
    // reads into a buffer that is enlarged until the result fits: the driver manager returns only the whole keys
    // that fit, so a list is complete only if it leaves more room than the longest key name (unixODBC: 1000 bytes)
    auto read = [&dsn](const char* key, std::vector<char>& buf) -> int {
        for (size_t size = 8192; size <= 2 * 1024 * 1024; size *= 4) {
            buf.assign(size, '\0');
            int len = SQLGetPrivateProfileString(dsn.c_str(), key, "", buf.data(), static_cast<int>(size),
                "odbc.ini");
            if (len <= 0) {
                return 0;
            }
            if (static_cast<size_t>(len) < size / 2) {
                return len;
            }
        }
        return static_cast<int>(buf.size() - 2);
    };
#pragma pop_macro("SQLGetPrivateProfileString")
    // the names of the keys of the section, each terminated by a NUL character, the list by a second one
    std::vector<char> keys;
    int len = read(nullptr, keys);
    if (len <= 0) {
        return;
    }
    keys[std::min<size_t>(len, keys.size() - 1)] = '\0';
    keys.back() = '\0';
    std::vector<char> value;
    for (const char* k = keys.data(); k < keys.data() + len && *k; k += strlen(k) + 1) {
        int vlen = read(k, value);
        if (vlen > 0) {
            f(upper(trim(k)), std::string(value.data(), std::min<size_t>(vlen, strnlen(value.data(),
                value.size()))));
        }
    }
}

//! adds the secret values of the DSN's entry in odbc.ini to \a secrets (see odbc_connstr::is_secret_key())
/** The driver uses the values of the DSN that the connection string does not give, and its diagnostics can name
    them, for example the user name or database of the DSN.
*/
static inline void add_dsn_secrets(const std::string& dsn, std::vector<std::string>& secrets) {
    each_dsn_key(dsn, [&secrets](const std::string& key, const std::string& value) {
        if (odbc_connstr::is_secret_key(key)) {
            odbc_connstr::add_key_secret(key, value, secrets);
        }
    });
}

//! the drivers that are known; the destinations of the ones for SQL Server are not
enum DriverKind { DK_POSTGRESQL, DK_MARIADB, DK_MYSQL, DK_MSSQL, DK_FREETDS };

//! returns the port that the driver uses if none is given
static inline int get_default_port(DriverKind kind) {
    switch (kind) {
        case DK_POSTGRESQL: return 5432;
        case DK_MARIADB:
        case DK_MYSQL: return 3306;
        case DK_MSSQL:
        case DK_FREETDS: return 1433;
    }
    return 0;
}

//! a destination: a host and a port
struct Target {
    std::string host;
    int port = 0;
};

//! how a key of a driver is used
enum KeyUse {
    KU_ANY,     //!< written as it is given
    KU_DSN,     //!< names a file or a library, or makes the driver use one: only from a DSN
    KU_LOGIN,   //!< only from a DSN, and a part of its login
    KU_UNUSED   //!< not read by the driver, but usual in a DSN, where it is skipped
};

//! a key that a driver knows
struct DriverKey {
    const char* name;   //!< the name in upper case
    const char* option; //!< the option that it sets: a driver can have several names for one
    KeyUse use;
};

//! the keys of psqlODBC (from the source of version 17.00.0007)
/** Without PQOPT (D5), which can name another server, XAOPT (D4), PREFERLIBPQ (D3), and CX and AB, which set several
    options in one number.
*/
static constexpr DriverKey PostgresqlKeys[] = {
    {"SERVERNAME", "SERVERNAME", KU_ANY}, {"SERVER", "SERVERNAME", KU_ANY}, {"DATABASE", "DATABASE", KU_ANY},
    {"DX", "DATABASE", KU_ANY}, {"PORT", "PORT", KU_ANY}, {"SSLMODE", "SSLMODE", KU_ANY}, {"CA", "SSLMODE", KU_ANY},
    {"READONLY", "READONLY", KU_ANY}, {"A0", "READONLY", KU_ANY}, {"PROTOCOL", "PROTOCOL", KU_ANY},
    {"A1", "PROTOCOL", KU_ANY}, {"FAKEOIDINDEX", "FAKEOIDINDEX", KU_ANY}, {"A2", "FAKEOIDINDEX", KU_ANY},
    {"SHOWOIDCOLUMN", "SHOWOIDCOLUMN", KU_ANY}, {"A3", "SHOWOIDCOLUMN", KU_ANY},
    {"ROWVERSIONING", "ROWVERSIONING", KU_ANY}, {"A4", "ROWVERSIONING", KU_ANY},
    {"SHOWSYSTEMTABLES", "SHOWSYSTEMTABLES", KU_ANY}, {"A5", "SHOWSYSTEMTABLES", KU_ANY},
    {"CONNSETTINGS", "CONNSETTINGS", KU_ANY}, {"A6", "CONNSETTINGS", KU_ANY}, {"FETCH", "FETCH", KU_ANY},
    {"A7", "FETCH", KU_ANY}, {"UNKNOWNSIZES", "UNKNOWNSIZES", KU_ANY}, {"A9", "UNKNOWNSIZES", KU_ANY},
    {"MAXVARCHARSIZE", "MAXVARCHARSIZE", KU_ANY}, {"B0", "MAXVARCHARSIZE", KU_ANY},
    {"MAXLONGVARCHARSIZE", "MAXLONGVARCHARSIZE", KU_ANY}, {"B1", "MAXLONGVARCHARSIZE", KU_ANY},
    {"USEDECLAREFETCH", "USEDECLAREFETCH", KU_ANY}, {"B6", "USEDECLAREFETCH", KU_ANY},
    {"TEXTASLONGVARCHAR", "TEXTASLONGVARCHAR", KU_ANY}, {"B7", "TEXTASLONGVARCHAR", KU_ANY},
    {"UNKNOWNSASLONGVARCHAR", "UNKNOWNSASLONGVARCHAR", KU_ANY}, {"B8", "UNKNOWNSASLONGVARCHAR", KU_ANY},
    {"BOOLSASCHAR", "BOOLSASCHAR", KU_ANY}, {"B9", "BOOLSASCHAR", KU_ANY}, {"PARSE", "PARSE", KU_ANY},
    {"C0", "PARSE", KU_ANY}, {"EXTRASYSTABLEPREFIXES", "EXTRASYSTABLEPREFIXES", KU_ANY},
    {"C2", "EXTRASYSTABLEPREFIXES", KU_ANY}, {"LFCONVERSION", "LFCONVERSION", KU_ANY}, {"C5", "LFCONVERSION", KU_ANY},
    {"UPDATABLECURSORS", "UPDATABLECURSORS", KU_ANY}, {"C4", "UPDATABLECURSORS", KU_ANY},
    {"TRUEISMINUS1", "TRUEISMINUS1", KU_ANY}, {"C6", "TRUEISMINUS1", KU_ANY}, {"BI", "BI", KU_ANY},
    {"BYTEAASLONGVARBINARY", "BYTEAASLONGVARBINARY", KU_ANY}, {"C7", "BYTEAASLONGVARBINARY", KU_ANY},
    {"USESERVERSIDEPREPARE", "USESERVERSIDEPREPARE", KU_ANY}, {"C8", "USESERVERSIDEPREPARE", KU_ANY},
    {"LOWERCASEIDENTIFIER", "LOWERCASEIDENTIFIER", KU_ANY}, {"C9", "LOWERCASEIDENTIFIER", KU_ANY},
    {"NUMERICAS", "NUMERICAS", KU_ANY}, {"D6", "NUMERICAS", KU_ANY}, {"OPTIONALERRORS", "OPTIONALERRORS", KU_ANY},
    {"D7", "OPTIONALERRORS", KU_ANY}, {"FETCHREFCURSORS", "FETCHREFCURSORS", KU_ANY},
    {"DA", "FETCHREFCURSORS", KU_ANY}, {"BATCHSIZE", "BATCHSIZE", KU_ANY}, {"D8", "BATCHSIZE", KU_ANY},
    {"IGNORETIMEOUT", "IGNORETIMEOUT", KU_ANY}, {"D9", "IGNORETIMEOUT", KU_ANY},
    {"KEEPALIVETIME", "KEEPALIVETIME", KU_ANY}, {"D1", "KEEPALIVETIME", KU_ANY},
    {"KEEPALIVEINTERVAL", "KEEPALIVEINTERVAL", KU_ANY}, {"D2", "KEEPALIVEINTERVAL", KU_ANY}, {"LIE", "LIE", KU_ANY},
    {"DEBUG", "DEBUG", KU_DSN}, {"COMMLOG", "COMMLOG", KU_DSN}, {"LOGDIR", "LOGDIR", KU_DSN},
    // options of earlier versions, which are in many DSN examples
    {"OPTIMIZER", "OPTIMIZER", KU_UNUSED}, {"KSQO", "KSQO", KU_UNUSED}, {"UNIQUEINDEX", "UNIQUEINDEX", KU_UNUSED},
    {"CANCELASFREESTMT", "CANCELASFREESTMT", KU_UNUSED}, {"DISALLOWPREMATURE", "DISALLOWPREMATURE", KU_UNUSED},
};

//! the keys of MariaDB Connector/ODBC (from the source of version 3.2.6), without USE_MYCNF, SAVEFILE and NamedPipe
static constexpr DriverKey MariadbKeys[] = {
    {"SERVER", "SERVER", KU_ANY}, {"SERVERNAME", "SERVER", KU_ANY}, {"PORT", "PORT", KU_ANY},
    {"SOCKET", "SOCKET", KU_ANY}, {"TCPIP", "TCPIP", KU_ANY},
    {"DATABASE", "DATABASE", KU_ANY}, {"DB", "DATABASE", KU_ANY},
    {"OPTIONS", "OPTION", KU_ANY}, {"OPTION", "OPTION", KU_ANY},
    {"INITSTMT", "INITSTMT", KU_ANY}, {"CHARSET", "CHARSET", KU_ANY}, {"ATTR", "ATTR", KU_ANY},
    {"CONN_TIMEOUT", "CONN_TIMEOUT", KU_ANY}, {"READ_TIMEOUT", "READ_TIMEOUT", KU_ANY},
    {"WRITE_TIMEOUT", "WRITE_TIMEOUT", KU_ANY}, {"AUTO_RECONNECT", "AUTO_RECONNECT", KU_ANY},
    {"NO_PROMPT", "NO_PROMPT", KU_ANY}, {"INTERACTIVE", "INTERACTIVE", KU_ANY},
    {"FORWARDONLY", "FORWARDONLY", KU_ANY}, {"SCHEMANOERROR", "SCHEMANOERROR", KU_ANY},
    {"NULLISCURRENT", "NULLISCURRENT", KU_ANY}, {"STREAMRS", "STREAMRS", KU_ANY}, {"NO_CACHE", "STREAMRS", KU_ANY},
    {"EDSERVER", "EDSERVER", KU_ANY}, {"PREPONCLIENT", "PREPONCLIENT", KU_ANY},
    {"PSCACHESIZE", "PSCACHESIZE", KU_ANY}, {"MAXCACHEKEY", "MAXCACHEKEY", KU_ANY},
    {"PCALLBACK", "PCALLBACK", KU_ANY}, {"RCALLBACK", "RCALLBACK", KU_ANY}, {"NOBIGINT", "NOBIGINT", KU_ANY},
    {"TRUNCDT", "TRUNCDT", KU_ANY}, {"FORCETLS", "FORCETLS", KU_ANY}, {"TLSVERSION", "TLSVERSION", KU_ANY},
    {"SSLCIPHER", "SSLCIPHER", KU_ANY}, {"SSLVERIFY", "SSLVERIFY", KU_ANY},
    {"TLSPEERFP", "TLSPEERFP", KU_ANY}, {"SSLFP", "TLSPEERFP", KU_ANY},
    {"NOLOCALINFILE", "NOLOCALINFILE", KU_ANY},
    // the list of fingerprints can be the name of a file
    {"TLSPEERFPLIST", "TLSPEERFPLIST", KU_DSN}, {"SSLFPLIST", "TLSPEERFPLIST", KU_DSN},
    {"SSLCA", "SSLCA", KU_DSN}, {"SSLCAPATH", "SSLCAPATH", KU_DSN}, {"SSLCRL", "SSLCRL", KU_DSN},
    {"SSLCRLPATH", "SSLCRLPATH", KU_DSN}, {"SSLKEY", "SSLKEY", KU_LOGIN}, {"SSLCERT", "SSLCERT", KU_LOGIN},
    {"TLSKEYPWD", "TLSKEYPWD", KU_LOGIN}, {"SERVERKEY", "SERVERKEY", KU_DSN}, {"PLUGIN_DIR", "PLUGIN_DIR", KU_DSN},
    {"TRACE", "TRACE", KU_DSN},
};

//! the keys of MySQL Connector/ODBC (from the source of versions 8.4.0 and 9.5.0)
/** Without USE_MYCNF, SAVEFILE, NAMED_PIPE, ENABLE_DNS_SRV (it looks the server up in the DNS), OPENTELEMETRY and the
    keys of the login plugins for Kerberos, Oracle Cloud, OpenID and WebAuthn.
*/
static constexpr DriverKey MysqlKeys[] = {
    {"SERVER", "SERVER", KU_ANY}, {"PORT", "PORT", KU_ANY}, {"SOCKET", "SOCKET", KU_ANY},
    {"MULTI_HOST", "MULTI_HOST", KU_ANY}, {"DATABASE", "DATABASE", KU_ANY}, {"DB", "DATABASE", KU_ANY},
    {"OPTION", "OPTION", KU_ANY}, {"INITSTMT", "INITSTMT", KU_ANY}, {"CHARSET", "CHARSET", KU_ANY},
    {"READTIMEOUT", "READTIMEOUT", KU_ANY}, {"WRITETIMEOUT", "WRITETIMEOUT", KU_ANY},
    {"INTERACTIVE", "INTERACTIVE", KU_ANY}, {"PREFETCH", "PREFETCH", KU_ANY}, {"FOUND_ROWS", "FOUND_ROWS", KU_ANY},
    {"BIG_PACKETS", "BIG_PACKETS", KU_ANY}, {"COMPRESSED_PROTO", "COMPRESSED_PROTO", KU_ANY},
    {"NO_BIGINT", "NO_BIGINT", KU_ANY}, {"SAFE", "SAFE", KU_ANY}, {"AUTO_RECONNECT", "AUTO_RECONNECT", KU_ANY},
    {"AUTO_IS_NULL", "AUTO_IS_NULL", KU_ANY}, {"NO_BINARY_RESULT", "NO_BINARY_RESULT", KU_ANY},
    {"CAN_HANDLE_EXP_PWD", "CAN_HANDLE_EXP_PWD", KU_ANY},
    {"ENABLE_CLEARTEXT_PLUGIN", "ENABLE_CLEARTEXT_PLUGIN", KU_ANY},
    {"GET_SERVER_PUBLIC_KEY", "GET_SERVER_PUBLIC_KEY", KU_ANY}, {"NO_PROMPT", "NO_PROMPT", KU_ANY},
    {"DYNAMIC_CURSOR", "DYNAMIC_CURSOR", KU_ANY}, {"NO_DEFAULT_CURSOR", "NO_DEFAULT_CURSOR", KU_ANY},
    {"NO_LOCALE", "NO_LOCALE", KU_ANY}, {"PAD_SPACE", "PAD_SPACE", KU_ANY}, {"NO_CACHE", "NO_CACHE", KU_ANY},
    {"FULL_COLUMN_NAMES", "FULL_COLUMN_NAMES", KU_ANY}, {"IGNORE_SPACE", "IGNORE_SPACE", KU_ANY},
    {"NO_CATALOG", "NO_CATALOG", KU_ANY}, {"NO_SCHEMA", "NO_SCHEMA", KU_ANY},
    {"NO_TRANSACTIONS", "NO_TRANSACTIONS", KU_ANY}, {"FORWARD_CURSOR", "FORWARD_CURSOR", KU_ANY},
    {"MULTI_STATEMENTS", "MULTI_STATEMENTS", KU_ANY}, {"COLUMN_SIZE_S32", "COLUMN_SIZE_S32", KU_ANY},
    {"MIN_DATE_TO_ZERO", "MIN_DATE_TO_ZERO", KU_ANY}, {"ZERO_DATE_TO_MIN", "ZERO_DATE_TO_MIN", KU_ANY},
    {"DFLT_BIGINT_BIND_STR", "DFLT_BIGINT_BIND_STR", KU_ANY}, {"NO_SSPS", "NO_SSPS", KU_ANY},
    {"NO_DATE_OVERFLOW", "NO_DATE_OVERFLOW", KU_ANY}, {"NO_TLS_1_2", "NO_TLS_1_2", KU_ANY},
    {"NO_TLS_1_3", "NO_TLS_1_3", KU_ANY}, {"TLS-VERSIONS", "TLS-VERSIONS", KU_ANY},
    {"SSL-MODE", "SSL-MODE", KU_ANY}, {"SSLMODE", "SSL-MODE", KU_ANY}, {"SSLVERIFY", "SSLVERIFY", KU_ANY},
    {"SSL-CIPHER", "SSL-CIPHER", KU_ANY}, {"SSLCIPHER", "SSL-CIPHER", KU_ANY},
    {"SSL-CA", "SSL-CA", KU_DSN}, {"SSLCA", "SSL-CA", KU_DSN}, {"SSL-CAPATH", "SSL-CAPATH", KU_DSN},
    {"SSLCAPATH", "SSL-CAPATH", KU_DSN}, {"SSL-CRL", "SSL-CRL", KU_DSN}, {"SSL-CRLPATH", "SSL-CRLPATH", KU_DSN},
    {"SSL-KEY", "SSL-KEY", KU_LOGIN}, {"SSLKEY", "SSL-KEY", KU_LOGIN}, {"SSL-CERT", "SSL-CERT", KU_LOGIN},
    {"SSLCERT", "SSL-CERT", KU_LOGIN}, {"RSAKEY", "RSAKEY", KU_DSN}, {"PLUGIN_DIR", "PLUGIN_DIR", KU_DSN},
    {"DEFAULT_AUTH", "DEFAULT_AUTH", KU_DSN}, {"LOG_QUERY", "LOG_QUERY", KU_DSN},
    {"ENABLE_LOCAL_INFILE", "ENABLE_LOCAL_INFILE", KU_DSN},
    {"LOAD_DATA_LOCAL_DIR", "LOAD_DATA_LOCAL_DIR", KU_DSN},
};

//! the keys of the Microsoft ODBC Driver for SQL Server (versions 17 and 18)
/** Without the ones for another login (Authentication, ClientCertificate, ClientKey, ServerSPN, ServerCertificate), for
    encrypted columns, whose keys are in key stores of the process, and for files.
*/
static constexpr DriverKey MssqlKeys[] = {
    {"SERVER", "SERVER", KU_ANY}, {"DATABASE", "DATABASE", KU_ANY}, {"ENCRYPT", "ENCRYPT", KU_ANY},
    {"TRUSTSERVERCERTIFICATE", "TRUSTSERVERCERTIFICATE", KU_ANY},
    {"HOSTNAMEINCERTIFICATE", "HOSTNAMEINCERTIFICATE", KU_ANY}, {"APP", "APP", KU_ANY}, {"WSID", "WSID", KU_ANY},
    {"LANGUAGE", "LANGUAGE", KU_ANY}, {"QUOTEDID", "QUOTEDID", KU_ANY}, {"ANSINPW", "ANSINPW", KU_ANY},
    {"REGIONAL", "REGIONAL", KU_ANY}, {"AUTOTRANSLATE", "AUTOTRANSLATE", KU_ANY},
    {"MARS_CONNECTION", "MARS_CONNECTION", KU_ANY}, {"APPLICATIONINTENT", "APPLICATIONINTENT", KU_ANY},
    {"MULTISUBNETFAILOVER", "MULTISUBNETFAILOVER", KU_ANY},
    {"TRANSPARENTNETWORKIPRESOLUTION", "TRANSPARENTNETWORKIPRESOLUTION", KU_ANY},
    {"CONNECTRETRYCOUNT", "CONNECTRETRYCOUNT", KU_ANY}, {"CONNECTRETRYINTERVAL", "CONNECTRETRYINTERVAL", KU_ANY},
    {"KEEPALIVE", "KEEPALIVE", KU_ANY}, {"KEEPALIVEINTERVAL", "KEEPALIVEINTERVAL", KU_ANY},
    {"PACKETSIZE", "PACKETSIZE", KU_ANY}, {"USEFMTONLY", "USEFMTONLY", KU_ANY},
    {"TRUSTED_CONNECTION", "TRUSTED_CONNECTION", KU_LOGIN}, {"AUTHENTICATION", "AUTHENTICATION", KU_LOGIN},
    {"CLIENTCERTIFICATE", "CLIENTCERTIFICATE", KU_LOGIN}, {"CLIENTKEY", "CLIENTKEY", KU_LOGIN},
    {"SERVERCERTIFICATE", "SERVERCERTIFICATE", KU_DSN},
};

//! the keys of the FreeTDS driver (from the source of version 1.5)
/** Without the ones for a login with a Kerberos ticket (ServerSPN, REALM) and AttachDbFilename. */
static constexpr DriverKey FreetdsKeys[] = {
    {"SERVER", "SERVER", KU_ANY}, {"PORT", "PORT", KU_ANY}, {"DATABASE", "DATABASE", KU_ANY},
    {"TDS_VERSION", "TDS_VERSION", KU_ANY}, {"LANGUAGE", "LANGUAGE", KU_ANY}, {"TEXTSIZE", "TEXTSIZE", KU_ANY},
    {"PACKETSIZE", "PACKETSIZE", KU_ANY}, {"CLIENTCHARSET", "CLIENTCHARSET", KU_ANY},
    {"CLIENT_CHARSET", "CLIENTCHARSET", KU_ANY}, {"ENCRYPTION", "ENCRYPTION", KU_ANY}, {"ENCRYPT", "ENCRYPT", KU_ANY},
    {"HOSTNAMEINCERTIFICATE", "HOSTNAMEINCERTIFICATE", KU_ANY}, {"APP", "APP", KU_ANY}, {"WSID", "WSID", KU_ANY},
    {"USENTLMV2", "USENTLMV2", KU_ANY}, {"MARS_CONNECTION", "MARS_CONNECTION", KU_ANY},
    {"APPLICATIONINTENT", "APPLICATIONINTENT", KU_ANY}, {"TIMEOUT", "TIMEOUT", KU_ANY},
    // a section of freetds.conf, which can name files
    {"SERVERNAME", "SERVER", KU_DSN}, {"DUMPFILE", "DUMPFILE", KU_DSN}, {"DUMPFILEAPPEND", "DUMPFILEAPPEND", KU_DSN},
    {"DEBUGFLAGS", "DEBUGFLAGS", KU_DSN},
    {"TRUSTED_CONNECTION", "TRUSTED_CONNECTION", KU_LOGIN}, {"SERVERSPN", "SERVERSPN", KU_LOGIN},
    {"REALM", "REALM", KU_LOGIN},
};

//! the keys of a DSN that are not for the driver
static constexpr DriverKey DsnKeys[] = {
    {"DRIVER", "", KU_UNUSED}, {"DRIVER64", "", KU_UNUSED}, {"SETUP", "", KU_UNUSED}, {"SETUP64", "", KU_UNUSED},
    {"DESCRIPTION", "", KU_UNUSED}, {"TRACE", "", KU_UNUSED}, {"TRACEFILE", "", KU_UNUSED},
};

template <size_t N>
static inline const DriverKey* find_driver_key(const DriverKey (&keys)[N], const std::string& name) {
    for (const DriverKey& k : keys) {
        if (name == k.name) {
            return &k;
        }
    }
    return nullptr;
}

static inline const DriverKey* find_driver_key(DriverKind kind, const std::string& name) {
    switch (kind) {
        case DK_POSTGRESQL: return find_driver_key(PostgresqlKeys, name);
        case DK_MARIADB: return find_driver_key(MariadbKeys, name);
        case DK_MYSQL: return find_driver_key(MysqlKeys, name);
        case DK_MSSQL: return find_driver_key(MssqlKeys, name);
        case DK_FREETDS: return find_driver_key(FreetdsKeys, name);
    }
    return nullptr;
}

//! identifies the driver of the connection; returns false with err set if it is not known
/** @param driver a driver name from odbcinst.ini, or the path of its library
    @param destination true if the destination of the connection must be known
    @param path set to the library of the driver
*/
static inline bool get_driver(const std::string& driver, bool destination, DriverKind& kind, std::string& path,
        std::string& err) {
    path = driver;
    if (driver.find('/') == std::string::npos) {
        // the order of the driver manager: a 64-bit one uses "Driver64" before "Driver"
        if (sizeof(long) == 8) {
            path = profile_value(driver, "Driver64", "odbcinst.ini");
        } else {
            path.clear();
        }
        if (path.empty()) {
            path = profile_value(driver, "Driver", "odbcinst.ini");
        }
        if (path.empty()) {
            err = "the ODBC driver '" + driver + "' is not defined in odbcinst.ini";
            return false;
        }
    }
    size_t s = path.rfind('/');
    std::string base = lower(s == std::string::npos ? path : path.substr(s + 1));
    if (base.find("psqlodbc") != std::string::npos) {
        kind = DK_POSTGRESQL;
    } else if (base.find("maodbc") != std::string::npos) {
        kind = DK_MARIADB;
    } else if (base.find("myodbc") != std::string::npos) {
        kind = DK_MYSQL;
    } else if (!destination && base.find("msodbcsql") != std::string::npos) {
        kind = DK_MSSQL;
    } else if (!destination && base.find("tdsodbc") != std::string::npos) {
        kind = DK_FREETDS;
    } else if (!destination) {
        err = "it is not known how connections with the ODBC driver '" + driver + "' (" + path + ") get their login";
        return false;
    } else if (base.find("msodbcsql") != std::string::npos) {
        err = "connections with the Microsoft ODBC Driver for SQL Server cannot be checked against the sandbox: the "
            "server can route the connection to another server during the login (TDS routing)";
        return false;
    } else if (base.find("tdsodbc") != std::string::npos) {
        err = "connections with the FreeTDS ODBC driver cannot be checked against the sandbox: the server can route "
            "the connection to another server during the login (TDS routing)";
        return false;
    } else if (base.find("sqlite") != std::string::npos) {
        err = "connections with the SQLite ODBC driver cannot be checked against the sandbox";
        return false;
    } else {
        err = "the destinations of connections with the ODBC driver '" + driver + "' (" + path + ") cannot be "
            "determined";
        return false;
    }
    return true;
}

static inline bool parse_port(const std::string& v, int dflt, int& port, std::string& err) {
    if (v.empty()) {
        port = dflt;
        return true;
    }
    char* end;
    long n = strtol(v.c_str(), &end, 10);
    if (*end || n <= 0 || n > 65535) {
        err = "invalid port '" + v + "'";
        return false;
    }
    port = (int)n;
    return true;
}

//! the keys of a connection: those of its connection string and, for the ones that it does not have, of its DSN
/** Holds each option of the driver once, and only options that are known for it, so that the keys can be written to a
    new connection string that has only one meaning.
*/
class ConnectionKeys {
public:
    /** @param destination true if the destination of the connection must be known, as it is checked against a sandbox
        @param own_login true if the connection takes no login from the process
    */
    ConnectionKeys(bool destination, bool own_login) : destination(destination), own_login(own_login) {
    }

    //! reads the keys; returns false with err set if the connection cannot be determined from them
    bool read(const std::string& conn_str, std::string& err) {
        std::vector<keyval_t> given;
        std::vector<bool> braced;
        if (!parse_connection_string(conn_str, given, err, &braced)) {
            return false;
        }
        if (find_key(given, "FILEDSN") || find_key(given, "SAVEFILE")) {
            err = destination ? "a file DSN cannot be checked against the sandbox"
                : "the connection string names a file DSN";
            return false;
        }
        std::string dsn;
        for (const keyval_t& p : given) {
            if ((p.first == "DSN" && !setOnce("DSN", p.second, dsn, err))
                || (p.first == "DRIVER" && !setOnce("DRIVER", p.second, driver, err))) {
                return false;
            }
        }
        if (find_key(given, "DSN") && find_key(given, "DRIVER")) {
            err = "the connection string has both DSN and DRIVER";
            return false;
        }
        if (!dsn.empty()) {
            // the DSN must exist: it has a Driver entry
            driver = profile_value(dsn, "Driver", "odbc.ini");
            if (driver.empty()) {
                // the DSN is not shown, as it identifies the connection
                err = "the ODBC DSN of the connection is not defined";
                return false;
            }
        } else if (driver.find('/') != std::string::npos) {
            // the driver manager would load any library with such a name
            err = "the connection string names a driver by the path of its library: use the name of a driver that is "
                "defined in odbcinst.ini";
            return false;
        }
        if (driver.empty()) {
            err = "the ODBC driver of the connection cannot be determined";
            return false;
        }
        if (driver.find_first_of(";{}") != std::string::npos) {
            err = "the name of the ODBC driver has an invalid character";
            return false;
        }
        if (!get_driver(driver, destination, kind, driver_path, err)) {
            return false;
        }
        for (size_t i = 0; i < given.size(); ++i) {
            const std::string& key = given[i].first;
            if (key != "DSN" && key != "DRIVER" && !add(key, given[i].second, braced[i], false, err)) {
                return false;
            }
        }
        bool ok = true;
        each_dsn_key(dsn, [this, &ok, &err](const std::string& key, const std::string& value) {
            ok = ok && add(key, value, false, true, err);
        });
        return ok && (dsn.empty() || checkDsnTarget(err));
    }

    //! determines the destination; returns false with err set if it cannot be determined
    bool getTarget(Target& t, std::string& err) const {
        t.host = get(getServerOption());
        if (!parse_port(get("PORT"), get_default_port(kind), t.port, err)) {
            return false;
        }
        if (kind != DK_POSTGRESQL) {
            if (find("SOCKET") || t.host.empty() || lower(t.host) == "localhost") {
                err = "a connection to a local socket of the MySQL server cannot be checked against the sandbox";
                return false;
            }
            if (isOn("MULTI_HOST")) {
                err = "a MySQL connection to a list of servers cannot be checked against the sandbox";
                return false;
            }
            if (upper(trim(get("SSL-MODE"))) == "VERIFY_IDENTITY" || isOn("SSLVERIFY")) {
                err = "a MySQL connection that verifies the host name of the server cannot be checked against the "
                    "sandbox yet: the driver would connect to the checked numeric address";
                return false;
            }
        }
        if (t.host.empty()) {
            err = "a connection to a local socket of the server cannot be checked against the sandbox";
            return false;
        }
        if (t.host.find(',') != std::string::npos) {
            err = "a connection to a list of servers cannot be checked against the sandbox";
            return false;
        }
        if (kind == DK_MYSQL && t.host.find(':') != std::string::npos) {
            err = "the server of a MySQL connection must be a host name or an IPv4 address: the driver reads the text "
                "after a ':' as a port, which must be given as PORT";
            return false;
        }
        return true;
    }

    //! returns true if the driver can connect to the numeric address
    bool accepts(const std::string& addr) const {
        return kind != DK_MYSQL || addr.find(':') == std::string::npos;
    }

    //! checks that a connection that takes no login from the process has its own one; returns false with err set if not
    /** A password that psqlODBC decodes is decoded here with strict rules, so that the one that is checked is the one
        that the driver uses; the driver is given the encoded text.
    */
    bool checkLogin(std::string& err) {
        if (kind == DK_POSTGRESQL) {
            for (const Entry& e : entries) {
                if (e.option != "PWD" || e.braced) {
                    continue;
                }
                // only checked here: the driver is given the encoded text and decodes it to the same value
                std::string password = e.value;
                if (!odbc_connstr::decode_password(password)) {
                    err = "the password is not encoded correctly: this driver reads '+' as a blank and '%' with two "
                        "hexadecimal digits, which cannot be 00, as the code of a character; write %2B for '+' and "
                        "%25 for '%'";
                    return false;
                }
                if (odbc_connstr::is_blank(password)) {
                    err = "the connection has no password, which must be given; the login of a DSN is not used";
                    return false;
                }
            }
        }
        for (const char* option : {"UID", "PWD"}) {
            // the login of a DSN is never read, see add(); the drivers can take a blank value as a missing one
            if (odbc_connstr::is_blank(get(option))) {
                err = std::string("the connection has no ") + (*option == 'U' ? "user name" : "password")
                    + ", which must be given; the login of a DSN is not used";
                return false;
            }
        }
        const std::string server = get(getServerOption());
        if (server.empty() && (kind == DK_MSSQL || kind == DK_FREETDS)) {
            err = "the connection has no server, which must be given";
            return false;
        }
        if ((kind == DK_MARIADB || kind == DK_MYSQL) && server.find_first_of(";=/") != std::string::npos) {
            err = "the server of the connection must be a host name or an address";
            return false;
        }
        if (isLocal(server)) {
            err = "the connection is made to a local socket, where the server can accept the system user of the "
                "process as the login: give the address 127.0.0.1 as the server";
            return false;
        }
        return true;
    }

    //! prepares the client library of the driver and its options for a connection that takes no login from the process
    /** @param pinned true if the connection is made to a checked address
        @param lib set to the library of the driver; it must exist until the connection has been made
        @param err set to the reason in case of an error

        @return false if the driver cannot connect without a login of the process
    */
    bool prepareLogin(bool pinned, qore_odbc_defaults::DriverLibrary& lib, std::string& err) {
        // the drivers that are given without a directory are looked for near the library of the driver manager
        lib.open(driver_path, reinterpret_cast<void*>(&SQLDriverConnect));
        switch (kind) {
            case DK_POSTGRESQL:
                return qore_odbc_defaults::add_libpq_options(lib, pinned, pqopt, err);
            case DK_MARIADB:
                if (!qore_odbc_defaults::load_mariadb_plugins(lib, err)) {
                    return false;
                }
                // fall through
            case DK_MYSQL:
                // the login methods that use a login of the process are plugins
                login_keys = std::string("PLUGIN_DIR=") + qore_odbc_defaults::NoFile + ";";
                break;
            case DK_MSSQL:
                login_keys = "TRUSTED_CONNECTION=No;";
                break;
            case DK_FREETDS:
                // a connection with a user name does not use the Kerberos ticket
                break;
        }
        return true;
    }

    //! writes the connection string
    /** @param t the destination of the connection if it was checked against a sandbox, otherwise nullptr
        @param addr the numeric address of the checked destination
        @param out set to the connection string
        @param err set to the reason in case of an error

        @return false if a value cannot be written so that the driver manager and the driver read it in the same way
    */
    bool write(const Target* t, const std::string& addr, std::string& out, std::string& err) const {
        out = "DRIVER=" + odbc_connstr::brace(driver) + ";";
        std::string server;
        if (t) {
            server = getServerOption();
            // libpq connects to hostaddr and keeps the host name for TLS
            if (!append(server, kind == DK_POSTGRESQL ? t->host : addr, false, out, err)) {
                return false;
            }
            out += "PORT=" + std::to_string(t->port) + ";";
        }
        for (const Entry& e : entries) {
            if (t && (e.option == server || e.option == "PORT")) {
                continue;
            }
            if (own_login && e.option == "PLUGIN_DIR") {
                continue;
            }
            if (!append(e.name, e.value, e.braced, out, err)) {
                return false;
            }
        }
        out += login_keys;
        if (kind == DK_MARIADB && !find("NOLOCALINFILE")) {
            out += "NOLOCALINFILE=1;";
        }
        std::string opts = pqopt;
        if (t && kind == DK_POSTGRESQL) {
            opts = "hostaddr=" + addr + (opts.empty() ? "" : " ") + opts;
        }
        if (!opts.empty()) {
            out += "PQOPT=" + odbc_connstr::brace(opts) + ";";
        }
        return true;
    }

private:
    struct Entry {
        std::string name;
        std::string option;
        std::string value;
        bool braced;
        bool dsn;           //!< the value is the one of the DSN
        bool same = false;  //!< the DSN has the same value as the connection string
    };

    std::vector<Entry> entries;
    std::string driver;
    std::string driver_path;
    //! the libpq options and the keys for a connection that takes no login from the process
    std::string pqopt;
    std::string login_keys;
    DriverKind kind = DK_POSTGRESQL;
    bool destination;
    bool own_login;

    const char* getServerOption() const {
        return kind == DK_POSTGRESQL ? "SERVERNAME" : "SERVER";
    }

    //! returns true if the driver can connect to a local socket for the server, which can be a list
    bool isLocal(const std::string& server) const {
        if (kind == DK_MSSQL || kind == DK_FREETDS) {
            return false;
        }
        if (find("SOCKET")) {
            return true;
        }
        for (size_t start = 0; start <= server.size();) {
            size_t end = std::min(server.find(',', start), server.size());
            std::string host = trim(server.substr(start, end - start));
            start = end + 1;
            if (host.empty() || host[0] == '/' || host[0] == '@') {
                return true;
            }
            // a list of MySQL servers can have ports
            if (kind != DK_POSTGRESQL && lower(host.substr(0, host.find(':'))) == "localhost") {
                return true;
            }
        }
        return false;
    }

    const Entry* find(const std::string& option) const {
        for (const Entry& e : entries) {
            if (e.option == option) {
                return &e;
            }
        }
        return nullptr;
    }

    std::string get(const char* option) const {
        const Entry* e = find(option);
        return e ? e->value : std::string();
    }

    //! anything but an explicit 0 counts as on
    bool isOn(const char* option) const {
        std::string v = trim(get(option));
        return !v.empty() && v != "0";
    }

    //! returns true if the option is a part of the destination
    static bool isTarget(const std::string& option) {
        return option == "SERVER" || option == "SERVERNAME" || option == "PORT";
    }

    //! a connection string with a DSN cannot name another server than the DSN: it would get the login of the DSN
    static bool raiseOtherTarget(const std::string& key, std::string& err) {
        err = "the key '" + key + "' of the connection string gives another destination than the DSN: the server and "
            "the port of a connection with a DSN are those of the DSN";
        return false;
    }

    //! checks the server and the port of the connection string that the DSN does not have
    bool checkDsnTarget(std::string& err) const {
        for (const Entry& e : entries) {
            if (e.dsn || e.same || !isTarget(e.option)) {
                continue;
            }
            // without a port in the DSN, the default port of the driver is the one of the DSN
            int port;
            int dflt = get_default_port(kind);
            if (e.option != "PORT" || !parse_port(e.value, dflt, port, err) || port != dflt) {
                return raiseOtherTarget(e.name, err);
            }
        }
        return true;
    }

    static bool raiseRepeated(const std::string& key, std::string& err) {
        err = "the connection string has different values for the key '" + key + "'";
        return false;
    }

    static bool setOnce(const char* key, const std::string& value, std::string& var, std::string& err) {
        if (!var.empty() && var != value) {
            return raiseRepeated(key, err);
        }
        var = value;
        return true;
    }

    //! the name of the option of a login key of the driver, or nullptr if the key is not one
    const char* getLoginOption(const std::string& key) const {
        return key == "UID" || key == "USER" || (key == "USERNAME" && kind == DK_POSTGRESQL) ? "UID"
            : key == "PWD" || key == "PASSWORD" ? "PWD"
            : nullptr;
    }

    bool add(const std::string& key, const std::string& value, bool braced, bool dsn, std::string& err) {
        const char* option = getLoginOption(key);
        if (option) {
            // the module writes USER and UID for the user name of the datasource, which psqlODBC knows as UID
            if (kind == DK_POSTGRESQL && key == "USER") {
                return true;
            }
            // nor does it for the drivers for SQL Server
            if ((kind == DK_MSSQL || kind == DK_FREETDS) && (key == "USER" || key == "PASSWORD")) {
                return true;
            }
            if (dsn && own_login) {
                return true;
            }
        } else {
            const DriverKey* k = find_driver_key(kind, key);
            if (!k && dsn) {
                k = find_driver_key(DsnKeys, key);
            }
            if (kind == DK_POSTGRESQL && (key == "PQOPT" || key == "D5")) {
                err = destination ? "libpq options (pqopt) cannot be checked against the sandbox"
                    : "the connection sets libpq options (pqopt)";
                return false;
            }
            if (k && k->use == KU_LOGIN && own_login) {
                if (!strcmp(k->option, "TRUSTED_CONNECTION")) {
                    std::string v = lower(trim(value));
                    if (v.empty() || v == "no" || v == "0" || v == "false") {
                        return true;
                    }
                }
                if (dsn) {
                    err = "the key '" + key + "' of the DSN is for another login than the user name and password of "
                        "the connection";
                    return false;
                }
            }
            if (!k || (k->use != KU_ANY && !dsn)) {
                err = "the key '" + key + "' " + (dsn ? "of the DSN " : "") + "is not known as one that is safe for "
                    "this driver";
                return false;
            }
            if (k->use == KU_UNUSED) {
                return true;
            }
            option = k->option;
        }
        if (!strcmp(option, "OPTION") && !checkOption(value, dsn, err)) {
            return false;
        }
        // the driver sends any file that the server asks for unless this is on; only the DSN can allow that
        if (!dsn && !strcmp(option, "NOLOCALINFILE") && value != "1") {
            err = "the key '" + key + "' can only be 1 in a connection string";
            return false;
        }
        for (Entry& e : entries) {
            if (e.option != option) {
                continue;
            }
            // a value of the connection string is used before the one of the DSN
            if (dsn && !e.dsn) {
                if (isTarget(e.option)) {
                    if (e.value != value) {
                        return raiseOtherTarget(e.name, err);
                    }
                    e.same = true;
                }
                return true;
            }
            // the login of the datasource is written after the connection string that it has as its database name
            if (dsn || !getLoginOption(key)) {
                return e.value == value || raiseRepeated(key, err);
            }
            e.name = key;
            e.value = value;
            e.braced = braced;
            return true;
        }
        entries.push_back(Entry{key, option, value, braced, dsn});
        return true;
    }

    //! checks the options of the MySQL drivers that are given as bits
    static bool checkOption(const std::string& value, bool dsn, std::string& err) {
        if (value.size() > 10 || value.find_first_not_of("0123456789") != std::string::npos) {
            err = "the value of the key 'OPTION' is not a number";
            return false;
        }
        // values from my.cnf; and, only from a DSN: log files (4, 524288) and a named pipe (8192)
        unsigned long long refused = 65536 | (dsn ? 0 : 4 | 8192 | 524288);
        if (strtoull(value.c_str(), nullptr, 10) & refused) {
            err = "the key 'OPTION' turns on an option that is not known as one that is safe for this driver";
            return false;
        }
        return true;
    }

    bool append(const std::string& key, const std::string& value, bool braced, std::string& out,
            std::string& err) const {
        // the parsers do not agree on where such a value ends
        bool ok = value.find(';') == std::string::npos || value.find('}') == std::string::npos;
        std::string v;
        if (kind != DK_POSTGRESQL) {
            v = odbc_connstr::quote_value(value);
        } else if (key == "PWD" || key == "PASSWORD" || key == "CONNSETTINGS" || key == "A6") {
            // psqlODBC decodes a value without braces: it must stay as it was given.  Such a value of a connection
            // string has no ';' and no '{' at its start, and a '}' in it has no meaning; one of a DSN can have them
            bool as_given = !braced && value.find(';') == std::string::npos && value.compare(0, 1, "{");
            v = as_given ? value : odbc_connstr::brace(value);
        } else {
            // psqlODBC does not remove the braces of any other value
            ok = ok && value.find_first_of(";{}") == std::string::npos;
            v = value;
        }
        if (!ok) {
            err = "the value of the key '" + key + "' has characters that cannot be passed on safely to this driver";
            return false;
        }
        out += key + "=" + v + ";";
        return true;
    }
};

//! raises the exception for a connection that cannot be made without a login of the process; returns -1
static inline int raise_own_login(const std::string& err, ExceptionSink* xsink) {
    xsink->raiseException("ODBC-OPTION-ERROR", "the connection cannot use a login of the process, and it cannot be "
        "made without one: %s", err.c_str());
    return -1;
}

//! determines the keys and the destination of a connection string; returns false with err set if they cannot be
//! determined
static inline bool get_target(const std::string& conn_str, ConnectionKeys& ck, Target& t, std::string& err) {
    return ck.read(conn_str, err) && ck.getTarget(t, err);
}

//! returns in \a out the connection string of a connection that takes no login from the process and that was not
//! checked against a sandbox; returns 0 for success, -1 if an exception was raised
static inline int own_login_connection_string(const QoreString& conn_str, qore_odbc_defaults::DriverLibrary& lib,
        QoreString& out, ExceptionSink* xsink) {
    ConnectionKeys ck(false, true);
    std::string str;
    std::string err;
    if (!ck.read(conn_str.c_str(), err) || !ck.checkLogin(err) || !ck.prepareLogin(false, lib, err)
        || !ck.write(nullptr, std::string(), str, err)) {
        return raise_own_login(err, xsink);
    }
    out.set(str.c_str(), QCS_UTF8);
    return 0;
}

#ifdef QDBI_METHOD_GET_CONNECT_TARGETS
//! returns the destinations of a connection of the datasource (QDBI_METHOD_GET_CONNECT_TARGETS)
static inline QoreListNode* get_connect_targets(Datasource* ds, ExceptionSink* xsink) {
    QoreString conn_str(QCS_UTF8);
    if (odbc::ODBCConnection::prepareConnectionString(ds, conn_str, xsink)) {
        return nullptr;
    }
    bool host_values;
    if (qore_odbc_defaults::check_chooser(ds, host_values, xsink)) {
        return nullptr;
    }
    ConnectionKeys ck(true, !host_values);
    Target t;
    std::string err;
    if (!get_target(conn_str.c_str(), ck, t, err)) {
        xsink->raiseException("NETWORK-ACCESS-DENIED", "the destination of the ODBC connection cannot be checked "
            "against the sandbox: %s", err.c_str());
        return nullptr;
    }
    ReferenceHolder<QoreListNode> rv(new QoreListNode(autoTypeInfo), xsink);
    ReferenceHolder<QoreHashNode> h(new QoreHashNode(autoTypeInfo), xsink);
    h->setKeyValue("host", new QoreStringNode(t.host), xsink);
    h->setKeyValue("port", t.port, xsink);
    rv->push(h.release(), xsink);
    return rv.release();
}

//! returns in \a out the connection string of a connection that was checked against the sandbox: written from its keys
//! and pinned to the first checked address of its destination; returns 0 for success, -1 if an exception was raised
static inline int checked_connection_string(const QoreString& conn_str, const QoreListNode* checked, bool own_login,
        qore_odbc_defaults::DriverLibrary& lib, QoreString& out, ExceptionSink* xsink) {
    ConnectionKeys ck(true, own_login);
    Target t;
    std::string err;
    if (!get_target(conn_str.c_str(), ck, t, err)) {
        xsink->raiseException("NETWORK-ACCESS-DENIED", "the destination of the ODBC connection cannot be checked "
            "against the sandbox: %s", err.c_str());
        return -1;
    }
    if (own_login && (!ck.checkLogin(err) || !ck.prepareLogin(true, lib, err))) {
        return raise_own_login(err, xsink);
    }
    // the destination is determined again (odbc.ini could have changed) and must be the checked one
    QoreValue v = checked->size() == 1 ? checked->retrieveEntry(0) : QoreValue();
    const QoreHashNode* h = v.getType() == NT_HASH ? v.get<const QoreHashNode>() : nullptr;
    QoreValue host = h ? h->getKeyValue("host") : QoreValue();
    QoreValue addrs = h ? h->getKeyValue("addresses") : QoreValue();
    if (host.getType() != NT_STRING || host.get<const QoreStringNode>()->compare(t.host.c_str())
            || h->getKeyValue("port").getAsBigInt() != t.port || addrs.getType() != NT_LIST
            || addrs.get<const QoreListNode>()->retrieveEntry(0).getType() != NT_STRING) {
        xsink->raiseException("NETWORK-ACCESS-DENIED", "the destination of the ODBC connection changed after it "
            "was checked against the sandbox");
        return -1;
    }
    std::string addr;
    for (ConstListIterator li(addrs.get<const QoreListNode>()); addr.empty() && li.next();) {
        QoreValue a = li.getValue();
        if (a.getType() == NT_STRING && ck.accepts(a.get<const QoreStringNode>()->c_str())) {
            addr = a.get<const QoreStringNode>()->c_str();
        }
    }
    if (addr.empty()) {
        xsink->raiseException("NETWORK-ACCESS-DENIED", "the ODBC driver cannot connect to an IPv6 address given as a "
            "number, and the server has no other address that was checked against the sandbox");
        return -1;
    }
    std::string str;
    if (!ck.write(&t, addr, str, err)) {
        xsink->raiseException("NETWORK-ACCESS-DENIED", "the ODBC connection cannot be made as it was checked against "
            "the sandbox: %s", err.c_str());
        return -1;
    }
    out.set(str.c_str(), QCS_UTF8);
    return 0;
}
#endif

}  // namespace qore_odbc_targets

#endif
