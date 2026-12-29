--TEST--
pdo_duckdb: the Appender stores lists of numbers as their literals would be
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec('CREATE TYPE score AS FLOAT');

$five = 5;
$hash = [1 => 2, 0 => 1];
ksort($hash);
$holes = [1, 2, 3];
unset($holes[2]);
$max = PHP_INT_MAX;
$wide = PHP_INT_SIZE === 8;

// [type, value, the same value in SQL]
$cases = [
    ['BOOLEAN[]', [true, false, null, 1, 0, 5], '[true, false, NULL, true, false, true]'],
    ['TINYINT[]', [-128, 127, null], '[-128, 127, NULL]'],
    ['SMALLINT[]', [-32768, 32767, null], '[-32768, 32767, NULL]'],
    ['INTEGER[]', [-2147483647 - 1, 2147483647, null], '[-2147483648, 2147483647, NULL]'],
    ['BIGINT[]', [PHP_INT_MIN, $max, null], '[' . PHP_INT_MIN . ", $max, NULL]"],
    ['UTINYINT[]', [0, 255, null], '[0, 255, NULL]'],
    ['USMALLINT[]', [0, 65535, null], '[0, 65535, NULL]'],
    ['UINTEGER[]', [0, $wide ? 4294967295 : $max, null], '[0, ' . ($wide ? 4294967295 : $max) . ', NULL]'],
    ['UBIGINT[]', [0, $max, null], "[0, $max, NULL]"],
    ['FLOAT[]', [0.5, 3, null, INF, -INF], "['0.5', '3', NULL, 'inf', '-inf']"],
    ['DOUBLE[]', [0.1, 3, null, NAN, 1.5e300], "['0.1', '3', NULL, 'nan', '1.5e300']"],
    ['score[]', [0.5, null], '[0.5, NULL]'],
    ['DOUBLE[3]', [1, null, 0.5], '[1, NULL, 0.5]'],
    ['INTEGER[]', [], '[]'],
    ['INTEGER[]', [null, null], '[NULL, NULL]'],
    ['INTEGER[]', [&$five, 1], '[5, 1]'],
    ['INTEGER[]', $hash, '[1, 2]'],
    ['INTEGER[]', $holes, '[1, 2]'],
    ['INTEGER[][]', [[1, 2], null, [], [3]], '[[1, 2], NULL, [], [3]]'],
    ['FLOAT[2][]', [[1.5, 2], [null, 4.5]], '[[1.5, 2], [NULL, 4.5]]'],
    ['STRUCT(a INTEGER[], b DOUBLE)', ['a' => [1], 'b' => 2.5], "{'a': [1], 'b': 2.5}"],
    ['MAP(VARCHAR, TINYINT[])', ['k' => [7]], "MAP {'k': [7]}"],
    // One element that needs a cast sends the whole list down the general path.
    ['INTEGER[]', [1, '2', null, 3], '[1, 2, NULL, 3]'],
    ['INTEGER[]', [1, 2.5, 3.0], '[1, 2.5::DOUBLE, 3]'],
    ['INTEGER[]', [1, true], '[1, 1]'],
    ['DOUBLE[]', [1.5, true], '[1.5, 1]'],
    ['DOUBLE[]', [1.5, false, '1e3'], '[1.5, 0, 1000]'],
    ['HUGEINT[]', [1, null, -1], '[1, NULL, -1]'],
    ['DECIMAL(9, 2)[]', [1, 2.25], '[1, 2.25]'],
];
foreach ($cases as [$type, $value, $sql]) {
    $db->exec("CREATE OR REPLACE TABLE t (id INTEGER, c $type)");
    $db->duckdbAppender('t')->appendRow(1, $value)->appendRow(2, null)->close();
    $row = $db->query("SELECT count(*) FILTER (id = 1 AND c = ($sql)::$type),"
        . " count(*) FILTER (id = 2 AND c IS NULL), any_value(c) FROM t")->fetch(PDO::FETCH_NUM);
    if ([(int) $row[0], (int) $row[1]] !== [1, 1]) {
        echo "$type stored $row[2] for $sql\n";
    }
}

