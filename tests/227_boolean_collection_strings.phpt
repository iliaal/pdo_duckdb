--TEST--
PDO DuckDB renders true, false and NULL in Boolean list and array strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$sql = "SELECT CASE WHEN i % 3 = 0 THEN []::BOOLEAN[]
                   WHEN i % 3 = 1 THEN [true, false, NULL]
                   ELSE [NULL, false, true] END AS flags,
               [i % 2 = 0, NULL, i % 2 != 0]::BOOLEAN[3] AS fixed
        FROM range(4099) r(i)";
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $rows = $db->query($sql);
    $i = 0;
    while (($row = $rows->fetch(PDO::FETCH_NUM)) !== false) {
        $list = ['[]', '[true, false, NULL]', '[NULL, false, true]'][$i % 3];
        $fixed = $i % 2 === 0 ? '[true, NULL, false]' : '[false, NULL, true]';
        if ($row !== [$list, $fixed]) {
            throw new RuntimeException('Incorrect Boolean strings at ' . $i);
        }
        $i++;
    }
    var_dump($i);
}
?>
--EXPECT--
int(4099)
int(4099)
