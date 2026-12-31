--TEST--
pdo_duckdb: a memory_limit error while the Appender builds structs or maps shuts down cleanly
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
/* The first list element is built when the second one runs out of memory. A leak
 * of it shows under LeakSanitizer, in the child's output. */
$child = <<<'PHP'
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->exec("CREATE TABLE t (c $argv[1][])");
$app = $db->duckdbAppender('t');
$text = str_repeat('x', 100);
$app->appendRow([['a' => [$text]]]);
$row = [['a' => [$text]], ['a' => array_fill(0, 400000, $text)]];
register_shutdown_function(function () {
    global $db, $app, $row;
    ini_set('memory_limit', '-1');
    echo preg_replace('/ of \d+ bytes exhausted.*/s', ' exhausted', error_get_last()['message'] ?? 'no error'), "\n";
    $app->appendRow($row)->close();
    echo $db->query("SELECT string_agg(len(c[-1]['a']), ' ') FROM t")->fetchColumn(), "\n";
});
ini_set('memory_limit', (string) (memory_get_usage(true) + 1000000));
$app->appendRow($row);
PHP;
foreach (['STRUCT(a VARCHAR[])', 'MAP(VARCHAR, VARCHAR[])'] as $type) {
    $process = proc_open(
        escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS')
            . ' -d display_errors=0 -d log_errors=0 -r ' . escapeshellarg($child) . ' ' . escapeshellarg($type),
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
1 400000
255
Allowed memory size exhausted
1 400000
255
