# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Fixed

- Appender column descriptor construction stops at a queued memory-limit error, releases partially built native types and cast probes, and permits shutdown functions to reuse the connection instead of exhausting the hard limit while walking a wide or nested schema. This applies on PHP engines with deferred memory-limit errors.

- SQL placeholder planning and deferred SQL rendering stop at a queued memory-limit error instead of allocating until the hard limit aborts PHP. A failed deferred expansion no longer executes SQL (including a parameterized `ATTACH`) before the pending fatal is delivered; the connection can be reused during shutdown. This applies to DuckDB 1.5 and 2.0 on PHP engines with deferred memory-limit errors.

- On DuckDB 2.0, backtick-quoted identifiers containing semicolons and transaction keywords no longer make `PDO::exec()` misclassify a SQL batch as a transaction batch and return the wrong affected-row count. Parentheses inside these identifiers no longer hide a later `BEGIN` from `inTransaction()`; backtick-quoted `EXPLAIN` options now also recognize `ANALYZE` when tracking transaction state.

### Performance

- A prepared `INSERT ... VALUES` with values bound alone, such as `(?, ?)`, no longer plans again at each `execute()` because
  PHP binds another type than the column's: a row of `INTEGER, VARCHAR, DOUBLE, SMALLINT, TIMESTAMP` took 85 µs instead of 420 µs,
  and 100 rows of `INTEGER, DOUBLE` per statement 480 µs instead of 1,653 µs. Statements that also use a parameter in
  `ORDER BY`, `LIMIT`, `OFFSET`, a `WITH` clause, `RETURNING` or `ON CONFLICT` plan as before. Lists whose types already match gain nothing, and
  100 rows of text per statement take about 1% more instructions (in a transaction, median of 15 alternating process pairs on
  one core, one thread, PHP 8.3.6, DuckDB 2.0.1, Intel Xeon Processor @ 2.10GHz; instructions from callgrind).

## [0.10.3] - 2026-12-31

### Fixed

- `open_basedir` now also applies to the files DuckDB keeps next to a database
  (`.wal`, `.wal.checkpoint` and `.wal.recovery`), and is checked on every
  file operation instead of only when the database is opened. A database whose
  files lead out of the allowed directories is refused, and later writes to
  such a path fail. On Windows the check still runs only when the database is
  opened. The README describes what each platform guarantees.
- A `PDOStatement` freed after its `PDO` object, by the cycle collector or at
  request shutdown, no longer uses the closed connection. Closing the
  connection now releases the results and prepared statements that remain.
- A failed `COMMIT` no longer leaves `inTransaction()` true. DuckDB ends the
  transaction when a commit fails, for example on a primary key conflict with
  another connection, but the handle kept reporting it: `rollBack()` failed and
  `beginTransaction()` threw "There is already an active transaction".
- Unicode spaces such as a no-break space, U+3000 or a BOM separate SQL tokens
  in the placeholder scanner. A `:name` written directly after one was not read
  as a placeholder, and one after a keyword was taken as part of it, so a `?` or
  `:name` inside a following `E'...'` or `$$...$$` literal was rewritten.

### Performance

- Native structured fetches of nonempty `LIST` and fixed `ARRAY` values with
  flat, unaliased `ENUM` leaves and flat, valid dictionaries borrow the index
  and label storage once. Querying and fetching 4,099 generated shipment rows
  with 32 nullable status labels used 78.9% less CPU for anonymous enum lists,
  77.4% for fixed arrays and 76.7% for named enum lists (median paired
  reductions over seven alternating process pairs, PHP 8.4.28, DuckDB 2.0.1,
  one thread, AMD EPYC 9V74 Linux x86-64). Four-element lists also improved;
  integer/VARCHAR controls were noisy, output and peak PHP heap unchanged.
  Default text rendering, scalar and non-flat/aliased leaves keep existing paths.
- Native structured fetches of nonempty `LIST` and fixed `ARRAY` values
  with flat, unaliased `BIT` leaves reuse the scalar formatter and avoid a
  logical-type lookup for every non-null element. On 4,099 generated shipment
  rows with 32 nullable bit-coded status readings, lookups fell from 131,651
  to 8,198 per query. Across seven alternating pairs of 48 query-and-fetchAll
  repetitions, median paired CPU reduction was 4.6% for bit lists (seven
  wins) and 18.4% for mixed rows (five wins, noisy; integer-only controls had
  inconsistent results). PHP 8.4.28, DuckDB 2.0.1, one thread, AMD EPYC 9V74
  Linux x86-64. Values are unchanged; non-flat/aliased leaves and default text
  rendering keep their existing paths.
- Appending 1,000 `FLOAT[768]` rows of PHP floats took 74.7 ms instead of 189.5 ms (`appendRow()` and
  `flush()`, median of 7 runs, one thread, PHP 8.3.6, DuckDB 2.0.1, x86-64 Intel Xeon 2.30GHz).
  Strings in nested `FLOAT` columns take the same time as before.
- Appending lists of booleans, `FLOAT`, `DOUBLE` and integers of up to 64 bits is faster: 10,000 `DOUBLE[]` rows
  of 20 elements took 19 ms instead of 43 ms, and 1,000 `FLOAT[768]` rows 51 ms instead of the 87 ms the change
  above gives (same calls and versions, median of 9 processes, x86-64 Intel Xeon 2.10GHz).
- Fetching nested `FLOAT` and `DOUBLE` values as text, the default, is faster: 1,000 `FLOAT[768]` rows took
  98 ms instead of 422 ms (`fetchColumn()`, median of 9 runs, PHP 8.3.6, DuckDB 2.0.1, x86-64 Intel Xeon
  2.10GHz). Values that also hold a type DuckDB renders itself, such as `BIT`, take the same time.
- `appendRow()` builds most nested values faster: 10,000 `MAP(VARCHAR, VARCHAR)` rows of 4 entries took 18.2 ms instead
  of 47.4 ms, 5,000 rows of 5 structs 12.4 ms instead of 20.2 ms (with `flush()`, median of 11 processes, PHP 8.3.6,
  DuckDB 2.0.1, x86-64 Intel Xeon 2.30GHz). Lists whose elements need a cast, such as `DATE[]`, take the same time.

- Native structured fetches of nonempty `LIST` and fixed `ARRAY` values with flat,
  unaliased temporal leaves borrow the leaf storage once and reuse the scalar
  formatter; exceptional dates and timestamps retain ordinary rendering. For
  4,099 generated shipment rows with 32 nullable readings, `fetchAll(PDO::FETCH_COLUMN)`
  including query and release took 13.24 ms instead of 18.82 ms for date lists
  (29.6% less CPU), 21.39 instead of 26.68 ms for timestamp lists (19.8% less),
  and 12.08 instead of 17.57 ms for time lists (31.3% less; median of seven
  alternating process pairs, PHP 8.4.28, DuckDB 2.0.1, AMD EPYC 9V74 Linux x86-64).
  Values are unchanged; scalar, integer-list and short-list controls showed no
  reliable gain.
- Native structured fetches reuse PHP's interned `key`, `value` and `type`
  array and property names (including exact matching STRUCT fields). Fetching
  4,099 synthetic shipment rows with 32 nullable MAP readings used 16.7% less
  peak PHP memory (64,837,560 to 54,016,200 bytes). Structs with those field
  names used 18.1% less peak memory and JSON objects 14.5% less. The seven
  alternating process pairs used PHP 8.4.28, DuckDB 2.0.1, and AMD EPYC 9V74
  Linux x86-64; serialized results match. Default string rendering is unchanged.
