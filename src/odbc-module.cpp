/* indent-tabs-mode: nil -*- */
/*
    odbc-module.cpp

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

#include <memory>

#include <sql.h>
#include <sqlext.h>

#include "qore/Qore.h"
#if defined(QDBI_METHOD_SELECT_COLUMNAR) || defined(QDBI_METHOD_STMT_FETCH_COLUMNAR)
#include <qore/QoreColumnarResult.h>
#endif
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "ODBCConnection.h"
#ifdef HAVE_ODBCINST
#include "ODBCConnectTargets.h"
#endif
#include "ODBCPreparedStatement.h"

void init_odbc_functions(QoreNamespace& ns);
void init_odbc_constants(QoreNamespace& ns);

static void odbc_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink);
static void odbc_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink);
static void odbc_module_delete();

// the module's namespace; purged when the module is deleted (see QoreModuleInfo::ns)
QoreNamespace OdbcNS("odbc");

extern "C" DLLEXPORT void odbc_qore_module_desc(QoreModuleInfo& mod_info) {
    mod_info.name = "odbc";
    mod_info.version = PACKAGE_VERSION;
    mod_info.desc = "ODBC database driver module";
    mod_info.author = "Ondrej Musil <ondrej.musil@qoretechnologies.com>";
    mod_info.url = "https://github.com/qorelanguage/module-odbc";
    mod_info.api_major = QORE_MODULE_API_MAJOR;
    mod_info.api_minor = QORE_MODULE_API_MINOR;
    mod_info.init = odbc_module_init;
    mod_info.ns_init = odbc_module_ns_init;
    mod_info.del = odbc_module_delete;
#ifdef QORE_HAS_MODULE_NS_PURGE
    // the namespace is purged when the module is deleted, before the types are freed (see QoreModuleInfo::ns)
    mod_info.ns = &OdbcNS;
#endif
    mod_info.license = QL_MIT;
    mod_info.license_str = "MIT";
}

static DBIDriver* DBID_ODBC;

// the capability is declared only if every option that chooses the connection target is registered with
// QDBI_OPT_DESTINATION, which for "conn" needs the sensitive options too (qore#8343)
#if defined(QORE_HAVE_DBI_DESTINATION_OPTIONS) && !defined(QORE_HAVE_DBI_SENSITIVE_OPTIONS)
#error "a Qore with DBI destination options but without sensitive options is not supported"
#endif

// capabilities of this driver
int DBI_ODBC_CAPS =
    DBI_CAP_TRANSACTION_MANAGEMENT
#ifdef QORE_HAVE_DBI_DESTINATION_OPTIONS
    // the driver declares the options that choose the connection target ("conn" and "no-process-defaults"), so the
    // setters of its other options are not counted as code that chose the connection (qore#8343)
    | DBI_CAP_DESTINATION_OPTIONS
#endif
    | DBI_CAP_CHARSET_SUPPORT
    | DBI_CAP_LOB_SUPPORT
    | DBI_CAP_STORED_PROCEDURES
    | DBI_CAP_BIND_BY_VALUE
    | DBI_CAP_HAS_ARRAY_BIND
    | DBI_CAP_HAS_NUMBER_SUPPORT
    | DBI_CAP_HAS_OPTION_SUPPORT
    | DBI_CAP_HAS_SELECT_ROW
    | DBI_CAP_HAS_STATEMENT
    | DBI_CAP_HAS_DESCRIBE
    | DBI_CAP_HAS_EXECRAW
    | DBI_CAP_TIME_ZONE_SUPPORT
    | DBI_CAP_SERVER_TIME_ZONE
    | DBI_CAP_AUTORECONNECT
#ifdef QDBI_METHOD_SELECT_TYPED
    | DBI_CAP_HAS_TYPED_SELECT
#endif
#ifdef QDBI_METHOD_SELECT_COLUMNAR
    | DBI_CAP_HAS_COLUMNAR_SELECT
#endif
    ;

static int odbc_open(Datasource* ds, ExceptionSink* xsink) {
    std::unique_ptr<odbc::ODBCConnection> conn(new odbc::ODBCConnection(ds, xsink));
    if (*xsink)
        return -1;

    ds->setPrivateData((void*)conn.release());
    return 0;
}

//! closes the connection with Qore versions whose DBI close method cannot report an error
static int odbc_close(Datasource* ds) {
    std::unique_ptr<odbc::ODBCConnection> conn(static_cast<odbc::ODBCConnection*>(ds->getPrivateData()));
    ds->setPrivateData(nullptr);
    return 0;
}

#ifdef QDBI_METHOD_CLOSE_SINK
//! closes the connection, raising ODBC-DISCONNECT-ERROR if the driver cannot disconnect it
/** the connection is released in every case
*/
static int odbc_close_sink(Datasource* ds, ExceptionSink* xsink) {
    std::unique_ptr<odbc::ODBCConnection> conn(static_cast<odbc::ODBCConnection*>(ds->getPrivateData()));
    ds->setPrivateData(nullptr);
    return conn ? conn->disconnect(xsink) : 0;
}
#endif

