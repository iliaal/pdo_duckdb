--TEST--
pdo_duckdb: native enum dictionary collection keeps an interrupted fetch destroyable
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
$child = <<<'PHP'
$reserve = str_repeat('r', 1024*1024);
$db = new PDO('duckdb::memory:;threads=1', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
// Nulls and long labels exercise validity and byte-length copying at OOM.
$sql = "list_transform(range(1000000), lambda j: CASE WHEN j%4=0 THEN NULL ELSE 'READY-FOR-DISPATCH-2026-12-31' END::ENUM('READY-FOR-DISPATCH-2026-12-31'))";
$st = $db->query("SELECT [7] AS ready, 7 AS bound, $sql AS exhausted");
$bound = 'unchanged';
$row = 'unassigned';
$st->bindColumn(2, $bound, PDO::PARAM_STR);
register_shutdown_function(function () {
    global $reserve,$st,$db,$row,$bound;
    $reserve = null;
    $error = error_get_last();
    if (!$error || !str_contains($error['message'], 'Allowed memory size')) return;
    if ($row !== 'unassigned' || $bound !== 'unchanged') {
        echo "partial row exposed\n";
        return;
    }
    $st = null;
    $db = null;
    echo "clean shutdown\n";
});
echo "fetching\n";
$row = $st->fetch(PDO::FETCH_NUM);
echo "unexpected success\n";
PHP;
$php = escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS');
$env = getenv();
if (($env['USE_ZEND_ALLOC'] ?? '') !== '0' || ($env['USE_TRACKED_ALLOC'] ?? '') !== '1') $env['USE_ZEND_ALLOC'] = '1';
foreach (['ENUM'] as $type) {
    $cmd = $php . ' -d memory_limit=32M -d display_errors=1 -r ' . escapeshellarg($child) . ' -- ' . $type;
    $proc = proc_open($cmd,[1=>['pipe','w'],2=>['redirect',1]],$pipes,null,$env);
    $output = stream_get_contents($pipes[1]);
    fclose($pipes[1]);
    $status = proc_close($proc);
    if ($status !== 255 || !str_contains($output,"fetching\n") || !str_contains($output,'Allowed memory size')
        || !str_contains($output,"clean shutdown\n") || str_contains($output,'unexpected success')) throw new Exception("$type exit $status: $output");
    echo "$type OOM cleanup OK\n";
}
?>
--EXPECT--
ENUM OOM cleanup OK
