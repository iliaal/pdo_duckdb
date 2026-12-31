/*
  +----------------------------------------------------------------------+
  | Copyright (c) 2026, Ilia Alshanetsky                                 |
  | Copyright (c) 2026, Advanced Internet Designs Inc.                   |
  +----------------------------------------------------------------------+
  | This source file is subject to the BSD 3-Clause license that is      |
  | bundled with this package in the file LICENSE.                       |
  +----------------------------------------------------------------------+
  | Author: Ilia Alshanetsky <ilia@ilia.ws>                              |
  +----------------------------------------------------------------------+
*/

#ifndef PHP_PDO_DUCKDB_INT_H
#define PHP_PDO_DUCKDB_INT_H

#include <duckdb.h>
#include "pdo_duckdb_bridge_query.h"
#include "pdo_duckdb_sql.h"

#ifdef ZEND_HAS_OOM
# define PDO_DUCKDB_HAS_OOM() ZEND_HAS_OOM()
#else
# define PDO_DUCKDB_HAS_OOM() false
#endif

/* Older PHP uses coarser type names in argument errors. */
#if PHP_VERSION_ID < 80300
# define zend_zval_value_name(zv) zend_zval_type_name(zv)
#endif

#if PHP_VERSION_ID < 80200
static zend_always_inline bool zend_str_has_nul_byte(const zend_string *s)
{
	return memchr(ZSTR_VAL(s), '\0', ZSTR_LEN(s)) != NULL;
}
#endif

/* Generated arginfo calls this PHP 8.4 API unconditionally. */
#if PHP_VERSION_ID < 80400
static zend_always_inline zend_class_entry *zend_register_internal_class_with_flags(
		zend_class_entry *class_entry, zend_class_entry *parent_ce, uint32_t flags)
{
	zend_class_entry *ce = zend_register_internal_class_ex(class_entry, parent_ce);
	ce->ce_flags |= flags;
	return ce;
}
#endif

/* Values must be >= PDO_ATTR_DRIVER_SPECIFIC so PDO core routes them to the
 * driver. */
#define PDO_DUCKDB_ATTR_CONFIG     (PDO_ATTR_DRIVER_SPECIFIC)      /* array, connect-time */
#define PDO_DUCKDB_ATTR_UNBUFFERED (PDO_ATTR_DRIVER_SPECIFIC + 1)  /* bool, default false */
#define PDO_DUCKDB_ATTR_NATIVE_STRUCTURES (PDO_ATTR_DRIVER_SPECIFIC + 2)

/* errorInfo[1] codes. SQLSTATE follows the code: CONNECT is 08000, SYNTAX is
 * 42000, the rest HY000. Exec-time SQL errors such as a missing table are
 * GENERAL, not SYNTAX, because DuckDB reports them at execution. */
#define PDO_DUCKDB_ERRCODE_GENERAL   1
#define PDO_DUCKDB_ERRCODE_CONNECT   2
#define PDO_DUCKDB_ERRCODE_SYNTAX    3
#define PDO_DUCKDB_ERRCODE_SANDBOX   4
#define PDO_DUCKDB_ERRCODE_STREAMING 5

typedef struct {
	const char *file;
	int line;
	unsigned int errcode;
	char *errmsg;
} pdo_duckdb_error_info;

struct _pdo_duckdb_appender;
struct _pdo_duckdb_instance;

typedef struct _pdo_duckdb_db_handle {
	duckdb_database db;
	duckdb_connection conn;
	pdo_duckdb_error_info einfo;
	struct _pdo_duckdb_instance *instance;
	struct _pdo_duckdb_db_handle *instance_next;
	char sandbox_error[256];
	bool persistent;
	/* PDO::DUCKDB_ATTR_UNBUFFERED */
	bool unbuffered;
	bool native_structures;
	/* PDO core re-applies constructor driver_options through set_attribute()
	 * after handle_factory. Accept DUCKDB_ATTR_CONFIG exactly for that reapply;
	 * later runtime calls cannot change an already-open DuckDB database. */
	bool config_reapply_pending;
	/* Appenders with native state on conn. The closer releases them before
	 * disconnecting: GC and request shutdown can free the PDO object before
	 * an appender that still references it. */
	struct _pdo_duckdb_appender *appenders;
	/* Statements of a non-persistent handle, which the closer releases for the
	 * same reason. A persistent handle outlives them all, and must not keep
	 * pointers into request memory. */
	struct _pdo_duckdb_stmt *statements;
} pdo_duckdb_db_handle;