static QoreValue odbc_select(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->select(qstr, args, xsink);
}

#ifdef QDBI_METHOD_SELECT_TYPED
static QoreValue odbc_select_typed(Datasource* ds, const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->selectTyped(qstr, args, xsink);
}
#endif

#ifdef QDBI_METHOD_SELECT_COLUMNAR
static QoreColumnarResult* odbc_select_columnar(Datasource* ds, const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return nullptr;
    }
    return conn->selectColumnar(qstr, args, xsink);
}
#endif

#ifdef _QORE_HAS_DBI_SELECT_ROW
static QoreHashNode* odbc_select_row(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return nullptr;
    }
    return conn->selectRow(qstr, args, xsink);
}
#endif

static QoreValue odbc_select_rows(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->selectRows(qstr, args, xsink);
}

#ifdef QDBI_METHOD_SELECT_TYPED
static QoreValue odbc_select_rows_typed(Datasource* ds, const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->selectRowsTyped(qstr, args, xsink);
}
#endif

static QoreValue odbc_exec(Datasource* ds, const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->exec(qstr, args, xsink);
}

static QoreValue odbc_execRaw(Datasource* ds, const QoreString* qstr, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->execRaw(qstr, xsink);
}

static int odbc_commit(Datasource* ds, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return -1;
    }
    return conn->commit(xsink);
}

static int odbc_rollback(Datasource* ds, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return -1;
    }
    return conn->rollback(xsink);
}

static QoreValue odbc_get_client_version(const Datasource* ds, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->getClientVersion();
}

static QoreValue odbc_get_server_version(Datasource* ds, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = static_cast<odbc::ODBCConnection*>(ds->getPrivateData());
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return QoreValue();
    }
    return conn->getServerVersion();
}

static QoreStringNode* odbc_get_driver_real_name(Datasource* ds, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = ds->getPrivateData<odbc::ODBCConnection>();
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return nullptr;
    }
    return conn->getDriverRealName();
}

static int odbc_stmt_prepare(SQLStatement* stmt, const QoreString& str, const QoreListNode* args, ExceptionSink* xsink) {
    assert(!stmt->getPrivateData());

    odbc::ODBCPreparedStatement* ps = new odbc::ODBCPreparedStatement(stmt->getDatasource(), xsink);
    if (*xsink) {
        delete ps;
        return -1;
    }
    stmt->setPrivateData(ps);

    return ps->prepare(str, args, xsink);
}

static int odbc_stmt_prepare_raw(SQLStatement* stmt, const QoreString& str, ExceptionSink* xsink) {
    assert(!stmt->getPrivateData());

    odbc::ODBCPreparedStatement* ps = new odbc::ODBCPreparedStatement(stmt->getDatasource(), xsink);
    if (*xsink) {
        delete ps;
        return -1;
    }
    stmt->setPrivateData(ps);

    return ps->prepare(str, nullptr, xsink);
}

static int odbc_stmt_bind(SQLStatement* stmt, const QoreListNode& args, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->bind(args, xsink);
}

