#include "pdo_duckdb_bridge_appender.h"
#include "pdo_duckdb_bridge_build.h"

#include <cstdio>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char *message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct Directory {
    std::filesystem::path path;
    Directory() {
        std::random_device random;
        for (int attempt = 0; attempt < 10; ++attempt) {
            path = std::filesystem::temp_directory_path() / ("pdo-duckdb-appender-" + std::to_string(random()));
            if (std::filesystem::create_directory(path)) {
                return;
            }
        }
        throw std::runtime_error("Cannot create test directory");
    }
    ~Directory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    Directory(const Directory &) = delete;
    Directory &operator=(const Directory &) = delete;
};

struct Database {
    duckdb_database database = nullptr;
    duckdb_connection connection = nullptr;
    explicit Database(const std::string &path) {
        require(duckdb_open(path.c_str(), &database) == DuckDBSuccess, "Database open failed");
        if (duckdb_connect(database, &connection) != DuckDBSuccess) {
            duckdb_close(&database);
            throw std::runtime_error("Connection failed");
        }
    }
    ~Database() {
        duckdb_disconnect(&connection);
        duckdb_close(&database);
    }
    Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;
};

struct Result {
    duckdb_result value = {};
    Result(duckdb_connection connection, const char *sql) {
        if (duckdb_query(connection, sql, &value) != DuckDBSuccess) {
            std::string error = duckdb_result_error(&value);
            duckdb_destroy_result(&value);
            throw std::runtime_error(std::string(sql) + ": " + error);
        }
    }
    ~Result() {
        duckdb_destroy_result(&value);
    }
    Result(const Result &) = delete;
    Result &operator=(const Result &) = delete;
};

void query(duckdb_connection connection, const char *sql) {
    Result result(connection, sql);
}

int64_t scalar(duckdb_connection connection, const char *sql) {
    Result result(connection, sql);
    require(duckdb_row_count(&result.value) == 1, "Expected one result row");
    return duckdb_value_int64(&result.value, 0, 0);
}

pdd_bridge_bytes bytes(const std::string &value) {
    return {const_cast<char *>(value.data()), value.size()};
}

struct Appender {
    duckdb_appender value = nullptr;
    Appender(duckdb_connection connection, const std::vector<std::string> &schema, const std::string &table) {
        std::vector<pdd_bridge_bytes> segments;
        for (const auto &segment : schema) {
            segments.push_back(bytes(segment));
        }
        pdd_bridge_error error = {};
        auto status = pdd_bridge_appender_create(connection, segments.data(), segments.size(), bytes(table), &value, &error);
        std::string message = error.data ? std::string(error.data, error.length) : "Appender creation failed without message";
        pdd_bridge_error_free(&error);
        require(status == PDD_BRIDGE_OK, message.c_str());
        require(value != nullptr, "Successful Appender is missing its C API handle");
    }
    ~Appender() {
        if (value) {
            duckdb_appender_destroy(&value);
        }
    }
    Appender(const Appender &) = delete;
    Appender &operator=(const Appender &) = delete;
    void row(int32_t number) {
        require(duckdb_append_int32(value, number) == DuckDBSuccess, "Integer append failed");
        require(duckdb_appender_end_row(value) == DuckDBSuccess, "End row failed");
    }
    void close() {
        require(duckdb_appender_destroy(&value) == DuckDBSuccess, "C API Appender destroy failed");
        require(value == nullptr, "C API destroy did not clear its handle");
    }
};

void error_test(duckdb_connection connection, const std::vector<std::string> &schema, const std::string &table,
                const char *expected = nullptr) {
    std::vector<pdd_bridge_bytes> segments;
    for (const auto &segment : schema) {
        segments.push_back(bytes(segment));
    }
    duckdb_appender appender = nullptr;
    pdd_bridge_error error = {};
    auto status = pdd_bridge_appender_create(connection, segments.data(), segments.size(), bytes(table), &appender, &error);
    require(status == PDD_BRIDGE_ERROR, "Invalid Appender request succeeded");
    require(appender == nullptr, "Failed creation published an Appender wrapper");
    std::string message = error.data ? std::string(error.data, error.length) : "";
    pdd_bridge_error_free(&error);
    require(!message.empty(), "Expected a diagnostic for invalid Appender request");
    if (expected) {
        require(message.find(expected) != std::string::npos, "Appender error did not identify the failed requirement");
    }
}

