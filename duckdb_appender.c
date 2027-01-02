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

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "php.h"
#include "php_ini.h"
#include "ext/standard/info.h"
#include "ext/pdo/php_pdo.h"
#include "ext/pdo/php_pdo_driver.h"
#include "php_pdo_duckdb.h"
#include "php_pdo_duckdb_int.h"
#include "duckdb_value.h"
#include "zend_exceptions.h"
#include "pdo_duckdb_arginfo.h"
#include "duckdb_driver_arginfo.h"
#include "pdo_duckdb_bridge_types.h"
#include "pdo_duckdb_bridge_variant.h"
#include "pdo_duckdb_bridge_appender.h"

zend_class_entry *pdo_duckdb_appender_ce;
static zend_object_handlers pdo_duckdb_appender_handlers;
static zend_class_entry *pdo_duckdb_ce; /* the Pdo\Duckdb PDO subclass */

#define PDO_DUCKDB_APPENDER_COL_NESTED 1u
#define PDO_DUCKDB_APPENDER_COL_BLOB   2u
#define PDO_DUCKDB_APPENDER_COL_PROBE_OWNER 4u

/* Per-column, per-scalar-kind pre-append validation, indexed by
 * Z_TYPE - IS_FALSE (false, true, long, double, string). */
#define PDO_DUCKDB_CHK_NONE       0u
#define PDO_DUCKDB_CHK_PROBE      1u /* exact CAST probe */
#define PDO_DUCKDB_CHK_BOUNDS     2u /* probe only outside col_num_bounds */
#define PDO_DUCKDB_CHK_INT_RANGE  3u /* pdo_duckdb_validate_integer_range() */
#define PDO_DUCKDB_CHK_FLOAT      4u /* DOUBLE -> FLOAT overflow */
#define PDO_DUCKDB_CHK_NOT_STRING 5u /* BLOB takes only strings */
#define PDO_DUCKDB_CHK_NESTED     6u /* nested columns take only arrays */
#define PDO_DUCKDB_CHK_STR_PLAIN  7u /* cast unless pdo_duckdb_appender_plain_string() */
#define PDO_DUCKDB_CHK_STR_CAST   8u /* append the cast value, not the string */
#define PDO_DUCKDB_CHK_UTF8       9u /* the string must be valid UTF-8 */
#define PDO_DUCKDB_CHK_CAST      10u /* no probe: append the bridge's cast value */
#define PDO_DUCKDB_CHK_JSON      11u /* the string must be valid JSON */
#define PDO_DUCKDB_CHK_KINDS      5

typedef struct {
	pdo_duckdb_nested_render_type type;
	bool tuple;
	bool json; /* a VARCHAR that DuckDB declares as JSON */
	pdd_bridge_bytes *names;
} pdo_duckdb_appender_desc;

static void pdo_duckdb_appender_bridge_throw(pdd_bridge_error *error, const char *what)
{
	zend_try {
		zend_throw_exception_ex(php_pdo_get_exception(), 0, "%s: %s", what,
			error->data ? error->data : "unable to construct DuckDB value");
	} zend_catch {
		pdd_bridge_error_free(error);
		zend_bailout();
	} zend_end_try();
	pdd_bridge_error_free(error);
}

static void pdo_duckdb_appender_bridge_error(pdd_bridge_error *error)
{
	pdo_duckdb_appender_bridge_throw(error, "Pdo\\Duckdb\\Appender");
}

static void pdo_duckdb_appender_report(duckdb_error_data ed, const char *what, bool warning)
{
	const char *msg = (ed && duckdb_error_data_has_error(ed)) ? duckdb_error_data_message(ed) : NULL;

	zend_try {
		if (warning) {
			php_error_docref(NULL, E_WARNING, "%s: %s", what, msg ? msg : "unknown error");
		} else {
			zend_throw_exception_ex(php_pdo_get_exception(), 0, "%s: %s", what, msg ? msg : "unknown error");
		}
	} zend_catch {
		if (ed) {
			duckdb_destroy_error_data(&ed);
		}
		zend_bailout();
	} zend_end_try();
	if (ed) {
		duckdb_destroy_error_data(&ed);
	}
}

static void pdo_duckdb_appender_throw(pdo_duckdb_db_handle *H, duckdb_appender ap, const char *what)
{
	duckdb_error_data ed;

	pdo_duckdb_instance_lock(H);
	ed = ap ? duckdb_appender_error_data(ap) : NULL;
	pdo_duckdb_instance_unlock(H);
	pdo_duckdb_appender_report(ed, what, false);
}

static bool pdo_duckdb_appender_enter(pdo_duckdb_db_handle *H)
{
	if (pdo_duckdb_native_enter_write(H)) {
		return true;
	}
	zend_throw_exception_ex(php_pdo_get_exception(), PDO_DUCKDB_ERRCODE_SANDBOX,
		"Pdo\\Duckdb\\Appender: %s", pdo_duckdb_sandbox_error(H));
	return false;
}
/* Cache nested metadata once per appender. Scalar leaves borrow col_types[i];
 * field names own bridge byte buffers. */
static void pdo_duckdb_appender_desc_destroy(pdo_duckdb_nested_render_type *t)
{
	idx_t i;
	pdo_duckdb_appender_desc *desc = (pdo_duckdb_appender_desc *)t;

	if (!t) {
		return;
	}
	for (i = 0; i < t->child_count; i++) {
		pdo_duckdb_appender_desc_destroy(t->children[i]);
		if (desc->names) {
			pdd_bridge_bytes_free(&desc->names[i]);
		}
	}
	if (t->children) {
		efree(t->children);
	}
	if (desc->names) {
		efree(desc->names);
	}
	if (t->owns_logical_type && t->logical_type) {
		duckdb_destroy_logical_type(&t->logical_type);
	}
	efree(t);
}

/* Each node is stored in its parent slot before anything inside it is
 * allocated, and child_count is set only once the child arrays exist, so a
 * memory_limit bailout leaves a tree pdo_duckdb_appender_desc_destroy() can
 * free, including the DuckDB-allocated child types and field names. When a
 * deferred memory-limit error is pending, keep the published node owned by
 * its parent but stop building the tree. */
static pdo_duckdb_nested_render_type *pdo_duckdb_appender_desc_node(pdo_duckdb_nested_render_type **slot)
{
	if (PDO_DUCKDB_HAS_OOM()) {
		return NULL;
	}
	*slot = ecalloc(1, sizeof(pdo_duckdb_appender_desc));
	return PDO_DUCKDB_HAS_OOM() ? NULL : *slot;
}

static void pdo_duckdb_appender_desc_child(pdo_duckdb_nested_render_type **slot, duckdb_logical_type parent,
	duckdb_type parent_tid, idx_t i);

static void pdo_duckdb_appender_desc_fill(pdo_duckdb_nested_render_type *t)
{
	idx_t i, n;
	pdo_duckdb_appender_desc *desc = (pdo_duckdb_appender_desc *)t;
	pdd_bridge_error error = {0};

	switch (t->type) {
		case DUCKDB_TYPE_ARRAY:
			t->array_size = duckdb_array_type_array_size(t->logical_type);
			ZEND_FALLTHROUGH;
		case DUCKDB_TYPE_LIST:
			t->children = ecalloc(1, sizeof(*t->children));
			t->child_count = 1;
			pdo_duckdb_appender_desc_child(&t->children[0], t->logical_type, t->type, 0);
			return;
		case DUCKDB_TYPE_STRUCT:
			if (pdd_bridge_type_is_tuple(t->logical_type, &desc->tuple, &error) != PDD_BRIDGE_OK) {
				pdo_duckdb_appender_bridge_error(&error);
				return;
			}
			n = duckdb_struct_type_child_count(t->logical_type);
			t->children = ecalloc(n, sizeof(*t->children));
			if (PDO_DUCKDB_HAS_OOM()) {
				return;
			}
			desc->names = ecalloc(n, sizeof(*desc->names));
			if (PDO_DUCKDB_HAS_OOM()) {
				return;
			}
			t->child_count = n;
			for (i = 0; i < n; i++) {
				if (pdd_bridge_type_field_name(t->logical_type, i, &desc->names[i], &error) != PDD_BRIDGE_OK) {
					pdo_duckdb_appender_bridge_error(&error);
					return;
				}
				pdo_duckdb_appender_desc_child(&t->children[i], t->logical_type, t->type, i);
				if (EG(exception) || PDO_DUCKDB_HAS_OOM()) {
					return;
				}
			}
			return;
		case DUCKDB_TYPE_MAP:
			t->children = ecalloc(2, sizeof(*t->children));
			t->child_count = 2;
			pdo_duckdb_appender_desc_child(&t->children[0], t->logical_type, t->type, 0);
			if (EG(exception) || PDO_DUCKDB_HAS_OOM()) {
				return;
			}
			pdo_duckdb_appender_desc_child(&t->children[1], t->logical_type, t->type, 1);
			return;
		case DUCKDB_TYPE_VARCHAR: {
			/* JSON is the only VARCHAR that counts as structured. */
			zend_string *message = NULL;

			if (pdo_duckdb_value_is_structured(t->logical_type, &desc->json, &message) == FAILURE) {
				zend_throw_exception_ex(php_pdo_get_exception(), 0, "Pdo\\Duckdb\\Appender: %s", ZSTR_VAL(message));
				zend_string_release(message);
			}
			return;
		}
		default:
			return;
	}
}

static void pdo_duckdb_appender_desc_child(pdo_duckdb_nested_render_type **slot, duckdb_logical_type parent,
	duckdb_type parent_tid, idx_t i)
{
	pdo_duckdb_nested_render_type *t = pdo_duckdb_appender_desc_node(slot);
	if (!t) {
		return;
	}

	switch (parent_tid) {
		case DUCKDB_TYPE_LIST:
			t->logical_type = duckdb_list_type_child_type(parent);
			break;
		case DUCKDB_TYPE_ARRAY:
			t->logical_type = duckdb_array_type_child_type(parent);
			break;
		case DUCKDB_TYPE_MAP:
			t->logical_type = i == 0 ? duckdb_map_type_key_type(parent) : duckdb_map_type_value_type(parent);
			break;
		default:
			t->logical_type = duckdb_struct_type_child_type(parent, i);
			break;
	}
	t->owns_logical_type = true;
	t->type = duckdb_get_type_id(t->logical_type);
	pdo_duckdb_appender_desc_fill(t);
}

/* CAST probes must match the exact target type, including DECIMAL width/scale.
 * pdo_duckdb_appender_plan_checks() picks the checks for a column without one. */