typedef struct _pdo_duckdb_nested_render_type {
	duckdb_type type;
	duckdb_logical_type logical_type;
	bool owns_logical_type;
	/* Validated DECIMAL metadata for the statement's direct string renderer. */
	uint8_t decimal_width;
	uint8_t decimal_scale;
	duckdb_type decimal_internal;
	/* ENUM labels, each rendered at its first use by the direct renderer. */
	pdd_bridge_bytes *enum_labels;
	uint32_t enum_size;
	bool enum_two_byte;
	idx_t child_count;
	struct _pdo_duckdb_nested_render_type **children;
	char **child_names;
	/* ARRAY element count, cached for the appender's per-row path (0 when not
	 * an ARRAY). */
	idx_t array_size;
} pdo_duckdb_nested_render_type;

/* Where a column's type tree can hold a VARIANT; children whose subtree has
 * none are NULL. */
typedef struct _pdo_duckdb_variant_probe {
	duckdb_type type;
	idx_t array_size;
	idx_t child_count;
	struct _pdo_duckdb_variant_probe **children;
#ifdef HAVE_DUCKDB_V2
	/* A leaf's real type id: VARIANT, or a type the driver cannot decode. */
	duckdb_type opaque_type;
#endif
} pdo_duckdb_variant_probe;

typedef enum {
	PDO_DUCKDB_TRANSACTION_NONE,
	PDO_DUCKDB_TRANSACTION_OPEN,
	PDO_DUCKDB_TRANSACTION_CLOSE
} pdo_duckdb_transaction_effect;

typedef struct _pdo_duckdb_stmt {
	/* NULL once the closer released the statement's native state */
	pdo_duckdb_db_handle *H;
	struct _pdo_duckdb_stmt *prev_live;
	struct _pdo_duckdb_stmt *next_live;
	duckdb_prepared_statement prepared;
	duckdb_result result;
	pdo_duckdb_sql_plan *sql_plan;
	pdd_bridge_result *bridge_result;
	pdo_duckdb_sql_binding *expanded_bindings;
	size_t expanded_binding_count;
	bool deferred_query;
	bool native_structures;
	zval *row_values;
	zval *row_canonical;
	/* Four two-entry MRU buckets for short scalar strings, indexed by colno & 3. */
	zend_string *scalar_text_cache[8];
	idx_t row_value_count;
	bool row_native;
	bool has_canonical_cols; /* result contains columns with eager canonical conversion */
	bool has_varchar_cols; /* VARCHAR can carry the native JSON alias */
	bool has_timestamp_cols; /* micro/milli/second timestamps can leave DuckDB's render range */
	bool chunk_has_extreme_timestamp; /* some row of this chunk needs the slow render */
	pdo_duckdb_error_info einfo;
	/* result holds a materialized rowset that must be destroyed */
	bool has_result;
	/* Forward-only, one data chunk at a time; get_col reads row `cur`. */
	duckdb_data_chunk chunk;	/* current chunk, NULL when none is loaded */
	idx_t chunk_size;			/* rows in the current chunk */
	idx_t cur;					/* current row within the chunk (valid after a fetch) */
	idx_t col_count;			/* cached result column count */
	duckdb_type *col_types;		/* cached result column type ids */
	uint8_t *col_native_classes; /* lazy per-result native type classification */
	zend_string **col_native_types;	/* type text shared by a column's wrappers, NULL until used */
	duckdb_logical_type *col_logical_types; /* cached result logical types */
	pdo_duckdb_nested_render_type **col_nested_renderers; /* immutable type/name
									 * descriptors for direct nested rendering */
	pdo_duckdb_variant_probe **col_variant_probes; /* per column, NULL without VARIANT */
	idx_t *variant_cols;		/* columns with a probe, checked on every row */
	idx_t variant_col_count;
	bool started;				/* has the first chunk been fetched? */
	bool done;					/* all chunks consumed */
	/* Explicit effect for transaction control wrapped by EXPLAIN ANALYZE (whose
	 * native statement type is EXPLAIN), and for direct aliases recognized at
	 * prepare time. Applied only after native execution succeeds. */
	pdo_duckdb_transaction_effect transaction_effect;
	/* Clear DuckDB's retained bindings once per execute, including execute([]),
	 * so omitted parameters cannot reuse stale values. */
	bool binds_cleared;
} pdo_duckdb_stmt;

extern const pdo_driver_t pdo_duckdb_driver;
extern const struct pdo_stmt_methods duckdb_stmt_methods;
void pdo_duckdb_stmt_link(pdo_duckdb_stmt *S, pdo_duckdb_db_handle *H);
void pdo_duckdb_statements_release(pdo_duckdb_db_handle *H);

