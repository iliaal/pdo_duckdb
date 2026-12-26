#ifndef PDO_DUCKDB_BRIDGE_APPENDER_H
#define PDO_DUCKDB_BRIDGE_APPENDER_H

#include "pdo_duckdb_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Zero segments select main; one is literal; multiple segments select a GA nested schema. */
/* On success, use duckdb_appender_destroy() to release the returned v1 C API handle. */
pdd_bridge_status pdd_bridge_appender_create(duckdb_connection connection,
    const pdd_bridge_bytes *schema_segments, size_t schema_count, pdd_bridge_bytes table,
    duckdb_appender *out, pdd_bridge_error *error);

/* The cast a native append applies, without an appender to invalidate. Free out with duckdb_destroy_value(). */
pdd_bridge_status pdd_bridge_appender_cast(duckdb_value input, duckdb_logical_type type,
    duckdb_value *out, pdd_bridge_error *error);

/* Fails with DuckDB's own message unless the connection can cast this valid UTF-8 text to JSON. */
pdd_bridge_status pdd_bridge_appender_check_json(duckdb_connection connection, const char *data, size_t length,
    pdd_bridge_error *error);

#ifdef __cplusplus
}
#endif

#endif
