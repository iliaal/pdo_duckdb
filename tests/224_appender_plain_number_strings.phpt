--TEST--
pdo_duckdb: Appender skips the CAST probe only for plain DECIMAL, DOUBLE and FLOAT number strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
// Plain numbers append without the probe. Strings just outside the plain
// shape still take the probe: castable ones append, and uncastable ones throw
// the probe's error without invalidating the appender or its buffered rows.
$cases = [
    ['DECIMAL(4,1)', ['999.9', '-999.9', '0', '-0', '0.5', '007.5', '12', '9.95', '.5', '5.', '+1.5', '1e2'],
        ['9999.9', '-9999', '999.95', '1.x', 'x.1', '1..5', '-', '.', '--1', '']],
    ['DECIMAL(3,3)', ['0.123', '-.5', '0'], ['1.000', '1']],
    ['DECIMAL(18,0)', ['123456789012345678', '-1', '1.5'], ['1234567890123456789', '1.x']],
    ['DECIMAL(38,10)', [str_repeat('9', 28) . '.' . str_repeat('9', 10), '-0.0000000001'],
        [str_repeat('9', 29) . '.5', '1.' . str_repeat('9', 10) . '5x']],
    ['FLOAT', [str_repeat('9', 38), '-' . str_repeat('9', 38) . '.5', '1.5', '0.' . str_repeat('0', 60) . '1',
        '3.' . str_repeat('1', 200), '1e3', '+1.5'],
        [str_repeat('9', 39), '-' . str_repeat('9', 39), '1.5x', 'abc']],
    ['DOUBLE', ['-0.5', str_repeat('9', 38) . '.5', '1e300'], ['1.5.5', '1e999', '1-']],
];
foreach ($cases as [$type, $good, $bad]) {
    $db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
    $db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $db->exec("CREATE TABLE t (id INTEGER, v $type)");
    $app = $db->duckdbAppender('t');
    $id = 0;
    foreach ($good as $value) {
        $app->appendRow(++$id, $value);
    }
    foreach ($bad as $value) {
        try {
            $app->appendRow(++$id, $value);
            echo "$type ", var_export($value, true), ": accepted\n";
        } catch (PDOException $e) {
            $probe = str_contains($e->getMessage(), 'SELECT CAST(? AS ') ? 'probe' : 'native';
            echo "$type ", var_export($value, true), ": $probe\n";
        }
    }
    $app->appendRow(++$id, $good[0]);
    $app->close();
    $rows = $db->query('SELECT id, v::VARCHAR FROM t ORDER BY id')->fetchAll(PDO::FETCH_NUM);
    echo "$type: ", implode(' ', array_map(fn ($r) => "$r[0]=$r[1]", $rows)), "\n";
}
?>
--EXPECT--
DECIMAL(4,1) '9999.9': probe
DECIMAL(4,1) '-9999': probe
DECIMAL(4,1) '999.95': probe
DECIMAL(4,1) '1.x': probe
DECIMAL(4,1) 'x.1': probe
DECIMAL(4,1) '1..5': probe
DECIMAL(4,1) '-': probe
DECIMAL(4,1) '.': probe
DECIMAL(4,1) '--1': probe
DECIMAL(4,1) '': probe
DECIMAL(4,1): 1=999.9 2=-999.9 3=0.0 4=0.0 5=0.5 6=7.5 7=12.0 8=10.0 9=0.5 10=5.0 11=1.5 12=100.0 23=999.9
DECIMAL(3,3) '1.000': probe
DECIMAL(3,3) '1': probe
DECIMAL(3,3): 1=.123 2=-.500 3=.000 6=.123
DECIMAL(18,0) '1234567890123456789': probe
DECIMAL(18,0) '1.x': probe
DECIMAL(18,0): 1=123456789012345678 2=-1 3=2 6=123456789012345678
DECIMAL(38,10) '99999999999999999999999999999.5': probe
DECIMAL(38,10) '1.99999999995x': probe
DECIMAL(38,10): 1=9999999999999999999999999999.9999999999 2=-0.0000000001 5=9999999999999999999999999999.9999999999
FLOAT '999999999999999999999999999999999999999': accepted
FLOAT '-999999999999999999999999999999999999999': accepted
FLOAT '1.5x': probe
FLOAT 'abc': probe
FLOAT: 1=1e+38 2=-1e+38 3=1.5 4=0.0 5=3.1111112 6=1000.0 7=1.5 8=inf 9=-inf 12=1e+38
DOUBLE '1.5.5': probe
DOUBLE '1e999': accepted
DOUBLE '1-': probe
DOUBLE: 1=-0.5 2=1e+38 3=1e+300 5=inf 7=-0.5