typedef struct _pdo_duckdb_appender {
	duckdb_appender appender;
	bool closed;
	idx_t ncols;					/* appender target column count */
	duckdb_logical_type *col_types;	/* owned; NULL if ncols == 0 */
	duckdb_type *col_type_ids;
	unsigned char *col_flags;		/* fast-path flags */
	/* Cached nested metadata; scalar leaves borrow col_types[i]. NULL if ncols == 0. */
	pdo_duckdb_nested_render_type **col_desc;
	/* CAST probes validate scalars before any append. Identical types borrow
	 * the first successful probe; col_flags marks its owner. NULL entries
	 * skip probing; the array is NULL when ncols == 0. */
	duckdb_prepared_statement *col_probes;
	/* Per column {lo, hi}: numeric values inside skip the CAST probe. NULL if
	 * ncols == 0. */
	double *col_num_bounds;
	/* Per column, PDO_DUCKDB_CHK_KINDS pre-append check codes. NULL if ncols == 0. */
	unsigned char *col_checks;
	zend_object *pdo;	/* PDO object kept alive; it owns the connection */
	/* Connection handle while linked into H->appenders; NULL once released. */
	pdo_duckdb_db_handle *H;
	struct _pdo_duckdb_appender *prev_live;
	struct _pdo_duckdb_appender *next_live;
	zend_object std;
} pdo_duckdb_appender;

extern zend_class_entry *pdo_duckdb_appender_ce;

static inline pdo_duckdb_appender *pdo_duckdb_appender_from_obj(zend_object *o)
{
	return (pdo_duckdb_appender *)((char *)o - offsetof(pdo_duckdb_appender, std));
}

zend_result pdo_duckdb_appender_minit(void);
void pdo_duckdb_appenders_release(pdo_duckdb_db_handle *H);
void pdo_duckdb_appenders_discard_for_rollback(pdo_duckdb_db_handle *H);
const zend_function_entry *pdo_duckdb_get_driver_methods(pdo_dbh_t *dbh, int kind);

/* Frees the grow-only thread-local statement caches so they aren't reported as
 * leaks at shutdown. Safe any time; entries regrow on next use. */
void pdo_duckdb_tls_caches_shutdown(void);

/* Applies the open_basedir SQL sandbox before running SQL, covering handles
 * opened before open_basedir was tightened. Returns false if the sandbox is
 * required but could not be applied. */
bool pdo_duckdb_enforce_sandbox(pdo_duckdb_db_handle *H);

zend_result pdo_duckdb_instances_minit(void);
void pdo_duckdb_instances_mshutdown(void);
void pdo_duckdb_timeout_hook_rinit(void);
void pdo_duckdb_instance_lock(pdo_duckdb_db_handle *H);
void pdo_duckdb_instance_unlock(pdo_duckdb_db_handle *H);
/* Success leaves the instance locked; failure leaves it unlocked. No PHP
 * callbacks may run before the caller releases the successful entry. */
bool pdo_duckdb_native_enter(pdo_duckdb_db_handle *H);
/* As pdo_duckdb_native_enter, holding the instance exclusively for SQL that
 * may write. */
bool pdo_duckdb_native_enter_write(pdo_duckdb_db_handle *H);
/* Leaves the instance locked after stopping local writers before native
 * destruction; runs no SQL and performs no PHP allocations. */
void pdo_duckdb_native_cleanup_enter(pdo_duckdb_db_handle *H);

/* Error text for a failed pdo_duckdb_enforce_sandbox(). */
const char *pdo_duckdb_sandbox_error(pdo_duckdb_db_handle *H);

/* Keep PDO's transaction flag aligned when SQL executes transaction control
 * outside beginTransaction()/commit()/rollBack(). */
void pdo_duckdb_apply_transaction_effect(pdo_dbh_t *dbh,
	pdo_duckdb_transaction_effect effect);
/* A failed COMMIT still ends DuckDB's transaction, so PDO's flag has to follow
 * the connection after a failed statement. The caller holds the instance lock. */
void pdo_duckdb_sync_failed_transaction(pdo_dbh_t *dbh);

/* persistent must match how errmsg was allocated (dbh vs stmt). */
void pdo_duckdb_clear_einfo(pdo_duckdb_error_info *einfo, bool persistent);

/* Records an error against the dbh, or stmt when non-NULL. msg is copied. */
extern int _pdo_duckdb_error_with_code(pdo_dbh_t *dbh, pdo_stmt_t *stmt, unsigned int code, const char *msg, const char *file, int line);
#define pdo_duckdb_error_code(dbh, code, msg) _pdo_duckdb_error_with_code(dbh, NULL, code, msg, __FILE__, __LINE__)
#define pdo_duckdb_error_stmt_code(stmt, code, msg) _pdo_duckdb_error_with_code((stmt)->dbh, stmt, code, msg, __FILE__, __LINE__)
extern int _pdo_duckdb_error(pdo_dbh_t *dbh, pdo_stmt_t *stmt, const char *msg, const char *file, int line);
#define pdo_duckdb_error(dbh, msg) _pdo_duckdb_error(dbh, NULL, msg, __FILE__, __LINE__)
#define pdo_duckdb_error_stmt(stmt, msg) _pdo_duckdb_error((stmt)->dbh, stmt, msg, __FILE__, __LINE__)

#endif /* PHP_PDO_DUCKDB_INT_H */
