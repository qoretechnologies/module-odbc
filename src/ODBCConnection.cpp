/* -*- indent-tabs-mode: nil -*- */
/*
    ODBCConnection.cpp

    Qore ODBC module

    Copyright (C) 2016 - 2026 Qore Technologies s.r.o.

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

#include "ODBCConnection.h"
#ifdef HAVE_ODBCINST
#include "ODBCConnectTargets.h"
#endif
#include "ODBCProcessDefaults.h"

#include <charconv>
#include <limits>
#include <cstdint>

#if defined(QDBI_METHOD_SELECT_COLUMNAR) || defined(QDBI_METHOD_STMT_FETCH_COLUMNAR)
#include <qore/QoreColumnarResult.h>
#endif

#include "qore/QoreLib.h"
#include "qore/DBI.h"

#include "ODBCCancelHelper.h"
#include "ODBCConnectionString.h"
#include "ODBCErrorHelper.h"
#include "ODBCStatement.h"

namespace odbc {

ODBCConnection::ODBCConnection(Datasource* d, ExceptionSink* xsink) : ds(d), connStr(QCS_UTF8) {
    // Parse options passed through the datasource.
    if (parseOptions(xsink)) {
        return;
    }

    // Timezone handling.
    if (!serverTz) {
        DateTime d(false); // Used just to get the local zone info.
        serverTz = d.getZone();
    }

    // set Qore encoding directly from DB encoding
    {
        const char* enc = d->getDBEncoding();
        d->setQoreEncoding(enc ? enc : "UTF-8");
    }

    // Initialize environment.
    if (envInit(xsink)) {
        return;
    }

    // Prepare ODBC connection string.
    if (prepareConnectionString(ds, connStr, xsink)) {
        return;
    }
    collectSecrets();

    // Connect.
    if (connect(xsink)) {
        return;
    }

    // Get DBMS (server) and ODBC DB driver (client) versions.
    getVersions();
}

ODBCConnection::~ODBCConnection() {
    disconnect();

    // Free up allocated handles.
    if (dbc != SQL_NULL_HDBC) {
        SQLFreeHandle(SQL_HANDLE_DBC, dbc);
    }
    if (env != SQL_NULL_HENV) {
        SQLFreeHandle(SQL_HANDLE_ENV, env);
    }
}

void ODBCConnection::collectSecrets() {
    secrets.clear();
    if (const char* user = ds->getUsername()) {
        odbc_connstr::add_secret(user, secrets);
    }
    if (const char* pass = ds->getPassword()) {
        odbc_connstr::add_secret(pass, secrets);
    }
    const std::string& db = ds->getDBNameStr();
    if (db.find('=') == std::string::npos) {
        odbc_connstr::add_secret(db, secrets);
    }
    // the secret values of the whole connection string: from a connection string in the database name, the "conn"
    // option and the other options
    odbc_connstr::add_secrets(connStr.c_str(), secrets);
#ifdef HAVE_ODBCINST
    // and those of its DSN, which the driver uses where the connection string does not give them
    {
        std::vector<odbc_connstr::keyval_t> kv;
        std::string err;
        if (odbc_connstr::parse_connection_string(connStr.c_str(), kv, err)) {
            for (const odbc_connstr::keyval_t& p : kv) {
                if (p.first == "DSN") {
                    qore_odbc_targets::add_dsn_secrets(p.second, secrets);
                    break;
                }
            }
        }
    }
#endif
    odbc_connstr::finish_secrets(secrets);
}

int ODBCConnection::connect(ExceptionSink* xsink) {
    SQLRETURN ret;

    // Free up allocated handle.
    if (dbc != SQL_NULL_HDBC) {
        SQLFreeHandle(SQL_HANDLE_DBC, dbc);
        dbc = SQL_NULL_HDBC;
    }

    // Allocate a connection handle.
    ret = SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc);
    if (!SQL_SUCCEEDED(ret)) { // error
        xsink->raiseException("ODBC-CONNECTION-HANDLE-ERROR", "could not allocate a connection handle");
        return -1;
    }

    // Transaction mode is required. Timeout defaults are best effort for drivers that do not
    // support them, but an explicitly requested timeout must never be silently rejected.
    auto set_attribute = [&](SQLINTEGER attr, SQLUINTEGER value, const char* name, bool required) -> bool {
        SQLRETURN rc = SQLSetConnectAttr(dbc, attr, reinterpret_cast<SQLPOINTER>(static_cast<uintptr_t>(value)),
            SQL_IS_UINTEGER);
        if (required && rc != SQL_SUCCESS) {
            ODBCErrorHelper::raiseRedactedException(xsink, "ODBC-CONNECTION-OPTION-ERROR", SQL_HANDLE_DBC, dbc,
                secrets, "could not set connection option '%s' to %u", name, value);
            return false;
        }
        return true;
    };
    const QoreHashNode* configured = ds->getConnectOptions();
    bool login_required = configured && !configured->getKeyValue(OPT_LOGIN_TIMEOUT).isNothing();
    bool timeout_required = configured && !configured->getKeyValue(OPT_CONN_TIMEOUT).isNothing();
    if (!set_attribute(SQL_ATTR_AUTOCOMMIT, SQL_AUTOCOMMIT_OFF, "autocommit", true)
            || !set_attribute(SQL_ATTR_LOGIN_TIMEOUT, options.loginTimeout, OPT_LOGIN_TIMEOUT, login_required)
            || !set_attribute(SQL_ATTR_CONNECTION_TIMEOUT, options.connTimeout, OPT_CONN_TIMEOUT, timeout_required)) {
        return -1;
    }
    SQLSetConnectAttr(dbc, SQL_ATTR_QUIET_MODE, 0, SQL_IS_POINTER);

    // the code that configured the connection decides, so a new connection is made in the same way
    bool host_values;
    if (qore_odbc_defaults::check_chooser(ds, host_values, xsink)) {
        return -1;
    }

    // Check for interrupt before connection attempt
    if (qore_check_cancel(xsink)) {
        return -1;
    }

    // Connect
    {
        // exists until the connection has been made
        qore_odbc_defaults::DriverLibrary driver_library;
        ODBCCancelHelper cancel_helper(dbc, SQL_HANDLE_DBC);
        // a connection checked against a sandbox is pinned to the checked address, also when it is made again
        QoreString pinned(QCS_UTF8);
        const QoreString* cs = &connStr;
#if defined(QDBI_METHOD_GET_CONNECT_TARGETS) && defined(HAVE_ODBCINST)
        if (const QoreListNode* checked = ds->getCheckedConnectTargets()) {
            if (qore_odbc_targets::checked_connection_string(connStr, checked, !host_values, driver_library, pinned,
                xsink)) {
                return -1;
            }
            cs = &pinned;
        } else
#endif
        if (!host_values) {
#ifdef HAVE_ODBCINST
            if (qore_odbc_targets::own_login_connection_string(connStr, driver_library, pinned, xsink)) {
                return -1;
            }
            cs = &pinned;
#else
            xsink->raiseException("ODBC-OPTION-ERROR", "the connection cannot use a login of the process, and this "
                "module was built without the installer library of the driver manager, which is needed for that");
            return -1;
#endif
        }
        if (checkConnectionStringLength(*cs, xsink)) {
            return -1;
        }
        ret = SQLDriverConnectA(dbc, 0, (SQLCHAR*)cs->c_str(), static_cast<SQLSMALLINT>(cs->size()), 0, 0, 0,
            SQL_DRIVER_NOPROMPT);
    }
    // Preserve cancellation even when the native driver cannot cancel connection establishment.
    connected = SQL_SUCCEEDED(ret);
    // a new connection is alive: the connection that was lost before a reconnect was found dead, which must not make
    // the new one unusable
    if (connected) {
        isDead = false;
    }
    if (qore_check_cancel(xsink, "connecting to the ODBC server")) {
        return -1;
    }
    if (!SQL_SUCCEEDED(ret)) { // error
        // the connection string is not shown, as it holds the DSN or database, the user name, the password and
        // possibly other secrets; only the ODBC driver is named, and the connection values are masked in the
        // diagnostics of the driver and server (qore#6994)
        std::string driver;
        {
            std::vector<odbc_connstr::keyval_t> kv;
            std::string err;
            if (odbc_connstr::parse_connection_string(connStr.c_str(), kv, err)) {
                for (const odbc_connstr::keyval_t& p : kv) {
                    if (p.first == "DRIVER") {
                        driver = p.second;
                        break;
                    }
                }
            }
        }
        odbc_connstr::redact(driver, secrets);
        if (driver.empty()) {
            ODBCErrorHelper::raiseRedactedException(xsink, "ODBC-CONNECTION-ERROR", SQL_HANDLE_DBC, dbc, secrets,
                "could not connect to the datasource");
        } else {
            ODBCErrorHelper::raiseRedactedException(xsink, "ODBC-CONNECTION-ERROR", SQL_HANDLE_DBC, dbc, secrets,
                "could not connect to the datasource with the ODBC driver '%s'", driver.c_str());
        }
        return -1;
    }
    return 0;
}

void ODBCConnection::releaseStatementHandleLater(SQLHSTMT stmt) noexcept {
    assert(stmt != SQL_NULL_HSTMT);
    // called from statement destructors: if the handle cannot be stored, it can only stay allocated
    try {
        unreleasedStatements.push_back(stmt);
    } catch (...) {
    }
}

int ODBCConnection::disconnect(ExceptionSink* xsink) {
    if (!connected) {
        return 0;
    }
    // the connection is never disconnected twice, whatever the driver answers
    connected = false;

    // a statement that is still executing or waiting for data makes SQLDisconnect() fail with HY010; such
    // statements were handed over when the driver refused to free them
    for (SQLHSTMT stmt : unreleasedStatements) {
        SQLCancel(stmt);
        SQLFreeStmt(stmt, SQL_CLOSE);
        SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    }
    unreleasedStatements.clear();

    SQLRETURN ret = SQLDisconnect(dbc);
    if (SQL_SUCCEEDED(ret)) {
        return 0;
    }

    char state[7];
    memset(state, 0, sizeof(state));
    ODBCErrorHelper::extractState(SQL_HANDLE_DBC, dbc, state);
    // 08003: the connection is not open
    if (!strncmp(state, "08003", 5)) {
        return 0;
    }
    // 25000: a transaction is still active; it is rolled back, as the server does when a connection is closed
    if (!strncmp(state, "25000", 5)) {
        SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_ROLLBACK);
        activeTransaction = false;
        ret = SQLDisconnect(dbc);
        if (SQL_SUCCEEDED(ret)) {
            return 0;
        }
    }

    // the driver cannot disconnect: the connection handle stays allocated, as a connected handle cannot be freed
    handleDbcError("ODBC-DISCONNECT-ERROR", "the driver could not disconnect the connection, which is closed "
        "without being disconnected", xsink);
    return -1;
}

int ODBCConnection::commit(ExceptionSink* xsink) {
    // the driver can report success for a connection that it knows is lost (psqlODBC does, after the server ended the
    // session), which would hide the loss of the transaction, so the connection's state is checked first; a driver
    // that cannot report it leaves the result to SQLEndTran()
    checkIfConnectionDead(nullptr);
    if (isDead) {
        deadConnectionError(xsink);
        return -1;
    }

    SQLRETURN ret = SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_COMMIT);
    if (!SQL_SUCCEEDED(ret)) { // error
        handleDbcError("ODBC-COMMIT-ERROR", "could not commit the transaction", xsink);
        return -1;
    }
    activeTransaction = false;
    return 0;
}

int ODBCConnection::rollback(ExceptionSink* xsink) {
    // the driver can report success for a connection that it knows is lost (psqlODBC does, after the server ended the
    // session), which would hide the loss of the transaction, so the connection's state is checked first; a driver
    // that cannot report it leaves the result to SQLEndTran()
    checkIfConnectionDead(nullptr);
    if (isDead) {
        deadConnectionError(xsink);
        return -1;
    }

    SQLRETURN ret = SQLEndTran(SQL_HANDLE_DBC, dbc, SQL_ROLLBACK);
    if (!SQL_SUCCEEDED(ret)) { // error
        handleDbcError("ODBC-ROLLBACK-ERROR", "could not rollback the transaction", xsink);
        return -1;
    }
    activeTransaction = false;
    return 0;
}

QoreValue ODBCConnection::select(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    ODBCStatement res(this, xsink);
    if (*xsink)
        return QoreValue();

    if (res.exec(qstr, args, xsink))
        return QoreValue();

    return res.getAllResults(xsink);
}

#ifdef QDBI_METHOD_SELECT_TYPED
QoreValue ODBCConnection::selectTyped(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    ODBCStatement res(this, xsink);
    if (*xsink) {
        return QoreValue();
    }

    if (res.exec(qstr, args, xsink)) {
        return QoreValue();
    }

    return res.getAllResults(xsink, true);
}
#endif

#ifdef QDBI_METHOD_SELECT_COLUMNAR
QoreColumnarResult* ODBCConnection::selectColumnar(const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    ODBCStatement res(this, xsink);
    if (*xsink) {
        return nullptr;
    }

    res.setSingleResultSet();
    if (res.exec(qstr, args, xsink) || res.advanceToResultSet(xsink)) {
        return nullptr;
    }

    if (!res.hasResultData()) {
        xsink->raiseException("COLUMNAR-RESULT-ERROR",
            "Datasource::selectColumnar() requires an SQL statement returning result columns");
        return nullptr;
    }

    return res.getOutputColumnar(xsink);
}
#endif

QoreListNode* ODBCConnection::selectRows(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    ODBCStatement res(this, xsink);
    if (*xsink)
        return nullptr;

    res.setSingleResultSet();
    if (res.exec(qstr, args, xsink) || res.advanceToResultSet(xsink)
        || res.checkResultSet("ODBC-SELECT-ROWS-ERROR", "selectRows()", xsink)) {
        return nullptr;
    }

    return res.getOutputList(xsink);
}

#ifdef QDBI_METHOD_SELECT_TYPED
QoreValue ODBCConnection::selectRowsTyped(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    ODBCStatement res(this, xsink);
    if (*xsink) {
        return QoreValue();
    }

    res.setSingleResultSet();
    if (res.exec(qstr, args, xsink) || res.advanceToResultSet(xsink)
        || res.checkResultSet("ODBC-SELECT-ROWS-ERROR", "selectRowsTyped()", xsink)) {
        return QoreValue();
    }

    ReferenceHolder<QoreListNode> rows(res.getOutputList(xsink), xsink);
    if (*xsink || !rows) {
        return QoreValue();
    }

    ReferenceHolder<QoreHashNode> desc(res.describe(xsink), xsink);
    if (*xsink) {
        return QoreValue();
    }

    QoreListNode* rv = qore_dbi_make_typed_select_rows_result(ds, *rows, *desc, xsink);
    return rv ? QoreValue(rv) : QoreValue();
}
#endif

QoreHashNode* ODBCConnection::selectRow(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    ODBCStatement res(this, xsink);
    if (*xsink)
        return nullptr;

    res.setSingleResultSet();
    if (res.exec(qstr, args, xsink) || res.advanceToResultSet(xsink)
        || res.checkResultSet("ODBC-SELECT-ROW-ERROR", "selectRow()", xsink)) {
        return nullptr;
    }

    return res.getSingleRow(xsink);
}

QoreValue ODBCConnection::exec(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    //fprintf(stderr, "ODBCConnection::exec called: '%s'\n", qstr->c_str());
    ODBCStatement res(this, xsink);
    if (*xsink) {
        return QoreValue();
    }

    if (res.exec(qstr, args, xsink)) {
        //fprintf(stderr, "exec failed\n");
        return QoreValue();
    }
    activeTransaction = true;

    return res.getAllResults(xsink);
}

QoreValue ODBCConnection::execRaw(const QoreString* qstr, ExceptionSink* xsink) {
    //fprintf(stderr, "ODBCConnection::execRaw called: '%s'\n", qstr->c_str());
    ODBCStatement res(this, xsink);
    if (*xsink)
        return QoreValue();

    if (res.exec(qstr, xsink)) {
        //fprintf(stderr, "execRaw failed\n");
        return QoreValue();
    }
    activeTransaction = true;

    return res.getAllResults(xsink);
}

int ODBCConnection::setOption(const char* opt, QoreValue val, ExceptionSink* xsink) {
    if (!strcasecmp(opt, DBI_OPT_NUMBER_OPT)) {
        options.numeric = ENO_OPTIMAL;
        return 0;
    } else if (!strcasecmp(opt, DBI_OPT_NUMBER_STRING)) {
        options.numeric = ENO_STRING;
        return 0;
    } else if (!strcasecmp(opt, DBI_OPT_NUMBER_NUMERIC)) {
        options.numeric = ENO_NUMERIC;
        return 0;
    } else if (!strcasecmp(opt, OPT_BIGINT_NATIVE)) {
        options.bigint = EBO_NATIVE;
        return 0;
    } else if (!strcasecmp(opt, OPT_BIGINT_STRING)) {
        options.bigint = EBO_STRING;
        return 0;
    } else if (!strcasecmp(opt, OPT_FRAC_PRECISION)) {
        return setFracPrecisionOption(val, xsink);
    } else if (!strcasecmp(opt, OPT_QORE_TIMEZONE)) {
        if (val.getType() == NT_STRING) {
            QoreStringValueHelper str(val);
            TempEncodingHelper tzName(*str, QCS_UTF8, xsink);
            if (*xsink)
                return -1;
            serverTz = find_create_timezone(tzName->c_str(), xsink);
            if (*xsink)
                return -1;
        } else {
            xsink->raiseException("ODBC-OPTION-ERROR", "'%s' option requires a name of a timezone (e.g. "
                "\"Europe/Prague\") or a time offset string (e.g. \"+02:00\")", OPT_QORE_TIMEZONE);
            return -1;
        }
    } else if (!strcasecmp(opt, OPT_LOGIN_TIMEOUT)) {
        return setLoginTimeoutOption(val, xsink);
    } else if (!strcasecmp(opt, OPT_CONN_TIMEOUT)) {
        return setConnectionTimeoutOption(val, xsink);
    } else if (!strcasecmp(opt, OPT_PRESERVE_CASE)) {
        options.preserve_case = val.getAsBool();
    } else if (!strcasecmp(opt, OPT_NO_PROCESS_DEFAULTS)) {
        return qore_odbc_defaults::parse_no_process_defaults(val, options.no_process_defaults, xsink);
    }

    return 0;
}

QoreValue ODBCConnection::getOption(const char* opt) {
    assert(options.numeric == ENO_OPTIMAL || options.numeric == ENO_STRING || options.numeric == ENO_NUMERIC);
    assert(options.bigint == EBO_NATIVE || options.bigint == EBO_STRING);

    if (!strcasecmp(opt, DBI_OPT_NUMBER_OPT))
        return options.numeric == ENO_OPTIMAL;

    if (!strcasecmp(opt, DBI_OPT_NUMBER_STRING))
        return options.numeric == ENO_STRING;

    if (!strcasecmp(opt, DBI_OPT_NUMBER_NUMERIC))
        return options.numeric == ENO_NUMERIC;

    if (!strcasecmp(opt, OPT_BIGINT_NATIVE))
        return options.bigint == EBO_NATIVE;

    if (!strcasecmp(opt, OPT_BIGINT_STRING))
        return options.bigint == EBO_STRING;

    if (!strcasecmp(opt, OPT_FRAC_PRECISION))
        return static_cast<int64>(options.frPrec);

    if (!strcasecmp(opt, OPT_QORE_TIMEZONE)) {
        if (serverTz) {
            DateTime x(static_cast<int64>(360000));
            x.setZone(serverTz);
            qore_tm info;
            x.getInfo(info);
            return new QoreStringNode(info.regionName());
        } else {
            return new QoreStringNode("UTC");
        }
    }

    if (!strcasecmp(opt, OPT_LOGIN_TIMEOUT))
        return static_cast<int64>(options.loginTimeout);

    if (!strcasecmp(opt, OPT_CONN_TIMEOUT))
        return static_cast<int64>(options.connTimeout);

    if (!strcasecmp(opt, OPT_CONN)) {
        return new QoreStringNode(options.conn);
    }

    if (!strcasecmp(opt, OPT_NO_PROCESS_DEFAULTS)) {
        return options.no_process_defaults;
    }

    return QoreValue();
}

int ODBCConnection::allocStatementHandle(SQLHSTMT& stmt, ExceptionSink* xsink) {
    checkIfConnectionDead(xsink);
    if (*xsink)
        return -1;

    if (isDead) {
        deadConnectionError(xsink);
        return -1;
    }

    SQLRETURN ret = SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt);
    if (!SQL_SUCCEEDED(ret)) { // error
        handleDbcError("ODBC-STATEMENT-ALLOC-ERROR", "could not allocate a statement handle", xsink);
        return -1;
    }

    return 0;
}

SQLSMALLINT ODBCConnection::getBindType(SQLSMALLINT sqlType, size_t len, ExceptionSink* xsink) {
    assert(sqlType == SQL_CHAR || sqlType == SQL_BINARY);
    // every driver's character type supports 254 bytes (the ODBC minimum for CHAR), so short values never need the
    // driver's limits
    if (len <= 254) {
        return sqlType;
    }
    if (!maxSizesKnown) {
        maxCharSize = readMaxColumnSize(SQL_CHAR, xsink);
        if (*xsink) {
            return sqlType;
        }
        maxBinarySize = readMaxColumnSize(SQL_BINARY, xsink);
        if (*xsink) {
            return sqlType;
        }
        maxSizesKnown = true;
    }
    if (sqlType == SQL_CHAR) {
        return maxCharSize && len > maxCharSize ? SQL_LONGVARCHAR : SQL_CHAR;
    }
    return maxBinarySize && len > maxBinarySize ? SQL_LONGVARBINARY : SQL_BINARY;
}

SQLULEN ODBCConnection::readMaxColumnSize(SQLSMALLINT sqlType, ExceptionSink* xsink) {
    if (qore_check_cancel(xsink, "reading ODBC type information")) {
        return 0;
    }
    SQLHSTMT stmt = SQL_NULL_HSTMT;
    if (!SQL_SUCCEEDED(SQLAllocHandle(SQL_HANDLE_STMT, dbc, &stmt))) {
        // no limit is known: the type is bound as before
        return 0;
    }
    SQLULEN maxSize = 0;
    SQLRETURN ret;
    {
        // SQL Server answers SQLGetTypeInfo() with a query on the server
        ODBCCancelHelper cancelHelper(stmt);
        ret = SQLGetTypeInfo(stmt, sqlType);
        while (SQL_SUCCEEDED(ret)) {
            ret = SQLFetch(stmt);
            if (!SQL_SUCCEEDED(ret)) {
                break;
            }
            // COLUMN_SIZE: the maximum length of the type; NULL if not applicable
            SQLINTEGER size = 0;
            SQLLEN indicator = SQL_NULL_DATA;
            if (SQL_SUCCEEDED(SQLGetData(stmt, 3, SQL_C_SLONG, &size, 0, &indicator))
                    && indicator != SQL_NULL_DATA && size > 0 && static_cast<SQLULEN>(size) > maxSize) {
                maxSize = static_cast<SQLULEN>(size);
            }
        }
    }
    SQLFreeHandle(SQL_HANDLE_STMT, stmt);
    if (qore_check_cancel(xsink, "reading ODBC type information")) {
        return 0;
    }
    return maxSize;
}

int ODBCConnection::envInit(ExceptionSink* xsink) {
    SQLRETURN ret;
    // Allocate an environment handle.
    ret = SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env);
    if (!SQL_SUCCEEDED(ret)) { // error
        xsink->raiseException("ODBC-ENV-HANDLE-ERROR", "could not allocate an environment handle");
        return -1;
    }

    // Use ODBC version 3.
    SQLSetEnvAttr(env, SQL_ATTR_ODBC_VERSION, (void*) SQL_OV_ODBC3, 0);

    return 0;
}

int ODBCConnection::parseOptions(ExceptionSink* xsink) {
    if (qore_odbc_defaults::wants_no_process_defaults(ds->getConnectOptions(), options.no_process_defaults, xsink)) {
        return -1;
    }
    ConstHashIterator hi(ds->getConnectOptions());
    while (hi.next()) {
        if (!strcasecmp(DBI_OPT_NUMBER_OPT, hi.getKey())) {
            options.numeric = ENO_OPTIMAL;
            continue;
        }
        if (!strcasecmp(DBI_OPT_NUMBER_STRING, hi.getKey())) {
            options.numeric = ENO_STRING;
            continue;
        }
        if (!strcasecmp(DBI_OPT_NUMBER_NUMERIC, hi.getKey())) {
            options.numeric = ENO_NUMERIC;
            continue;
        }
        if (!strcasecmp(OPT_BIGINT_NATIVE, hi.getKey())) {
            options.bigint = EBO_NATIVE;
            continue;
        }
        if (!strcasecmp(OPT_BIGINT_STRING, hi.getKey())) {
            options.bigint = EBO_STRING;
            continue;
        }
        if (!strcasecmp(OPT_FRAC_PRECISION, hi.getKey())) {
            QoreValue val = hi.get();
            if (setFracPrecisionOption(val, xsink))
                return -1;
            continue;
        }
        if (!strcasecmp(OPT_QORE_TIMEZONE, hi.getKey())) {
            QoreValue val = hi.get();
            if (val.getType() != NT_STRING) {
                xsink->raiseException("ODBC-OPTION-ERROR", "non-string value passed for the '%s' option",
                    OPT_QORE_TIMEZONE);
                return -1;
            }
            QoreStringValueHelper str(val);
            const AbstractQoreZoneInfo* tz = find_create_timezone(str->c_str(), xsink);
            if (*xsink)
                return -1;
            serverTz = tz;
            continue;
        }
        if (!strcasecmp(OPT_LOGIN_TIMEOUT, hi.getKey())) {
            QoreValue val = hi.get();
            if (setLoginTimeoutOption(val, xsink))
                return -1;
            continue;
        }
        if (!strcasecmp(OPT_CONN_TIMEOUT, hi.getKey())) {
            QoreValue val = hi.get();
            if (setConnectionTimeoutOption(val, xsink))
                return -1;
            continue;
        }
        if (!strcasecmp(OPT_CONN, hi.getKey())) {
            QoreValue val = hi.get();
            if (val.getType() != NT_STRING) {
                xsink->raiseException("ODBC-OPTION-ERROR", "non-string value passed for the '%s' option",
                    OPT_CONN);
                return -1;
            }
            QoreStringValueHelper str(val);
            options.conn.assign(str->c_str(), str->size());
            continue;
        }
    }
    return 0;
}

int ODBCConnection::setFracPrecisionOption(QoreValue val, ExceptionSink* xsink) {
    if (val) {
        if (val.getType() == NT_INT) {
            int64 i = val.getAsBigInt();
            if (i <= 0 || i > 9) {
                xsink->raiseException("ODBC-OPTION-ERROR", "'%s' option requires an integer argument from 1 to 9",
                    OPT_FRAC_PRECISION);
                return -1;
            }
            options.frPrec = i;
        } else if (val.getType() == NT_STRING) {
            QoreStringValueHelper str(val);
            TempEncodingHelper tstr(*str, QCS_UTF8, xsink);
            if (*xsink)
                return -1;
            long int num = strtol(tstr->c_str(), 0, 10);
            if (num <= 0 || num > 9) {
                xsink->raiseException("ODBC-OPTION-ERROR", "'%s' option requires an integer argument from 1 to 9",
                    OPT_FRAC_PRECISION);
                return -1;
            }
            options.frPrec = num;
        } else {
            xsink->raiseException("ODBC-OPTION-ERROR", "'%s' option requires an integer argument from 1 to 9",
                OPT_FRAC_PRECISION);
            return -1;
        }
    } else {
        xsink->raiseException("ODBC-OPTION-ERROR", "'%s' option requires an integer argument from 1 to 9",
            OPT_FRAC_PRECISION);
        return -1;
    }

    return 0;
}

// Timeout attributes use SQLUINTEGER. Reject malformed strings and overflow before narrowing,
// and accept zero (ODBC's explicit no-timeout value).
static int parse_timeout_option(QoreValue val, const char* name, SQLUINTEGER& result, ExceptionSink* xsink) {
    if (val.getType() == NT_INT) {
        int64 value = val.getAsBigInt();
        if (value >= 0 && static_cast<uint64_t>(value) <= std::numeric_limits<SQLUINTEGER>::max()) {
            result = static_cast<SQLUINTEGER>(value);
            return 0;
        }
    } else if (val.getType() == NT_STRING) {
        QoreStringValueHelper value(val);
        QoreString text(*value);
        text.trim();
        SQLUINTEGER parsed;
        auto rc = std::from_chars(text.c_str(), text.c_str() + text.size(), parsed);
        if (rc.ec == std::errc() && rc.ptr == text.c_str() + text.size()) {
            result = parsed;
            return 0;
        }
    }
    xsink->raiseException("ODBC-OPTION-ERROR", "'%s' requires an integer from 0 to %llu seconds", name,
        static_cast<unsigned long long>(std::numeric_limits<SQLUINTEGER>::max()));
    return -1;
}

int ODBCConnection::setLoginTimeoutOption(QoreValue val, ExceptionSink* xsink) {
    return parse_timeout_option(val, OPT_LOGIN_TIMEOUT, options.loginTimeout, xsink);
}

int ODBCConnection::setConnectionTimeoutOption(QoreValue val, ExceptionSink* xsink) {
    return parse_timeout_option(val, OPT_CONN_TIMEOUT, options.connTimeout, xsink);
}

//! appends <tt>key=value;</tt> to the connection string, with the value in braces if needed
static void append_value(QoreString& connStr, const char* key, const std::string& value) {
    connStr.concat(key);
    connStr.concat('=');
    std::string v = odbc_connstr::quote_value(value);
    connStr.concat(v.c_str(), v.size());
    connStr.concat(';');
}

int ODBCConnection::checkConnectionStringLength(const QoreString& conn_str, ExceptionSink* xsink) {
    if (odbc_connstr::length_fits<SQLSMALLINT>(conn_str.size())) {
        return 0;
    }
    xsink->raiseException("ODBC-CONNECTION-STRING-ERROR", "the ODBC connection string has " QLLD " bytes; the limit is "
        "%d", static_cast<int64>(conn_str.size()), static_cast<int>(std::numeric_limits<SQLSMALLINT>::max()));
    return -1;
}

int ODBCConnection::prepareConnectionString(Datasource* ds, QoreString& connStr, ExceptionSink* xsink) {
    {
        const std::string& db = ds->getDBNameStr();
        if (!db.empty()) {
            if (db.find('=') != std::string::npos) {
                // a connection string, used as it is
                connStr.set(db);
                if (db.back() != ';') {
                    connStr.concat(';');
                }
            } else {
                append_value(connStr, "DSN", db);
            }
        }
    }

    // values with ';', '{' or '}' are written in braces: written as they are, they would be cut, and the rest
    // would be read as other keys
    if (const char* user = ds->getUsername()) {
        append_value(connStr, "USER", user);
        append_value(connStr, "UID", user);
    }

    if (const char* pass = ds->getPassword()) {
        append_value(connStr, "PASSWORD", pass);
        append_value(connStr, "PWD", pass);
    }

    ConstHashIterator hi(ds->getConnectOptions());
    while (hi.next()) {
        QoreValue val = hi.get();
        if (!val) {
            continue;
        }

        // Skip module-specific (non-ODBC) options.
        if (!strcasecmp(DBI_OPT_NUMBER_OPT, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(DBI_OPT_NUMBER_STRING, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(DBI_OPT_NUMBER_NUMERIC, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_BIGINT_NATIVE, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_BIGINT_STRING, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_FRAC_PRECISION, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_QORE_TIMEZONE, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_LOGIN_TIMEOUT, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_CONN_TIMEOUT, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_PRESERVE_CASE, hi.getKey())) {
            continue;
        }
        if (!strcasecmp(OPT_NO_PROCESS_DEFAULTS, hi.getKey())) {
            continue;
        }

        // Append options to the connection string.
        qore_type_t ntype = val.getType();
        switch (ntype) {
            case NT_STRING: {
                QoreStringValueHelper strNode(val);
                TempEncodingHelper tstr(*strNode, QCS_UTF8, xsink);
                if (*xsink) {
                    return -1;
                }
                // the option names are case-insensitive, as for setOption()
                if (!strcasecmp(hi.getKey(), OPT_CONN)) {
                    connStr.concat(tstr->c_str());
                } else {
                    QoreString key(hi.getKey());
                    key.toupr();
                    if (key.equal("DRIVER")) {
                        connStr.sprintf("%s={%s};", key.c_str(), tstr->c_str());
                    } else {
                        connStr.sprintf("%s=%s;", key.c_str(), tstr->c_str());
                    }
                }
                break;
            }
            case NT_INT:
            case NT_FLOAT:
            case NT_NUMBER: {
                QoreStringValueHelper vh(val);
                connStr.sprintf("%s=%s;", hi.getKey(), vh->c_str());
                break;
            }
            case NT_BOOLEAN: {
                bool b = val.getAsBool();
                connStr.sprintf("%s=%s;", hi.getKey(), b ? "1" : "0");
                break;
            }
            default: {
                xsink->raiseException("ODBC-OPTION-ERROR", "option values of type '%s' are not supported by the "
                    "ODBC driver", val.getTypeName());
                return -1;
            }
        } //  switch
    } // while

    return checkConnectionStringLength(connStr, xsink);
}

void ODBCConnection::getVersions() {
    SQLRETURN ret;
    SQLSMALLINT unused;

    char str[256];

    // Get DBMS (server) product name
    {
        ret = SQLGetInfoA(dbc, SQL_DBMS_NAME, str, 256, &unused);
        if (SQL_SUCCEEDED(ret)) {
            serverProductName = str;
        }
    }

    // Get DBMS (server) version
    {
        ret = SQLGetInfoA(dbc, SQL_DBMS_VER, str, 256, &unused);
        if (SQL_SUCCEEDED(ret)) {
            serverVersionString = str;
            serverVer = parseOdbcVersion(str);
        }
    }

    // Get DB name
    {
        ret = SQLGetInfoA(dbc, SQL_DATABASE_NAME, str, 256, &unused);
        if (SQL_SUCCEEDED(ret)) {
            dbName = str;
        }
    }

    // Get ODBC DB driver version.
    ret = SQLGetInfoA(dbc, SQL_DRIVER_VER, str, 256, &unused);
    if (SQL_SUCCEEDED(ret)) {
        clientVer = parseOdbcVersion(str);
    }
}

void ODBCConnection::checkIfConnectionDead(ExceptionSink* xsink) {
    SQLULEN deadAttr = 0;
    SQLRETURN ret = SQLGetConnectAttr(dbc, SQL_ATTR_CONNECTION_DEAD, reinterpret_cast<SQLPOINTER>(&deadAttr),
        sizeof(deadAttr), 0);
    if (SQL_SUCCEEDED(ret)) {
        if (deadAttr == SQL_CD_TRUE) // Connection is dead.
            isDead = true;
    } else { // error
        handleDbcError("ODBC-CONNECTION-ERROR", "could not find out if connection is alive", xsink);
    }
}

bool ODBCConnection::isAlive() noexcept {
    if (isDead) {
        return false;
    }
    SQLULEN deadAttr = SQL_CD_TRUE;
    SQLRETURN ret = SQLGetConnectAttr(dbc, SQL_ATTR_CONNECTION_DEAD, reinterpret_cast<SQLPOINTER>(&deadAttr),
        sizeof(deadAttr), 0);
    if (!SQL_SUCCEEDED(ret) || deadAttr == SQL_CD_TRUE) {
        isDead = true;
        return false;
    }
    return true;
}

void ODBCConnection::handleDbcError(const char* err, const char* desc, ExceptionSink* xsink) {
    if (!xsink) {
        return;
    }
    ODBCErrorHelper::raiseRedactedException(xsink, err, SQL_HANDLE_DBC, dbc, secrets, "%s", desc);
}

void ODBCConnection::deadConnectionError(ExceptionSink* xsink) {
    if (!xsink)
        return;
    xsink->raiseException("ODBC-CONNECTION-DEAD-ERROR", "the connection is dead; create a new one");
}

// Version string is in the form "INT.INT.INT".
int ODBCConnection::parseOdbcVersion(const char* str) {
    int major = 0;
    int minor = 0;
    int sub = 0;
    int ret = sscanf(str, "%d.%d.%d", &major, &minor, &sub);
    if (ret == EOF || ret == 0) {
        return 0;
    }

    return major*1000000 + minor*10000 + sub;
}

} // namespace odbc