- Native structured fetches reuse the two most recent byte-identical 8–64 byte
  strings within each flat, unaliased VARCHAR or BLOB LIST or fixed ARRAY of
  at least eight elements. Querying and fetching 4,099 synthetic shipment rows
  with 32 nullable status or binary readings reduced incremental peak PHP heap
  by 53.5% for grouped statuses (11,147,840 to 5,181,152 bytes), 53.8% for
  alternating statuses, and 52.0% for alternating BLOBs. Three-value cycles,
  unique values and short-list controls used the same memory; CPU timings
  were noisy. PHP 8.4.28, DuckDB 2.0.1, AMD EPYC 9V74 Linux x86-64, one thread,
  seven alternating process pairs. Values and default text rendering are unchanged.

## [0.10.2] - 2026-12-28

### Fixed

- `appendRow()` rejects malformed JSON strings for `JSON` columns and nested `JSON`
  values, and keeps the buffered rows. It stored them, so `json_type()` failed on
  those rows, and `COPY` to a JSON file invalidated the database on DuckDB 2.0.
- On DuckDB 1.5, fetching a stored `TIMESTAMP_NS` value on 1677-09-21 aborted
  the PHP process, or failed when it was nested. It now returns the value.
- On DuckDB 1.5 and 2.0.0, fetching a `TIMESTAMP`, `TIMESTAMPTZ`,
  `TIMESTAMP_S` or `TIMESTAMP_MS` value before 290309-12-22 (BC), scalar or
  nested, aborted the PHP process. The fetch now fails with DuckDB's "Date out
  of range in timestamp conversion" error. DuckDB 2.0.1 renders these values,
  and so does the driver.

### Performance

- With native structured fetches, nonempty LIST and fixed ARRAY values of
  flat, unaliased DECIMAL elements with valid precision and scale retain one
  logical type per collection and call the scalar decimal formatter directly.
  Fetching 48,000 rows of 24 nullable `DECIMAL(12,2)` values used median
  262.75 ms instead of 524.66 ms of CPU (49.9% less, 10 alternating pairs,
  PHP 8.5.13, DuckDB 2.0.0, one thread, Linux x86-64); 36,000 mixed
  structured rows fell from 375.02 to 274.63 ms (26.8% less), with identical
  values and nulls.
- With native structured fetches, nonempty LIST and fixed ARRAY values of
  flat, unaliased UBIGINT, HUGEINT and UHUGEINT elements use the scalar
  decimal-string formatter directly. On 4,099 stored shipment rows with
  nullable 32-element UBIGINT ID lists, logical-type lookups fell from
  129,277 to 8,198. Median query-and-fetch CPU time fell
  from 599.44 to 418.31 ms across 15 repetitions per process (11 randomized
  pairs, PHP 8.4.28, DuckDB 2.0.1, one thread, Linux x86-64 AMD EPYC 9V74;
  noisy timings, shorter runs showed inconsistent gains).
  Exact decimal strings and nulls are unchanged.
- Native structured fetches format flat, unaliased UUID elements directly for
  nonempty LIST and fixed ARRAY values. For 4,099 stored shipment rows with
  nullable 32-element UUID lists, logical-type lookups fell from 129,277 to
  8,198; median query-and-fetch CPU time was 81.90 ms before and 37.09 ms
  after (15 randomized pairs, PHP 8.4.28, DuckDB 2.0.1, one thread, Linux
  x86-64 AMD EPYC 9V74; noisy timings, median paired reduction 34%).
  UUID strings and nulls are unchanged.
- Native structured fetches copy flat, unaliased VARCHAR and BLOB elements
  directly for nonempty LIST and fixed ARRAY values, retaining the generic
  path for JSON and other aliases. Querying and fetching 4,096 shipment
  rows with nullable 32-element VARCHAR lists took 43.80 ms instead of
  79.38 ms (median of nine alternating process pairs, PHP 8.4.28, DuckDB
  2.0.1, one thread, AMD EPYC 9V74 Linux x86-64); values are unchanged.
- Appender creation shares a prepared CAST probe among columns with the
  same scalar type (including identical DECIMAL width and scale). For
  synthetic 28-column telemetry batches, 60 appenders inserting 16 rows
  each took 69% less median paired CPU time (1,864.89 to 747.79 ms
  raw medians, seven randomized pairs; PHP 8.4.28, DuckDB 2.0.1,
  Linux x86-64 AMD EPYC 9V74, one thread). Values and validation errors
  are unchanged; single-column and distinct-type tables do not share probes.
- With `PDO::DUCKDB_ATTR_NATIVE_STRUCTURES`, 20,000 `INTEGER`/`DATE`/`DECIMAL` structs
  took 23.7 ms instead of 68.8 ms, and three-date lists 14.1 ms instead of 52.5 ms (`fetch()`,
  median of 45 runs, one thread, PHP 8.3.6, DuckDB 2.0.1, x86-64 Intel Xeon 2.30GHz).
- Fetching 20,000 structs of a `BIGINT` and an `ENUM` took 3.2 ms instead of 48.8 ms, and one-element `BLOB`
  lists 5.3 ms instead of 42.2 ms; nested `INTERVAL`, `TIMETZ` and `TIME_NS` gain too (`fetch()`, median
  of 9 runs, one thread, PHP 8.3.6, DuckDB 2.0.1, x86-64 Intel Xeon 2.30GHz).
- Fetching 65,536 finite `TIMESTAMP_NS` values took 7.6 ms instead of 45.3 ms, and
  structs holding a `TIMESTAMPTZ` 15.6 ms instead of 194.8 ms (`fetch()`, median of
  9 runs, one thread, PHP 8.3.6, DuckDB 2.0.1, x86-64 Intel Xeon 2.30GHz).
- Native structured fetches read flat `USMALLINT` elements directly for
  nonempty LIST and fixed ARRAY values, and also `UINTEGER` and `BIGINT`
  elements on 64-bit PHP. On AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28,
  DuckDB 2.0.1, one thread), querying and fetching 8,192 shipment rows
  with nullable 32-element parcel ID lists, four-element account ID
  arrays and nullable 16-element sensor-code lists took 89.75 ms instead
  of 117.72 ms, with identical native values and nulls. On 32-bit PHP,
  wider integer elements retain the exact decimal-string fallback.
- SQL preparation reuses the captured statement for probe and native renders
  when no parameter substitution is required; deferred expansion does the
  same only when it has no placeholders to substitute. Preparing a 253,975-byte
  statement containing a synthetic shipment JSON payload used 1,128 instead of
  517,184 bytes of incremental peak PHP memory (PHP 8.4.28, DuckDB 1.5.3 and
  2.0.1, Linux x86-64 AMD EPYC 9V74). Output and parameter binding are unchanged.

## [0.10.1] - 2026-12-23

### Fixed

- Fetching a `TIMESTAMP_S` or `TIMESTAMP_MS` value outside the microsecond
  range, such as one before 290309 BC in a database written through DuckDB's
  value API, throws DuckDB's conversion error instead of aborting the process.
- Fixed an intermittent failure in test 136 by reserving three distinct
  loopback ports before starting the Quack listeners.
- Fixed source builds through PIE 1.6 or newer failing with "Unable to stage
  the DuckDB shared library" when PHP was built with a multiarch
  `--with-libdir` (such as `lib/x86_64-linux-gnu`) and libduckdb sits in the
  prefix's plain `lib/` directory. `configure` now falls back to `lib/` when
  the multiarch directory holds no libduckdb.
- `appendRow()` applies the offset or zone name in `TIMESTAMPTZ` strings:
  `10:00:00+05:30` was stored as `10:00:00+00`. `INTERVAL` strings such as
  `1 day` now append; they failed and closed the appender.
- `appendRow()` rejects an uncastable `TIMETZ` value without closing the
  appender. It lost every buffered row.
- `appendRow()` rejects an uncastable `ENUM`, `UNION`, `BIGNUM` or `GEOMETRY`
  value without closing the appender. It lost every buffered row.