void common(duckdb_connection connection) {
    query(connection, "CREATE TABLE plain(i INTEGER)");
    query(connection, "CREATE SCHEMA \"literal.dot\"");
    query(connection, "CREATE TABLE \"literal.dot\".rows(i INTEGER)");
    query(connection, "CREATE SCHEMA \"quote\"\"schema\"");
    query(connection, "CREATE TABLE \"quote\"\"schema\".\"t\"\"able\"(i INTEGER)");
    for (auto number : {17, 18}) {
        Appender appender(connection, {}, "plain");
        appender.row(number);
        require(duckdb_appender_flush(appender.value) == DuckDBSuccess, "Explicit flush failed");
        appender.close();
    }
    Appender dotted(connection, {"literal.dot"}, "rows");
    dotted.row(23);
    dotted.close();
    Appender quoted(connection, {"quote\"schema"}, "t\"able");
    quoted.row(29);
    quoted.close();
    require(scalar(connection, "SELECT sum(i) FROM plain") == 35, "Default schema writes missing");
    require(scalar(connection, "SELECT i FROM \"literal.dot\".rows") == 23, "Literal dotted schema was misrouted");
    require(scalar(connection, "SELECT i FROM \"quote\"\"schema\".\"t\"\"able\"") == 29, "Quoted identifier was misrouted");
    error_test(connection, {""}, "plain", "empty");
    error_test(connection, {std::string("main\0ignored", 12)}, "plain", "NUL");
    error_test(connection, {}, std::string("plain\0ignored", 13), "NUL");
    error_test(connection, {}, "", "empty");
    error_test(connection, {"missing"}, "plain");
    error_test(connection, {}, "does_not_exist");
    error_test(nullptr, {}, "plain", "connection");
}

void cast_test() {
    const char *labels[] = {"new", "paid"};
    auto type = duckdb_create_enum_type(labels, 2);
    auto good = duckdb_create_varchar("paid");
    auto bad = duckdb_create_varchar("lost");
    duckdb_value out = nullptr;
    pdd_bridge_error error = {};
    require(pdd_bridge_appender_cast(good, type, &out, &error) == PDD_BRIDGE_OK && out, "ENUM label cast failed");
    require(duckdb_get_type_id(duckdb_get_value_type(out)) == DUCKDB_TYPE_ENUM && duckdb_get_enum_value(out) == 1,
            "ENUM label cast to the wrong value");
    duckdb_destroy_value(&out);
    require(pdd_bridge_appender_cast(bad, type, &out, &error) == PDD_BRIDGE_ERROR && !out, "Unknown ENUM label cast");
    require(error.data && std::string(error.data).rfind("Failed to cast value: Could not convert string 'lost'", 0) == 0,
            "Failed cast lost its DuckDB message");
    pdd_bridge_error_free(&error);
    require(pdd_bridge_appender_cast(nullptr, type, &out, &error) == PDD_BRIDGE_ERROR && !out, "Missing input cast");
    pdd_bridge_error_free(&error);
    duckdb_destroy_value(&bad);
    duckdb_destroy_value(&good);
    duckdb_destroy_logical_type(&type);
}