static bool pdo_duckdb_appender_probe_sql(duckdb_type tid, duckdb_logical_type lt, char **out_sql)
{
	const char *kw = NULL;

	*out_sql = NULL;
	switch (tid) {
		case DUCKDB_TYPE_BOOLEAN: kw = "BOOLEAN"; break;
		case DUCKDB_TYPE_TINYINT: kw = "TINYINT"; break;
		case DUCKDB_TYPE_SMALLINT: kw = "SMALLINT"; break;
		case DUCKDB_TYPE_INTEGER: kw = "INTEGER"; break;
		case DUCKDB_TYPE_BIGINT: kw = "BIGINT"; break;
		case DUCKDB_TYPE_UTINYINT: kw = "UTINYINT"; break;
		case DUCKDB_TYPE_USMALLINT: kw = "USMALLINT"; break;
		case DUCKDB_TYPE_UINTEGER: kw = "UINTEGER"; break;
		case DUCKDB_TYPE_UBIGINT: kw = "UBIGINT"; break;
		case DUCKDB_TYPE_HUGEINT: kw = "HUGEINT"; break;
		case DUCKDB_TYPE_UHUGEINT: kw = "UHUGEINT"; break;
		case DUCKDB_TYPE_FLOAT: kw = "FLOAT"; break;
		case DUCKDB_TYPE_DOUBLE: kw = "DOUBLE"; break;
		case DUCKDB_TYPE_DECIMAL:
			spprintf(out_sql, 0, "SELECT CAST(? AS DECIMAL(%u,%u))",
				(unsigned)duckdb_decimal_width(lt), (unsigned)duckdb_decimal_scale(lt));
			return true;
		case DUCKDB_TYPE_DATE: kw = "DATE"; break;
		case DUCKDB_TYPE_TIME: kw = "TIME"; break;
		case DUCKDB_TYPE_TIME_NS: kw = "TIME_NS"; break;
		case DUCKDB_TYPE_TIME_TZ: kw = "TIMETZ"; break;
		case DUCKDB_TYPE_TIMESTAMP: kw = "TIMESTAMP"; break;
		case DUCKDB_TYPE_TIMESTAMP_S: kw = "TIMESTAMP_S"; break;
		case DUCKDB_TYPE_TIMESTAMP_MS: kw = "TIMESTAMP_MS"; break;
		case DUCKDB_TYPE_TIMESTAMP_NS: kw = "TIMESTAMP_NS"; break;
		case DUCKDB_TYPE_TIMESTAMP_TZ: kw = "TIMESTAMPTZ"; break;
#ifdef HAVE_DUCKDB_V2
		case DUCKDB_TYPE_TIMESTAMP_TZ_NS: kw = "TIMESTAMPTZ_NS"; break;
#endif
		case DUCKDB_TYPE_INTERVAL: kw = "INTERVAL"; break;
		case DUCKDB_TYPE_UUID: kw = "UUID"; break;
		case DUCKDB_TYPE_BIT: kw = "BIT"; break;
		default: return false;
	}
	spprintf(out_sql, 0, "SELECT CAST(? AS %s)", kw);
	return true;
}

/* DuckDB supports DECIMAL precision 1..38 and scale 0..precision.
 * Keep the cache local to construction: native ownership stays in col_flags. */
#define PDO_DUCKDB_PROBE_DECIMAL_DIM 39
#ifdef HAVE_DUCKDB_V2
#define PDO_DUCKDB_PROBE_TYPE_COUNT (DUCKDB_TYPE_TIMESTAMP_TZ_NS + 1)
#else
#define PDO_DUCKDB_PROBE_TYPE_COUNT (DUCKDB_TYPE_TIME_NS + 1)
#endif
typedef struct {
	duckdb_prepared_statement scalar[PDO_DUCKDB_PROBE_TYPE_COUNT];
	duckdb_prepared_statement decimal[PDO_DUCKDB_PROBE_DECIMAL_DIM][PDO_DUCKDB_PROBE_DECIMAL_DIM];
} pdo_duckdb_appender_probe_cache;

static duckdb_prepared_statement pdo_duckdb_appender_prepare_probe(pdo_duckdb_appender *a, idx_t c,
	pdo_duckdb_appender_probe_cache *cache)
{
	pdo_duckdb_db_handle *H = a->H;
	duckdb_type tid = a->col_type_ids[c];
	duckdb_logical_type lt = a->col_types[c];
	duckdb_prepared_statement probe = NULL, *slot = NULL;
	char *sql = NULL;

	/* Identical CAST SQL uses the same prepared statement within this
	 * appender. Every execution binds its sole parameter anew under the
	 * connection lock. DECIMAL requires matching width AND scale.
	 * An unsuccessful preparation leaves its slot empty for the next retry. */
	if (tid == DUCKDB_TYPE_DECIMAL) {
		uint8_t width = duckdb_decimal_width(lt), scale = duckdb_decimal_scale(lt);
		if (width < PDO_DUCKDB_PROBE_DECIMAL_DIM && scale < PDO_DUCKDB_PROBE_DECIMAL_DIM) {
			slot = &cache->decimal[width][scale];
		}
	} else if ((unsigned)tid < PDO_DUCKDB_PROBE_TYPE_COUNT) {
		slot = &cache->scalar[tid];
	}
	if (slot && *slot) {
		return *slot;
	}
	if (!pdo_duckdb_appender_probe_sql(tid, lt, &sql)) {
		return NULL;
	}
	if (!pdo_duckdb_appender_enter(H)) {
		efree(sql);
		return NULL;
	}
	if (duckdb_prepare(H->conn, sql, &probe) != DuckDBSuccess) {
		/* Without a probe, the column's scalars are cast before the append. */
		if (probe) {
			duckdb_destroy_prepare(&probe);
		}
		pdo_duckdb_instance_unlock(H);
		efree(sql);
		return NULL;
	}
	a->col_flags[c] |= PDO_DUCKDB_APPENDER_COL_PROBE_OWNER;
	if (slot) {
		*slot = probe;
	}
	pdo_duckdb_instance_unlock(H);
	efree(sql);
	return probe;
}

/* The instant a TIMESTAMPTZ or TIMESTAMPTZ_NS probe cast to, or NULL. */
static duckdb_value pdo_duckdb_appender_probe_instant(duckdb_result *res)
{
	duckdb_value value = NULL;
	duckdb_type tid = duckdb_column_type(res, 0);
	duckdb_data_chunk chunk = duckdb_fetch_chunk(*res);
	void *data;

	if (!chunk) {
		return NULL;
	}
	data = duckdb_vector_get_data(duckdb_data_chunk_get_vector(chunk, 0));
	if (tid == DUCKDB_TYPE_TIMESTAMP_TZ) {
		value = duckdb_create_timestamp_tz(*(duckdb_timestamp *)data);
	}
#ifdef HAVE_DUCKDB_V2
	if (tid == DUCKDB_TYPE_TIMESTAMP_TZ_NS) {
		value = duckdb_create_timestamp_tz_ns(*(duckdb_timestamp_ns *)data);
	}
#endif
	duckdb_destroy_data_chunk(&chunk);
	return value;
}

/* On failure stores an emalloc'd detail in *errp. */
static bool pdo_duckdb_appender_probe_value(pdo_duckdb_db_handle *H,
	duckdb_prepared_statement probe, zval *v, duckdb_value *instant, char **errp)
{
	duckdb_result res = {0};
	duckdb_state bst;

	*errp = NULL;
	if (!pdo_duckdb_appender_enter(H)) {
		return false;
	}
	switch (Z_TYPE_P(v)) {
		case IS_TRUE:
		case IS_FALSE:
			bst = duckdb_bind_boolean(probe, 1, Z_TYPE_P(v) == IS_TRUE);
			break;
		case IS_LONG:
			bst = duckdb_bind_int64(probe, 1, (int64_t)Z_LVAL_P(v));
			break;
		case IS_DOUBLE:
			bst = duckdb_bind_double(probe, 1, Z_DVAL_P(v));
			break;
		default:
			bst = duckdb_bind_varchar_length(probe, 1, Z_STRVAL_P(v), (idx_t)Z_STRLEN_P(v));
			break;
	}
	if (bst != DuckDBSuccess) {
		pdo_duckdb_instance_unlock(H);
		*errp = estrdup("unable to bind the cast probe");
		return false;
	}
	if (duckdb_execute_prepared(probe, &res) != DuckDBSuccess) {
		const char *e = duckdb_result_error(&res);
		zend_try {
			*errp = estrdup(e ? e : "cast failed");
		} zend_catch {
			duckdb_destroy_result(&res);
			pdo_duckdb_instance_unlock(H);
			zend_bailout();
		} zend_end_try();
		duckdb_destroy_result(&res);
		pdo_duckdb_instance_unlock(H);
		return false;
	}
	if (instant) {
		*instant = pdo_duckdb_appender_probe_instant(&res);
	}
	duckdb_destroy_result(&res);
	pdo_duckdb_instance_unlock(H);
	return true;
}

static zend_object *pdo_duckdb_appender_new(zend_class_entry *ce)
{
	pdo_duckdb_appender *a = zend_object_alloc(sizeof(pdo_duckdb_appender), ce);

	a->appender = NULL;
	a->closed = false;
	a->ncols = 0;
	a->col_types = NULL;
	a->col_type_ids = NULL;
	a->col_flags = NULL;
	a->col_desc = NULL;
	a->col_probes = NULL;
	a->col_num_bounds = NULL;
	a->col_checks = NULL;
	a->pdo = NULL;
	a->H = NULL;
	a->prev_live = NULL;
	a->next_live = NULL;
	zend_object_std_init(&a->std, ce);
	object_properties_init(&a->std, ce);
	a->std.handlers = &pdo_duckdb_appender_handlers;

	return &a->std;
}

static void pdo_duckdb_appender_link(pdo_duckdb_appender *a, pdo_duckdb_db_handle *H)
{
	a->H = H;
	a->prev_live = NULL;
	a->next_live = H->appenders;
	if (H->appenders) {
		H->appenders->prev_live = a;
	}
	H->appenders = a;
}

static void pdo_duckdb_appender_unlink(pdo_duckdb_appender *a)
{
	if (!a->H) {
		return;
	}
	if (a->prev_live) {
		a->prev_live->next_live = a->next_live;
	} else {
		a->H->appenders = a->next_live;
	}
	if (a->next_live) {
		a->next_live->prev_live = a->prev_live;
	}
	a->prev_live = NULL;
	a->next_live = NULL;
	a->H = NULL;
}

/* Closes (flushing buffered rows) and destroys the native appender and its
 * cast probes while the connection is still open. Runs from free_obj, or
 * from the driver's closer when GC or request shutdown frees the PDO object
 * first; whichever runs first unlinks the appender, and an unlinked appender
 * has no native state left. */
static void pdo_duckdb_appender_release_native(pdo_duckdb_appender *a)
{
	pdo_duckdb_db_handle *H = a->H;
	duckdb_error_data close_error = NULL;
	bool close_failed = false;
	bool destroy_failed = false;
	bool allowed = false;

	if (!H) {
		return;
	}
	if (a->appender && !a->closed) {
		allowed = pdo_duckdb_native_enter_write(H);
	}
	if (!allowed) {
		pdo_duckdb_instance_lock(H);
	}
	pdo_duckdb_appender_unlink(a);
	if (a->appender) {
		duckdb_appender ap = a->appender;
		bool was_closed = a->closed;
		duckdb_state close_state = DuckDBSuccess;

		a->appender = NULL;
		a->closed = true;
		if (!was_closed && allowed) {
			close_state = duckdb_appender_close(ap);
			if (close_state != DuckDBSuccess) {
				close_failed = true;
				close_error = duckdb_appender_error_data(ap);
			}
		}
		/* Destroy closes again, so failed or sandbox-denied writes must be
		 * discarded first. */
		(void)duckdb_appender_clear(ap);
		if (duckdb_appender_destroy(&ap) != DuckDBSuccess && !was_closed && close_state == DuckDBSuccess) {
			destroy_failed = true;
		}
	}
	if (a->col_probes) {
		idx_t c;
		for (c = 0; c < a->ncols; c++) {
			if (a->col_flags[c] & PDO_DUCKDB_APPENDER_COL_PROBE_OWNER) {
				duckdb_destroy_prepare(&a->col_probes[c]);
			}
		}
	}
	pdo_duckdb_instance_unlock(H);
	if (a->col_probes) {
		efree(a->col_probes);
		a->col_probes = NULL;
	}
	if (close_failed) {
		pdo_duckdb_appender_report(close_error,
			"Pdo\\Duckdb\\Appender close during destruction failed", true);
	}
	if (destroy_failed) {
		php_error_docref(NULL, E_WARNING,
			"Pdo\\Duckdb\\Appender destroy during destruction failed");
	}
}