- `appendRow()` throws `TypeError` for invalid UTF-8 in a `VARCHAR` or `VARIANT`
  column and keeps the buffered rows. For `VARCHAR` it accepted the row, and the
  next `flush()` or `close()` lost every buffered row.

### Performance

- Native structured fetches read flat `BOOLEAN` elements directly for
  nonempty LIST and fixed ARRAY values, preserving integer 1/0 and nulls.
  Querying and fetching 8,192 shipment rows with IDs, scalar flags, a
  32-element nullable Boolean list and a four-element Boolean array took
  41.52 ms instead of 55.16 ms on AMD EPYC 9V74 Linux x86-64 (PHP
  8.4.28, DuckDB 2.0.1, one thread), with identical values.
- Scalar INTERVAL fetches format nonzero month components as years and
  remaining months without a DuckDB string cast. Querying and fetching 65,536
  nullable contract-period rows with IDs and depots took 23.73 ms instead of
  107.51 ms on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 1.5.3), with
  byte-identical results.
- Scalar INTERVAL fetches format nonzero day counts directly when the month
  component is zero, preserving the same strings. Fetching 65,536 shipment
  rows with an ID, depot, and nullable elapsed interval took 9.54 ms instead
  of 12.39 ms on Intel Xeon Platinum 8573C Linux x86-64 (PHP 8.4.28,
  DuckDB 2.0.1), with byte-identical results.
- Scalar fetches reuse PHP's empty string for zero-length VARCHAR and BLOB
  values, not for SQL NULL or nonempty values. Fetching 65,536 shipment rows
  with sparsely populated optional text and binary columns lowered peak PHP
  heap growth from 26,140,160 to 18,767,456 bytes on AMD EPYC 9V74 Linux
  x86-64 (PHP 8.4.28, DuckDB 2.0.1), with byte-identical results.
- Scalar VARCHAR and BLOB fetches reuse byte-identical 8–64 byte strings
  when they match one of the two most recently used eligible values in
  their per-result cache bucket (`colno & 3`, four buckets shared by columns).
  Querying and fetching 65,536 shipment rows with alternating statuses and
  binary metadata lowered peak PHP heap growth from 21,081,360 to 15,210,064
  bytes on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 1.5.3).
  Previously, single-entry buckets reduced peak fetch heap growth for
  65,536 rows with grouped statuses and binary metadata from 21,289,960 to
  15,306,808 bytes on the same system. Three distinct eligible values
  cycling through one bucket still miss each time.
  Output is unchanged.
- Native structured fetches read flat `TINYINT` and `UTINYINT` elements
  directly for nonempty LIST and fixed ARRAY values. On AMD EPYC 9V74
  Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), querying and fetching 8,192
  telemetry rows with a 32-element nullable signed byte list and a
  four-element signed byte array took 51.27 ms instead of 63.12 ms.
  The unsigned equivalent took 49.42 ms instead of 61.88 ms.
  Native values and nulls are unchanged.
- String fetches copy quoted nested values of 32 to 4,096 bytes in one
  span when they contain neither an apostrophe nor a backslash. For 8,192
  shipment rows with mixed nested labels and notes, query plus fetch went
  from 9.85 to 7.60 ms on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28,
  DuckDB 2.0.1). Output is unchanged; short labels showed no clear gain.
- `appendRow()` skips the `CAST` probe query for plain integer, date and
  timestamp strings: 1,000 rows of four such strings appended in 1.68 ms, not
  1,158 ms (median of 7; Linux x86-64, Intel Xeon @ 2.30GHz, DuckDB 2.0.1).
- `appendRow()` also skips the `CAST` probe for plain `DECIMAL`, `DOUBLE` and
  `FLOAT` number strings: 1,000 rows of four such strings appended in 1.80 ms,
  not 1,005 ms (median of 7; Linux x86-64, Intel Xeon Processor, DuckDB 2.0.1).
- `appendRow()` skips the `CAST` probe for `TIMESTAMPTZ` strings with an offset:
  1,000 of them appended in 1.40 ms, not 232 ms (median of 7; Linux x86-64,
  Intel Xeon Processor, PHP 8.3.6, DuckDB 2.0.1).
- `appendRow()` probes only strings that fail to cast, except `TIMESTAMP_S`,
  `TIMESTAMP_MS` and `TIMESTAMP_NS` strings on DuckDB 1.5: 1,000 rows of `UUID`,
  `BOOLEAN`, `TIME` and ISO 8601 `TIMESTAMP` strings took 4.87 ms, not 1,588 ms
  (median of 7; Linux x86-64, Intel Xeon @ 2.10GHz, DuckDB 2.0.1).
- Render offsets directly when fetching top-level non-NULL `TIMETZ` strings.
  On Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), querying and fetching 65,536
  shift rows with two `TIMETZ` columns took 15.05 ms instead of 18.29 ms,
  with identical rows.
- The nested string renderer writes Boolean LIST and fixed ARRAY leaves
  directly, including NULLs. Querying and fetching 8,192 telemetry rows
  with 32 alarms per list and four flags per array took 3.62 ms instead of
  4.65 ms on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1).
  Strings are unchanged.
- With native structures enabled and fetch stringification disabled, copy
  non-NULL flat VARCHAR (excluding JSON) and BLOB leaves directly into PHP
  strings rather than boxing them first. Querying and fetching 4,096 shipment
  rows with nullable text lists, fixed text arrays and binary lists took
  87.17 ms instead of 118.29 ms on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28,
  DuckDB 2.0.1); native and default string results are unchanged.
- Fast string rendering of LIST and ARRAY values with 16-, 32-, or 64-bit
  DECIMAL elements reuses cached width and scale without allocating a PHP
  string for each cell. Querying and fetching 16,384 invoice rows with
  twelve nullable DECIMAL values per list took 6.94 ms instead of 10.49 ms
  on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1). Strings are
  unchanged.
- In the nested string renderer, 128-bit DECIMAL elements now use cached
  width and scale and append without allocating a temporary PHP string.
  Querying and fetching 8,192 invoice rows with twelve nullable
  DECIMAL(38,6) values per list took 7.84 ms instead of 10.88 ms on AMD
  EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1). Strings are unchanged.
- Write clock digits directly when fetching top-level month-free INTERVAL
  strings. On Linux x86-64, fetching 65,536 rows with two elapsed-duration
  columns went from 11.94 ms to 7.76 ms with identical strings.
- Native structured fetches read flat FLOAT and DOUBLE elements directly
  when converting LIST and fixed ARRAY values. Querying and fetching 8,192
  telemetry rows with a six-element FLOAT list and a six-element DOUBLE
  array took 114.93 ms instead of 149.58 ms on AMD EPYC 9V74 Linux x86-64
  (PHP 8.4.28, DuckDB 2.0.1). Values are unchanged.
- Native structured fetches read flat INTEGER elements directly in LIST and
  fixed ARRAY values. Querying and fetching 8,192 shipment rows with a
  32-element counts list and a 24-element counters array took 54.50 ms instead
  of 78.17 ms on Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), with identical values.
- Fetch LIST and ARRAY values with scalar elements faster as strings. 65,536
  rows of a 10-element BIGINT list fetched in 25.56 ms instead of 30.80 ms
  (median of 41 runs, Linux x86-64, Intel Xeon 2.10GHz); strings unchanged.
- Fetch top-level `DATE`, `TIMESTAMP`, and `TIMESTAMPTZ` values faster when
  their finite years are 1 through 9999. On Linux x86-64, fetching 65,536
  order rows with two date columns and one timestamp took 21.33 ms instead
  of 30.08 ms. Date and timestamp strings are unchanged.
- Faster fetching of top-level UUIDs and UUID leaves in nested values using
  the direct string renderer. On 65,536 rows, `fetchAll()` with two UUID
  columns took 14.10 ms instead of 23.98 ms, and with a list of two UUIDs
  16.53 ms instead of 26.09 ms. Their lowercase, dashed strings are unchanged.
