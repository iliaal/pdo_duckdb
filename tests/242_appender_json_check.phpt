--TEST--
pdo_duckdb: appendRow() accepts the same strings for JSON as an SQL cast, and a malformed one leaves the buffered rows alone
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$db->exec('CREATE TYPE doc AS JSON');

$strings = ['{"a": [1, null]}', '[]', '"x"', '7', '-0.5e3', 'null', ' true ', '1e400', "\"\u{E9}\"",
    '', ' ', '{', '{"a":1', '{"a":1}}', "{'a':1}", '{a:1}', '[1,]', '[1 2]', '01', '+5', '.5', 'abc', '"x', "7\0", "\0",
    "\"\t\"", '"\x"', '"\ud800"', '/**/1', 'NaN', '-Infinity', 'nul'];
$cast = $db->prepare('SELECT TRY_CAST(? AS JSON) IS NOT NULL');
$columns = [
    'JSON' => fn($s) => $s,
    'doc' => fn($s) => $s,
    'JSON[]' => fn($s) => ['1', $s],
    'JSON[1]' => fn($s) => [$s],
    'STRUCT(v VARCHAR, j JSON)' => fn($s) => ['v' => '{', 'j' => $s],
    'MAP(JSON, INTEGER)' => fn($s) => [$s => 1],
    'MAP(VARCHAR, STRUCT(j JSON)[])' => fn($s) => ['{' => [['j' => $s]]],
];
$n = 0;
foreach ($columns as $type => $wrap) {
    $n++;
    $db->exec("CREATE TABLE t$n (id INTEGER, v $type)");
    $app = $db->duckdbAppender("t$n");
    $good = $bad = 0;
    $errors = [];
    foreach ($strings as $id => $string) {
        $cast->bindValue(1, $string);
        $cast->execute();
        $valid = (bool) $cast->fetchColumn();
        try {
            $app->appendRow($id, $wrap($string));
            $accepted = true;
            $good++;
        } catch (PDOException | ValueError $e) {
            $accepted = false;
            $bad++;
            $errors[get_class($e) . ': ' . preg_replace('/ at byte .+/s', '...', $e->getMessage())] = true;
        }
        if ($accepted !== $valid) {
            echo "$type ", json_encode($string), $valid ? " refused\n" : " accepted\n";
        }
    }
    $app->close();
    $rows = $db->query("SELECT count(*) FROM t$n")->fetchColumn();
    echo "$type: $good kept, $bad refused, $rows rows\n  ", implode("\n  ", array_keys($errors)), "\n";
}

echo 'json_type() reads ', $db->query('SELECT count(json_type(v)) FROM t1')->fetchColumn(), " rows\n";

echo "-- other values\n";
$db->exec('CREATE TABLE o (j JSON, l JSON[], v VARCHAR, lv VARCHAR[], x VARIANT)');
$app = $db->duckdbAppender('o');
$app->appendRow(5, [5, 1.5, true, null], '{', ['{'], '{');
$app->appendRow(null, null, 'abc', ['abc'], ['{']);
foreach ([["\"\xff\"", null], [null, ["\"\xff\""]]] as [$j, $l]) {
    try {
        $app->appendRow($j, $l, null, null, null);
    } catch (TypeError $e) {
        echo $e->getMessage(), "\n";
    }
}
$app->close();
foreach ($db->query('SELECT j, l::VARCHAR, v, lv::VARCHAR, x::VARCHAR FROM o')->fetchAll(PDO::FETCH_NUM) as $row) {
    echo json_encode($row), "\n";
}
?>
--EXPECT--
JSON: 12 kept, 20 refused, 12 rows
  PDOException: Failed to append value: Malformed JSON...
doc: 12 kept, 20 refused, 12 rows
  PDOException: Failed to append value: Malformed JSON...
JSON[]: 12 kept, 20 refused, 12 rows
  ValueError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid JSON: Malformed JSON...
JSON[1]: 12 kept, 20 refused, 12 rows
  ValueError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid JSON: Malformed JSON...
STRUCT(v VARCHAR, j JSON): 12 kept, 20 refused, 12 rows
  ValueError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid JSON: Malformed JSON...
MAP(JSON, INTEGER): 12 kept, 20 refused, 12 rows
  ValueError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid JSON: Malformed JSON...
MAP(VARCHAR, STRUCT(j JSON)[]): 12 kept, 20 refused, 12 rows
  ValueError: Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid JSON: Malformed JSON...
json_type() reads 12 rows
-- other values
Pdo\Duckdb\Appender::appendRow(): argument #1 contains a string that is not valid UTF-8
Pdo\Duckdb\Appender::appendRow(): argument #2 contains a string that is not valid UTF-8
["5","[5, 1.5, true, NULL]","{","['{']","{"]
[null,null,"abc","[abc]","['{']"]
