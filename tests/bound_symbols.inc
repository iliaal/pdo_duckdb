<?php
/* Fetches SELECT $expr, after running $setup, in a child process and returns how many of the symbols
 * matching $symbols pdo_duckdb.so called during the fetch. glibc binds a
 * symbol at its first call and LD_DEBUG=bindings logs that. Always 0 where the
 * loader doesn't log it: other systems, static DuckDB builds and -z now. */
function pdo_duckdb_symbols_called(string $symbols, string $expr, bool $native, string $setup = ''): int
{
    $code = '$db = new PDO("duckdb::memory:", null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => (bool) $argv[2]]);'
        . ' if ($argv[3] !== "") $db->exec($argv[3]); $s = $db->query("SELECT " . $argv[1]);'
        . ' fwrite(STDERR, "\nfetch start\n"); $s->fetchColumn(); fwrite(STDERR, "\nfetch end\n");';
    $process = proc_open(
        escapeshellarg(PHP_BINARY) . ' ' . getenv('TEST_PHP_EXTRA_ARGS') . ' -r ' . escapeshellarg($code)
            . ' ' . escapeshellarg($expr) . ' ' . (int) $native . ' ' . escapeshellarg($setup),
        [1 => ['pipe', 'w'], 2 => ['pipe', 'w']],
        $pipes,
        null,
        ['LD_DEBUG' => 'bindings'] + getenv()
    );
    $log = stream_get_contents($pipes[2]);
    stream_get_contents($pipes[1]);
    if (proc_close($process) !== 0 || !preg_match('/^fetch start$(.*)^fetch end$/ms', $log, $fetch)) {
        throw new RuntimeException("child failed for $expr: " . substr($log, -500));
    }
    return preg_match_all('/binding file \S*pdo_duckdb\.so .* symbol .(?:' . $symbols . ')/', $fetch[1]);
}

/* Counts the DuckDB value renderers: duckdb_get_varchar() for a scalar,
 * Value::DefaultCastAs() for a nested value. */
function pdo_duckdb_value_renderers_called(string $expr, bool $native = false): int
{
    return pdo_duckdb_symbols_called('duckdb_get_varchar|_ZNK6duckdb5Value13DefaultCastAs', $expr, $native);
}