void numbers_test() {
    const struct {
        duckdb_type type;
        pdd_bridge_number low, high;
        const char *expected;
    } cases[] = {
        {DUCKDB_TYPE_BOOLEAN, {0}, {1}, "[false, NULL, true]"},
        {DUCKDB_TYPE_TINYINT, {INT8_MIN}, {INT8_MAX}, "[-128, NULL, 127]"},
        {DUCKDB_TYPE_SMALLINT, {INT16_MIN}, {INT16_MAX}, "[-32768, NULL, 32767]"},
        {DUCKDB_TYPE_INTEGER, {INT32_MIN}, {INT32_MAX}, "[-2147483648, NULL, 2147483647]"},
        {DUCKDB_TYPE_BIGINT, {INT64_MIN}, {INT64_MAX}, "[-9223372036854775808, NULL, 9223372036854775807]"},
        {DUCKDB_TYPE_UTINYINT, {0}, {UINT8_MAX}, "[0, NULL, 255]"},
        {DUCKDB_TYPE_USMALLINT, {0}, {UINT16_MAX}, "[0, NULL, 65535]"},
        {DUCKDB_TYPE_UINTEGER, {0}, {UINT32_MAX}, "[0, NULL, 4294967295]"},
        {DUCKDB_TYPE_UBIGINT, {0}, {INT64_MAX}, "[0, NULL, 9223372036854775807]"},
        {DUCKDB_TYPE_FLOAT, {}, {}, "[-0.5, NULL, 1.5]"},
        {DUCKDB_TYPE_DOUBLE, {}, {}, "[-0.5, NULL, 1.5]"},
    };
    const bool nulls[] = {false, true, false};
    duckdb_value out = nullptr;
    pdd_bridge_error error = {};
    for (const auto &item : cases) {
        auto type = duckdb_create_logical_type(item.type);
        pdd_bridge_number numbers[] = {item.low, {}, item.high};
        if (item.type == DUCKDB_TYPE_FLOAT || item.type == DUCKDB_TYPE_DOUBLE) {
            numbers[0].floating = -0.5;
            numbers[2].floating = 1.5;
        }
        for (const bool fixed : {false, true}) {
            require(pdd_bridge_appender_numbers(type, fixed, numbers, nulls, 3, &out, &error) == PDD_BRIDGE_OK && out,
                    "Number list failed");
            require(duckdb_get_type_id(duckdb_get_value_type(out)) == (fixed ? DUCKDB_TYPE_ARRAY : DUCKDB_TYPE_LIST),
                    "Number list has the wrong container type");
            auto text = duckdb_get_varchar(out);
            require(std::string(text) == item.expected, "Number list has the wrong elements");
            duckdb_free(text);
            duckdb_destroy_value(&out);
        }
        duckdb_destroy_logical_type(&type);
    }
    auto alias = duckdb_create_logical_type(DUCKDB_TYPE_INTEGER);
    duckdb_logical_type_set_alias(alias, "score");
    const pdd_bridge_number seven = {7};
    require(pdd_bridge_appender_numbers(alias, false, &seven, nulls, 1, &out, &error) == PDD_BRIDGE_OK && out,
            "Aliased number list failed");
    auto element = duckdb_get_list_child(out, 0);
    auto name = duckdb_logical_type_get_alias(duckdb_get_value_type(element));
    require(name && std::string(name) == "score" && duckdb_get_int32(element) == 7, "Number lost the element type's alias");
    duckdb_free(name);
    duckdb_destroy_value(&element);
    duckdb_destroy_value(&out);
    duckdb_destroy_logical_type(&alias);
    auto text_type = duckdb_create_logical_type(DUCKDB_TYPE_VARCHAR);
    const pdd_bridge_number number = {};
    require(pdd_bridge_appender_numbers(text_type, false, &number, nulls, 1, &out, &error) == PDD_BRIDGE_ERROR && !out,
            "VARCHAR elements accepted as numbers");
    require(error.data && std::string(error.data) == "Unsupported Appender number type", "Wrong number type error");
    pdd_bridge_error_free(&error);
    require(pdd_bridge_appender_numbers(text_type, false, nullptr, nulls, 1, &out, &error) == PDD_BRIDGE_ERROR && !out,
            "Missing numbers accepted");
    pdd_bridge_error_free(&error);
    duckdb_destroy_logical_type(&text_type);
}