// Every rejected list keeps the appender and names the argument.
$bad = [
    ['TINYINT[]', [1, 128]], ['TINYINT[]', [-129]],
    ['SMALLINT[]', [32768]], ['UTINYINT[]', [256]], ['UTINYINT[]', [null, -1]],
    ['USMALLINT[]', [65536]], ['UBIGINT[]', [-1]],
    ['TINYINT[]', ['x', 128]], ['TINYINT[]', [128, 'x']],
    ['INTEGER[]', [1, 'x']], ['INTEGER[]', [1, [2]]], ['INTEGER[]', [1, 1e10]],
    ['FLOAT[]', [1.5, 3.4028235677973366e38]],
    ['INTEGER[]', ['a' => 1]], ['INTEGER[2]', [1]], ['INTEGER[2]', [1, 2, 3]], ['INTEGER[2]', []],
];
foreach ($bad as [$type, $value]) {
    $db->exec("CREATE OR REPLACE TABLE t (id INTEGER, c $type)");
    $app = $db->duckdbAppender('t');
    try {
        $app->appendRow(1, $value);
        echo "accepted\n";
    } catch (Throwable $e) {
        echo $type, ' ', get_class($e), ': ', str_replace('Pdo\Duckdb\Appender::appendRow(): ', '', $e->getMessage()),
            $e->getPrevious() ? ' (thrown twice)' : '', "\n";
    }
    $app->appendRow(2, null)->close();
    if ((int) $db->query('SELECT sum(id) FROM t')->fetchColumn() !== 2) {
        echo "rows changed\n";
    }
}

// DuckDB declares ARRAY types of up to 100,000 elements but builds values of up to 99,999.
foreach ([99999, 100000] as $size) {
    $db->exec("CREATE OR REPLACE TABLE t (c TINYINT[$size])");
    try {
        $db->duckdbAppender('t')->appendRow(array_fill(0, $size, 1))->close();
        echo $db->query('SELECT list_sum(c::TINYINT[]) FROM t')->fetchColumn(), "\n";
    } catch (ValueError $e) {
        echo $e->getMessage(), "\n";
    }
}

// 128 levels hold numbers; the elements of a 129th are too deep.
foreach ([128, 129] as $levels) {
    $db->exec('CREATE OR REPLACE TABLE t (c INTEGER' . str_repeat('[]', $levels) . ')');
    $value = 7;
    for ($i = 0; $i < $levels; $i++) {
        $value = [$value];
    }
    try {
        $db->duckdbAppender('t')->appendRow($value)->close();
        echo $db->query('SELECT c::VARCHAR FROM t')->fetchColumn() === str_repeat('[', $levels) . 7 . str_repeat(']', $levels)
            ? "stored\n" : "changed\n";
    } catch (PDOException $e) {
        echo $e->getMessage(), "\n";
    }
}
?>
--EXPECT--
TINYINT[] ValueError: argument #2 integer 128 is out of range for the target column type
TINYINT[] ValueError: argument #2 integer -129 is out of range for the target column type
SMALLINT[] ValueError: argument #2 integer 32768 is out of range for the target column type
UTINYINT[] ValueError: argument #2 integer 256 is out of range for the target column type
UTINYINT[] ValueError: argument #2 integer -1 is out of range for the target column type
USMALLINT[] ValueError: argument #2 integer 65536 is out of range for the target column type
UBIGINT[] ValueError: argument #2 integer -1 is out of range for the target column type
TINYINT[] ValueError: argument #2 integer 128 is out of range for the target column type
TINYINT[] ValueError: argument #2 integer 128 is out of range for the target column type
INTEGER[] ValueError: argument #2 could not be built as a nested value
INTEGER[] TypeError: argument #2 is an array but the target column is not a nested type
INTEGER[] ValueError: argument #2 could not be built as a nested value
FLOAT[] ValueError: argument #2 could not be built as a nested value
INTEGER[] ValueError: argument #2 expects a list-shaped array
INTEGER[2] ValueError: argument #2 expects 2 fixed-array element(s), got 1
INTEGER[2] ValueError: argument #2 expects 2 fixed-array element(s), got 3
INTEGER[2] ValueError: argument #2 expects 2 fixed-array element(s), got 0
99999
Pdo\Duckdb\Appender::appendRow(): argument #1 could not be built as a nested value
stored
Pdo\Duckdb\Appender::appendRow(): maximum nesting depth (128) exceeded