- The direct string renderer writes `UUID` hex from a byte table. `fetchAll()`
  of 65,536 rows with two UUID columns took 7.98 ms, not 9.50 ms (median of 41
  runs, Linux x86-64, Intel Xeon 2.10GHz, PHP 8.3.6, DuckDB 2.0.1).
- The shared result string formatter writes two digits at a time when an
  integer magnitude is at least 10 and fits in an unsigned 64-bit value.
  On AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), querying and
  fetching 65,536 event rows with a four-ID `UBIGINT` list took 16.75 ms
  instead of 19.35 ms. The strings are unchanged.
- Write nonzero fractional seconds directly in the string renderer for
  `TIME`, `TIME_NS`, `TIMETZ`, `TIMESTAMP`, `TIMESTAMPTZ`, and month-free
  `INTERVAL` values. On Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1),
  `fetchAll()` for 65,536 log rows with two fractional timestamp columns
  took 15.59 ms instead of 18.41 ms. The strings are unchanged.
- Scalar non-NULL `TIMESTAMP_S` and `TIMESTAMP_MS` fetches use the existing
  timestamp string formatter when the value fits in signed microseconds and
  has a positive calendar year. Infinities, BC years and out-of-range values
  retain DuckDB's generic formatter. On AMD EPYC 9V74 Linux x86-64 (PHP
  8.4.28, DuckDB 2.0.1, one thread), querying and fetching 16,384 shipment
  rows with an ID, depot and two nullable timestamp columns took 32.73 ms
  instead of 113.96 ms (9/9 faster confirmation pairs). Returned strings
  are unchanged.
- Faster fetching of top-level `TIME`, `TIME_NS`, `TIMETZ`, `TIMESTAMP`, and
  `TIMESTAMPTZ` columns by writing two-digit clock fields directly. Returned
  strings are unchanged.
- Skip the per-row conversion scan when the result has no nested or ENUM
  columns that need it, and no VARCHAR columns that could carry native JSON
  when native structures are enabled. On Linux x86-64 (PHP 8.4.28, DuckDB
  2.0.1), `fetchAll()` for 65,536 rows with 16 numeric/Boolean columns took
  24.36 ms before and 15.21 ms after with native structures enabled, or
  16.86 ms before and 15.26 ms after in default mode. Returned values are unchanged.
- Append nested `DECIMAL` values backed by 16-, 32-, or 64-bit integers
  directly in the fast string renderer, using cached precision and scale.
  On AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), executing
  and fetching 32,768 invoice rows with four decimal fields in a struct
  took 11.07 ms instead of 13.90 ms with identical strings.
- Cache key and value vector access per MAP with at least two entries and
  two scalar, non-DECIMAL child types in the fast string renderer. On AMD
  EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), querying and fetching
  16,384 stored service-metric maps with 12 entries each took 10.10 ms
  instead of 12.62 ms, with identical strings.
- Faster fetching of top-level `BIT` columns, especially longer bit strings.
  The returned strings are unchanged.
- `PDO::quote()` copies strings over 64 bytes in runs between quotes:
  quoting 4,092 bytes with 66 quotes took 0.85 µs instead of 2.75 µs (median
  of 21 runs, PHP 8.3, x86-64 Intel Xeon). Quoted output is unchanged.
- In the default string fetch mode, quoted text inside nested values copies
  unescaped spans in bounded runs. On Linux x86-64 (AMD EPYC 9V74, PHP 8.4.28,
  DuckDB 2.0.1), executing and fetching 10,000 shipment-label lists took
  2.96 ms instead of 3.47 ms. Returned strings are unchanged.
- Avoid temporary PHP strings for `DATE` and `TIME` leaves in the fast
  nested string renderer. On AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28,
  DuckDB 2.0.1), querying and fetching 16,384 schedule rows with two
  seven-element lists took 12.17 ms instead of 14.42 ms in default mode.
  The returned strings are unchanged.
- Faster fetching of top-level `HUGEINT`, `UHUGEINT`, and `DECIMAL` values
  whose unscaled magnitude exceeds 64 bits. Returned strings are unchanged.
- When a fetched `HUGEINT`, `UHUGEINT`, or `DECIMAL` uses the direct
  formatter for an unscaled magnitude over 64 bits, emit pairs of digits
  within zero-padded decimal groups. Querying and fetching 52,431 filtered
  ledger rows with two `DECIMAL(38,4)` amounts and a wide unsigned ID took
  16.37 ms instead of 18.21 ms on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28,
  DuckDB 2.0.1; 13 paired runs). Returned values are unchanged.
- Format top-level `UBIGINT` values directly and avoid temporary PHP strings
  for `UBIGINT` leaves in the fast nested string renderer. On Linux x86-64
  (PHP 8.4.28, DuckDB 2.0.1), executing and fetching 65,536 rows with two
  unsigned IDs took 12.19 ms instead of 13.83 ms, and fetching the pairs as
  lists took 18.47 ms instead of 22.48 ms. Returned strings are unchanged.
- With native structures enabled and fetch stringification disabled, reuse
  each unbound column's native type classification for the current result.
  On AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), executing and
  fetching 65,536 shipment rows with five text columns took 17.17 ms instead
  of 32.78 ms. Returned values and scalar binding behavior are unchanged.
- Avoid scanning all 128 scratch frames after successful structured-value
  conversion through the bridge; errors still use full cleanup. On AMD EPYC
  9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1), executing and fetching 5,461
  filtered telemetry rows with a nullable native struct took 29.15 ms instead
  of 36.71 ms, with identical results.
- With native structures enabled, fetch Boolean and integer leaves (through
  `BIGINT` and `UINTEGER`) directly from flat vectors when they fit in a PHP
  integer. On Linux x86-64, `fetchAll()` for 32,768 sensor rows with a readings
  list and a status struct took 205.96 ms instead of 280.76 ms. Returned values,
  including exact strings for integers too wide on 32-bit PHP, are unchanged.
- With native structures enabled and fetch stringification disabled, read
  flat `SMALLINT` elements in non-empty lists and arrays directly, preserving
  signed values and NULLs. Querying and fetching 8,192 telemetry rows with
  32 readings per list and four calibration slots per array took 53.30 ms
  instead of 65.65 ms on AMD EPYC 9V74 Linux x86-64 (PHP 8.4.28, DuckDB 2.0.1).
  Returned values are unchanged.

### Compatibility

- Windows binaries now build on PHP 8.2.37, 8.3.38, 8.4.29, 8.5.14 and 8.6.1,
  the SDKs that php-windows-builder now resolves, and require those versions or
  newer in their series. Linux and macOS minimums are unchanged.

## [0.10.0] - 2026-11-20

### Fixed

- Fixed thread-safe PHP (FrankenPHP, ZTS) serializing every query on a shared
  database file: `SELECT` statements on one file now run concurrently, while
  writes still queue so concurrent autocommit updates don't hit write conflicts.
  Under `open_basedir`, releasing a result or closing a connection still
  waits for running same-file queries. A persistent-connection checkout waits
  for them only the first time per database and after a request changed
  `http_proxy` settings or httpfs options, which it resets.
- Fixed opening or closing a connection in one thread waiting for a slow query
  on a different database file that another thread was closing.
- Fixed `max_execution_time` not stopping a running DuckDB query. The driver
  now interrupts the query when the limit expires, on Linux and FreeBSD
  thread-safe builds and on non-thread-safe POSIX builds. Thread-safe builds
  on macOS and all Windows builds still run the query to completion first.
- Fixed `COPY ... TO` and `duckdb_extensions()` failing with "Database path
  was replaced or unlinked" on DuckDB 2.0.1 after the target file or an
  installed extension was deleted or replaced. Only files opened as attached
  databases now refuse replacement.