void nested_test() {
    auto text = duckdb_create_logical_type(DUCKDB_TYPE_VARCHAR);
    auto number = duckdb_create_logical_type(DUCKDB_TYPE_INTEGER);
    duckdb_logical_type fields[] = {text, number};
    const char *names[] = {"a", "b"};
    const struct {
        duckdb_logical_type type;
        idx_t count;
        const char *expected;
    } cases[] = {
        {duckdb_create_list_type(text), 2, "[x, 7]"},
        {duckdb_create_array_type(text, 2), 2, "[x, 7]"},
        {duckdb_create_struct_type(fields, names, 2), 2, "{'a': x, 'b': 7}"},
        {duckdb_create_map_type(number, text), 2, "{1=x, 2=7}"},
        {duckdb_create_array_type(text, 3), 2, nullptr},
        {duckdb_create_struct_type(fields, names, 1), 2, nullptr},
        {duckdb_create_struct_type(fields, names, 2), 1, nullptr},
        {duckdb_create_logical_type(DUCKDB_TYPE_INTEGER), 2, nullptr},
        {duckdb_create_list_type(number), 2, nullptr},
    };
    duckdb_value out = nullptr;
    pdd_bridge_error error = {};
    for (auto item : cases) {
        duckdb_value keys[] = {duckdb_create_int64(1), duckdb_create_int32(2)};
        duckdb_value values[] = {duckdb_create_varchar("x"), duckdb_create_int64(7)};
        const auto status = pdd_bridge_appender_nested(item.type, keys, values, item.count, &out, &error);
        require((status == PDD_BRIDGE_OK) == (item.expected != nullptr) && (out != nullptr) == (item.expected != nullptr),
                "Wrong nested value status");
        if (out) {
            require(duckdb_get_type_id(duckdb_get_value_type(out)) == duckdb_get_type_id(item.type),
                    "Nested value has the wrong type");
            auto rendered = duckdb_get_varchar(out);
            require(std::string(rendered) == item.expected, "Nested value has the wrong children");
            duckdb_free(rendered);
            duckdb_destroy_value(&out);
        }
        pdd_bridge_error_free(&error);
        for (auto &value : keys) duckdb_destroy_value(&value);
        for (auto &value : values) duckdb_destroy_value(&value);
        duckdb_destroy_logical_type(&item.type);
    }
    auto map = duckdb_create_map_type(text, text);
    duckdb_value missing[] = {nullptr};
    require(pdd_bridge_appender_nested(map, nullptr, missing, 0, &out, &error) == PDD_BRIDGE_ERROR && !out,
            "MAP without keys accepted");
    pdd_bridge_error_free(&error);
    require(pdd_bridge_appender_nested(map, missing, missing, 1, &out, &error) == PDD_BRIDGE_ERROR && !out,
            "Missing element accepted");
    pdd_bridge_error_free(&error);
    require(pdd_bridge_appender_nested(map, missing, nullptr, 0, &out, &error) == PDD_BRIDGE_ERROR && !out,
            "Missing values accepted");
    pdd_bridge_error_free(&error);
    duckdb_destroy_logical_type(&map);
    duckdb_destroy_logical_type(&number);
    duckdb_destroy_logical_type(&text);
}

void json_test(duckdb_connection connection) {
    pdd_bridge_error error = {};
    const std::string good = "{\"a\": [1, null]}";
    require(pdd_bridge_appender_check_json(connection, good.data(), good.size(), &error) == PDD_BRIDGE_OK && !error.data,
            "Valid JSON was rejected");
    for (const auto &bad : {std::string(), std::string("{a}"), good + '\0', good.substr(0, good.size() - 1)}) {
        require(pdd_bridge_appender_check_json(connection, bad.data(), bad.size(), &error) == PDD_BRIDGE_ERROR,
                "Malformed JSON was accepted");
        require(error.data && std::string(error.data).rfind("Malformed JSON at byte ", 0) == 0,
                "Malformed JSON lost its DuckDB message");
        pdd_bridge_error_free(&error);
    }
    require(pdd_bridge_appender_check_json(nullptr, good.data(), good.size(), &error) == PDD_BRIDGE_ERROR,
            "Missing JSON connection");
    pdd_bridge_error_free(&error);
}

