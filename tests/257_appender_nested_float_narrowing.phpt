--TEST--
pdo_duckdb: nested FLOAT elements are narrowed before DuckDB sees them, with the same bits as its cast
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs the glibc loader');
require __DIR__ . '/257_appender_nested_float_narrowing.inc';
if (doubles_built('STRUCT(x DOUBLE)', ['x' => 1e100]) !== 1) {
    die('skip the loader does not log calls between the driver and DuckDB');
}
?>
--FILE--
<?php
require __DIR__ . '/257_appender_nested_float_narrowing.inc';

// A DOUBLE in a FLOAT slot makes DuckDB cast it, one element at a time.
$cases = [
    ['FLOAT[]', [1.5], 0],
    ['FLOAT[2]', [0.1, -0.1], 0],
    ['FLOAT[][]', [[1e-50]], 0],
    ['STRUCT(x FLOAT)', ['x' => 3.4028235677973362e38], 0],
    ['MAP(VARCHAR, FLOAT)', ['x' => -INF], 0],
    ['FLOAT[]', [NAN], 0],
    ['FLOAT[]', [3.4028235677973366e38], 1],
    ['FLOAT[]', [-1e100], 1],
    ['STRUCT(x DOUBLE)', ['x' => 1.5], 1],
];
foreach ($cases as [$type, $value, $want]) {
    $got = doubles_built($type, $value);
    if ($got !== $want) {
        echo "$type ", var_export($value, true), ": built $got DOUBLE values, expected $want\n";
    }
}

$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec('CREATE TYPE score AS FLOAT');
$db->exec('CREATE TABLE t (id INTEGER, d DOUBLE, f FLOAT[], s score[], dd DOUBLE[])');
// Ties to even on both sides, the smallest FLOAT and half of it, a double rounding trap, signed zero.
$values = [0.1, -0.1, 1 + 2 ** -24, 1 + 3 * 2 ** -24, 1 + 2 ** -24 + 2 ** -52, 2 ** -149, 2 ** -150,
    2 ** -150 * (1 + 2 ** -52), 1.1754943508222875e-38, 3.4028235677973362e38, -3.4028235677973362e38,
    0.0, -0.0, INF, -INF, 16777217.0, 5e-324];
$app = $db->duckdbAppender('t');
foreach ($values as $i => $value) {
    $app->appendRow($i, $value, [$value, null, 1], [$value], [$value]);
}
$app->close();
$rows = $db->query('SELECT d, d::FLOAT, f[1], s[1]::FLOAT, f[2], f[3], dd[1] FROM t ORDER BY id')->fetchAll(PDO::FETCH_NUM);
foreach ($rows as $i => [$d, $cast, $f, $s, $null, $int, $double]) {
    if ([pack('E', $d), pack('E', $values[$i]), pack('E', $cast), pack('E', $cast), null, 1.0]
        !== [pack('E', $values[$i]), pack('E', $double), pack('E', $f), pack('E', $s), $null, $int]) {
        echo json_encode([$i, bin2hex(pack('E', $cast)), bin2hex(pack('E', $f)), bin2hex(pack('E', $s))]), "\n";
    }
}
echo count($rows) === count($values) ? "done\n" : "rows missing\n";
?>
--EXPECT--
done
