--TEST--
pdo_duckdb: running out of memory while a nested ENUM label is copied leaks no label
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
/* The leak itself shows under LeakSanitizer, in the child's output. */
$child = <<<'PHP'
$db = new PDO('duckdb::memory:;threads=1');
$db->exec("CREATE TYPE long_label AS ENUM (SELECT repeat('x', 4000000))");
$stmt = $db->query("SELECT [enum_first(NULL::long_label)::long_label]");
register_shutdown_function(function () {
    global $db, $stmt;
    ini_set('memory_limit', '-1');
    echo preg_replace('/ of \d+ bytes exhausted.*/s', ' exhausted', error_get_last()['message'] ?? 'no error'), "\n";
    $stmt = null;
    echo $db->query('SELECT 1')->fetchColumn(), "\n";
});
ini_set('memory_limit', (string) (memory_get_usage(true) + 1000000));
$stmt->fetchColumn();
PHP;
$process = proc_open(
    escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS') . ' -d display_errors=0 -d log_errors=0 -r '
        . escapeshellarg($child),
    [1 => ['pipe', 'w'], 2 => ['redirect', 1]],
    $pipes,
    null,
    ['USE_ZEND_ALLOC' => '0', 'USE_TRACKED_ALLOC' => '1'] + getenv()
);
echo stream_get_contents($pipes[1]);
proc_close($process);
?>
--EXPECT--
Allowed memory size exhausted
1