- Fixed fetched nested values on DuckDB 2.0.1 leaving a scalar UNION member
  inside a LIST, ARRAY, STRUCT, or MAP unquoted; they now match
  `CAST(... AS VARCHAR)`, which quotes such members from 2.0.1 on.

### Changed

- PHP 8.6 binaries are now stable builds against the PHP 8.6.0 release on
  Linux, macOS, and Windows, replacing the 8.6.0 release-candidate builds.
- Prebuilt binaries now bundle DuckDB 2.0.1, replacing 2.0.0.
- PHP now refuses to start with a clear warning when pdo_duckdb was compiled
  against a newer patch release of the same PHP minor than the one running,
  such as a build for 8.4.28 loaded on 8.4.27. Previously such a build loaded
  and then killed the process with an `undefined symbol` error on the first
  call that needed a newer engine function. Requires PHP 8.3 or later headers.

### Compatibility

- Linux and macOS prebuilt binaries now require PHP 8.2.35+, 8.3.36+, 8.4.27+,
  8.5.12+, or 8.6.0+, the first patches with the engine's safe allocation APIs.
  Windows binaries require 8.2.36+, 8.3.37+, 8.4.28+, 8.5.13+, or 8.6.0+.
  Older patches require an explicit source build.
- Source builds now compile against DuckDB 2.0.1, which renamed the engine's
  log storage classes to log sinks. Source builds against 2.0.0 and 1.5.3 or
  later are unchanged.

## [0.9.0] - 2026-10-27

### Fixed

- Fixed lost writes and stale reads between PDO connections to the same file.
  Equivalent paths share an instance while transactions remain connection-local.
- Coordinated shared-instance configuration and `open_basedir` enforcement
  across handles, persistent reuse, and concurrent ZTS requests.
- Preserved embedded NUL bytes in nested values, ENUM labels, and column names.
- Fixed remote `CONNECT` preparation executing statements prematurely, bound
  `ATTACH` parameters, and remote affected-row counts.
- Stopped Appender writes and partial fetch or metadata results after PHP
  allocation failures, including deferred `memory_limit` errors.

### Added

- Added `getColumnMeta()` fields `duckdb:decl_type` for complete logical types
  and `duckdb:type_annotations` for retained collations and their child paths.
- Added opt-in `PDO::DUCKDB_ATTR_NATIVE_STRUCTURES` on connections and statements
  for lossless LIST, ARRAY, STRUCT, TUPLE, MAP, UNION, JSON, and VARIANT fetches.
- Preserved exact numeric values, binary keys, UNION tags, JSON object/array
  distinctions, and SQL NULL versus VARIANT null in native structured fetches.
- Added top-level and nested VARIANT fetching and extended VARIANT Appender
  input to PHP arrays and plain objects.
- Added unnamed STRUCT/TUPLE rendering and positional DuckDB 2.0 tuple input
  to the Appender, including nested types and quoted column subsets.
- Added schema-segment arrays to `duckdbAppender()` for DuckDB 2.0 nested
  schemas, preserving literal dots and quotes in individual identifiers.
- Added DuckDB 2.0 session variables alongside PDO placeholders and repeated
  bindings, plus remote prepared bindings, fetching, and transactions.

### Changed

- Bundled DuckDB 2.0.0 GA with core functions, JSON, Parquet, and timezone support.
  Source builds still support PHP 8.1+ and DuckDB 1.5.3+.
- Matched DuckDB 2.0 fixed-array quoting while retaining DuckDB 1.5 formatting.
  Default PHP scalar mappings and canonical-string structured fetches remain.
- Refused another statement while a DuckDB 2.0 unbuffered result is live,
  keeping the original result usable until drained or closed.
- Expanded PHP 8.2–8.6 binaries to Linux glibc x86_64/arm64 NTS and ZTS,
  Linux musl x86_64/arm64 NTS, macOS arm64 NTS and ZTS, and Windows x64 NTS and TS.
- Marked PHP 8.6 binaries as development builds, pinned to PHP 8.6.0RC4.
  PHP 8.1 remains supported through source builds.

### Compatibility

- Prebuilt binaries require PHP 8.2.35+, 8.3.36+, 8.4.27+, or 8.5.12+ to retain
  memory-limit safeguards. Older patches require an explicit source build.
- PIE selects binaries by PHP minor, so it cannot select a compatible archive
  for older patches automatically; see the README's source-build instructions.
- New DuckDB 2.0 files require `storage_compatibility_version` for DuckDB 1.5
  readers; existing 1.5 files retain their format after 2.0 writes.
- Documented DuckDB 2.0 transaction invalidation, SQL and profiling changes,
  and remote prepare-error timing. See the README's DuckDB 2.0 section.
- Source builds require Python 3, C++17, and verified DuckDB source headers
  matching the linked library; see BUILDING.md for the updated build commands.

## [0.8.1] - 2026-10-26

### Security

- Under `open_basedir`, stop the `quack` listeners of a connection that is
  refused because its loaded extensions can't be listed, for example when the
  extension directory holds a corrupt `.info` file. The failed listing used to
  hide a loaded `quack`, so its listeners kept serving.

### Fixed

- Under `open_basedir`, a connection is no longer refused, at open or when an
  open connection is sandboxed later, just because another process was
  installing a DuckDB extension into the same extension directory while the
  driver listed the loaded extensions. The driver retries the listing error
  that names the install's temporary `.info` file every millisecond for up to
  500 ms; an install that keeps colliding past that, and every other listing
  error, still refuses.

## [0.8.0] - 2026-10-16

### Security

- Keep an unclosed `Pdo\Duckdb\Appender` from reading its PDO connection after
  garbage collection or request shutdown has freed it; the appender's native
  state is now released before the connection closes.
- Initialize DuckDB type handles before publishing them, so running out of
  `memory_limit` while creating an appender or caching result columns no longer
  frees uninitialized handles.
- Reject a row that holds a non-NULL `VARIANT` value before any of its columns
  are read, so a warning-mode error handler or output callback can no longer
  run while PDO is still reading the row.
- Under `open_basedir`, refuse a connection that is sandboxed after it opened
  (the limit was tightened at runtime, or a persistent connection is reused)
  when a DuckDB extension the sandbox can't govern is loaded, and stop that
  instance's quack listeners. The trusted extensions are autocomplete,
  core_functions, excel, fts, httpfs, icu, inet, json, parquet, spatial, tpcds,
  tpch, and vss. A refused persistent connection is replaced with a freshly
  sandboxed one.
- Under `open_basedir`, stop writing to a DuckDB file log sink that was enabled
  before the sandbox applied, and keep `CALL enable_logging()` from re-arming it.
  Tightening `open_basedir` on an open handle now sets
  `logging_storage='memory'` on all DuckDB versions, so a file log silently
  stops receiving entries; read `duckdb_logs` instead.
- On DuckDB 2.0 builds under `open_basedir`, reject the
  `allow_extension_repositories` and `extension_repository_directory` options
  and forbid extension repositories.

### Added

- Build against the DuckDB 2.0 preview. Configure detects `duckdb_v2.h` next to
  the selected `duckdb.h`, defines `HAVE_DUCKDB_V2`, and stops when the headers
  and library come from different releases. Builds against DuckDB 1.5.x are
  unchanged.
- Run the test suite in a blocking CI lane against a DuckDB 2.0 preview pinned
  by URL and SHA-256.
- On DuckDB 2.0 builds, fetch `TIMESTAMPTZ_NS` values at the top level and inside
  nested values as their UTC string instead of `null`, report `TIMESTAMP_TZ_NS`
  from `getColumnMeta()`, and check `TIMESTAMPTZ_NS` values before appending
  them.
- Document DuckDB 2.0 behavior that affects PDO users: storage-version interop
  (`storage_compatibility_version`, `ATTACH ... (STORAGE_VERSION ...)`),
  transaction invalidation after errors, division by zero, lambda syntax, the
  profiling layout, unbuffered error timing, and a DuckDB 2.0 defect that makes
  `query()` and `prepare()` fail while a connection is `CONNECT`ed.