void pdo_duckdb_appenders_release(pdo_duckdb_db_handle *H)
{
	while (H->appenders) {
		pdo_duckdb_appender_release_native(H->appenders);
	}
}

/* PDO's free_obj rolls back an open transaction before the closer runs. Rows
 * still buffered in that PDO object's appenders belong to the abandoned
 * transaction, so they are discarded rather than flushed afterwards in
 * autocommit. An appender freed before its PDO object flushed into the
 * transaction instead, and the rollback discards those rows the same way. */
void pdo_duckdb_appenders_discard_for_rollback(pdo_duckdb_db_handle *H)
{
	pdo_duckdb_appender *a;

	pdo_duckdb_instance_lock(H);
	for (a = H->appenders; a; a = a->next_live) {
		/* A linked appender holds a reference to a->pdo, and neither GC nor
		 * the shutdown sweep releases object memory before every free_obj
		 * has run, so the flags read is safe. */
		if (a->appender && !a->closed && a->pdo && (OBJ_FLAGS(a->pdo) & IS_OBJ_FREE_CALLED)) {
			(void)duckdb_appender_clear(a->appender);
		}
	}
	pdo_duckdb_instance_unlock(H);
}

static void pdo_duckdb_appender_free(zend_object *obj)
{
	pdo_duckdb_appender *a = pdo_duckdb_appender_from_obj(obj);

	/* Never reach the PDO object's inner handle here: GC and request shutdown
	 * may already have freed it. A still-linked a->H is live, because the
	 * driver's closer unlinks every appender before freeing H. */
	pdo_duckdb_appender_release_native(a);
	/* Descriptors borrow col_types[i], so destroy them first. */
	if (a->col_desc) {
		idx_t c;
		for (c = 0; c < a->ncols; c++) {
			pdo_duckdb_appender_desc_destroy(a->col_desc[c]);
		}
		efree(a->col_desc);
		a->col_desc = NULL;
	}
	if (a->col_types) {
		idx_t c;
		for (c = 0; c < a->ncols; c++) {
			if (a->col_types[c]) {
				duckdb_destroy_logical_type(&a->col_types[c]);
			}
		}
		efree(a->col_types);
		a->col_types = NULL;
	}
	if (a->col_type_ids) {
		efree(a->col_type_ids);
		a->col_type_ids = NULL;
	}
	if (a->col_flags) {
		efree(a->col_flags);
		a->col_flags = NULL;
	}
	if (a->col_num_bounds) {
		efree(a->col_num_bounds);
		a->col_num_bounds = NULL;
	}
	if (a->col_checks) {
		efree(a->col_checks);
		a->col_checks = NULL;
	}
	if (a->pdo) {
		OBJ_RELEASE(a->pdo);
		a->pdo = NULL;
	}
	zend_object_std_dtor(obj);
}

/* The appender holds a reference to the PDO object (it owns the connection);
 * expose it so a cycle through that object stays collectable. */
static HashTable *pdo_duckdb_appender_get_gc(zend_object *obj, zval **table, int *n)
{
	pdo_duckdb_appender *a = pdo_duckdb_appender_from_obj(obj);

	if (a->pdo) {
		zend_get_gc_buffer *buf = zend_get_gc_buffer_create();
		zend_get_gc_buffer_add_obj(buf, a->pdo);
		zend_get_gc_buffer_use(buf, table, n);
	} else {
		*table = NULL;
		*n = 0;
	}
	return zend_std_get_properties(obj);
}

zend_result pdo_duckdb_appender_minit(void)
{
	pdo_duckdb_appender_ce = register_class_Pdo_Duckdb_Appender();
	pdo_duckdb_appender_ce->create_object = pdo_duckdb_appender_new;

	memcpy(&pdo_duckdb_appender_handlers, zend_get_std_object_handlers(), sizeof(zend_object_handlers));
	pdo_duckdb_appender_handlers.offset = offsetof(pdo_duckdb_appender, std);
	pdo_duckdb_appender_handlers.free_obj = pdo_duckdb_appender_free;
	pdo_duckdb_appender_handlers.clone_obj = NULL;
	pdo_duckdb_appender_handlers.get_gc = pdo_duckdb_appender_get_gc;

#if PHP_VERSION_ID >= 80400
	pdo_duckdb_ce = register_class_Pdo_Duckdb(php_pdo_get_dbh_ce());
	pdo_duckdb_ce->create_object = pdo_dbh_new;
	return php_pdo_register_driver_specific_ce(&pdo_duckdb_driver, pdo_duckdb_ce);
#else
	/* 8.1-8.3 use get_driver_methods instead of the generated subclass. */
	(void) register_class_Pdo_Duckdb;
	(void) pdo_duckdb_ce;
	return SUCCESS;
#endif
}

const zend_function_entry *pdo_duckdb_get_driver_methods(pdo_dbh_t *dbh, int kind)
{
	/* Base-PDO instances (`new PDO('duckdb:')`) always get the methods, for BC
	 * and for 8.1-8.3, as in pdo_sqlite. */
	switch (kind) {
		case PDO_DBH_DRIVER_METHOD_KIND_DBH:
			return class_PdoDuckDb_Ext_methods;
		default:
			return NULL;
	}
}

/* Bounds sit strictly inside DuckDB's cast limits, so a value within them
 * cannot fail the cast whichever way DuckDB rounds it. Values outside, and
 * NaN, fall back to the exact CAST probe. */
static bool pdo_duckdb_appender_num_bounds(duckdb_type tid, duckdb_logical_type lt, double *b)
{
	switch (tid) {
		case DUCKDB_TYPE_TINYINT:   b[0] = -127.0; b[1] = 126.0; return true;
		case DUCKDB_TYPE_SMALLINT:  b[0] = -32767.0; b[1] = 32766.0; return true;
		case DUCKDB_TYPE_INTEGER:   b[0] = -2147483647.0; b[1] = 2147483646.0; return true;
		case DUCKDB_TYPE_BIGINT:    b[0] = -9.2e18; b[1] = 9.2e18; return true;
		case DUCKDB_TYPE_HUGEINT:   b[0] = -1.7e38; b[1] = 1.7e38; return true;
		case DUCKDB_TYPE_UTINYINT:  b[0] = 0.0; b[1] = 254.0; return true;
		case DUCKDB_TYPE_USMALLINT: b[0] = 0.0; b[1] = 65534.0; return true;
		case DUCKDB_TYPE_UINTEGER:  b[0] = 0.0; b[1] = 4294967294.0; return true;
		case DUCKDB_TYPE_UBIGINT:   b[0] = 0.0; b[1] = 1.8e19; return true;
		case DUCKDB_TYPE_UHUGEINT:  b[0] = 0.0; b[1] = 3.4e38; return true;
		case DUCKDB_TYPE_DECIMAL: {
			/* Keep at least one unit of the last digit, and a relative margin
			 * far above double rounding error, below 10^width. */
			double limit = pow(10.0, (double)duckdb_decimal_width(lt));
			double margin = limit * 1e-6 > 1.0 ? limit * 1e-6 : 1.0;
			b[1] = (limit - margin) / pow(10.0, (double)duckdb_decimal_scale(lt));
			b[0] = -b[1];
			return true;
		}
		default:
			return false;
	}
}

static bool pdo_duckdb_appender_digits(const char *s, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (s[i] < '0' || s[i] > '9') {
			return false;
		}
	}
	return true;
}

static unsigned int pdo_duckdb_appender_two(const char *s)
{
	return (unsigned int)(s[0] - '0') * 10 + (unsigned int)(s[1] - '0');
}

