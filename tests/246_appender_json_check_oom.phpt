--TEST--
pdo_duckdb: appendRow() creates no DuckDB value for malformed JSON, so running out of memory in the error leaks none
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
require __DIR__ . '/_bailout_shutdown.inc';
if (!pdo_duckdb_oom_runs_shutdown()) die('skip memory_limit exhaustion exits without shutdown functions');
$env = getenv();
$env['USE_ZEND_ALLOC'] = '0';
$env['USE_TRACKED_ALLOC'] = '1';
$p = proc_open([PHP_BINARY, '-n', '-r', 'ini_set("memory_limit", "4M"); str_repeat("x", 8 << 20);'],
    [1 => ['pipe', 'w'], 2 => ['redirect', 1]], $pipes, null, $env);
$out = stream_get_contents($pipes[1]);
fclose($pipes[1]);
proc_close($p);
if (!str_contains($out, 'Allowed memory size')) die('skip tracked allocator does not enforce memory_limit');
?>
--FILE--
<?php
/* A PHP that leaves appendRow() at the memory limit skips the cleanup after the
 * JSON check, so the string's value must not exist yet. glibc binds a function
 * at its first call and LD_DEBUG=bindings logs that; where the loader doesn't
 * log it (see bound_symbols.inc), only the error and the kept rows are checked.
 * The deep stack makes the ValueError's trace larger than the memory left. */
$child = <<<'PHP'
$db = new PDO('duckdb::memory:;threads=1');
$db->exec("CREATE TABLE t (v $argv[1])");
$app = $db->duckdbAppender('t');
$app->appendRow(null);
$row = json_decode($argv[2], true);
register_shutdown_function(function () {
    global $app, $db;
    ini_set('memory_limit', '-1');
    fwrite(STDERR, "\nstopped: " . (error_get_last()['message'] ?? 'no error') . "\n");
    $app->appendRow(null);
    $app->close();
    fwrite(STDERR, "\nrows: " . $db->query('SELECT count(*) FROM t')->fetchColumn() . "\n");
});
function append(int $depth): void
{
    global $app, $row;
    if ($depth) {
        append($depth - 1);
        return;
    }
    fwrite(STDERR, "\nappending\n");
    ini_set('memory_limit', (string) (memory_get_usage(true) + 40000));
    $app->appendRow($row);
}
append(1000);
PHP;
$env = ['USE_ZEND_ALLOC' => '0', 'USE_TRACKED_ALLOC' => '1', 'LD_DEBUG' => 'bindings'] + getenv();
$bad = '{"a": 1';
foreach ([
    'JSON' => $bad,
    'JSON[]' => [1, $bad],
    'JSON[2]' => [1, $bad],
    'STRUCT(i INTEGER, j JSON)' => ['i' => 1, 'j' => $bad],
    'MAP(JSON, INTEGER)' => [$bad => 1],
    'MAP(INTEGER, JSON[])' => [1 => [$bad]],
] as $type => $row) {
    $process = proc_open(
        escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS') . ' -d display_errors=0 -r '
            . escapeshellarg($child) . ' -- ' . escapeshellarg($type) . ' ' . escapeshellarg(json_encode($row)),
        [1 => ['pipe', 'w'], 2 => ['pipe', 'w']],
        $pipes,
        null,
        $env
    );
    $log = stream_get_contents($pipes[2]);
    stream_get_contents($pipes[1]);
    $status = proc_close($process);
    if (!preg_match('/^appending$(.*)^stopped: ([^\n]*)$.*^rows: (\d+)$/ms', $log, $m)) {
        throw new Exception("$type exit $status: " . substr($log, -1000));
    }
    $created = preg_match('/binding file \S*pdo_duckdb\.so .* symbol .duckdb_create_varchar/', $m[1]);
    echo "$type: ", preg_replace('/ of \d+ bytes exhausted.*/', ' exhausted', $m[2]), ", $m[3] rows, ",
        $created ? 'string value created' : 'no string value', "\n";
}
?>
--EXPECT--
JSON: Allowed memory size exhausted, 2 rows, no string value
JSON[]: Allowed memory size exhausted, 2 rows, no string value
JSON[2]: Allowed memory size exhausted, 2 rows, no string value
STRUCT(i INTEGER, j JSON): Allowed memory size exhausted, 2 rows, no string value
MAP(JSON, INTEGER): Allowed memory size exhausted, 2 rows, no string value
MAP(INTEGER, JSON[]): Allowed memory size exhausted, 2 rows, no string value