### Changed

- Build, test, and ship against DuckDB 1.5.6 (was 1.5.5). Source builds still
  accept DuckDB 1.5.3 or newer.
- A row holding a non-NULL `VARIANT` value now fails the fetch: `fetch()`
  returns `false`, or throws under `ERRMODE_EXCEPTION`, instead of returning the
  cell as `null`. A `while ($row = $stmt->fetch())` loop stops at that row, so
  cast `VARIANT` columns to `VARCHAR` in SQL or check `errorInfo()` after the
  loop.
- An unclosed `Pdo\Duckdb\Appender` flushes its buffered rows when it or its
  connection is torn down, including after a fatal error. When PDO rolls back
  an open transaction at teardown, the appender's buffered rows are discarded
  with it, whichever object PHP frees first. Rows left buffered by a failed
  append, flush, or close are discarded instead of being flushed later.
- On DuckDB 2.0 builds, report `PDO::PARAM_NULL` for columns of DuckDB's `NULL`
  type, and raise a PDO error instead of returning `null` for a non-NULL value
  of a type the build doesn't recognize.

### Fixed

- Closing a connection no longer aborts the PHP process when a DuckDB file log
  sink can't write its files; the failed query still raises a `PDOException`.
- Compute bind positions without signed overflow for `execute()` array keys at
  `PHP_INT_MAX`; such keys still fail as out-of-range parameters.
- Quote nested `TIME` and `TIMESTAMP` values in `LIST`, `STRUCT`, and `MAP`
  exactly as `CAST(... AS VARCHAR)` does, for example
  `['2020-01-01 10:00:00']`.
- Report invalid UTF-8 in a nested appender string as
  `contains a string that is not valid UTF-8` instead of
  `is of unsupported type string`.
- Don't leak nested-type render descriptors when `memory_limit` runs out while
  caching result columns.
- On DuckDB 2.0 builds, fetch an empty `STRUCT` nested next to other fields
  instead of returning the whole value as `null`, and accept `[]` for it in the
  appender.
- Read the open_basedir sandbox helpers' query results through DuckDB's
  data-chunk API, which avoids a crash with DuckDB 2.0 libraries.
- On DuckDB 2.0 builds, discard a reused persistent connection that is still
  `CONNECT`ed to a remote database instead of sending its reset statements to
  the remote.
- Stop every quack listener of a refused connection, including one whose URI
  contains a NUL byte, and name the reason when an attached database name or
  path containing a NUL byte blocks the sandbox.
- Correct the streaming notes: another statement on the connection aborts a
  partially read unbuffered result. Under `ERRMODE_SILENT` and `ERRMODE_WARNING`,
  check `errorCode()` right after the fetch loop ends.
- Document that NUL bytes truncate nested `VARCHAR` members and how the
  appender handles invalid UTF-8, including the top-level `VARCHAR` case that
  loses the whole buffered batch.
- Return an empty array from `PDO::duckdbTableNames()` for valid `UPDATE`,
  `DELETE`, and `MERGE` statements instead of throwing.
- Check the complete PHP module listing before loading shared PDO in the common
  test runner, avoiding duplicate loads after an early pipe close, and stop if
  the module probe fails.
- Preserve apostrophes and backslashes in the PDO common test directory and
  database path instead of generating invalid or altered redirect PHP.
- Reject finite floating-point overflow in nested appender `FLOAT` values instead
  of silently storing infinity; validation failures leave the appender usable.
- Reject booleans, integers, and floats that DuckDB cannot cast to their
  appender column before appending them, instead of invalidating the appender
  and discarding its buffered rows. This covers `FLOAT` overflow, out-of-range
  values for integer and `DECIMAL` columns, and numbers or booleans for
  temporal, `UUID`, and `BLOB` columns.
- Clear stale statement results when parameter binding fails during `execute()`,
  while preserving active results and row counts after failed standalone
  `bindValue()` or `bindParam()` calls.
- Reject empty or entirely skipped ASan test runs in the local helper and CI,
  instead of treating a successful runner process as runtime validation.
- Match DuckDB's dollar-quote tag grammar, including non-ASCII identifier bytes.
- Support DuckDB prefixes containing spaces in shared and static builds, including
  out-of-tree builds, macOS shared libraries, relative library symlinks, and
  rebuilds after `make clean`. Run configure regression probes in an isolated
  directory so they cannot remove libraries or alter the source checkout.
- Accept a directory value for the `--with-pdo-duckdb-static` PIE option, which
  configure requires; PIE previously rejected or dropped the bundle path.
- Finish macOS load-command inspection before selecting the minimum version,
  preventing broken-pipe failures in binary validation and release archive checks.

### Known limitation

- PHP PDO converts execute-array strings before invoking driver hooks; immediate
  metadata/row-count reset for first and later conversion failures remains an
  explicit XFAIL until php-src exposes a conversion-failure hook.

## [0.7.1] - 2026-09-04

### Fixed
- Free substituted GEOMETRY child types in nested `STRUCT`/`UNION` containers
  (24-byte logical-type leak per fetch, LSan-clean).

## [0.7.0] - 2026-09-04

### Security
- Reject `PDO::PARAM_LOB` binds over 64MB (worker OOM guardrail); non-seekable
  streams bind the remainder on re-execute instead of failing.
- Reject appender rows nested deeper than 128 levels (C stack guardrail).

### Added
- Driver error taxonomy in `errorInfo()[1]`: 1 general, 2/`08000` connect,
  3/`42000` syntax, 4 sandbox, 5 streaming.

### Changed
- Probe-caught appender cast failures throw without poisoning the appender;
  native-path failures still invalidate it. Documented exception matrix.

### Fixed
- Nested `GEOMETRY` containers fetch as uppercase-hex renders, not NULL.

## [0.6.0] - 2026-08-30

### Security
- Reject `force_mbedtls_unsafe` at connect time; a falsy value SIGSEGVs
  libduckdb 1.5.3–1.5.5 (`ForceMbedtlsUnsafeSetting::SetGlobal` on a NULL
  `DatabaseInstance`). `SET` after open still works.
- Reject DECIMAL types whose width/scale fall outside DuckDB's
  `1 <= width <= 38 && scale <= width` before the fixed-buffer fast renderer.
  Crafted catalog/Parquet metadata can present any `uint8` scale; the renderer
  wrote `2+scale` bytes into a 43-byte stack buffer.
- Persistent checkout now closes the DuckDB instance before a liveness FAILURE
  (PDO core can leak the discarded persistent dbh).
- Persistent checkout disables profiling and `RESET`s `http_proxy` /
  `http_proxy_username` / `http_proxy_password` so the next request cannot steer
  httpfs through another request's proxy. httpfs-only TLS settings are reset
  only if httpfs is already loaded; `RESET` of those options otherwise autoloads
  the extension.
- Convert parameters in EXEC_PRE on a local zval copy, so a `__toString` or
  stream callback that re-enters `execute()` can't make the driver write through
  a freed bound-param struct. Re-entrant `execute()` still crashes inside PDO
  core, which caches `bound_params` across the conversion; don't call
  `execute()` from `__toString()` on the same statement.

### Changed
- A `PDO::PARAM_LOB` stream is rewound after the driver drains it, so
  re-executing a statement bound to the same stream binds the same bytes
  instead of an empty value.
- A `PDO::PARAM_STR` / `PDO::PARAM_INT` value bound by reference with
  `bindParam()` is now converted from the variable's current value on every
  `execute()`. Previously the first conversion was written back into the bound
  parameter, so later executes reused the stale converted value.

## [0.5.0] - 2026-07-26