/* YYYY-MM-DD naming a real day; DuckDB reads year 0000 as 1 BC, a leap year. */
static bool pdo_duckdb_appender_plain_date(const char *s)
{
	static const unsigned char mdays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	unsigned int year, month, day;

	if (s[4] != '-' || s[7] != '-' || !pdo_duckdb_appender_digits(s, 4)
		|| !pdo_duckdb_appender_digits(s + 5, 2) || !pdo_duckdb_appender_digits(s + 8, 2)) {
		return false;
	}
	year = pdo_duckdb_appender_two(s) * 100 + pdo_duckdb_appender_two(s + 2);
	month = pdo_duckdb_appender_two(s + 5);
	day = pdo_duckdb_appender_two(s + 8);
	if (month < 1 || month > 12 || day < 1 || day > mdays[month - 1]) {
		return false;
	}
	return month != 2 || day < 29 || (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

/* Decimal digits that always fit the integer type, or 0 for other types. */
static size_t pdo_duckdb_appender_int_digits(duckdb_type tid, bool *is_signed)
{
	*is_signed = true;
	switch (tid) {
		case DUCKDB_TYPE_TINYINT:   return 2;
		case DUCKDB_TYPE_SMALLINT:  return 4;
		case DUCKDB_TYPE_INTEGER:   return 9;
		case DUCKDB_TYPE_BIGINT:    return 18;
		case DUCKDB_TYPE_HUGEINT:   return 38;
		default: break;
	}
	*is_signed = false;
	switch (tid) {
		case DUCKDB_TYPE_UTINYINT:  return 2;
		case DUCKDB_TYPE_USMALLINT: return 4;
		case DUCKDB_TYPE_UINTEGER:  return 9;
		case DUCKDB_TYPE_UBIGINT:   return 19;
		case DUCKDB_TYPE_UHUGEINT:  return 38;
		default: return 0;
	}
}

static bool pdo_duckdb_appender_has_plain_strings(duckdb_type tid)
{
	bool is_signed;

	return tid == DUCKDB_TYPE_DATE || tid == DUCKDB_TYPE_TIMESTAMP
		|| tid == DUCKDB_TYPE_DECIMAL || tid == DUCKDB_TYPE_DOUBLE || tid == DUCKDB_TYPE_FLOAT
		|| pdo_duckdb_appender_int_digits(tid, &is_signed) > 0;
}

/* -digits[.digits] with at most max_int integer and max_frac fraction digits. */
static bool pdo_duckdb_appender_plain_number(const char *s, size_t len, size_t max_int, size_t max_frac)
{
	const char *dot;
	size_t int_len;

	if (len > 0 && s[0] == '-') {
		s++;
		len--;
	}
	dot = memchr(s, '.', len);
	int_len = dot ? (size_t)(dot - s) : len;
	if (int_len < 1 || int_len > max_int || !pdo_duckdb_appender_digits(s, int_len)) {
		return false;
	}
	if (!dot) {
		return true;
	}
	len -= int_len + 1;
	return len >= 1 && len <= max_frac && pdo_duckdb_appender_digits(dot + 1, len);
}

/* Strings that the CAST probe always accepts: decimal integers with at most
 * the digits in pdo_duckdb_appender_int_digits(), YYYY-MM-DD dates, and
 * YYYY-MM-DD HH:MM:SS timestamps, optionally followed by a point and fraction
 * digits. DECIMAL(w,s) takes plain numbers with at most w-s integer and s
 * fraction digits, so nothing rounds; DOUBLE and FLOAT take at most 38 integer
 * digits, below FLOAT's 3.4e38. Any other string is cast first. */
static bool pdo_duckdb_appender_plain_string(duckdb_type tid, duckdb_logical_type lt,
	const char *s, size_t len)
{
	bool is_signed;
	size_t max_digits;

	if (tid == DUCKDB_TYPE_DECIMAL) {
		size_t width = duckdb_decimal_width(lt), scale = duckdb_decimal_scale(lt);

		return pdo_duckdb_appender_plain_number(s, len, width - scale, scale);
	}
	if (tid == DUCKDB_TYPE_DOUBLE || tid == DUCKDB_TYPE_FLOAT) {
		return pdo_duckdb_appender_plain_number(s, len, 38, SIZE_MAX);
	}

	if (tid == DUCKDB_TYPE_DATE) {
		return len == 10 && pdo_duckdb_appender_plain_date(s);
	}
	if (tid == DUCKDB_TYPE_TIMESTAMP) {
		if (len < 19 || !pdo_duckdb_appender_plain_date(s) || s[10] != ' '
			|| s[13] != ':' || s[16] != ':' || !pdo_duckdb_appender_digits(s + 11, 2)
			|| !pdo_duckdb_appender_digits(s + 14, 2) || !pdo_duckdb_appender_digits(s + 17, 2)
			|| pdo_duckdb_appender_two(s + 11) > 23 || pdo_duckdb_appender_two(s + 14) > 59
			|| pdo_duckdb_appender_two(s + 17) > 59) {
			return false;
		}
		return len == 19 || (s[19] == '.' && pdo_duckdb_appender_digits(s + 20, len - 20));
	}
	max_digits = pdo_duckdb_appender_int_digits(tid, &is_signed);
	if (is_signed && len > 0 && s[0] == '-') {
		s++;
		len--;
	}
	return len >= 1 && len <= max_digits && pdo_duckdb_appender_digits(s, len);
}

/* At the edges of their ranges, DuckDB 1.5 casts some strings to TIMESTAMP_S,
 * TIMESTAMP_MS and TIMESTAMP_NS values that it can't read back. The CAST probe
 * rejects those, so these types keep it there. */
static bool pdo_duckdb_appender_casts_strings(duckdb_type tid)
{
#ifdef HAVE_DUCKDB_V2
	(void)tid;
	return true;
#else
	return tid != DUCKDB_TYPE_TIMESTAMP_S && tid != DUCKDB_TYPE_TIMESTAMP_MS
		&& tid != DUCKDB_TYPE_TIMESTAMP_NS;
#endif
}

/* Casts through a one-element list, as nested columns do, so a bad string
 * returns NULL instead of invalidating the appender. DuckDB's value functions
 * pass a NULL value through. The cast also applies a TIMESTAMPTZ offset and
 * reads an INTERVAL, which DuckDB's string append does not. */
static duckdb_value pdo_duckdb_appender_cast_string(duckdb_logical_type lt, const zend_string *s)
{
	duckdb_value text = duckdb_create_varchar_length(ZSTR_VAL(s), (idx_t)ZSTR_LEN(s));
	duckdb_value list = duckdb_create_list_value(lt, &text, 1);
	duckdb_value value = duckdb_get_list_child(list, 0);

	duckdb_destroy_value(&list);
	duckdb_destroy_value(&text);
	return value;
}

/* A failed native append invalidates the appender and discards every row it
 * has buffered, so each scalar DuckDB might refuse to cast is checked first.
 * Planned once per column to keep appendRow() to a table lookup. */
static void pdo_duckdb_appender_plan_checks(pdo_duckdb_appender *a, idx_t c)
{
	unsigned char *chk = &a->col_checks[c * PDO_DUCKDB_CHK_KINDS];
	duckdb_type tid = a->col_type_ids[c];
	bool bounded = pdo_duckdb_appender_num_bounds(tid, a->col_types[c],
		&a->col_num_bounds[c * 2]);
	unsigned char *b = &chk[0], *l = &chk[IS_LONG - IS_FALSE];
	unsigned char *d = &chk[IS_DOUBLE - IS_FALSE], *s = &chk[IS_STRING - IS_FALSE];

	if (a->col_flags[c] & PDO_DUCKDB_APPENDER_COL_NESTED) {
		memset(chk, PDO_DUCKDB_CHK_NESTED, PDO_DUCKDB_CHK_KINDS);
		return;
	}
	if (a->col_flags[c] & PDO_DUCKDB_APPENDER_COL_BLOB) {
		memset(chk, PDO_DUCKDB_CHK_NOT_STRING, PDO_DUCKDB_CHK_KINDS);
		*s = PDO_DUCKDB_CHK_NONE;
		return;
	}
	if (tid == DUCKDB_TYPE_VARCHAR) {
		/* Every scalar casts to VARCHAR, but a flush refuses invalid UTF-8. */
		memset(chk, PDO_DUCKDB_CHK_NONE, PDO_DUCKDB_CHK_KINDS);
		*s = ((pdo_duckdb_appender_desc *)a->col_desc[c])->json ? PDO_DUCKDB_CHK_JSON : PDO_DUCKDB_CHK_UTF8;
		return;
	}
	if (!a->col_probes[c]) {
		memset(chk, PDO_DUCKDB_CHK_CAST, PDO_DUCKDB_CHK_KINDS);
		return;
	}
	*s = pdo_duckdb_appender_has_plain_strings(tid) ? PDO_DUCKDB_CHK_STR_PLAIN
		: pdo_duckdb_appender_casts_strings(tid) ? PDO_DUCKDB_CHK_STR_CAST : PDO_DUCKDB_CHK_PROBE;
	switch (tid) {
		/* Non-string scalars always cast to these targets. */
		case DUCKDB_TYPE_BOOLEAN:
		case DUCKDB_TYPE_BIT:
		case DUCKDB_TYPE_DOUBLE:
			*b = *l = *d = PDO_DUCKDB_CHK_NONE;
			break;
		case DUCKDB_TYPE_FLOAT:
			*b = *l = PDO_DUCKDB_CHK_NONE;
			*d = PDO_DUCKDB_CHK_FLOAT;
			break;
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_HUGEINT:
			*l = PDO_DUCKDB_CHK_NONE;
			*b = *d = bounded ? PDO_DUCKDB_CHK_BOUNDS : PDO_DUCKDB_CHK_PROBE;
			break;
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER:
		case DUCKDB_TYPE_UBIGINT:
		case DUCKDB_TYPE_UHUGEINT:
			*l = PDO_DUCKDB_CHK_INT_RANGE;
			*b = *d = bounded ? PDO_DUCKDB_CHK_BOUNDS : PDO_DUCKDB_CHK_PROBE;
			break;
		default:
			*b = *l = *d = bounded ? PDO_DUCKDB_CHK_BOUNDS : PDO_DUCKDB_CHK_PROBE;
			break;
	}
	chk[IS_TRUE - IS_FALSE] = *b;
}

/* {{{ duckdbAppender(string $table, string|array|null $schema = null, ?array $columns = null): Pdo\Duckdb\Appender */
static void pdo_duckdb_appender_create_impl(INTERNAL_FUNCTION_PARAMETERS)
{
	zend_string *table;
	zend_string *schema = NULL;
	HashTable *schema_path = NULL;
	HashTable *columns = NULL;
	pdd_bridge_bytes *segments = NULL;
	pdd_bridge_error bridge_error = {0};
	size_t schema_count = 0;
	pdo_dbh_t *dbh;
	pdo_duckdb_db_handle *H;
	duckdb_appender ap = NULL;
	duckdb_state create_state;
	pdo_duckdb_appender *a;

	ZEND_PARSE_PARAMETERS_START(1, 3)
		Z_PARAM_STR(table)
		Z_PARAM_OPTIONAL
		Z_PARAM_ARRAY_HT_OR_STR_OR_NULL(schema_path, schema)
		Z_PARAM_ARRAY_HT_OR_NULL(columns)
	ZEND_PARSE_PARAMETERS_END();

	dbh = Z_PDO_DBH_P(ZEND_THIS);
	PDO_CONSTRUCT_CHECK;
	H = (pdo_duckdb_db_handle *)dbh->driver_data;

	if (!pdo_duckdb_enforce_sandbox(H)) {
		zend_throw_exception_ex(php_pdo_get_exception(), PDO_DUCKDB_ERRCODE_SANDBOX,
			"PDO::duckdbAppender(): %s", pdo_duckdb_sandbox_error(H));
		RETURN_THROWS();
	}

	/* duckdb_appender_create() would truncate "safe\0bad" to "safe". */
	if (zend_str_has_nul_byte(table) || (schema && zend_str_has_nul_byte(schema))) {
		zend_value_error("Pdo\\Duckdb\\Appender table and schema names must not contain a NUL byte");
		RETURN_THROWS();
	}
	if (schema_path) {
		zval *segment;
		schema_count = zend_hash_num_elements(schema_path);
		if (!schema_count || !zend_array_is_list(schema_path)) {
			zend_value_error("Pdo\\Duckdb\\Appender schema path must be a nonempty list of identifier segments");
			RETURN_THROWS();
		}
		ZEND_HASH_FOREACH_VAL(schema_path, segment) {
			ZVAL_DEREF(segment);
			if (Z_TYPE_P(segment) != IS_STRING) {
				zend_type_error("Pdo\\Duckdb\\Appender schema path segments must be strings");
				RETURN_THROWS();
			}
			if (!Z_STRLEN_P(segment) || zend_str_has_nul_byte(Z_STR_P(segment))) {
				zend_value_error("Pdo\\Duckdb\\Appender schema path segments must be nonempty and must not contain a NUL byte");
				RETURN_THROWS();
			}
			if (schema_count == 1) {
				schema = Z_STR_P(segment);
			}
		} ZEND_HASH_FOREACH_END();
	}

	if (columns) {
		zval *col;

		if (zend_hash_num_elements(columns) == 0) {
			zend_value_error("Pdo\\Duckdb\\Appender column list must not be empty");
			RETURN_THROWS();
		}
		ZEND_HASH_FOREACH_VAL(columns, col) {
			ZVAL_DEREF(col);
			if (Z_TYPE_P(col) != IS_STRING) {
				zend_type_error("Pdo\\Duckdb\\Appender column names must be strings");
				RETURN_THROWS();
			}
			if (zend_str_has_nul_byte(Z_STR_P(col))) {
				zend_value_error("Pdo\\Duckdb\\Appender column names must not contain a NUL byte");
				RETURN_THROWS();
			}
		} ZEND_HASH_FOREACH_END();
	}

	/* The object comes first so a memory_limit bailout cannot strand a native
	 * appender: from here on free_obj owns everything stored in it. */
	object_init_ex(return_value, pdo_duckdb_appender_ce);
	a = pdo_duckdb_appender_from_obj(Z_OBJ_P(return_value));
	a->pdo = Z_OBJ_P(ZEND_THIS);
	GC_ADDREF(a->pdo);
	if (schema_count > 1) {
		zval *segment;
		size_t i = 0;
		segments = ecalloc(schema_count, sizeof(*segments));
		ZEND_HASH_FOREACH_VAL(schema_path, segment) {
			ZVAL_DEREF(segment);
			segments[i].data = Z_STRVAL_P(segment);
			segments[i++].length = Z_STRLEN_P(segment);
		} ZEND_HASH_FOREACH_END();
	}

	if (!pdo_duckdb_appender_enter(H)) {
		if (segments) efree(segments);
		zval_ptr_dtor(return_value);
		ZVAL_NULL(return_value);
		RETURN_THROWS();
	}
	if (segments) {
		pdd_bridge_bytes table_name = {ZSTR_VAL(table), ZSTR_LEN(table)};
		create_state = pdd_bridge_appender_create(H->conn, segments, schema_count, table_name, &ap, &bridge_error)
			== PDD_BRIDGE_OK ? DuckDBSuccess : DuckDBError;
		efree(segments);
	} else {
		create_state = duckdb_appender_create(H->conn, schema ? ZSTR_VAL(schema) : NULL, ZSTR_VAL(table), &ap);
	}
	if (create_state != DuckDBSuccess) {
		duckdb_error_data ed = ap ? duckdb_appender_error_data(ap) : NULL;

		if (ap) {
			duckdb_appender_destroy(&ap);
		}
		pdo_duckdb_instance_unlock(H);
		if (bridge_error.data) {
			if (ed) duckdb_destroy_error_data(&ed);
			pdo_duckdb_appender_bridge_error(&bridge_error);
		} else {
			pdo_duckdb_appender_report(ed, "Unable to create DuckDB appender", false);
		}
		zval_ptr_dtor(return_value);
		ZVAL_NULL(return_value);
		RETURN_THROWS();
	}
	a->appender = ap;
	a->closed = false;
	pdo_duckdb_appender_link(a, H);

	if (columns) {
		zval *col;

		ZEND_HASH_FOREACH_VAL(columns, col) {
			ZVAL_DEREF(col);
			if (duckdb_appender_add_column(ap, Z_STRVAL_P(col)) != DuckDBSuccess) {
				/* Nothing was appended; skip the destruction-time close. */
				a->closed = true;
				pdo_duckdb_instance_unlock(H);
				pdo_duckdb_appender_throw(H, ap, "Unable to add appender column");
				zval_ptr_dtor(return_value);
				ZVAL_NULL(return_value);
				RETURN_THROWS();
			}
		} ZEND_HASH_FOREACH_END();
	}

	/* Cached so appendRow() doesn't allocate a logical type per cell. Zeroed:
	 * free_obj walks ncols entries, and a memory_limit bailout in the
	 * allocations below fires before the fill loop. */
	a->ncols = duckdb_appender_column_count(ap);
	pdo_duckdb_instance_unlock(H);
	if (a->ncols) {
		idx_t c;
		a->col_types = ecalloc(a->ncols, sizeof(duckdb_logical_type));
		a->col_type_ids = emalloc(sizeof(duckdb_type) * a->ncols);
		a->col_flags = ecalloc(a->ncols, sizeof(unsigned char));
		a->col_num_bounds = ecalloc(a->ncols * 2, sizeof(double));
		for (c = 0; c < a->ncols; c++) {
			duckdb_type tid;

			pdo_duckdb_instance_lock(H);
			a->col_types[c] = duckdb_appender_column_type(ap, c);
			pdo_duckdb_instance_unlock(H);
			tid = duckdb_get_type_id(a->col_types[c]);
			a->col_type_ids[c] = tid;
			if (tid == DUCKDB_TYPE_LIST || tid == DUCKDB_TYPE_ARRAY ||
				tid == DUCKDB_TYPE_STRUCT || tid == DUCKDB_TYPE_MAP) {
				a->col_flags[c] |= PDO_DUCKDB_APPENDER_COL_NESTED;
			}
			if (tid == DUCKDB_TYPE_BLOB) {
				a->col_flags[c] |= PDO_DUCKDB_APPENDER_COL_BLOB;
			}
		}
		pdo_duckdb_appender_probe_cache cache = {0};
		/* Cache one "SELECT CAST(? AS <T>)" probe per distinct spellable
		 * scalar type; pdo_duckdb_appender_plan_checks() covers the others. */
		a->col_desc = ecalloc(a->ncols, sizeof(pdo_duckdb_nested_render_type *));
		a->col_probes = ecalloc(a->ncols, sizeof(duckdb_prepared_statement));
		for (c = 0; c < a->ncols; c++) {
			pdo_duckdb_nested_render_type *d = pdo_duckdb_appender_desc_node(&a->col_desc[c]);
			if (!d) {
				goto cache_oom;
			}
			d->type = a->col_type_ids[c];
			d->logical_type = a->col_types[c];
			pdo_duckdb_appender_desc_fill(d);
			if (PDO_DUCKDB_HAS_OOM()) {
				goto cache_oom;
			}
			if (EG(exception)) {
				zval_ptr_dtor(return_value);
				ZVAL_NULL(return_value);
				RETURN_THROWS();
			}
			if (!(a->col_flags[c] & PDO_DUCKDB_APPENDER_COL_NESTED)) {
				a->col_probes[c] = pdo_duckdb_appender_prepare_probe(a, c, &cache);
				if (EG(exception)) {
					zval_ptr_dtor(return_value);
					ZVAL_NULL(return_value);
					RETURN_THROWS();
				}
			}
		}
		if (PDO_DUCKDB_HAS_OOM()) {
			goto cache_oom;
		}
		a->col_checks = emalloc(a->ncols * PDO_DUCKDB_CHK_KINDS);
		for (c = 0; c < a->ncols; c++) {
			pdo_duckdb_appender_plan_checks(a, c);
		}
	}
	return;

cache_oom:
	/* The object owns even partially filled descriptors and probes. Nothing
	 * was appended; destroy without trying to flush before the queued fatal. */
	a->closed = true;
	zval_ptr_dtor(return_value);
	ZVAL_NULL(return_value);
}

ZEND_METHOD(Pdo_Duckdb, duckdbAppender)
{
	pdo_duckdb_appender_create_impl(INTERNAL_FUNCTION_PARAM_PASSTHRU);
}

ZEND_METHOD(PdoDuckDb_Ext, duckdbAppender)
{
	pdo_duckdb_appender_create_impl(INTERNAL_FUNCTION_PARAM_PASSTHRU);
}
/* }}} */

ZEND_METHOD(Pdo_Duckdb_Appender, __construct)
{
	ZEND_PARSE_PARAMETERS_NONE();
	zend_throw_error(NULL, "Pdo\\Duckdb\\Appender cannot be constructed directly; use PDO::duckdbAppender()");
}

/* Throws Error when closed; re-applies the sandbox if open_basedir tightened
 * after create. */
static pdo_duckdb_appender *pdo_duckdb_appender_live(zval *zthis)
{
	pdo_duckdb_appender *a = pdo_duckdb_appender_from_obj(Z_OBJ_P(zthis));

	if (!a->appender || a->closed) {
		zend_throw_error(NULL, "Pdo\\Duckdb\\Appender is closed");
		return NULL;
	}
	if (a->H && !pdo_duckdb_enforce_sandbox(a->H)) {
		zend_throw_exception_ex(php_pdo_get_exception(), PDO_DUCKDB_ERRCODE_SANDBOX,
			"Pdo\\Duckdb\\Appender: %s", pdo_duckdb_sandbox_error(a->H));
		return NULL;
	}
	return a;
}

static bool pdo_duckdb_validate_integer_range(zend_long l, duckdb_type tid, uint32_t argpos)
{
	switch (tid) {
		case DUCKDB_TYPE_TINYINT:
			if (l >= INT8_MIN && l <= INT8_MAX) { return true; }
			break;
		case DUCKDB_TYPE_SMALLINT:
			if (l >= INT16_MIN && l <= INT16_MAX) { return true; }
			break;
		case DUCKDB_TYPE_INTEGER:
			if (l >= INT32_MIN && l <= INT32_MAX) { return true; }
			break;
		case DUCKDB_TYPE_UTINYINT:
			if (l >= 0 && l <= UINT8_MAX) { return true; }
			break;
		case DUCKDB_TYPE_USMALLINT:
			if (l >= 0 && l <= UINT16_MAX) { return true; }
			break;
		case DUCKDB_TYPE_UINTEGER:
			if (l >= 0 && (uint64_t)l <= UINT32_MAX) { return true; }
			break;
		case DUCKDB_TYPE_UBIGINT:
		case DUCKDB_TYPE_UHUGEINT:
			if (l >= 0) { return true; }
			break;
		default:
			return true;
	}

	zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u integer "
		ZEND_LONG_FMT " is out of range for the target column type", argpos, l);
	return false;
}

/* Smallest magnitude that rounds to FLOAT infinity (2^128 - 2^103), which is
 * where DuckDB's DOUBLE -> FLOAT cast starts failing. Comparing avoids the
 * undefined out-of-range double -> float conversion in C. */
#define PDO_DUCKDB_FLOAT_ROUNDS_TO_INF 0x1.ffffffp+127

/* Constructed integer values bypass DuckDB's cast validation: range-check
 * before narrowing to avoid silent wraparound. */
static duckdb_value pdo_duckdb_make_leaf(zval *z, duckdb_type tid, uint32_t argpos)
{
	switch (Z_TYPE_P(z)) {
		case IS_NULL:  return duckdb_create_null_value();
		case IS_TRUE:  return duckdb_create_bool(true);
		case IS_FALSE: return duckdb_create_bool(false);
		case IS_DOUBLE:
			/* Narrow here as DuckDB's DOUBLE -> FLOAT cast would, since running
			 * that cast per element is slow. A finite value that would round to
			 * infinity stays a DOUBLE, so that DuckDB refuses it. */
			if (tid == DUCKDB_TYPE_FLOAT && (!zend_finite(Z_DVAL_P(z))
				|| fabs(Z_DVAL_P(z)) < PDO_DUCKDB_FLOAT_ROUNDS_TO_INF)) {
				return duckdb_create_float((float)Z_DVAL_P(z));
			}
			return duckdb_create_double(Z_DVAL_P(z));
		case IS_STRING:
			return tid == DUCKDB_TYPE_BLOB
				? duckdb_create_blob((const uint8_t *)Z_STRVAL_P(z), (idx_t)Z_STRLEN_P(z))
				: duckdb_create_varchar_length(Z_STRVAL_P(z), (idx_t)Z_STRLEN_P(z));
		case IS_LONG: {
			zend_long l = Z_LVAL_P(z);
			if (!pdo_duckdb_validate_integer_range(l, tid, argpos)) {
				return NULL;
			}
			switch (tid) {
				case DUCKDB_TYPE_BOOLEAN:   return duckdb_create_bool(l != 0);
				case DUCKDB_TYPE_TINYINT:   return duckdb_create_int8((int8_t)l);
				case DUCKDB_TYPE_SMALLINT:  return duckdb_create_int16((int16_t)l);
				case DUCKDB_TYPE_INTEGER:   return duckdb_create_int32((int32_t)l);
				case DUCKDB_TYPE_UTINYINT:  return duckdb_create_uint8((uint8_t)l);
				case DUCKDB_TYPE_USMALLINT: return duckdb_create_uint16((uint16_t)l);
				case DUCKDB_TYPE_UINTEGER:  return duckdb_create_uint32((uint32_t)l);
				case DUCKDB_TYPE_UBIGINT:   return duckdb_create_uint64((uint64_t)l);
				case DUCKDB_TYPE_FLOAT:     return duckdb_create_float((float)l);
				case DUCKDB_TYPE_DOUBLE:    return duckdb_create_double((double)l);
				case DUCKDB_TYPE_HUGEINT: {
					duckdb_hugeint h;
					h.lower = (uint64_t)l;
					h.upper = l < 0 ? -1 : 0;
					return duckdb_create_hugeint(h);
				}
				case DUCKDB_TYPE_UHUGEINT: {
					duckdb_uhugeint h;
					h.lower = (uint64_t)l;
					h.upper = 0;
					return duckdb_create_uhugeint(h);
				}
				default:                    return duckdb_create_int64((int64_t)l);
			}
		}
		default:
			return NULL;
	}
}

static void pdo_duckdb_appender_utf8_error(uint32_t argpos)
{
	zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u contains a string that is not valid UTF-8",
		argpos);
}

