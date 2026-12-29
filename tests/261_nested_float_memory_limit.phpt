--TEST--
pdo_duckdb: a memory_limit error in a nested FLOAT or DOUBLE fetch shuts down cleanly
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
require __DIR__ . '/_bailout_shutdown.inc';
if (!pdo_duckdb_oom_runs_shutdown()) die('skip memory_limit exhaustion exits without shutdown functions');
if (PHP_OS_FAMILY === 'Windows') die('skip escapeshellarg() drops double quotes on Windows');
?>
--FILE--
<?php
/* A leak shows under LeakSanitizer, in the child's output. */
$child = <<<'PHP'
$db = new PDO('duckdb::memory:;threads=1');
$stmt = $db->query("SELECT list((i / 3)::$argv[1]) FROM range(400000) t(i)");
register_shutdown_function(function () {
    global $db, $stmt;
    ini_set('memory_limit', '-1');
    echo preg_replace('/ of \d+ bytes exhausted.*/s', ' exhausted', error_get_last()['message'] ?? 'no error'), "\n";
    $stmt = null;
    echo $db->query('SELECT [1.5::FLOAT]')->fetchColumn(), "\n";
});
ini_set('memory_limit', (string) (memory_get_usage(true) + 1000000));
$stmt->fetchColumn();
PHP;
foreach (['FLOAT', 'DOUBLE'] as $type) {
    $process = proc_open(
        escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS')
            . ' -d display_errors=0 -d log_errors=0 -r ' . escapeshellarg($child) . " $type",
        [1 => ['pipe', 'w'], 2 => ['redirect', 1]],
        $pipes,
        null,
        ['USE_ZEND_ALLOC' => '1'] + getenv()
    );
    echo stream_get_contents($pipes[1]), proc_close($process), "\n";
}
?>
--EXPECT--
Allowed memory size exhausted
[1.5]
255
Allowed memory size exhausted
[1.5]
255
