/* -*- mode: c++; indent-tabs-mode: nil -*- */
/*
    ODBCConnection.h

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

#ifndef _QORE_MODULE_ODBC_ODBCCONNECTION_H
#define _QORE_MODULE_ODBC_ODBCCONNECTION_H

#include <memory>

#include <sql.h>
#include <sqlext.h>

#include <string>
#include <vector>

#include "qore/Qore.h"
#include <qore/QoreSandboxManager.h>

#include "ODBCOptions.h"

class AbstractQoreZoneInfo;
class QoreColumnarResult;

namespace odbc {

//! A class representing an ODBC connection.
class ODBCConnection {
public:
    //! builds the connection string of the datasource in \a conn_str; also used without a connection, to determine
    //! the destinations of one (see ODBCConnectTargets.h)
    DLLLOCAL static int prepareConnectionString(Datasource* ds, QoreString& conn_str, ExceptionSink* xsink);

    //! Refuses a connection string that is longer than SQLDriverConnect() can take.
    /** @param conn_str the connection string
        @param xsink exception sink; the description has the length and the limit, never the text

        @return 0 for OK, -1 if an exception was raised
     */
    DLLLOCAL static int checkConnectionStringLength(const QoreString& conn_str, ExceptionSink* xsink);

    //! Constructor.
    /** @param d Qore datasource
        @param xsink exception sink
     */
    DLLLOCAL ODBCConnection(Datasource* d, ExceptionSink* xsink);

    //! Destructor.
    DLLLOCAL ~ODBCConnection();

    //! Disabled copy constructor.
    DLLLOCAL ODBCConnection(const ODBCConnection& c) = delete;

    //! Disabled assignment operator.
    DLLLOCAL ODBCConnection& operator=(const ODBCConnection& c) = delete;

    //! Connect to the server.
    /** @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int connect(ExceptionSink* xsink);

    //! Disconnect the connection.
    /** Disconnects once and never retries.  Statement handles that the driver refused to free are cancelled and
        freed first, and a transaction that is still active is rolled back, as the server does when a connection
        is closed.  If the driver still refuses, the connection handle is kept allocated (ODBC does not allow
        freeing a connected handle) and the connection is treated as closed.

        @param xsink if given, \c ODBC-DISCONNECT-ERROR is raised here if the driver refuses; none is given when
        the connection is disconnected to reconnect after it was lost, as nothing can be reported then

        @return 0 if disconnected, -1 if the driver refused
     */
    DLLLOCAL int disconnect(ExceptionSink* xsink = nullptr);

    //! Takes a statement handle that the driver refused to free; it is cancelled and freed before disconnecting
    DLLLOCAL void releaseStatementHandleLater(SQLHSTMT stmt) noexcept;

    //! Returns true if the driver reports that the connection is alive
    /** A connection that the driver cannot report on (\c SQL_ATTR_CONNECTION_DEAD fails) is taken as dead, as is one
        that was found dead before: the handles of a dead connection's statements may already have been released by
        the driver
    */
    DLLLOCAL bool isAlive() noexcept;

    //! Commit an ODBC transaction.
    /** Raises \c ODBC-CONNECTION-DEAD-ERROR without calling the driver if the driver reports the connection as dead
        (\c SQL_ATTR_CONNECTION_DEAD)

        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int commit(ExceptionSink* xsink);

    //! Rollback an ODBC transaction.
    /** Raises \c ODBC-CONNECTION-DEAD-ERROR without calling the driver if the driver reports the connection as dead
        (\c SQL_ATTR_CONNECTION_DEAD)

        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int rollback(ExceptionSink* xsink);

    //! Select from the database.
    /** @param qstr Qore-style SQL statement
        @param args SQL parameters
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL QoreValue select(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink);
#ifdef QDBI_METHOD_SELECT_TYPED
    DLLLOCAL QoreValue selectTyped(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink);
#endif
#ifdef QDBI_METHOD_SELECT_COLUMNAR
    DLLLOCAL QoreColumnarResult* selectColumnar(const QoreString* qstr, const QoreListNode* args,
        ExceptionSink* xsink);
#endif

    //! Select multiple rows from the database.
    /** @param qstr Qore-style SQL statement
        @param args SQL parameters
        @param xsink exception sink

        @return a list of row hashes
     */
    DLLLOCAL QoreListNode* selectRows(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink);
