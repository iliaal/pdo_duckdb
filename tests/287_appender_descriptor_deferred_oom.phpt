--TEST--
pdo_duckdb: appender descriptor construction stops on a queued memory-limit error
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:;threads=1') : new PDO('duckdb::memory:;threads=1');
$db->exec('CREATE TABLE t (a INTEGER, b INTEGER[][], c INTEGER[2], d STRUCT(x INTEGER[]), e MAP(VARCHAR,INTEGER[]))');
$app = $db->duckdbAppender('t');
$app->appendRow(7, [[1,2],[]], [3,4], ['x'=>[5]], ['x'=>[6]]);
$app->close();
if ($db->query('SELECT a+b[1][1]+c[2]+d.x[1]+e[\'x\'][1] FROM t')->fetchColumn() !== 23) {
    die("ordinary append failed\n");
}
echo "ordinary append ok\n";
if (PHP_OS_FAMILY !== 'Linux' || ini_get('memory_hard_limit_percent') === false) {
    echo "Not applicable: deferred tracked allocator unavailable\n";
    return;
}
if (!function_exists('proc_open') || getenv('TEST_PHP_EXTRA_ARGS') === false) die("subprocess test unavailable\n");
$env = getenv();
$env['USE_ZEND_ALLOC'] = '0';
$env['USE_TRACKED_ALLOC'] = '1';
function descriptorChild(string $cmd, array $env): array {
    $p = proc_open($cmd, [1 => ['pipe', 'w'], 2 => ['redirect', 1]], $pipes, null, $env);
    $out = stream_get_contents($pipes[1]);
    fclose($pipes[1]);
    return [proc_close($p), $out];
}
$php = escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS') . ' -d memory_limit=-1';
[$rc,$out] = descriptorChild($php . ' -r ' . escapeshellarg('echo memory_get_usage(true)>0 ? "tracked" : "broken";'), $env);
if ($rc !== 0 || $out !== 'tracked') die("allocator probe failed: $rc $out\n");
$child = <<<'PHP'
[$_, $kind, $count, $margin] = $argv;
$n = (int)$count;
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:;threads=1') : new PDO('duckdb::memory:;threads=1');
$cols = match($kind) {
    'scalar' => implode(',', array_map(fn($i)=>"c$i INTEGER", range(1,$n))),
    'list' => implode(',', array_map(fn($i)=>"c$i INTEGER[][]", range(1,$n))),
    'array' => implode(',', array_map(fn($i)=>"c$i INTEGER[2][]", range(1,$n))),
    'struct' => 'c STRUCT(' . implode(',', array_map(fn($i)=>"f$i INTEGER[]", range(1,$n))) . ')',
    'map' => implode(',', array_map(fn($i)=>"c$i MAP(INTEGER,INTEGER[])", range(1,$n))),
};
$db->exec("CREATE TABLE t ($cols)");
$db->exec('CREATE TABLE recovery (x INTEGER)');
unset($cols);
// Warm method lookup before setting the limit.
$a = $db->duckdbAppender('recovery');
unset($a);
register_shutdown_function(static function() use($db) {
    ini_set('memory_limit', '-1');
    $a = $db->duckdbAppender('recovery');
    $a->appendRow(42);
    $a->close();
    echo "\nshutdown=" . $db->query('SELECT x FROM recovery')->fetchColumn() . "\n";
});
if (ini_set('memory_limit', (string)(memory_get_usage(true)+(int)$margin)) === false) exit(42);
echo "constructing\n";
$a = $db->duckdbAppender('t');
echo "unexpected success\n";
PHP;
foreach ([
    ['scalar',512,16384,110],
    ['list',512,32768,110], ['list',512,65536,110],
    ['array',512,65536,110],
    ['map',512,32768,110], ['map',512,98304,110],
    ['struct',512,32768,110],
    // The first child's pointer table can queue the soft fatal before the
    // generously sized second table would hit the hard limit.
    ['struct',8192,32768,125],
    ['struct',4096,65536,125],
] as [$kind,$n,$margin,$hard]) {
    [$rc,$out] = descriptorChild($php . " -d memory_hard_limit_percent=$hard -r " . escapeshellarg($child)
        . " -- $kind $n $margin", $env);
    if ($rc !== 255 || !str_contains($out,"constructing\n") ||
        !str_contains($out,'Allowed memory size') || !str_contains($out,"shutdown=42\n") ||
        str_contains($out,'unexpected success')) {
        die("FAIL $kind $n $margin rc=$rc\n$out\n");
    }
}
echo "deferred OOM cleanup ok\n";
?>
--EXPECTREGEX--
ordinary append ok
(?:deferred OOM cleanup ok|Not applicable: deferred tracked allocator unavailable)