### Changed
- Build, test, and ship against DuckDB 1.5.5. The prebuilt binaries link it; a
  source build still works against the advertised 1.5.3 floor.

### Fixed
- Render `DECIMAL` values whose type has no integer digits (`width == scale`,
  e.g. `DECIMAL(2,2)`) as DuckDB does: `.05`, not `0.05`. Affected scalar cells
  since 0.4.1 and nested `LIST`/`ARRAY`/`STRUCT`/`MAP` cells since the direct
  nested renderer was added.
- Rebuild `PDOStatement` column metadata after re-execute when columns were
  freed by `set_column_count(0)`, fixing a SEGV in `getColumnMeta()` without an
  intervening fetch.
- Open-time `open_basedir` sandbox for file-backed DBs now runs the full
  post-connect escalate sequence (empty `temp_directory`, clear allowlists,
  then external access off + lock) so DuckDB cannot permanently allowlist
  `{db}.tmp` for SQL FS.
- Runtime open_basedir escalate no longer seeds `temp_directory` with the first
  basedir entry (which DuckDB permanently allowlisted, allowing in-basedir
  `read_csv` and surviving basedir re-narrow). Temp is cleared instead; a
  re-narrowed basedir after escalate fails closed. Fetch re-latches the sandbox
  for unbuffered streams; appender destruction latches before implicit close.
- Map `PDO::DUCKDB_ATTR_CONFIG` PHP bools to DuckDB `"true"`/`"false"`; treat
  string `"0"` as false for `UNBUFFERED`/`AUTOCOMMIT`. Clear sticky `errorInfo`
  on successful `quote`, avoid double WARNING on quote NUL, message
  `PDO_PARAM_STMT` rejects, fail LOB binds when stream read fails, and zero
  `columnCount` when a result is torn down. Reset the bind latch if EXEC_PRE
  leaves an exception.
- Escalate the `open_basedir` sandbox from `beginTransaction()` / `commit()` /
  `rollBack()` and from live `Appender` methods (`appendRow` / `flush` / `close`),
  matching prepare/exec so sticky writers and OOB attachments cannot survive a
  mid-request basedir tighten.
- Clear sticky driver `errorInfo` payloads on successful operations and on
  persistent `check_liveness`, and record quote NUL rejections through the
  normal error path under all ERRMODE values.
- Zero `PDOStatement::rowCount()` when a re-execute fails after a prior success.
- Guard ARRAY slow-path reconstruction against `row * n` overflow (parity with
  the fast nested renderer) and reject out-of-range ENUM dictionary indices on
  the slow path.
- Align `getColumnMeta()` `pdo_type` for `BOOLEAN` with fetch (`PDO::PARAM_INT`
  / PHP int 0/1) and document cast-failure appender poison plus profile metric
  nullability.
- Reject callback-capable `PDO::DUCKDB_ATTR_CONFIG` values before conversion,
  preventing Stringable reentrancy during connection setup.
- Synchronize raw SQL transaction control with PDO state, including prepared
  statements, partially failing multi-statements, and DuckDB's `END` / `ABORT`
  aliases. Track transaction control wrapped by `EXPLAIN ANALYZE` explicitly
  because DuckDB executes it while exposing only the outer `EXPLAIN` type.
- Report non-NULL `VARIANT` fetches as unsupported instead of silently returning
  PHP `null`; explicit SQL casts and genuine NULL cells continue to work.
- Render 1 BC DATE/TIMESTAMP values through DuckDB's canonical formatter rather
  than emitting the nonexistent year zero.
- Accept PHP integer array keys for numeric STRUCT field names in Appender rows.
- Reject unsupported scroll cursors during `prepare()` rather than on the first
  non-forward fetch.
- Clear partial DuckDB parameter bindings after a failed bind round, so the next
  `execute([])` cannot reuse values from the failed attempt.
- Keep native error messages statement-local, so one statement's `errorInfo()`
  is not overwritten by a later failure on another statement.
- Apply the `open_basedir` sandbox latch before creating an appender, matching
  the other SQL/catalog entry points.
- Return `UNKNOWN` rather than `VARCHAR` from `getColumnMeta()` for future
  DuckDB type ids the driver does not know yet.
- Release unbuffered results from `closeCursor()`, allowing another statement
  to run while a streaming result is partially consumed.
- Surface DuckDB fetch errors that arrive when `duckdb_fetch_chunk()` returns no
  chunk, rather than treating them as ordinary end-of-result.
- Release the native result (including unbuffered streams) after a mid-fetch
  DuckDB error so the connection is not pinned until a later re-execute.
- Reset the per-execute bind latch when sandbox escalate fails after `EXEC_PRE`,
  so the next execute does not skip `duckdb_clear_bindings`.
- Drop the latent `in_txn` toggle for unclassified `TRANSACTION` statements;
  only explicit OPEN/CLOSE effects update PDO transaction state.

### Security
- On open-time and runtime/`check_liveness` open_basedir sandbox, clear
  `temp_directory` (to empty, never the basedir root), clear sticky
  `log_query_path` / `profiling_output` writers, clear `allowed_configs` and
  path allowlists, and `DETACH` out-of-basedir attachments before
  `enable_external_access=false` (DuckDB's OnSet re-allowlists non-empty temp
  and attached paths after that flip and they cannot be cleared afterward).
  Re-narrowing `open_basedir` after sandbox fails closed.
- Reject `allowed_configs` under open_basedir at connect time (lock-bypass list).
- Harden the `open_basedir` DuckDB sandbox profile by rejecting path and
  extension-loading config keys, applying the full escalate sequence after
  connect for file-backed DBs, and locking further DuckDB configuration changes.
  The lock blocks every later `SET`, including security-irrelevant ones
  (`threads`, `memory_limit`, …); pass those as connect-time DSN or
  `PDO::DUCKDB_ATTR_CONFIG` options instead. `TimeZone` has no connect-time
  equivalent and is therefore not settable under `open_basedir`.
- Redact raw `duckdb_open_ext()` failure details from connection exceptions, so
  filesystem paths and OS error text from DuckDB are not exposed.
- Pass release tags and package names to Linux/macOS and Windows release scripts
  through environment variables and validate their filename grammar, preventing
  GitHub expression values from becoming shell or PowerShell source code.
- Build Linux release archives inside pinned Debian 12/PHP containers and macOS
  archives with an 11.0 deployment target, then gate the final archive's glibc
  and Mach-O minimum versions. Stage every platform artifact before one
  least-privilege publisher uploads the complete set.

### Performance
- Re-latch the `open_basedir` sandbox once per fetched data chunk instead of once
  per row, and compare the recorded basedir by string rather than by hash. Under
  `open_basedir` the per-row cost no longer scales with the basedir length: a
  400k-row scan with a 223-character `open_basedir` went from 133 ns/row back to
  51 ns/row, and bulk `Appender::appendRow()` from 196 ns/row back to 96 ns/row.
- Cache nested render descriptors and STRUCT names per result column, and bypass
  portable 128-bit division for 64-bit values.
- Add direct string renderers for `TIME_TZ`, `TIMESTAMP_TZ`, monthless
  `INTERVAL`, and `BIT` result cells, avoiding per-cell `duckdb_value`
  reconstruction on those scalar types.
- Add a cached direct renderer for nested `LIST`/`ARRAY`/`STRUCT`/`MAP`/`UNION`
  values whose leaves are safe to render without DuckDB's quoting rules
  (booleans, integers, `DECIMAL`, `DATE`, and `UUID`). Nested string-like,
  floating-point, and time-like leaves keep the DuckDB renderer.

### Tests
- Add regression coverage for `DECIMAL(w,w)` canonical rendering (scalar, list,
  and struct) and for a mid-fetch `open_basedir` re-narrow failing closed at the
  next chunk pull.
