# Security policy

pdo_duckdb is a PDO driver exposing DuckDB, an in-process analytical
database, to PHP through the standard PDO API. The realistic threat
surface is SQL reaching the DuckDB engine, opening untrusted `.db`
files or DSN config options (DuckDB can read and write local files and
load extensions), and the C-to-DuckDB-C-API marshaling boundary in the
driver.

## Supported versions

| Version | Supported          |
|---------|--------------------|
| 0.7.x   | :white_check_mark: |

Pre-1.0: the current minor gets security fixes, and the API may still
move between minors until 1.0.

## Reporting a vulnerability

**Do not file a public GitHub issue for security vulnerabilities.**

Use GitHub's private security advisory feature at
<https://github.com/iliaal/pdo_duckdb/security/advisories/new>
or email Ilia Alshanetsky <ilia@ilia.ws> directly.

Please include:

- Affected pdo_duckdb version (`php -r 'echo phpversion("pdo_duckdb");'`)
- DuckDB library version. Prebuilt binaries statically link a pinned
  DuckDB; source builds use your system libduckdb.
- PHP version (`php -v`)
- A minimal reproducing case (PHP code plus the DSN, query, or `.db`
  fixture that triggers it, small enough to inline in the report)
- Impact: crash / RCE / info disclosure / DoS / etc.
- Whether you've coordinated disclosure with anyone else

Acknowledgement within 7 days, fix or status update within 30. Once a
fix is released the advisory becomes public.

## Scope

In scope:

- Crashes, memory corruption, or read-after-free in the driver's own
  code (`pdo_duckdb.c`, `duckdb_driver.c`, `duckdb_statement.c`,
  `duckdb_appender.c`) reachable through PDO: `PDO::__construct` with a
  `duckdb:` DSN, `query()`, `prepare()`/`execute()` with bound
  parameters, `getColumnMeta()`, and the driver methods
  `duckdbAppender()`, `duckdbTableNames()`, `duckdbLastProfile()`.
- Type-conversion and appender bugs (`Pdo\Duckdb\Appender::appendRow()`
  and the DuckDB-value-to-PHP marshaling) when a result or bound
  parameter declares unusual types, widths, or NULL patterns.
- `open_basedir` bypasses. On the database file, the driver runs the
  `duckdb:` DSN path through `php_check_open_basedir()` before opening
  it. On Linux and macOS it also checks the database file and the `.wal`
  files next to it each time DuckDB opens, creates, renames or removes one.
  When `open_basedir` is set, it applies a locked DuckDB sandbox
  profile: it sets `enable_external_access=false`, rejects or clears path
  allowlists (leaving `temp_directory` empty so DuckDB can't seed a permanent
  allowlist from it), disables extension auto-install/load, and locks runtime
  configuration. The sandbox blocks `read_csv`, `COPY`, `ATTACH`, downloaded
  extensions, and extension files, including paths inside `open_basedir`;
  only the files of the databases a connection has open stay readable. If
  `open_basedir` is re-narrowed after the sandbox is applied, the driver fails
  closed, because DuckDB freezes the allowlists. `LOAD` still works for an
  extension compiled into DuckDB, such as `json`, because it doesn't cross a
  filesystem boundary. A bypass of either filesystem gate is in scope.
- Parameter-binding flaws that break the prepared-statement boundary (a
  bound value altering statement structure).
- Arginfo / ZPP mismatches that cause undefined behavior reachable from
  PHP.

Out of scope:

- SQL injection in application code. Prepared statements are supported;
  concatenating user input into SQL is the application's
  responsibility, not a driver bug.
- Vulnerabilities in DuckDB itself. Report those to the DuckDB project.
  Prebuilt binaries statically link a pinned DuckDB release, so a
  DuckDB-side fix ships here as a rebuild once upstream releases it.
- Consequences of deliberately opening an untrusted `.db` file with
  file access enabled, or loading a DuckDB extension, when
  `open_basedir` is not set. Treat an untrusted database file as any
  other untrusted input and constrain it at the application layer.
- Isolation between PDO persistent handles with the same DSN. Persistence
  reuses the DuckDB connection/session by design, so catalog state,
  attachments, and `SET` options can survive across requests in the same
  PHP process.
- On macOS, Windows, and Linux without `/proc`: a link swapped in between the
  `open_basedir` check of a database file and DuckDB's use of it. Windows also
  follows links created after the database was opened. Keep every writable path
  component there under trusted, non-writable directory ancestry. On Linux with
  `/proc` DuckDB works on the file that was checked, so a bypass is in scope.
- Extensions already `LOAD`ed before `open_basedir` is tightened. Escalate
  disables auto-install/load and external access but cannot unload in-process
  extension code; set `open_basedir` before untrusted SQL or `LOAD`.
