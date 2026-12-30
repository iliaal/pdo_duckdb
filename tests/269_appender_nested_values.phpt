--TEST--
pdo_duckdb: the Appender stores lists, arrays, structs and maps as their literals would be
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec("CREATE TYPE mood AS ENUM ('sad', 'ok')");
$db->exec('CREATE TYPE label AS VARCHAR');
$v2 = version_compare(ltrim($db->query('SELECT version()')->fetchColumn(), 'v'), '2.0', '>=');

// [type, value, the same value in SQL]
$cases = [
    ['VARCHAR[]', ['a', null, ''], "['a', NULL, '']"],
    ['VARCHAR[2]', ['a', null], "['a', NULL]"],
    ['label[]', ['a', null], "['a', NULL]"],
    ['VARCHAR[][]', [['a'], [], null], "[['a'], [], NULL]"],
    ['STRUCT(id INTEGER, name VARCHAR, ok BOOLEAN)', ['name' => 'x', 'ok' => true, 'id' => 7], "{'id': 7, 'name': 'x', 'ok': true}"],
    ['STRUCT(a INTEGER, b STRUCT(c VARCHAR))[]', [['a' => 1, 'b' => ['c' => 'x']], ['a' => null, 'b' => null], null],
        "[{'a': 1, 'b': {'c': 'x'}}, {'a': NULL, 'b': NULL}, NULL]"],
    ['MAP(VARCHAR, VARCHAR)', ['b' => 'x', 'a' => null, '' => 'z'], "MAP {'b': 'x', 'a': NULL, '': 'z'}"],
    ['MAP(VARCHAR, INTEGER)', [], 'MAP {}'],
    ['MAP(INTEGER, VARCHAR)', [3 => 'c', -1 => 'a'], "MAP {3: 'c', -1: 'a'}"],
    ['MAP(VARCHAR, MAP(BIGINT, DOUBLE)[])', ['k' => [[1 => 0.5], []]], "MAP {'k': [MAP {1: 0.5}, MAP {}]}"],
    ['MAP(label, mood)', ['k' => 'ok'], "MAP {'k': 'ok'}"],
    // Children that DuckDB has to cast.
    ['DATE[]', ['2026-01-02', null], "['2026-01-02', NULL]"],
    ['VARCHAR[]', [1, 'a', true], "['1', 'a', 'true']"],
    ['STRUCT(d DATE, p DECIMAL(10, 2), i INTEGER)', ['d' => '2026-01-02', 'p' => '1.25', 'i' => '5'],
        "{'d': '2026-01-02', 'p': 1.25, 'i': 5}"],
    ['mood[1]', ['sad'], "['sad']"],
    ['MAP(DATE, INTEGER)', ['2026-01-02' => '5'], "MAP {'2026-01-02': 5}"],
    ['MAP(VARCHAR, INTEGER)', [1 => 1, 2 => 2], "MAP {'1': 1, '2': 2}"],
    // Distinct PHP keys that stay distinct.
    ['MAP(VARCHAR, INTEGER)', ['01' => 1, '1.0' => 2, 'a' => 3, 'A' => 4], "MAP {'01': 1, '1.0': 2, 'a': 3, 'A': 4}"],
    ['MAP(VARCHAR, INTEGER)', ['01' => 1, 1 => 2], "MAP {'01': 1, '1': 2}"],
    ['MAP(JSON, INTEGER)', ['1' => 1, '1.0' => 2], "MAP {'1'::JSON: 1, '1.0'::JSON: 2}"],
    ['MAP(JSON, INTEGER)', ['[1]' => 1, '[1 ]' => 2], "MAP {'[1]'::JSON: 1, '[1 ]'::JSON: 2}"],
    // NULL children of every nested kind.
    ['STRUCT(l INTEGER[], a FLOAT[2], s STRUCT(x JSON), m MAP(DATE, BLOB), u UNION(n BIGINT, t VARCHAR))',
        ['l' => null, 'a' => null, 's' => ['x' => null], 'm' => ['2026-01-02' => null], 'u' => null],
        "{'l': NULL, 'a': NULL, 's': {'x': NULL}, 'm': MAP {'2026-01-02'::DATE: NULL}, 'u': NULL}"],
    ['MAP(INTEGER, INTEGER)', ['01' => 1, '2' => 2], 'MAP {1: 1, 2: 2}'],
];
if ($v2) {
    $cases[] = ['TUPLE(INTEGER, VARCHAR)', [1, 'x'], "ROW(1, 'x')"];
}
foreach ($cases as [$type, $value, $sql]) {
    $db->exec("CREATE OR REPLACE TABLE t (id INTEGER, c $type)");
    $db->duckdbAppender('t')->appendRow(1, $value)->appendRow(2, null)->close();
    $row = $db->query("SELECT count(*) FILTER (id = 1 AND c = ($sql)::$type AND c::VARCHAR = ($sql)::$type::VARCHAR),"
        . " count(*) FILTER (id = 2 AND c IS NULL), any_value(c)::VARCHAR FROM t")->fetch(PDO::FETCH_NUM);
    if ([(int) $row[0], (int) $row[1]] !== [1, 1]) {
        echo "$type stored $row[2] for $sql\n";
    }
}