- Add CI coverage for the advertised DuckDB 1.5.3 source-build floor and
  for the portable integer renderers without compiler `int128` support, plus
  regression coverage for config reentrancy, raw persistent transactions,
  transaction aliases and executing `EXPLAIN` transaction wrappers, BC temporal values,
  top-level and nested VARIANT errors, numeric STRUCT fields, and cursor modes.
- Add regression coverage for `PDO::quote()`, sandbox config and allowlists,
  persistent-option reuse, unbuffered cursor cleanup, appender destructor
  warnings, statement-execute sandboxing, interleaved unbuffered streams,
  extended scalar rendering, nested direct rendering, statement-local error
  messages, and failed-bind cleanup.

## [0.4.1] - 2026-07-03

### Fixed
- Reject embedded NUL bytes in `PDO::DUCKDB_ATTR_CONFIG` option names and values,
  which previously truncated silently and could apply an unintended option.
- Clear DuckDB prepared-statement bindings once per `execute()`, so re-running with
  fewer parameters reports the missing parameter instead of reusing a stale value.
- Unregister the PDO driver in MINIT when appender initialization fails, instead
  of leaving a half-registered `duckdb` driver.
- Report `rowCount()` as 0 for a non-DML statement in unbuffered mode instead of
  reading `rows_changed` on a streaming SELECT result.
- Prevalidate scalar integer ranges in the appender so an out-of-range value is
  rejected before it poisons the native appender state.

### Security
- Redact DSN and config values from all connection-error messages, so secrets in
  the DSN tail or `PDO::DUCKDB_ATTR_CONFIG` no longer leak into exception text.

### Performance
- Cache result column types and add a stack-buffer fast path for string-rendered
  types (HUGEINT, DECIMAL, UUID, DATE/TIME/TIMESTAMP, ENUM), cutting per-cell
  allocations (~3.6x faster conversion of large results of these types). The
  appender also skips a per-cell type-id lookup.

## [0.4.0] - 2026-06-21

### Added
- `GEOMETRY` columns now return WKB bytes as an uppercase hex string instead of `NULL`
  (round-trips via `ST_GeomFromHEXWKB()`; use `ST_AsText()` for WKT).
- `duckdbTableNames(string $query, bool $qualified = false)` returns the tables a
  query references, using DuckDB's parser.
- `duckdbLastProfile()` returns the last query's profiling tree (operator timings,
  cardinalities) as a nested array, or `null` until `PRAGMA enable_profiling` is set.

### Fixed
- A connection that fails because the database path can't be resolved no longer
  reports it as an `open_basedir` denial; the two cases now give distinct messages.

## [0.3.0] - 2026-06-20

### Added
- Set DuckDB config options on the DSN (`duckdb:file.db;access_mode=read_only;memory_limit=2GB`)
  or with a `PDO::DUCKDB_ATTR_CONFIG` array. `open_basedir` still disables external
  file access whatever you pass.
- `getColumnMeta()` returns the real DuckDB type per column, with `precision` and
  `scale` for `DECIMAL`.
- The appender accepts PHP arrays for `LIST`, `ARRAY`, `STRUCT`, and `MAP` columns.
- `duckdbAppender()` takes an optional column list (`duckdbAppender($table, $schema, $columns)`);
  omitted columns fall back to their `DEFAULT`.
- Stream large queries instead of buffering them in memory with `PDO::DUCKDB_ATTR_UNBUFFERED`.

### Fixed
- Reading an empty `LIST`, `ARRAY`, or `MAP` no longer crashes.
- `TIMESTAMP_S`/`TIMESTAMP_MS`/`TIMESTAMP_NS`, `TIME_NS`, `UNION`, and `VARINT`
  columns now return their value instead of `NULL`.

### Security
- Bounds-check the result decoder against malformed storage files: a `UNION`
  tag, a `DECIMAL` internal-width, a zero-length `BIT`, and `LIST`/`MAP`
  `{offset,length}` entries are validated before use, so a crafted `.duckdb`
  file can no longer drive an out-of-bounds read on fetch. Not reachable from
  ordinary SQL or user rows.

## [0.2.1] - 2026-06-18

### Fixed
- Linux prebuilt binaries are now self-contained. The 0.2.0 Linux `.so` failed
  to load on a clean host (`undefined symbol:
  _ZTVN10__cxxabiv120__function_type_infoE`) because the gcc C-driver link
  ignored the g++-only `-static-libstdc++` flag; the build now links static
  `libstdc++`/`libgcc_eh` explicitly. macOS and Windows were unaffected. The
  broken 0.2.0 Linux assets were removed, so 0.2.0 pins fall back to a source
  build on Linux.

## [0.2.0] - 2026-06-18

### Added
- Prebuilt binaries are now published with each release, so
  `pie install iliaal/pdo_duckdb` installs a ready-to-use extension with no
  local DuckDB library or build toolchain. Coverage: Linux glibc x86_64 and
  arm64, macOS Apple Silicon (arm64), and Windows x64 (thread-safe and
  non-thread-safe). PIE falls back to a source build when no prebuilt matches.
- `--with-pdo-duckdb-static=DIR` configure mode, which statically links
  DuckDB's static-libs bundle into a self-contained extension (how the Linux
  and macOS prebuilts are built; the Windows package bundles `duckdb.dll`).

## [0.1.0] - 2026-06-18

Initial release. A PDO driver for DuckDB.

### Added
- Connect to a file-backed or in-memory DuckDB database through the standard PDO
  API: `new PDO('duckdb:…')` and, on PHP 8.4+, `PDO::connect('duckdb:…')`.
- Prepared statements with positional `?` and named `:name` placeholders
  (rewritten to DuckDB `$N`; a repeated `:name` binds once).
- Result decoding via DuckDB's data-chunk/vector API: native scalars map to PHP
  `int`/`float`/`string`/`bool`; `UBIGINT`/`HUGEINT`/`DECIMAL`/temporal/`UUID`/
  `ENUM`/`BIT` and nested `LIST`/`ARRAY`/`STRUCT`/`MAP` render to their canonical
  string form. `execute()` materializes the result; rows are then fetched chunk
  by chunk.
- `Pdo\Duckdb\Appender` (via `PDO::duckdbAppender()`) for fast bulk inserts over
  DuckDB's native appender. It validates the whole row before appending and is
  marked unusable after a failed append/flush/close, per DuckDB's contract. On
  PHP 8.4+ the method lives on a driver-specific `Pdo\Duckdb` subclass.
- Transactions (`beginTransaction`/`commit`/`rollBack`), `PDO::quote()`, and
  DuckDB extension loading through ordinary SQL (`LOAD`/`INSTALL`).
- PHP 8.1 through 8.5 support.

### Security
- When `open_basedir` is set, the connection disables DuckDB's external SQL file
  access (`read_csv`/`COPY`/`ATTACH`/httpfs) via `enable_external_access=false`,
  fails closed if it cannot be applied, and re-enforces the sandbox on the live
  connection at every SQL entry point, which covers persistent-connection reuse
  and `open_basedir` tightened mid-request after a connection opened.
- Embedded NUL bytes in SQL (`query`/`prepare`/`exec`) and in `duckdbAppender()`
  table/schema names are rejected, rather than silently truncating the statement
  or identifier at the NUL.

[Unreleased]: https://github.com/iliaal/pdo_duckdb/compare/0.10.3...HEAD
[0.10.3]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.10.3
[0.10.2]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.10.2
[0.10.1]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.10.1
[0.10.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.10.0
[0.9.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.9.0
[0.8.1]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.8.1
[0.8.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.8.0
[0.7.1]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.7.1
[0.7.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.7.0
[0.6.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.6.0
[0.5.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.5.0
[0.4.1]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.4.1
[0.4.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.4.0
[0.3.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.3.0
[0.2.1]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.2.1
[0.2.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.2.0
[0.1.0]: https://github.com/iliaal/pdo_duckdb/releases/tag/0.1.0