static bool pdo_duckdb_appender_valid_utf8(const zend_string *s, uint32_t argpos)
{
	duckdb_error_data ed = duckdb_valid_utf8_check(ZSTR_VAL(s), (idx_t)ZSTR_LEN(s));

	if (!ed) {
		return true;
	}
	duckdb_destroy_error_data(&ed);
	pdo_duckdb_appender_utf8_error(argpos);
	return false;
}

/* DuckDB's appender and nested value functions copy a string into JSON without
 * parsing it, unlike a CAST, so json_type() would fail on the row later.
 * nested_argpos is 0 for a scalar column. */
static bool pdo_duckdb_appender_valid_json(pdo_duckdb_db_handle *H, const zend_string *s, uint32_t nested_argpos)
{
	pdd_bridge_error error = {0};
	pdd_bridge_status status;

	pdo_duckdb_instance_lock(H);
	status = pdd_bridge_appender_check_json(H->conn, ZSTR_VAL(s), ZSTR_LEN(s), &error);
	pdo_duckdb_instance_unlock(H);
	if (status == PDD_BRIDGE_OK) {
		return true;
	}
	if (!nested_argpos) {
		pdo_duckdb_appender_bridge_throw(&error, "Failed to append value");
		return false;
	}
	zend_try {
		zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u contains a string that is not valid JSON: %s",
			nested_argpos, error.data ? error.data : "unknown error");
	} zend_catch {
		pdd_bridge_error_free(&error);
		zend_bailout();
	} zend_end_try();
	pdd_bridge_error_free(&error);
	return false;
}