// Every rejected value keeps the appender. The equal MAP keys come from distinct PHP keys.
$bad = [
    ['DATE[]', ['2026-01-02', 'x']],
    ['mood[1]', ['happy']],
    ['STRUCT(a VARCHAR, d DATE)', ['a' => 'x', 'd' => 'x']],
    ['MAP(VARCHAR, DATE)', ['a' => '2026-01-02', 'b' => 'x']],
    ['MAP(DATE, INTEGER)', ['x' => 1]],
    ['MAP(INTEGER, INTEGER)', [1 => 1, '01' => 2]],
    ['MAP(INTEGER, INTEGER)', ['01' => 1, '1 ' => 2]],
    ['MAP(BOOLEAN, INTEGER)', [1 => 1, 2 => 2]],
    ['MAP(FLOAT, INTEGER)', [16777216 => 1, 16777217 => 2]],
    ['MAP(DOUBLE, INTEGER)', ['1.0' => 1, '1.00' => 2]],
    ['MAP(TINYINT, INTEGER)', [128 => 1]],
];
foreach ($bad as [$type, $value]) {
    $db->exec("CREATE OR REPLACE TABLE t (id INTEGER, c $type)");
    $app = $db->duckdbAppender('t');
    try {
        $app->appendRow(1, $value);
        echo "$type accepted ", json_encode($value), "\n";
    } catch (ValueError $e) {
        echo $type, ': ', str_replace('Pdo\Duckdb\Appender::appendRow(): ', '', $e->getMessage()), "\n";
    }
    $app->appendRow(2, null)->close();
    if ((int) $db->query('SELECT sum(id) FROM t')->fetchColumn() !== 2) {
        echo "rows changed\n";
    }
}

// DuckDB declares ARRAY types of up to 100,000 elements but builds values of up to 99,999.
foreach ([99999, 100000] as $size) {
    $db->exec("CREATE OR REPLACE TABLE t (c VARCHAR[$size])");
    try {
        $db->duckdbAppender('t')->appendRow(array_fill(0, $size, 'x'))->close();
        echo $db->query("SELECT len(list_filter(c::VARCHAR[], lambda x: x = 'x')) FROM t")->fetchColumn(), "\n";
    } catch (ValueError $e) {
        echo $e->getMessage(), "\n";
    }
}
?>
--EXPECT--
DATE[]: argument #2 could not be built as a nested value
mood[1]: argument #2 could not be built as a nested value
STRUCT(a VARCHAR, d DATE): argument #2 could not be built as a struct
MAP(VARCHAR, DATE): argument #2 could not be built as a map
MAP(DATE, INTEGER): argument #2 could not be built as a map
MAP(INTEGER, INTEGER): argument #2 could not be built as a map
MAP(INTEGER, INTEGER): argument #2 could not be built as a map
MAP(BOOLEAN, INTEGER): argument #2 could not be built as a map
MAP(FLOAT, INTEGER): argument #2 could not be built as a map
MAP(DOUBLE, INTEGER): argument #2 could not be built as a map
MAP(TINYINT, INTEGER): argument #2 integer 128 is out of range for the target column type
99999
Pdo\Duckdb\Appender::appendRow(): argument #1 could not be built as a nested value