#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
void nested(duckdb_connection connection) {
    query(connection, "CREATE SCHEMA literal");
    query(connection, "CREATE SCHEMA bridge.literal.dot");
    query(connection, "CREATE TABLE bridge.literal.dot.rows(i INTEGER)");
    Appender distinct(connection, {"literal", "dot"}, "rows");
    distinct.row(31);
    distinct.close();
    require(scalar(connection, "SELECT i FROM bridge.literal.dot.rows") == 31, "Nested path was not addressed");
    require(scalar(connection, "SELECT i FROM \"literal.dot\".rows") == 23, "Nested path overwrote literal dotted schema");

    query(connection, "CREATE SCHEMA outer_schema");
    query(connection, "CREATE SCHEMA bridge.outer_schema.\"inner.\"\"quoted\"");
    query(connection, "CREATE SEQUENCE sequence_value START 100");
    query(connection, "CREATE TABLE bridge.outer_schema.\"inner.\"\"quoted\".\"t.\"\"able\"("
                      "id INTEGER DEFAULT nextval('sequence_value'), \"key\"\"name\" INTEGER, "
                      "note VARCHAR DEFAULT 'retained', generated INTEGER GENERATED ALWAYS AS (\"key\"\"name\" * 2))");
    Appender subset(connection, {"outer_schema", "inner.\"quoted"}, "t.\"able");
    require(scalar(connection, "SELECT count(*) FROM duckdb_sequences() WHERE sequence_name='sequence_value' AND last_value IS NULL") == 1,
            "Appender creation evaluated a sequence default");
    require(duckdb_appender_add_column(subset.value, "key\"name") == DuckDBSuccess, "Quoted subset selection failed");
    subset.row(7);
    subset.row(8);
    require(duckdb_appender_flush(subset.value) == DuckDBSuccess, "Subset flush failed");
    require(duckdb_appender_add_column(subset.value, "key\"name") == DuckDBError, "Duplicate subset column accepted");
    require(duckdb_appender_add_column(subset.value, "generated") == DuckDBError, "Generated column accepted");
    require(duckdb_appender_add_column(subset.value, "missing") == DuckDBError, "Missing subset column accepted");
    require(duckdb_appender_clear_columns(subset.value) == DuckDBSuccess, "Clear subset failed");
    require(duckdb_appender_add_column(subset.value, "note") == DuckDBSuccess, "First reordered subset failed");
    require(duckdb_appender_add_column(subset.value, "key\"name") == DuckDBSuccess, "Second reordered subset failed");
    require(duckdb_append_default(subset.value) == DuckDBSuccess, "Foldable default append failed");
    subset.row(9);
    subset.close();
    require(scalar(connection, "SELECT count(*) FROM bridge.outer_schema.\"inner.\"\"quoted\".\"t.\"\"able\" "
                               "WHERE id IN (100,101,102) AND note='retained' AND generated=\"key\"\"name\"*2") == 3,
            "Subset order, generated value, sequence, or default was lost");
    require(scalar(connection, "SELECT currval('sequence_value')") == 102, "Sequence default was not evaluated per row");
    require(scalar(connection, "SELECT sum(\"key\"\"name\") FROM bridge.outer_schema.\"inner.\"\"quoted\".\"t.\"\"able\"") == 24,
            "Subset selection changed the appended values");

    query(connection, "BEGIN");
    Appender transactional(connection, {"literal", "dot"}, "rows");
    transactional.row(41);
    transactional.close();
    require(scalar(connection, "SELECT count(*) FROM bridge.literal.dot.rows") == 2, "Transaction append is invisible");
    query(connection, "ROLLBACK");
    require(scalar(connection, "SELECT count(*) FROM bridge.literal.dot.rows") == 1, "Appender committed its transaction");
    error_test(connection, {"literal", "absent"}, "rows");

    query(connection, "CREATE TABLE bridge.literal.dot.unique_rows(i INTEGER PRIMARY KEY)");
    Appender constraint(connection, {"literal", "dot"}, "unique_rows");
    constraint.row(5);
    require(duckdb_appender_flush(constraint.value) == DuckDBSuccess, "Initial unique row flush failed");
    constraint.row(5);
    require(duckdb_appender_flush(constraint.value) == DuckDBError, "Duplicate key flush succeeded");
    require(duckdb_appender_error(constraint.value) != nullptr, "Flush error has no C API diagnostic");
    require(duckdb_appender_destroy(&constraint.value) == DuckDBError, "Destroy lost the earlier flush failure");
    require(constraint.value == nullptr, "Failed Appender destroy leaked its handle");
    require(scalar(connection, "SELECT count(*) FROM bridge.literal.dot.unique_rows") == 1, "Failed flush lost committed rows");

    query(connection, "ATTACH ':memory:' AS alternate");
    query(connection, "CREATE SCHEMA alternate.top");
    query(connection, "CREATE SCHEMA alternate.top.child");
    query(connection, "CREATE TABLE alternate.top.child.rows(i INTEGER)");
    query(connection, "USE alternate");
    Appender alternate(connection, {"top", "child"}, "rows");
    query(connection, "USE bridge");
    alternate.row(53);
    alternate.close();
    require(scalar(connection, "SELECT i FROM alternate.top.child.rows") == 53, "Appender lost its creation-time catalog");
    query(connection, "DETACH alternate");
}