/* The scalar cast to a column type that has no CAST probe, such as ENUM or
 * UNION, or NULL with an exception. DUCKDB_TYPE_ANY builds the leaf unnarrowed,
 * as the native append passes it, so only invalid UTF-8 returns no leaf. */
static duckdb_value pdo_duckdb_appender_cast_scalar(pdo_duckdb_appender *a, uint32_t i, zval *v)
{
	pdd_bridge_error error = {0};
	duckdb_value input = pdo_duckdb_make_leaf(v, DUCKDB_TYPE_ANY, i + 1);
	duckdb_value value = NULL;
	pdd_bridge_status status;

	if (!input) {
		pdo_duckdb_appender_utf8_error(i + 1);
		return NULL;
	}
	status = pdd_bridge_appender_cast(input, a->col_types[i], &value, &error);
	duckdb_destroy_value(&input);
	if (status != PDD_BRIDGE_OK) {
		pdo_duckdb_appender_bridge_throw(&error, "Failed to append value");
	}
	return value;
}

#define PDO_DUCKDB_APPENDER_MAX_DEPTH 128

static void *pdo_duckdb_appender_calloc(size_t count, size_t size)
{
#ifdef ZEND_HAS_OOM
	if (count > (1U << 20) / size) {
		return fecalloc(count, size, true);
	}
#endif
	return ecalloc(count, size);
}

typedef struct {
	HashTable *active;
	duckdb_value value;
	duckdb_value *children;
	pdd_bridge_bytes *keys;
	zend_string **numeric_keys;
	idx_t count;
} pdo_duckdb_variant_input_frame;

typedef struct {
	pdo_duckdb_variant_input_frame frames[PDO_DUCKDB_APPENDER_MAX_DEPTH + 1];
	pdd_bridge_error error;
} pdo_duckdb_variant_input;

static void pdo_duckdb_variant_input_clear(pdo_duckdb_variant_input_frame *frame)
{
	idx_t i;
	if (frame->value) {
		duckdb_destroy_value(&frame->value);
	}
	for (i = 0; (frame->children || frame->numeric_keys) && i < frame->count; i++) {
		if (frame->children && frame->children[i]) {
			duckdb_destroy_value(&frame->children[i]);
		}
		if (frame->numeric_keys && frame->numeric_keys[i]) {
			zend_string_release(frame->numeric_keys[i]);
		}
	}
	if (frame->children) efree(frame->children);
	if (frame->keys) efree(frame->keys);
	if (frame->numeric_keys) efree(frame->numeric_keys);
	memset(frame, 0, sizeof(*frame));
}

static duckdb_value pdo_duckdb_variant_input_build(pdo_duckdb_variant_input *input, zval *z,
	uint32_t argpos, int depth)
{
	pdo_duckdb_variant_input_frame *frame;
	HashTable *ht;
	bool object;
	zend_string *key;
	zend_ulong index;
	zval *child;
	idx_t i = 0;
	duckdb_value result;

	if (PDO_DUCKDB_HAS_OOM()) {
		return NULL;
	}
	if (depth > PDO_DUCKDB_APPENDER_MAX_DEPTH) {
		zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): maximum nesting depth (128) exceeded");
		return NULL;
	}
	frame = &input->frames[depth];
	ZVAL_DEREF(z);
	if (Z_TYPE_P(z) != IS_ARRAY && Z_TYPE_P(z) != IS_OBJECT) {
		frame->value = pdo_duckdb_make_leaf(z, DUCKDB_TYPE_VARIANT, argpos);
		if (!frame->value && !EG(exception)) {
			zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u contains an unsupported VARIANT value or invalid UTF-8 string",
				argpos);
		}
		result = frame->value;
		frame->value = NULL;
		return result;
	}
	if (Z_TYPE_P(z) == IS_OBJECT) {
		if (Z_OBJCE_P(z) != zend_standard_class_def) {
			zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects plain stdClass objects for VARIANT objects",
				argpos);
			return NULL;
		}
		ht = zend_std_get_properties(Z_OBJ_P(z));
		object = true;
	} else {
		ht = Z_ARRVAL_P(z);
		object = !zend_array_is_list(ht);
	}
	if (PDO_DUCKDB_HAS_OOM()) {
		return NULL;
	}
	for (int ancestor = 0; ancestor < depth; ancestor++) {
		if (input->frames[ancestor].active == ht) {
			zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u contains a recursive VARIANT value", argpos);
			return NULL;
		}
	}
	frame->active = ht;
	frame->count = zend_hash_num_elements(ht);
	frame->children = pdo_duckdb_appender_calloc(frame->count ? frame->count : 1, sizeof(*frame->children));
	if (!frame->children || PDO_DUCKDB_HAS_OOM()) {
		return NULL;
	}
	if (object) {
		frame->keys = pdo_duckdb_appender_calloc(frame->count ? frame->count : 1, sizeof(*frame->keys));
		if (!frame->keys || PDO_DUCKDB_HAS_OOM()) {
			return NULL;
		}
		frame->numeric_keys = pdo_duckdb_appender_calloc(frame->count ? frame->count : 1, sizeof(*frame->numeric_keys));
		if (!frame->numeric_keys || PDO_DUCKDB_HAS_OOM()) {
			return NULL;
		}
	}
	ZEND_HASH_FOREACH_KEY_VAL(ht, index, key, child) {
		if (object) {
			if (!key) {
				frame->numeric_keys[i] = zend_long_to_str((zend_long)index);
				if (PDO_DUCKDB_HAS_OOM()) {
					return NULL;
				}
				key = frame->numeric_keys[i];
			}
			frame->keys[i].data = ZSTR_VAL(key);
			frame->keys[i].length = ZSTR_LEN(key);
		}
		frame->children[i] = pdo_duckdb_variant_input_build(input, child, argpos, depth + 1);
		if (!frame->children[i]) {
			return NULL;
		}
		i++;
	} ZEND_HASH_FOREACH_END();
	if ((object ? pdd_bridge_variant_object(frame->keys, frame->children, frame->count, &frame->value, &input->error)
		: pdd_bridge_variant_array(frame->children, frame->count, &frame->value, &input->error)) != PDD_BRIDGE_OK) {
		pdo_duckdb_appender_bridge_error(&input->error);
		return NULL;
	}
	result = frame->value;
	frame->value = NULL;
	pdo_duckdb_variant_input_clear(frame);
	return result;
}

static duckdb_value pdo_duckdb_build_variant(zval *z, uint32_t argpos, int depth)
{
	pdo_duckdb_variant_input *input = ecalloc(1, sizeof(*input));
	duckdb_value result = NULL;

	zend_try {
		result = pdo_duckdb_variant_input_build(input, z, argpos, depth);
	} zend_catch {
		for (int i = 0; i <= PDO_DUCKDB_APPENDER_MAX_DEPTH; i++) {
			pdo_duckdb_variant_input_clear(&input->frames[i]);
		}
		pdd_bridge_error_free(&input->error);
		efree(input);
		zend_bailout();
	} zend_end_try();
	for (int i = 0; i <= PDO_DUCKDB_APPENDER_MAX_DEPTH; i++) {
		pdo_duckdb_variant_input_clear(&input->frames[i]);
	}
	pdd_bridge_error_free(&input->error);
	efree(input);
	return result;
}

typedef struct {
	duckdb_value *keys;
	duckdb_value *values;
	pdd_bridge_number *numbers;
	idx_t count;
} pdo_duckdb_cell_input;

static duckdb_value pdo_duckdb_build_value(pdo_duckdb_db_handle *H, zval *z, const pdo_duckdb_nested_render_type *t,
	uint32_t argpos, int depth);

static void pdo_duckdb_cell_input_free(pdo_duckdb_cell_input *input)
{
	for (idx_t i = 0; i < input->count; i++) {
		if (input->keys && input->keys[i]) duckdb_destroy_value(&input->keys[i]);
		if (input->values && input->values[i]) duckdb_destroy_value(&input->values[i]);
	}
	if (input->keys) efree(input->keys);
	if (input->values) efree(input->values);
	if (input->numbers) efree(input->numbers);
	efree(input);
}

/* Read one list element as pdo_duckdb_make_leaf() would build it. False when
 * the element needs a cast or a check that only the general path makes, or,
 * with an exception set, when the integer is out of range. */
static bool pdo_duckdb_appender_read_number(const zval *z, duckdb_type tid, uint32_t argpos,
	pdd_bridge_number *out)
{
	switch (Z_TYPE_P(z)) {
		case IS_DOUBLE:
			if (tid == DUCKDB_TYPE_DOUBLE) {
				out->floating = Z_DVAL_P(z);
				return true;
			}
			if (tid == DUCKDB_TYPE_FLOAT && (!zend_finite(Z_DVAL_P(z))
				|| fabs(Z_DVAL_P(z)) < PDO_DUCKDB_FLOAT_ROUNDS_TO_INF)) {
				out->floating = (float)Z_DVAL_P(z);
				return true;
			}
			return false;
		case IS_LONG:
			if (tid == DUCKDB_TYPE_DOUBLE) {
				out->floating = (double)Z_LVAL_P(z);
			} else if (tid == DUCKDB_TYPE_FLOAT) {
				out->floating = (float)Z_LVAL_P(z);
			} else if (!pdo_duckdb_validate_integer_range(Z_LVAL_P(z), tid, argpos)) {
				return false;
			} else {
				out->integer = Z_LVAL_P(z);
			}
			return true;
		case IS_TRUE:
		case IS_FALSE:
			out->integer = Z_TYPE_P(z) == IS_TRUE;
			return tid == DUCKDB_TYPE_BOOLEAN;
		default:
			return false;
	}
}

/* Build a list of numbers without a duckdb_value per element. False when an
 * element needs the general path, which then starts over. */
