--TEST--
pdo_duckdb: native flat BIT lists and fixed arrays preserve padding, nulls and retained rows
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:;threads=1', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$db->exec(<<<'SQL'
CREATE TABLE t AS SELECT i, CASE WHEN i % 9 = 0 THEN NULL
  ELSE (repeat('10', (i % 16)::INTEGER) || repeat('1', (i % 8 + 1)::INTEGER))::BIT END AS v
FROM range(4099) a(i)
SQL);
foreach ([false, true] as $streamed) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $streamed);
    $st = $db->query(<<<'SQL'
SELECT i, v, [v, NULL, '00000000'::BIT], array_value(v, NULL::BIT),
  [[v], []::BIT[]], {'v': v}, union_value(bits := v),
  CASE WHEN v IS NOT NULL THEN MAP([v], [v]) END,
  [v]::VARCHAR AS text_list
FROM t ORDER BY i
SQL);
    $i = 0;
    $saved = null;
    while (($row = $st->fetch(PDO::FETCH_NUM)) !== false) {
        [$id, $v, $list, $fixed, $nested, $struct, $union, $map, $text] = $row;
        $want = $i % 9 === 0 ? null : str_repeat('10', $i % 16) . str_repeat('1', $i % 8 + 1);
        if ($id !== $i || $v !== $want || $list->value !== [$want, null, '00000000']
            || $fixed->value !== [$want, null] || $nested->value !== [[$want], []]
            || $struct->value !== ['v' => $want] || $union->value !== ['tag' => 'bits', 'value' => $want]
            || ($want === null ? $map !== null : $map->value !== [['key' => $want, 'value' => $want]])
            || $text !== '[' . ($want ?? 'NULL') . ']') {
            throw new RuntimeException("Unexpected BIT value at row $i: " . var_export($row, true));
        }
        if ($i === 1) $saved = $row;
        $i++;
    }
    $st->closeCursor();
    if ($i !== 4099 || $saved[2]->value !== ['1011', null, '00000000']
        || $saved[3]->value !== ['1011', null]) throw new RuntimeException('Retained BIT row changed');
    echo $streamed ? "streamed: " : "buffered: ", $i, " rows\n";
}
if ($db->query('SELECT []::BIT[]')->fetchColumn()->value !== []) throw new RuntimeException('empty BIT list');
$db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, false);
foreach ([127, 128] as $depth) {
    try {
        $value = $db->query('SELECT ' . str_repeat('[', $depth) . "'101'::BIT" . str_repeat(']', $depth))->fetchColumn()->value;
        if ($depth === 128) throw new RuntimeException('expected depth error');
        for ($i=0; $i<$depth; $i++) $value = $value[0];
        if ($value !== '101') throw new RuntimeException('deepest BIT changed');
    } catch (PDOException $e) {
        if ($depth !== 128 || $e->getCode() !== 'HY000'
            || !str_contains($e->getMessage(), 'maximum nesting depth (128)')) throw $e;
    }
}
echo "empty list and depth preserved\n";
?>
--EXPECT--
buffered: 4099 rows
streamed: 4099 rows
empty list and depth preserved
