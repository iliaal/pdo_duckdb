--TEST--
pdo_duckdb: deferred OOM stops SQL planning and expansion before native execution
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
require __DIR__ . '/duckdb_v2.inc';
$v2 = pdo_duckdb_v2_headers();
$db = new PDO('duckdb::memory:;threads=1');
foreach ([
    ['SELECT ?,?', [7, 8], ['7', '8']],
    ['SELECT :p,:p', ['p' => 'a'], ['a', 'a']],
    ['SELECT :a,:b', ['a' => 'x', 'b' => 'y'], ['x', 'y']],
    ['SELECT $1,$1', [7], ['7', '7']],
] as [$sql,$args,$expected]) {
    $st = $db->prepare($sql);
    $st->execute($args);
    if ($st->fetch(PDO::FETCH_NUM) !== $expected) die("bad plan control: $sql\n");
}
$st = $db->prepare('ATTACH :p AS child /* ordinary tail */');
$st->execute(['p' => ':memory:']);
if ($db->query("SELECT count(*) FROM duckdb_databases() WHERE database_name='child'")->fetchColumn() !== 1) {
    die("bad attach control\n");
}
$db->exec('DETACH child');
$attach = "ATTACH (CASE WHEN length(:p || :p || :p || :p || :p || :p)>0 THEN ':memory:' ELSE ':memory:' END) AS child";
foreach ($v2 ? ['plain' => 'text', 'quoted' => "t'e", 'nul' => "t\0e"] : [] as $kind => $value) {
    $st = $db->prepare($attach);
    $st->execute(['p' => $value]);
    if ($db->query("SELECT count(*) FROM duckdb_databases() WHERE database_name='child'")->fetchColumn() !== 1) {
        die("bad expansion control: $kind\n");
    }
    $db->exec('DETACH child');
}
if ($v2) {
    $st = $db->prepare(str_replace('length(', 'octet_length(', $attach));
    $st->bindValue(':p', "\xff\0", PDO::PARAM_LOB);
    $st->execute();
    if ($db->query("SELECT count(*) FROM duckdb_databases() WHERE database_name='child'")->fetchColumn() !== 1) {
        die("bad BLOB expansion control\n");
    }
    $db->exec('DETACH child');
}
echo "controls ok\n";
if (PHP_OS_FAMILY !== 'Linux' || ini_get('memory_hard_limit_percent') === false) {
    echo "Not applicable: deferred tracked allocator unavailable\n";
    return;
}
if (!function_exists('proc_open') || getenv('TEST_PHP_EXTRA_ARGS') === false) {
    die("subprocess test unavailable\n");
}
$env = getenv();
$env['USE_ZEND_ALLOC'] = '0';
$env['USE_TRACKED_ALLOC'] = '1';
function runChild(string $cmd, array $env): array {
    $proc = proc_open($cmd, [1 => ['pipe', 'w'], 2 => ['redirect', 1]], $pipes, null, $env);
    $out = stream_get_contents($pipes[1]);
    fclose($pipes[1]);
    return [proc_close($proc), $out];
}
$php = escapeshellarg(getenv('TEST_PHP_EXECUTABLE')) . ' ' . getenv('TEST_PHP_EXTRA_ARGS')
     . ' -d memory_limit=-1 -d memory_hard_limit_percent=110';
[$rc,$out] = runChild($php . ' -r ' . escapeshellarg('echo ini_get("memory_hard_limit_percent") === "110" && memory_get_usage(true) > 0 ? "tracked" : "broken";'), $env);
if ($rc !== 0 || $out !== 'tracked') die("allocator probe failed: $rc $out\n");
$child = <<<'PHP'
[$_, $kind, $n, $margin] = $argv;
$n = (int)$n;
$db = new PDO('duckdb::memory:;threads=1');
$expand = in_array($kind, ['plain','quoted','nul','blob','tail'], true);
if ($kind === 'tail') {
    $stmt = $db->prepare('ATTACH :p AS child /*' . str_repeat('x', $n) . '*/');
    $stmt->bindValue(':p', ':memory:', PDO::PARAM_STR);
} elseif ($expand) {
    $length = $kind === 'blob' ? 'octet_length' : 'length';
    $stmt = $db->prepare("ATTACH (CASE WHEN $length(:p || :p || :p || :p || :p || :p)>0 THEN ':memory:' ELSE ':memory:' END) AS child");
    $value = str_repeat(match($kind) {'plain'=>'x','quoted'=>"'",'nul'=>"\0",'blob'=>"\xff"}, $n);
    $stmt->bindValue(':p', $value, $kind === 'blob' ? PDO::PARAM_LOB : PDO::PARAM_STR);
} elseif ($kind === 'nativequoted') {
    $sql = 'SELECT $"' . str_repeat('x', $n) . '"';
} else {
    $prefix = match($kind) {'pos'=>'?,','named'=>':x,','native'=>'$1,','unique'=>null};
    $sql = 'SELECT ' . ($prefix === null
        ? implode(',', array_map(fn($i)=>':x'.$i, range(1,$n))).','
        : str_repeat($prefix,$n)) . '0';
}
register_shutdown_function(static function() use($db) {
    ini_set('memory_limit','-1');
    // Check the same connection and a new prepare, not just process survival.
    $attached = $db->query("SELECT count(*) FROM duckdb_databases() WHERE database_name='child'")->fetchColumn();
    $retry = $db->prepare('SELECT :p');
    $retry->execute(['p' => 'recovered']);
    echo "\nattached=$attached\n", $retry->fetchColumn() === 'recovered' ? "shutdown ok\n" : "shutdown bad\n";
});
if (ini_set('memory_limit',(string)(memory_get_usage(true)+(int)$margin)) === false) exit(42);
echo "operation reached\n";
if ($expand) $stmt->execute();
else $stmt = $db->prepare($sql);
echo "unexpected success\n";
PHP;
$cases = [
    ['pos',4096,98304], ['pos',8192,262144], ['named',4096,65536],
    ['native',4096,65536], ['unique',4096,65536], ['unique',4096,98304], ['unique',8192,131072],
    ['nativequoted',65536,32768],
    ['tail',32768,32768], ['tail',65536,65536],
];
// DuckDB 1.5 rejects expression-valued ATTACH paths. Its native plan and
// simple parameterized ATTACH tail cases above are still covered.
if ($v2) {
    array_push($cases, ['plain',8192,32768], ['plain',32768,98304],
        ['quoted',16384,65536], ['nul',16384,65536], ['blob',16384,65536]);
}
foreach ($cases as [$kind,$n,$margin]) {
    // The larger unique-name table can grow by 80 KiB in one allocation on
    // debug PHP. Leave enough hard-limit headroom for that allocation to queue
    // the soft fatal rather than abort immediately. The soft limit is unchanged.
    $hardLimit = $kind === 'unique' && $n === 8192 ? 150 : 110;
    [$rc,$out] = runChild($php . " -d memory_hard_limit_percent=$hardLimit -r " . escapeshellarg($child) . ' -- '
        . escapeshellarg($kind) . " $n $margin", $env);
    if ($rc !== 255 || !str_contains($out,"operation reached\n") ||
        !str_contains($out,'Allowed memory size') || !str_contains($out,"attached=0\nshutdown ok\n")
        || str_contains($out,'unexpected success')) {
        die("FAIL $kind $n $margin rc=$rc\n$out\n");
    }
}
echo "deferred OOM cleanup ok\n";
?>
--EXPECTREGEX--
controls ok
(?:deferred OOM cleanup ok|Not applicable: deferred tracked allocator unavailable)