static bool pdo_duckdb_appender_build_numbers(HashTable *ht, const pdo_duckdb_nested_render_type *t,
	uint32_t argpos, pdo_duckdb_cell_input *input, duckdb_value *out)
{
	const idx_t n = zend_hash_num_elements(ht);
	const duckdb_type tid = t->children[0]->type;
	pdd_bridge_error error = {0};
	bool *nulls;
	idx_t i = 0;
	zval *elem;

	input->numbers = pdo_duckdb_appender_calloc(n, sizeof(*input->numbers) + sizeof(*nulls));
	if (!input->numbers || PDO_DUCKDB_HAS_OOM()) {
		return true;
	}
	nulls = (bool *)(input->numbers + n);
	ZEND_HASH_FOREACH_VAL(ht, elem) {
		ZVAL_DEREF(elem);
		if (Z_TYPE_P(elem) == IS_NULL) {
			nulls[i] = true;
		} else if (!pdo_duckdb_appender_read_number(elem, tid, argpos, &input->numbers[i])) {
			efree(input->numbers);
			input->numbers = NULL;
			return EG(exception) != NULL;
		}
		i++;
	} ZEND_HASH_FOREACH_END();

	if (pdd_bridge_appender_numbers(t->children[0]->logical_type, t->type == DUCKDB_TYPE_ARRAY,
			input->numbers, nulls, n, out, &error) != PDD_BRIDGE_OK) {
		pdd_bridge_error_free(&error);
		zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u could not be built as a nested value", argpos);
	}
	return true;
}

/* The element types pdd_bridge_appender_numbers() takes. */
static bool pdo_duckdb_appender_is_number(duckdb_type tid)
{
	switch (tid) {
		case DUCKDB_TYPE_BOOLEAN:
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER:
		case DUCKDB_TYPE_UBIGINT:
		case DUCKDB_TYPE_FLOAT:
		case DUCKDB_TYPE_DOUBLE:
			return true;
		default:
			return false;
	}
}

/* NULL when a child cannot be cast. Empties keys and values, which the caller still destroys. */
static duckdb_value pdo_duckdb_appender_build_nested(const pdo_duckdb_nested_render_type *t, duckdb_value *keys,
	duckdb_value *values, idx_t count)
{
	pdd_bridge_error error = {0};
	duckdb_value value = NULL;

	if (pdd_bridge_appender_nested(t->logical_type, keys, values, count, &value, &error) != PDD_BRIDGE_OK) {
		pdd_bridge_error_free(&error);
	}
	return value;
}

/* Whether the keys of a PHP array stay distinct as MAP keys of this type. Strings
 * keep their bytes in a VARCHAR, and integers their value in a VARCHAR or an
 * integer type of up to 64 bits. False means that DuckDB has to compare them:
 * the casts of '1' and '01' to INTEGER are equal, for example. */
static bool pdo_duckdb_appender_unique_keys(duckdb_type tid, bool strings, bool integers)
{
	switch (tid) {
		case DUCKDB_TYPE_VARCHAR:
			return !(strings && integers);
		case DUCKDB_TYPE_TINYINT:
		case DUCKDB_TYPE_SMALLINT:
		case DUCKDB_TYPE_INTEGER:
		case DUCKDB_TYPE_BIGINT:
		case DUCKDB_TYPE_UTINYINT:
		case DUCKDB_TYPE_USMALLINT:
		case DUCKDB_TYPE_UINTEGER:
		case DUCKDB_TYPE_UBIGINT:
			return !strings;
		default:
			return false;
	}
}

/* depth starts at zero; argpos is the 1-based appendRow() argument number. */
static duckdb_value pdo_duckdb_build_value_impl(pdo_duckdb_db_handle *H, zval *z, const pdo_duckdb_nested_render_type *t,
	uint32_t argpos, int depth, pdo_duckdb_cell_input *input)
{
	duckdb_type tid = t->type;
	HashTable *ht;

	if (PDO_DUCKDB_HAS_OOM()) {
		return NULL;
	}
	if (depth > PDO_DUCKDB_APPENDER_MAX_DEPTH) {
		zend_throw_exception_ex(php_pdo_get_exception(), 0,
			"Pdo\\Duckdb\\Appender::appendRow(): maximum nesting depth (128) exceeded");
		return NULL;
	}

	ZVAL_DEREF(z);
	if (tid == DUCKDB_TYPE_VARIANT && (Z_TYPE_P(z) == IS_ARRAY || Z_TYPE_P(z) == IS_OBJECT)) {
		return pdo_duckdb_build_variant(z, argpos, depth);
	}

	if (Z_TYPE_P(z) == IS_NULL) {
		return duckdb_create_null_value();
	}

	if (Z_TYPE_P(z) != IS_ARRAY) {
		duckdb_value v;
		if (tid == DUCKDB_TYPE_LIST || tid == DUCKDB_TYPE_ARRAY ||
			tid == DUCKDB_TYPE_STRUCT || tid == DUCKDB_TYPE_MAP) {
			zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects an array for a nested column", argpos);
			return NULL;
		}
		/* Check the string before building its value: a memory_limit bailout in
		 * the error path would skip the value's cleanup. */
		if (Z_TYPE_P(z) == IS_STRING && ((const pdo_duckdb_appender_desc *)t)->json
			&& (!pdo_duckdb_appender_valid_utf8(Z_STR_P(z), argpos)
				|| !pdo_duckdb_appender_valid_json(H, Z_STR_P(z), argpos))) {
			return NULL;
		}
		v = pdo_duckdb_make_leaf(z, tid, argpos);
		if (!v && !EG(exception)) {
			/* make_leaf throws on an out-of-range integer; only report an
			 * unsupported type when it returned NULL without throwing.
			 * duckdb_create_varchar_length returns NULL for invalid UTF-8. */
			if (Z_TYPE_P(z) == IS_STRING && tid != DUCKDB_TYPE_BLOB) {
				pdo_duckdb_appender_utf8_error(argpos);
			} else {
				zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u is of unsupported type %s",
					argpos, zend_zval_value_name(z));
			}
		}
		return v;
	}

	ht = Z_ARRVAL_P(z);

	switch (tid) {
		case DUCKDB_TYPE_LIST:
		case DUCKDB_TYPE_ARRAY: {
			idx_t n = zend_hash_num_elements(ht);

			if (!zend_array_is_list(ht)) {
				zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects a list-shaped array",
					argpos);
				return NULL;
			}
			if (tid == DUCKDB_TYPE_ARRAY && n != t->array_size) {
				zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects %u fixed-array element(s), got %u",
					argpos, (uint32_t)t->array_size, (uint32_t)n);
				return NULL;
			}
			/* An element one level too deep gets its error from the general path. */
			if (n && depth < PDO_DUCKDB_APPENDER_MAX_DEPTH && pdo_duckdb_appender_is_number(t->children[0]->type)) {
				duckdb_value list = NULL;

				if (pdo_duckdb_appender_build_numbers(ht, t, argpos, input, &list)) {
					return list;
				}
			}
			/* The bridge rejects a NULL values pointer, even for an empty list. */
			input->count = n;
			duckdb_value *vals = input->values = pdo_duckdb_appender_calloc(n ? n : 1, sizeof(duckdb_value));
			idx_t built = 0;
			duckdb_value ret = NULL;
			bool ok = true;
			zval *elem;

			if (!vals || PDO_DUCKDB_HAS_OOM()) {
				return NULL;
			}
			ZEND_HASH_FOREACH_VAL(ht, elem) {
				duckdb_value cv = pdo_duckdb_build_value(H, elem, t->children[0], argpos, depth + 1);
				if (!cv) { ok = false; break; }
				vals[built++] = cv;
			} ZEND_HASH_FOREACH_END();

			if (ok) {
				ret = pdo_duckdb_appender_build_nested(t, NULL, vals, n);
				if (!ret) {
					zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u could not be built as a nested value", argpos);
				}
			}
			return ret;
		}

		case DUCKDB_TYPE_STRUCT: {
			const pdo_duckdb_appender_desc *desc = (const pdo_duckdb_appender_desc *)t;
			idx_t cnt = t->child_count;
			duckdb_value *vals;
			idx_t i, built = 0;
			duckdb_value ret = NULL;
			bool ok = true;

			if (desc->tuple && !zend_array_is_list(ht)) {
				zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects a list-shaped array for a tuple",
					argpos);
				return NULL;
			}
			if (zend_hash_num_elements(ht) != cnt) {
				zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects exactly %u struct field(s), got %u",
					argpos, (uint32_t)cnt, (uint32_t)zend_hash_num_elements(ht));
				return NULL;
			}
			input->count = cnt;
			vals = input->values = pdo_duckdb_appender_calloc(cnt ? cnt : 1, sizeof(duckdb_value));
			if (!vals || PDO_DUCKDB_HAS_OOM()) {
				return NULL;
			}

			for (i = 0; i < cnt; i++) {
				const pdd_bridge_bytes *name = &desc->names[i];
				zval *fv = desc->tuple ? zend_hash_index_find(ht, i)
					: zend_symtable_str_find(ht, name->data, name->length);
				duckdb_value cv;

				if (!fv) {
					zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u is missing struct field \"%s\"",
						argpos, name->data ? name->data : "");
					ok = false;
					break;
				}
				cv = pdo_duckdb_build_value(H, fv, t->children[i], argpos, depth + 1);
				if (!cv) { ok = false; break; }
				vals[built++] = cv;
			}

			if (ok) {
				ret = pdo_duckdb_appender_build_nested(t, NULL, vals, cnt);
				if (!ret) {
					zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u could not be built as a struct", argpos);
				}
			}
			return ret;
		}

		case DUCKDB_TYPE_MAP: {
			idx_t n = zend_hash_num_elements(ht);
			input->count = n;
			duckdb_value *keys = input->keys = pdo_duckdb_appender_calloc(n ? n : 1, sizeof(duckdb_value));
			duckdb_value *vals;
			idx_t built = 0;
			duckdb_value ret = NULL;
			bool ok = true, strings = false, integers = false;
			zend_string *skey;
			zend_ulong nkey;
			zval *val;

			if (!keys || PDO_DUCKDB_HAS_OOM()) {
				return NULL;
			}
			vals = input->values = pdo_duckdb_appender_calloc(n ? n : 1, sizeof(duckdb_value));
			if (!vals || PDO_DUCKDB_HAS_OOM()) {
				return NULL;
			}
			ZEND_HASH_FOREACH_KEY_VAL(ht, nkey, skey, val) {
				duckdb_value kv, vv;
				zval ztmp;

				if (skey) {
					ZVAL_STR(&ztmp, skey);
					strings = true;
				} else {
					integers = true;
					ZVAL_LONG(&ztmp, (zend_long)nkey);
				}
				kv = keys[built] = pdo_duckdb_build_value(H, &ztmp, t->children[0], argpos, depth + 1);
				if (!kv) { ok = false; break; }
				vv = vals[built] = pdo_duckdb_build_value(H, val, t->children[1], argpos, depth + 1);
				if (!vv) { ok = false; break; }
				built++;
			} ZEND_HASH_FOREACH_END();

			if (ok) {
				/* DuckDB's own function looks for equal keys, which is slow. */
				ret = pdo_duckdb_appender_unique_keys(t->children[0]->type, strings, integers)
					? pdo_duckdb_appender_build_nested(t, keys, vals, n)
					: duckdb_create_map_value(t->logical_type, keys, vals, n);
				if (!ret) {
					zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u could not be built as a map", argpos);
				}
			}
			return ret;
		}

		default:
			zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u is an array but the target column is not a nested type", argpos);
			return NULL;
	}
}

