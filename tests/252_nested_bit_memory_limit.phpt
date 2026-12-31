--TEST--
pdo_duckdb: a nested BIT value over the memory_limit ends in PHP's normal fatal error
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
require __DIR__ . '/_bailout_shutdown.inc';
if (!pdo_duckdb_oom_runs_shutdown()) die('skip memory_limit exhaustion exits without shutdown functions');
?>
--FILE--
<?php
/* Some PHP builds kill the process when one allocation passes twice the
 * memory_limit, so the text of each value is longer than that. */
$child = <<<'PHP'
register_shutdown_function(function () {
    ini_set('memory_limit', '-1');
    echo preg_replace('/ of \d+ bytes exhausted.*/s', ' exhausted', error_get_last()['message'] ?? 'no error'), "\n";
});
$shapes = ['[v]', '{a: v}', 'MAP {1: v}', '[v]::BIT[1]'];
$stmt = (new PDO('duckdb::memory:;threads=1', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => (bool) $argv[2]]))
    ->query('SELECT ' . $shapes[(int) $argv[1]] . " FROM (SELECT repeat('1', 10000000)::BIT AS v)");
ini_set('memory_limit', '4M');
$stmt->fetchColumn();
PHP;
$env = getenv();
if (($env['USE_ZEND_ALLOC'] ?? '') !== '0' || ($env['USE_TRACKED_ALLOC'] ?? '') !== '1') {
    $env['USE_ZEND_ALLOC'] = '1';
}
foreach ([false, true] as $native) {
    foreach (['LIST', 'STRUCT', 'MAP', 'ARRAY'] as $kind => $type) {
        $process = proc_open(
            escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS') . ' -d display_errors=0 -d log_errors=0 -r '
                . escapeshellarg($child) . ' -- ' . $kind . ' ' . (int) $native,
            [1 => ['pipe', 'w'], 2 => ['redirect', 1]],
            $pipes,
            null,
            $env
        );
        echo ($native ? "native " : ""), "$type: ", stream_get_contents($pipes[1]);
        echo proc_close($process), "\n";
    }
}
?>
--EXPECT--
LIST: Allowed memory size exhausted
255
STRUCT: Allowed memory size exhausted
255
MAP: Allowed memory size exhausted
255
ARRAY: Allowed memory size exhausted
255
native LIST: Allowed memory size exhausted
255
native STRUCT: Allowed memory size exhausted
255
native MAP: Allowed memory size exhausted
255
native ARRAY: Allowed memory size exhausted
255
