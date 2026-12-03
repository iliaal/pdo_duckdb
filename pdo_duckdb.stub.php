<?php

/** @generate-class-entries */

namespace Pdo\Duckdb {
    /**
     * Fast bulk-insert handle for a single table, created via
     * PDO::duckdbAppender() / Pdo\Duckdb::duckdbAppender(). Wraps DuckDB's
     * native appender API.
     *
     * @strict-properties
     * @not-serializable
     */
    final class Appender
    {
        private function __construct() {}

        /** Append one row; each argument is a column value (left to right). */
        public function appendRow(mixed ...$values): static {}

        /** Flush buffered rows to the table. */
        public function flush(): void {}

        /** Flush and finalize; the appender is unusable afterwards. */
        public function close(): void {}
    }
}

namespace Pdo {
    /**
     * Driver-specific PDO subclass for DuckDB. On PHP 8.4+, PDO::connect()
     * with a duckdb: DSN returns this class; new PDO() still returns base PDO.
     * Its methods don't trip the 8.5 deprecation of base-PDO driver methods.
     * On 8.1-8.3 the same methods are exposed on the base PDO object instead.
     */
    class Duckdb extends \PDO
    {
        /**
         * Create a bulk-insert appender for the given table. When $columns is
         * given, the appender targets only those columns (in that order) and any
         * omitted column is filled with its DEFAULT, or NULL. A schema string
         * is a literal identifier; an array gives nested schema segments.
         */
        public function duckdbAppender(string $table, string|array|null $schema = null, ?array $columns = null): \Pdo\Duckdb\Appender {}

        /**
         * Return the tables a query references, using DuckDB's parser. UPDATE
         * and DELETE yield an empty array when DuckDB can prepare them, as does
         * MERGE on DuckDB 1.5.5 or newer (older releases throw PDOException);
         * INSERT ... SELECT lists the tables it reads; DDL behavior is
         * unspecified. With $qualified, a non-default schema is included (e.g.
         * "s.orders"). A NUL byte in $query throws ValueError; a query that
         * cannot be parsed, or an UPDATE, DELETE or MERGE that cannot be
         * prepared (e.g. a missing table or column), throws PDOException with
         * a detail-free message (prepare the query for specifics).
         */
        public function duckdbTableNames(string $query, bool $qualified = false): array {}

        /**
         * Return the profiling tree of the last executed query as a nested
         * array shaped ['metrics' => array<string, string|null>, 'children' => list],
         * or null if profiling is not enabled. Enable it first with
         * PRAGMA enable_profiling; the method doesn't execute any query.
         * A metric whose DuckDB value is SQL NULL becomes PHP null.
         */
        public function duckdbLastProfile(): ?array {}
    }
}