static int odbc_stmt_bind_placeholders(SQLStatement* stmt, const QoreListNode& args, ExceptionSink* xsink) {
    xsink->raiseException("ODBC-BIND-PLACEHOLDERS-ERROR", "binding placeholders is not necessary or supported with the odbc driver");
    return -1;
}

static int odbc_stmt_bind_values(SQLStatement* stmt, const QoreListNode& args, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->bind(args, xsink);
}

static int odbc_stmt_exec(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->exec(xsink);
}

static int odbc_stmt_define(SQLStatement* stmt, ExceptionSink* xsink) {
    // define is a noop in the odbc driver
    return 0;
}

static int odbc_stmt_affected_rows(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->rowsAffected();
}

static QoreHashNode* odbc_stmt_get_output(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->getOutputHash(xsink, false);
}

static QoreHashNode* odbc_stmt_get_output_rows(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->getOutputHash(xsink, false);
}

static QoreHashNode* odbc_stmt_fetch_row(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->fetchRow(xsink);
}

static QoreListNode* odbc_stmt_fetch_rows(SQLStatement* stmt, int maxRows, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->fetchRows(maxRows, xsink);
}

static QoreHashNode* odbc_stmt_fetch_columns(SQLStatement* stmt, int maxRows, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->fetchColumns(maxRows, xsink);
}

#ifdef QDBI_METHOD_STMT_FETCH_COLUMNAR
static QoreColumnarResult* odbc_stmt_fetch_columnar(SQLStatement* stmt, int maxRows, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->fetchColumnar(maxRows, xsink);
}
#endif

static QoreHashNode* odbc_stmt_describe(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->describe(xsink);
}

static bool odbc_stmt_next(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    return ps->next(xsink);
}

static int odbc_stmt_free(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    // Free all handles without closing the statement or freeing private data.
    ps->clear(xsink);
    return *xsink ? -1 : 0;
}

static int odbc_stmt_close(SQLStatement* stmt, ExceptionSink* xsink) {
    odbc::ODBCPreparedStatement* ps = static_cast<odbc::ODBCPreparedStatement*>(stmt->getPrivateData());
    assert(ps);

    delete ps;
    stmt->setPrivateData(nullptr);
    return *xsink ? -1 : 0;
}

static int odbc_opt_set(Datasource* ds, const char* opt, const QoreValue val, ExceptionSink* xsink) {
    odbc::ODBCConnection* conn = (odbc::ODBCConnection*)ds->getPrivateData();
    if (!conn) {
        xsink->raiseException("ODBC-NO-CONNECTION-ERROR", "there is no open connection");
        return -1;
    }
    return conn->setOption(opt, val, xsink);
}

static QoreValue odbc_opt_get(const Datasource* ds, const char* opt) {
    odbc::ODBCConnection* conn = (odbc::ODBCConnection*)ds->getPrivateData();
    if (!conn) {
        return QoreValue();
    }
    return conn->getOption(opt);
}