void disconnected() {
    duckdb_database database = nullptr;
    duckdb_connection connection = nullptr;
    require(duckdb_open(nullptr, &database) == DuckDBSuccess, "Disconnected test open failed");
    require(duckdb_connect(database, &connection) == DuckDBSuccess, "Disconnected test connect failed");
    try {
        query(connection, "CREATE SCHEMA top");
        query(connection, "CREATE SCHEMA memory.top.child");
        query(connection, "CREATE TABLE memory.top.child.rows(i INTEGER)");
        Appender appender(connection, {"top", "child"}, "rows");
        appender.row(61);
        duckdb_disconnect(&connection);
        require(duckdb_appender_flush(appender.value) == DuckDBError, "Flush through a closed connection succeeded");
        require(duckdb_appender_destroy(&appender.value) == DuckDBError, "Closed-connection error was lost at destruction");
        require(appender.value == nullptr, "Closed-connection Appender leaked its handle");
    } catch (...) {
        duckdb_disconnect(&connection);
        duckdb_close(&database);
        throw;
    }
    duckdb_close(&database);
}
#endif

}

int main() {
    try {
        Directory directory;
        const auto path = (directory.path / "bridge.duckdb").string();
        {
            Database database(path);
            common(database.connection);
            cast_test();
            numbers_test();
            nested_test();
            json_test(database.connection);
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
            nested(database.connection);
#else
            error_test(database.connection, {"literal", "dot"}, "rows", "require DuckDB 2.0");
#endif
        }
        {
            Database reopened(path);
            require(scalar(reopened.connection, "SELECT sum(i) FROM plain") == 35, "Reopen lost default-schema rows");
            require(scalar(reopened.connection, "SELECT i FROM \"literal.dot\".rows") == 23, "Reopen lost literal-schema row");
            require(scalar(reopened.connection, "SELECT i FROM \"quote\"\"schema\".\"t\"\"able\"") == 29,
                    "Reopen lost quoted-schema row");
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
            require(scalar(reopened.connection, "SELECT i FROM bridge.literal.dot.rows") == 31, "Reopen lost nested-schema row");
            require(scalar(reopened.connection, "SELECT count(*) FROM bridge.outer_schema.\"inner.\"\"quoted\".\"t.\"\"able\"") == 3,
                    "Reopen lost subset/default rows");
#endif
        }
        std::puts("PASS: literal/quoted schema Appenders, native C API lifecycle, invalid identifiers, durable writes");
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
        std::puts("PASS: nested schema paths, subset order, generated columns, sequence/default values, rollback");
        disconnected();
        std::puts("PASS: failed-flush diagnostics, retained catalog, closed-connection cleanup");
#else
        std::puts("PASS: nested schema capability fails explicitly on DuckDB 1.5");
#endif
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        return 1;
    }
}