#ifdef QDBI_METHOD_SELECT_TYPED
    DLLLOCAL QoreValue selectRowsTyped(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink);
#endif

    //! Select one row from the database.
    /** @param qstr Qore-style SQL statement
        @param args SQL parameters
        @param xsink exception sink

        @return one row hash
     */
    DLLLOCAL QoreHashNode* selectRow(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink);

    //! Execute a Qore-style SQL statement with arguments.
    /** @param qstr Qore-style SQL statement
        @param args SQL parameters
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL QoreValue exec(const QoreString* qstr, const QoreListNode* args, ExceptionSink* xsink);

    //! Execute a raw SQL statement.
    /** @param qstr SQL statement
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL QoreValue execRaw(const QoreString* qstr, ExceptionSink* xsink);

    //! Allocate an ODBC statement handle.
    /** @param stmt ODBC statement handle
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int allocStatementHandle(SQLHSTMT& stmt, ExceptionSink* xsink);

    //! Returns the SQL type for binding a character or binary value of the given length
    /** A value longer than the driver's maximum column size for \c SQL_CHAR or \c SQL_BINARY (8000 bytes with SQL
        Server) is bound as \c SQL_LONGVARCHAR or \c SQL_LONGVARBINARY: drivers refuse a larger column size (the
        Microsoft driver) or silently truncate the value to the maximum (FreeTDS).  The maximum is read from
        SQLGetTypeInfo() once per connection, only when a value is longer than 254 bytes, which every driver's
        character type supports; if the driver reports none, the type is not changed.

        @param sqlType \c SQL_CHAR or \c SQL_BINARY
        @param len the length of the value in bytes
        @param xsink exception sink for cancellation

        @return \a sqlType, or its long variant for a value longer than the driver's maximum
     */
    DLLLOCAL SQLSMALLINT getBindType(SQLSMALLINT sqlType, size_t len, ExceptionSink* xsink);

    //! Set an option for the connection.
    /** @param opt option name
        @param val option value to use
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int setOption(const char* opt, const QoreValue val, ExceptionSink* xsink);

    //! Get the current value of an option of the connection.
    /** @param opt option name

        @return option's value
     */
    DLLLOCAL QoreValue getOption(const char* opt);

    //! Get the current options of the connection.
    DLLLOCAL ODBCOptions getOptions() const { return options; }

    //! If column name case should be perserved or not
    DLLLOCAL bool preserveCase() const {
        return options.preserve_case;
    }

    //! Return ODBC driver (client) version
    /** @return version in the form: major*1000000 + minor*10000 + sub
     */
    DLLLOCAL int getClientVersion() const {
        return clientVer;
    }

    //! Return DBMS (server) version
    /** @return version in the form: major*1000000 + minor*10000 + sub
     */
    DLLLOCAL QoreHashNode* getServerVersion() const {
        ReferenceHolder<QoreHashNode> h(new QoreHashNode(autoTypeInfo), nullptr);
        h->setKeyValue("name", new QoreStringNode(serverProductName), nullptr);
        h->setKeyValue("version", new QoreStringNode(serverVersionString), nullptr);
        h->setKeyValue("version_code", serverVer, nullptr);
        h->setKeyValue("dbname", new QoreStringNode(dbName), nullptr);
        return h.release();
    }

    DLLLOCAL QoreStringNode* getDriverRealName() const {
        return new QoreStringNode(serverProductName);
    }

    //! Return datasource of the connection.
    DLLLOCAL Datasource* getDatasource() const {
        return ds;
    }

    //! Return server timezone set for this connection.
    DLLLOCAL const AbstractQoreZoneInfo* getServerTimezone() const {
        return serverTz;
    }

