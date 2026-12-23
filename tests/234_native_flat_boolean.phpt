--TEST--
pdo_duckdb: native flat Boolean lists and fixed arrays retain integer values and nulls
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$sql = <<<'SQL'
WITH src AS (
    SELECT i, CASE WHEN i % 13 = 0 THEN NULL ELSE i % 2 = 0 END AS b
    FROM range(4099) t(i)
)
SELECT i, b, [b, true, false, NULL] AS checks,
       [NULL, b, true, false]::BOOLEAN[4] AS flags,
       struct_pack(checks := [b, NULL]) AS detail,
       MAP(['ready'], [b]) AS named, [i::SMALLINT] AS numeric_control
FROM src
SQL;
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $seen = 0;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$i, $scalar, $list, $array, $detail, $named, $numeric] = $row;
        $bit = $i % 13 === 0 ? null : (int)($i % 2 === 0);
        if ($i !== $seen || $scalar !== $bit
            || $list->type !== 'BOOLEAN[]' || $list->value !== [$bit, 1, 0, null]
            || $array->type !== 'BOOLEAN[4]' || $array->value !== [null, $bit, 1, 0]
            || $detail->value['checks'] !== [$bit, null]
            || $named->value !== [['key' => 'ready', 'value' => $bit]]
            || $numeric->value !== [$i]) {
            throw new RuntimeException("Unexpected Boolean payload at row $seen");
        }
        ++$seen;
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $seen);
}
var_dump($db->query('SELECT []::BOOLEAN[]')->fetchColumn()->value);
foreach ([127, 128] as $depth) {
    $sql = 'SELECT ' . str_repeat('[', $depth) . 'true' . str_repeat(']', $depth);
    try {
        $payload = $db->query($sql)->fetchColumn()->value;
        if ($depth === 128) throw new RuntimeException('Expected depth error');
        for ($level = 0; $level < $depth; $level++) {
            $payload = $payload[0];
        }
        if ($payload !== 1) throw new RuntimeException('Unexpected deepest Boolean');
    } catch (PDOException $e) {
        if ($depth !== 128 || $e->getCode() !== 'HY000'
            || !str_contains($e->getMessage(), 'DuckDB value exceeds the maximum nesting depth (128)')) throw $e;
    }
}
echo "depth limit preserved\n";
?>
--EXPECT--
buffered: 4099 rows
streamed: 4099 rows
array(0) {
}
depth limit preserved