static duckdb_value pdo_duckdb_build_value(pdo_duckdb_db_handle *H, zval *z, const pdo_duckdb_nested_render_type *t,
	uint32_t argpos, int depth)
{
	pdo_duckdb_cell_input *input;
	duckdb_value value = NULL;
	zval *const dereferenced = Z_ISREF_P(z) ? Z_REFVAL_P(z) : z;

	if (Z_TYPE_P(dereferenced) != IS_ARRAY || t->type == DUCKDB_TYPE_VARIANT) {
		return pdo_duckdb_build_value_impl(H, z, t, argpos, depth, NULL);
	}
	input = ecalloc(1, sizeof(*input));
	zend_try {
		value = pdo_duckdb_build_value_impl(H, z, t, argpos, depth, input);
	} zend_catch {
		pdo_duckdb_cell_input_free(input);
		zend_bailout();
	} zend_end_try();
	pdo_duckdb_cell_input_free(input);
	return value;
}

static bool pdo_duckdb_appender_probe_row_value(pdo_duckdb_appender *a, uint32_t i, zval *v,
	duckdb_value *instant)
{
	char *perr = NULL;

	if (pdo_duckdb_appender_probe_value(a->H, a->col_probes[i], v, instant, &perr)) {
		return true;
	}
	if (!EG(exception)) {
		zend_throw_exception_ex(php_pdo_get_exception(), 0,
			"Failed to append value: %s", perr ? perr : "unknown error");
	}
	if (perr) {
		efree(perr);
	}
	return false;
}

static void pdo_duckdb_appender_row_values_free(duckdb_value *built, uint32_t count)
{
	if (built) {
		for (uint32_t i = 0; i < count; i++) {
			if (built[i]) duckdb_destroy_value(&built[i]);
		}
		efree(built);
	}
}

static bool pdo_duckdb_appender_row_values_init(duckdb_value **built,
	duckdb_value *volatile *built_out, uint32_t count)
{
	if (!*built) {
		*built = pdo_duckdb_appender_calloc(count, sizeof(duckdb_value));
		*built_out = *built;
	}
	return *built && !PDO_DUCKDB_HAS_OOM();
}

static bool pdo_duckdb_appender_append_row(pdo_duckdb_appender *a, zval *args, uint32_t argc,
	duckdb_value *volatile *built_out)
{
	duckdb_value *built = NULL;
	uint32_t i;

	if (PDO_DUCKDB_HAS_OOM()) {
		return false;
	}
	for (i = 0; i < argc; i++) {
		zval *v = &args[i];
		ZVAL_DEREF(v);
		switch (Z_TYPE_P(v)) {
			case IS_TRUE:
			case IS_FALSE:
			case IS_LONG:
			case IS_DOUBLE:
			case IS_STRING: {
				double d;
				switch (a->col_checks[i * PDO_DUCKDB_CHK_KINDS + (Z_TYPE_P(v) - IS_FALSE)]) {
					case PDO_DUCKDB_CHK_NONE:
						break;
					case PDO_DUCKDB_CHK_INT_RANGE:
						if (!pdo_duckdb_validate_integer_range(Z_LVAL_P(v), a->col_type_ids[i], i + 1)) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_FLOAT:
						if (zend_finite(Z_DVAL_P(v)) &&
							fabs(Z_DVAL_P(v)) >= PDO_DUCKDB_FLOAT_ROUNDS_TO_INF) {
							zend_throw_exception_ex(php_pdo_get_exception(), 0,
								"Failed to append value: argument #%u value %.17G is out of range for FLOAT",
								i + 1, Z_DVAL_P(v));
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_BOUNDS:
						d = Z_TYPE_P(v) == IS_DOUBLE ? Z_DVAL_P(v)
							: Z_TYPE_P(v) == IS_LONG ? (double)Z_LVAL_P(v)
							: (double)(Z_TYPE_P(v) == IS_TRUE);
						if (d >= a->col_num_bounds[i * 2] && d <= a->col_num_bounds[i * 2 + 1]) {
							break;
						}
						if (!pdo_duckdb_appender_probe_row_value(a, i, v, NULL)) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_STR_PLAIN:
						if (pdo_duckdb_appender_plain_string(a->col_type_ids[i], a->col_types[i],
								Z_STRVAL_P(v), Z_STRLEN_P(v))) {
							break;
						}
						ZEND_FALLTHROUGH;
					case PDO_DUCKDB_CHK_STR_CAST:
						if (!pdo_duckdb_appender_row_values_init(&built, built_out, argc)) {
							return false;
						}
						built[i] = pdo_duckdb_appender_cast_string(a->col_types[i], Z_STR_P(v));
						/* The probe explains a failure, or resolves a named zone. */
						if (!built[i] && !pdo_duckdb_appender_probe_row_value(a, i, v, &built[i])) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_PROBE:
						if (!pdo_duckdb_appender_probe_row_value(a, i, v, NULL)) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_UTF8:
						if (!pdo_duckdb_appender_valid_utf8(Z_STR_P(v), i + 1)) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_JSON:
						if (!pdo_duckdb_appender_valid_utf8(Z_STR_P(v), i + 1)
							|| !pdo_duckdb_appender_valid_json(a->H, Z_STR_P(v), 0)) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_CAST:
						if (!pdo_duckdb_appender_row_values_init(&built, built_out, argc)) {
							return false;
						}
						built[i] = pdo_duckdb_appender_cast_scalar(a, i, v);
						if (!built[i]) {
							return false;
						}
						break;
					case PDO_DUCKDB_CHK_NOT_STRING:
						zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects a string for a BLOB column",
							i + 1);
						return false;
					case PDO_DUCKDB_CHK_NESTED:
						zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u expects an array for a nested column",
							i + 1);
						return false;
				}
				break;
			}
			case IS_NULL:
				break;
			case IS_ARRAY:
			case IS_OBJECT:
				if (!pdo_duckdb_appender_row_values_init(&built, built_out, argc)) {
					return false;
				}
				built[i] = pdo_duckdb_build_value(a->H, v, a->col_desc[i], i + 1, 0);
				if (!built[i]) {
					return false;
				}
				break;
			default:
				zend_type_error("Pdo\\Duckdb\\Appender::appendRow(): argument #%u is of unsupported type %s",
					i + 1, zend_zval_value_name(v));
				return false;
		}
	}

	if (PDO_DUCKDB_HAS_OOM() || !pdo_duckdb_appender_enter(a->H)) {
		return false;
	}
	if (PDO_DUCKDB_HAS_OOM()) {
		pdo_duckdb_instance_unlock(a->H);
		return false;
	}
	for (i = 0; i < argc; i++) {
		zval *v = &args[i];
		duckdb_state st;

		if (built && built[i]) {
			st = duckdb_append_value(a->appender, built[i]);
		} else {
			ZVAL_DEREF(v);
			switch (Z_TYPE_P(v)) {
				case IS_NULL:
					st = duckdb_append_null(a->appender);
					break;
				case IS_TRUE:
				case IS_FALSE:
					st = duckdb_append_bool(a->appender, Z_TYPE_P(v) == IS_TRUE);
					break;
				case IS_LONG:
					st = duckdb_append_int64(a->appender, (int64_t)Z_LVAL_P(v));
					break;
				case IS_DOUBLE:
					st = duckdb_append_double(a->appender, Z_DVAL_P(v));
					break;
				default: {
					/* DuckDB rejects non-UTF-8 VARCHAR, so BLOB columns get raw
					 * bytes. */
					st = (a->col_flags[i] & PDO_DUCKDB_APPENDER_COL_BLOB)
						? duckdb_append_blob(a->appender, Z_STRVAL_P(v), (idx_t)Z_STRLEN_P(v))
						: duckdb_append_varchar_length(a->appender, Z_STRVAL_P(v), (idx_t)Z_STRLEN_P(v));
					break;
				}
			}
		}
		if (st != DuckDBSuccess) {
			/* DuckDB invalidates the appender after a failed append. */
			a->closed = true;
			pdo_duckdb_instance_unlock(a->H);
			pdo_duckdb_appender_throw(a->H, a->appender, "Failed to append value");
			return false;
		}
	}
	if (duckdb_appender_end_row(a->appender) != DuckDBSuccess) {
		a->closed = true;
		pdo_duckdb_instance_unlock(a->H);
		pdo_duckdb_appender_throw(a->H, a->appender, "Failed to end appender row");
		return false;
	}
	pdo_duckdb_instance_unlock(a->H);

	return true;
}

ZEND_METHOD(Pdo_Duckdb_Appender, appendRow)
{
	zval *args = NULL;
	uint32_t argc = 0;
	pdo_duckdb_appender *a;

	ZEND_PARSE_PARAMETERS_START(0, -1)
		Z_PARAM_VARIADIC('*', args, argc)
	ZEND_PARSE_PARAMETERS_END();

	if (PDO_DUCKDB_HAS_OOM()) {
		RETURN_NULL();
	}
	a = pdo_duckdb_appender_live(ZEND_THIS);
	if (!a) {
		RETURN_THROWS();
	}

	/* Validate the whole row first: DuckDB cannot roll back a partial append,
	 * and a mid-row failure makes the appender unusable. */
	if (argc != a->ncols) {
		zend_value_error("Pdo\\Duckdb\\Appender::appendRow(): appender expects %u column(s), but %u value(s) were given",
			(uint32_t)a->ncols, argc);
		RETURN_THROWS();
	}

	duckdb_value *volatile built = NULL;
	bool ok;

	zend_try {
		ok = pdo_duckdb_appender_append_row(a, args, argc, &built);
	} zend_catch {
		pdo_duckdb_appender_row_values_free(built, argc);
		zend_bailout();
	} zend_end_try();
	pdo_duckdb_appender_row_values_free(built, argc);
	if (!ok) {
		if (PDO_DUCKDB_HAS_OOM()) {
			RETURN_NULL();
		}
		RETURN_THROWS();
	}
	RETURN_OBJ_COPY(Z_OBJ_P(ZEND_THIS));
}

ZEND_METHOD(Pdo_Duckdb_Appender, flush)
{
	pdo_duckdb_appender *a;

	ZEND_PARSE_PARAMETERS_NONE();

	a = pdo_duckdb_appender_live(ZEND_THIS);
	if (!a) {
		RETURN_THROWS();
	}
	if (!pdo_duckdb_appender_enter(a->H)) {
		RETURN_THROWS();
	}
	if (duckdb_appender_flush(a->appender) != DuckDBSuccess) {
		/* DuckDB invalidates the appender after a failed flush. */
		a->closed = true;
		pdo_duckdb_instance_unlock(a->H);
		pdo_duckdb_appender_throw(a->H, a->appender, "Failed to flush appender");
		RETURN_THROWS();
	}
	pdo_duckdb_instance_unlock(a->H);
}

ZEND_METHOD(Pdo_Duckdb_Appender, close)
{
	pdo_duckdb_appender *a;

	ZEND_PARSE_PARAMETERS_NONE();

	a = pdo_duckdb_appender_live(ZEND_THIS);
	if (!a) {
		RETURN_THROWS();
	}
	if (!pdo_duckdb_appender_enter(a->H)) {
		RETURN_THROWS();
	}
	if (duckdb_appender_close(a->appender) != DuckDBSuccess) {
		a->closed = true;
		pdo_duckdb_instance_unlock(a->H);
		pdo_duckdb_appender_throw(a->H, a->appender, "Failed to close appender");
		RETURN_THROWS();
	}
	a->closed = true;
	pdo_duckdb_instance_unlock(a->H);
}
