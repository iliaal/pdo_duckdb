<?php
/* Counts the $symbols that pdo_duckdb.so called while a child process appended
 * $value to a $type column: glibc binds a symbol at its first call and
 * LD_DEBUG=bindings logs that. */
function symbols_called(string $symbols, string $type, array $value): int
{
    $code = '$db = PHP_VERSION_ID >= 80400 ? PDO::connect("duckdb::memory:") : new PDO("duckdb::memory:");'
        . '$db->exec("CREATE TABLE t (c " . $argv[1] . ")"); $app = $db->duckdbAppender("t");'
        . '$value = unserialize($argv[2]); fwrite(STDERR, "\nappend start\n");'
        . 'try { $app->appendRow($value); } catch (ValueError $e) {} fwrite(STDERR, "\nappend end\n");';
    $process = proc_open(
        escapeshellarg(PHP_BINARY) . ' ' . getenv('TEST_PHP_EXTRA_ARGS') . ' -r ' . escapeshellarg($code)
            . ' ' . escapeshellarg($type) . ' ' . escapeshellarg(serialize($value)),
        [1 => ['pipe', 'w'], 2 => ['pipe', 'w']],
        $pipes,
        null,
        ['LD_DEBUG' => 'bindings'] + getenv()
    );
    $log = stream_get_contents($pipes[2]);
    stream_get_contents($pipes[1]);
    if (proc_close($process) !== 0 || !preg_match('/^append start$(.*)^append end$/ms', $log, $append)) {
        throw new RuntimeException("child failed for $type: " . substr($log, -500));
    }
    return preg_match_all('/binding file \S*pdo_duckdb\.so .* symbol .(?:' . $symbols . ')/', $append[1]);
}

/* 1 if the append built a DOUBLE value, else 0. */
function doubles_built(string $type, array $value): int
{
    return symbols_called('duckdb_create_double', $type, $value);
}