private:
    //! Qore datasource.
    Datasource* ds;

    //! Server timezone.
    const AbstractQoreZoneInfo* serverTz = nullptr;

    //! ODBC environment handle.
    SQLHENV env = SQL_NULL_HENV;

    //! ODBC connection handle.
    SQLHDBC dbc = SQL_NULL_HDBC;

    //! Connection string.
    QoreString connStr;

    //! The connection values that are masked in diagnostics: user name, password, DSN or database, other secrets
    std::vector<std::string> secrets;

    //! Whether an ODBC connection has been opened.
    bool connected = false;

    //! Statement handles that the driver refused to free; see releaseStatementHandleLater()
    std::vector<SQLHSTMT> unreleasedStatements;

    //! Whether the ODBC connection is dead.
    bool isDead = false;

    //! Whether a transaction is active.
    bool activeTransaction = false;

    //! Options regarding parameters and results.
    ODBCOptions options;

    //! Version of the used ODBC DB driver.
    int clientVer = 0;

    // Server DB product name
    std::string serverProductName;

    // Server DB product version string
    std::string serverVersionString;

    // DB name
    std::string dbName;

    //! Version of the connected DBMS.
    int serverVer = 0;

    //! Maximum column sizes of SQL_CHAR and SQL_BINARY parameters (0: none reported); see getBindType()
    SQLULEN maxCharSize = 0;
    SQLULEN maxBinarySize = 0;

    //! Whether maxCharSize and maxBinarySize have been read from the driver
    bool maxSizesKnown = false;

    //! Reads the largest COLUMN_SIZE that SQLGetTypeInfo() reports for the type; 0 if none
    DLLLOCAL SQLULEN readMaxColumnSize(SQLSMALLINT sqlType, ExceptionSink* xsink);

    //! Initialize environment.
    /** @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int envInit(ExceptionSink* xsink);

    //! Parse options passed through Datasource.
    /** @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int parseOptions(ExceptionSink* xsink);

    //! Set fractional precision option to the passed value, check for errors.
    /** @param val new value for the option
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int setFracPrecisionOption(QoreValue val, ExceptionSink* xsink);

    //! Set login timeout to the passed value, check for errors.
    /** @param val new value for the option
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int setLoginTimeoutOption(QoreValue val, ExceptionSink* xsink);

    //! Set connection timeout to the passed value, check for errors.
    /** @param val new value for the option
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */
    DLLLOCAL int setConnectionTimeoutOption(QoreValue val, ExceptionSink* xsink);

    //! Prepare ODBC connection string and save it to the passed string.
    /** @param str connection string
        @param xsink exception sink

        @return 0 for OK, -1 for error
     */

    // Get DBMS (server) and ODBC DB driver (client) versions.
    DLLLOCAL void getVersions();

    //! Check if connection is dead.
    /** Checks if the ODBC connection is dead and optionally modifies isDead variable.
        @param xsink exception sink for an error querying the connection's state; if nullptr, the error is ignored and
        isDead is left as it is
     */
    DLLLOCAL void checkIfConnectionDead(ExceptionSink* xsink);

    //! Extract ODBC diagnostic and raise a Qore exception.
    /** @param err error "code"
        @param desc error description
        @param xsink exception sink
     */
    DLLLOCAL void handleDbcError(const char* err, const char* desc, ExceptionSink* xsink);

    //! Collects the connection values that are masked in the diagnostics of the connection
    DLLLOCAL void collectSecrets();

    //! Throw a CONNECTION-DEAD-ERROR exception via xsink.
    DLLLOCAL void deadConnectionError(ExceptionSink* xsink);

    //! Parse ODBC version string.
    /** @param str version string

        @return version in the form: major*1000000 + minor*10000 + sub
     */
    DLLLOCAL int parseOdbcVersion(const char* str);
};

} // namespace odbc

#endif // _QORE_MODULE_ODBC_ODBCCONNECTION_H