static void odbc_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink) {
    init_odbc_functions(OdbcNS);
    init_odbc_constants(OdbcNS);

    qore_dbi_method_list methods;
    methods.add(QDBI_METHOD_OPEN, odbc_open);
    // the close method that cannot report an error stays registered for earlier Qore versions
    methods.add(QDBI_METHOD_CLOSE, odbc_close);
#ifdef QDBI_METHOD_CLOSE_SINK
    methods.add(QDBI_METHOD_CLOSE_SINK, odbc_close_sink);
#endif
    methods.add(QDBI_METHOD_SELECT, odbc_select);
#ifdef QDBI_METHOD_SELECT_TYPED
    methods.add(QDBI_METHOD_SELECT_TYPED, odbc_select_typed);
    methods.add(QDBI_METHOD_SELECT_ROWS_TYPED, odbc_select_rows_typed);
#endif
#ifdef QDBI_METHOD_SELECT_COLUMNAR
    methods.add(QDBI_METHOD_SELECT_COLUMNAR, odbc_select_columnar);
#endif
    methods.add(QDBI_METHOD_SELECT_ROW, odbc_select_row);
    methods.add(QDBI_METHOD_SELECT_ROWS, odbc_select_rows);
    methods.add(QDBI_METHOD_EXEC, odbc_exec);
    methods.add(QDBI_METHOD_EXECRAW, odbc_execRaw);
    methods.add(QDBI_METHOD_COMMIT, odbc_commit);
    methods.add(QDBI_METHOD_ROLLBACK, odbc_rollback);
    // SQL_AUTOCOMMIT_OFF starts transactions implicitly. With no begin method Qore calls
    // odbc_commit() after each Datasource operation in autocommit mode (qore#10020).
    methods.add(QDBI_METHOD_GET_CLIENT_VERSION, odbc_get_client_version);
    methods.add(QDBI_METHOD_GET_SERVER_VERSION, odbc_get_server_version);
    methods.add(QDBI_METHOD_GET_DRIVER_REAL_NAME, odbc_get_driver_real_name);

    methods.add(QDBI_METHOD_STMT_PREPARE, odbc_stmt_prepare);
    methods.add(QDBI_METHOD_STMT_PREPARE_RAW, odbc_stmt_prepare_raw);
    methods.add(QDBI_METHOD_STMT_BIND, odbc_stmt_bind);
    methods.add(QDBI_METHOD_STMT_BIND_PLACEHOLDERS, odbc_stmt_bind_placeholders);
    methods.add(QDBI_METHOD_STMT_BIND_VALUES, odbc_stmt_bind_values);
    methods.add(QDBI_METHOD_STMT_EXEC, odbc_stmt_exec);
    // describe() uses SQLNumResultCols and SQLDescribeCol on the handle from SQLPrepare.
    methods.add(QDBI_METHOD_STMT_EXEC_DESCRIBE, odbc_stmt_define);
    methods.add(QDBI_METHOD_STMT_DEFINE, odbc_stmt_define);
    methods.add(QDBI_METHOD_STMT_FETCH_ROW, odbc_stmt_fetch_row);
    methods.add(QDBI_METHOD_STMT_FETCH_ROWS, odbc_stmt_fetch_rows);
    methods.add(QDBI_METHOD_STMT_FETCH_COLUMNS, odbc_stmt_fetch_columns);
#ifdef QDBI_METHOD_STMT_FETCH_COLUMNAR
    methods.add(QDBI_METHOD_STMT_FETCH_COLUMNAR, odbc_stmt_fetch_columnar);
#endif
    methods.add(QDBI_METHOD_STMT_DESCRIBE, odbc_stmt_describe);
    methods.add(QDBI_METHOD_STMT_NEXT, odbc_stmt_next);
    methods.add(QDBI_METHOD_STMT_FREE, odbc_stmt_free);
    methods.add(QDBI_METHOD_STMT_CLOSE, odbc_stmt_close);
    methods.add(QDBI_METHOD_STMT_AFFECTED_ROWS, odbc_stmt_affected_rows);
    methods.add(QDBI_METHOD_STMT_GET_OUTPUT, odbc_stmt_get_output);
    methods.add(QDBI_METHOD_STMT_GET_OUTPUT_ROWS, odbc_stmt_get_output_rows);

    methods.add(QDBI_METHOD_OPT_SET, odbc_opt_set);
    methods.add(QDBI_METHOD_OPT_GET, odbc_opt_get);
#if defined(QDBI_METHOD_GET_CONNECT_TARGETS) && defined(HAVE_ODBCINST)
    // the destinations of a connection, which the Qore library checks against the sandbox of the code that chose it
    methods.add(QDBI_METHOD_GET_CONNECT_TARGETS, qore_odbc_targets::get_connect_targets);
#endif

    // the options that are not sensitive are registered with option flags, so that their values can be shown where
    // Qore shows the options of a datasource; an option registered without flags counts as undeclared, and its value
    // is masked (qore#7070)
    auto register_plain_option = [&methods](const char* name, const char* desc, const QoreTypeInfo* type = nullptr) {
#ifdef QORE_HAVE_DBI_SENSITIVE_OPTIONS
        methods.registerOption(name, desc, type, 0);
#else
        methods.registerOption(name, desc, type);
#endif
    };

    register_plain_option(DBI_OPT_NUMBER_OPT, "when set, numeric/decimal values are returned as integers if "
        "possible, otherwise as arbitrary-precision number values; the argument is ignored; setting this option "
        "turns it on and turns off 'string-numbers' and 'numeric-numbers'");
    register_plain_option(DBI_OPT_NUMBER_STRING, "when set, numeric/decimal values are returned as strings for "
        "backwards-compatibility; the argument is ignored; setting this option turns it on and turns off "
        "'optimal-numbers' and 'numeric-numbers'");
    register_plain_option(DBI_OPT_NUMBER_NUMERIC, "when set, numeric/decimal values are returned as "
        "arbitrary-precision number values; the argument is ignored; setting this option turns it on and turns off "
        "'string-numbers' and 'optimal-numbers'");
    register_plain_option(OPT_QORE_TIMEZONE, "set the server-side timezone, value must be a string in the format "
        "accepted by Timezone::constructor() on the client (ie either a region name or a UTC offset like "
        "\"+01:00\"), if not set the server's time zone will be assumed to be the same as the client's",
        stringTypeInfo);
    // the connection string can hold the user name and password (UID and PWD) and other secrets, so its value is
    // masked where Qore shows the options of a datasource (qore#7070)
    // it also chooses the connection target (DSN, server, file), so its setter counts as code that chose the
    // connection in the sandbox checks of the Qore library (qore#8343)
#if defined(QORE_HAVE_DBI_SENSITIVE_OPTIONS) && defined(QORE_HAVE_DBI_DESTINATION_OPTIONS)
    methods.registerOption(OPT_CONN, "set the ODBC connection string; it can hold credentials and is sensitive",
        stringTypeInfo, QDBI_OPT_SENSITIVE | QDBI_OPT_DESTINATION);
#elif defined(QORE_HAVE_DBI_SENSITIVE_OPTIONS)
    methods.registerOption(OPT_CONN, "set the ODBC connection string; it can hold credentials and is sensitive",
        stringTypeInfo, QDBI_OPT_SENSITIVE);
#else
    methods.registerOption(OPT_CONN, "set the ODBC connection string; it can hold credentials and is sensitive",
        stringTypeInfo);
#endif
    // it chooses the login of the connection
#if defined(QORE_HAVE_DBI_SENSITIVE_OPTIONS) && defined(QORE_HAVE_DBI_DESTINATION_OPTIONS)
    methods.registerOption(OPT_NO_PROCESS_DEFAULTS, "when True, the connection takes no login from the process: it "
        "uses only the user name and password of the datasource, and not the ones of a DSN, the environment or files of "
        "the client library, a Kerberos ticket or the system user", boolTypeInfo, QDBI_OPT_DESTINATION);
#else
    register_plain_option(OPT_NO_PROCESS_DEFAULTS, "when True, the connection takes no login from the process: it "
        "uses only the user name and password of the datasource, and not the ones of a DSN, the environment or files of "
        "the client library, a Kerberos ticket or the system user", boolTypeInfo);
#endif
    register_plain_option(OPT_BIGINT_NATIVE, "sets native bigint support");
    register_plain_option(OPT_BIGINT_STRING, "sets string bigint support");
    register_plain_option(OPT_FRAC_PRECISION, "sets fractional precision");
    register_plain_option(OPT_LOGIN_TIMEOUT, "sets the login timeout in seconds");
    register_plain_option(OPT_CONN_TIMEOUT, "sets the connection timeout in seconds");
    register_plain_option(OPT_PRESERVE_CASE, "if set, case is preserved in results");

    DBID_ODBC = DBI.registerDriver("odbc", methods, DBI_ODBC_CAPS);
}

static void odbc_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink) {
    qns->addNamespace(OdbcNS.copy());
}

static void odbc_module_delete() {
    // nothing to do here in this case
}
