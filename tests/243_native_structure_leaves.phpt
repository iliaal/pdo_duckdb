--TEST--
pdo_duckdb: native structured fetches give leaves their scalar mapping and share one type string per column
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$values = [
    'UBIGINT' => ['0', '9223372036854775808', '18446744073709551615'],
    'HUGEINT' => ['-170141183460469231731687303715884105728', '-1', '170141183460469231731687303715884105727'],
    'UHUGEINT' => ['0', '340282366920938463463374607431768211455'],
    'DECIMAL(4,2)' => ['-99.99', '-0.05', '0.05'],
    'DECIMAL(2,2)' => ['-0.99', '0.05'],
    'DECIMAL(9,3)' => ['-999999.999', '0.001'],
    'DECIMAL(18,0)' => ['-999999999999999999', '7'],
    'DECIMAL(38,38)' => ['-0.00000000000000000000000000000000000001', '0.1'],
    'DATE' => ['4000-01-01 (BC)', '0001-01-01 (BC)', '0001-01-01', '9999-12-31', '10000-01-01', 'infinity', '-infinity'],
    'TIME' => ['00:00:00', '10:00:00.1', '23:59:59.999999', '24:00:00'],
    'TIME_NS' => ['00:00:00', '23:59:59.999999999'],
    'TIMETZ' => ['00:00:00+00', '10:00:00.5+05:30', '23:59:59.999999-15:59:59'],
    'INTERVAL' => ['0 days', '-5 days', '1 year -1 month 3 days 10:00:00.5', '-00:00:00.000001'],
    'UUID' => ['00000000-0000-0000-0000-000000000000', '80000000-0000-0000-0000-000000000001'],
    'BIT' => ['0', '10101010', '101010101'],
    'FLOAT' => ['0.1', '-0.0', '3.4028235e38', '1e-45', '-inf'],
    'DOUBLE' => ['0.1', '-0.0', '1.7976931348623157e308', '5e-324', 'inf'],
];
$cells = 0;
foreach ($values as $type => $literals) {
    $rows = implode(',', array_map(fn ($s) => "('$s'::$type)", $literals));
    $db->exec("CREATE OR REPLACE TABLE t AS SELECT v FROM (VALUES (NULL),$rows) s(v)");
    $query = 'SELECT v, [v, NULL], array_value(v, v), {\'a\': v}, row(v), union_value(m := v),'
        . ' CASE WHEN v IS NOT NULL THEN MAP([v], [v]) END, [{\'a\': [v]}] FROM t';
    foreach ($db->query($query, PDO::FETCH_NUM) as $row) {
        $v = $row[0];
        $want = [[$v, null], [$v, $v], ['a' => $v], [$v], ['tag' => 'm', 'value' => $v],
            [['key' => $v, 'value' => $v]], [['a' => [$v]]]];
        foreach ($want as $i => $payload) {
            if ($i === 5 && $v === null) {
                continue;
            }
            $cells++;
            if (serialize($row[$i + 1]->value) !== serialize($payload)) {
                echo "$type shape $i: ", var_export($row[$i + 1]->value, true), "\n";
            }
        }
    }
    foreach ($db->query('SELECT v, v::VARCHAR FROM t', PDO::FETCH_NUM) as [$v, $text]) {
        if (is_string($v) && $v !== $text) {
            echo "$type: $v, expected $text\n";
        }
    }
}
echo "$cells cells\n";

/* A FLOAT keeps its single precision, and NaN stays NaN. */
$leaf = $db->query("SELECT {'f': 0.1::FLOAT, 'd': 0.1::DOUBLE, 'n': 'nan'::FLOAT, 'm': 'nan'::DOUBLE}")->fetchColumn()->value;
var_dump($leaf['f'] === unpack('g', pack('g', 0.1))[1], $leaf['d'] === 0.1, is_nan($leaf['n']), is_nan($leaf['m']));

/* Kept rows hold one copy of the type text, here about 2,000 bytes. */
$name = str_repeat('n', 1950);
$st = $db->query("SELECT {'$name': i} AS s FROM range(1001) r(i)");
$first = $st->fetchColumn();
$kept = [];
$before = memory_get_usage();
while (($s = $st->fetchColumn()) !== false) {
    $kept[] = $s->type;
}
$used = memory_get_usage() - $before;
echo count($kept), ' ', $used < 1000 * 1000 ? 'shared' : "$used bytes", "\n";
var_dump(array_unique($kept) === [$first->type], strlen($first->type) > 1950);
$st = null;
echo strlen($kept[999]) === strlen($first->type) ? "survives the statement\n" : "lost\n";

/* Each execution starts with its own type text, for every column. */
$db->exec("CREATE OR REPLACE TABLE t AS SELECT [1] AS a, {'x': 1::BIGINT} AS b");
$st = $db->prepare('SELECT * FROM t');
foreach ([null, "SELECT [DATE '2020-01-01'] AS a, {'y': 'z'} AS b"] as $next) {
    if ($next) {
        $db->exec("CREATE OR REPLACE TABLE t AS $next");
    }
    $st->execute();
    foreach ($st->fetch(PDO::FETCH_ASSOC) as $column => $cell) {
        echo "$column {$cell->type} ", json_encode($cell->value), "\n";
    }
    $st->closeCursor();
}
?>
--EXPECT--
480 cells
bool(true)
bool(true)
bool(true)
bool(true)
1000 shared
bool(true)
bool(true)
survives the statement
a INTEGER[] [1]
b STRUCT(x BIGINT) {"x":1}
a DATE[] ["2020-01-01"]
b STRUCT(y VARCHAR) {"y":"z"}
