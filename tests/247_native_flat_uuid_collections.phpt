--TEST--
pdo_duckdb: native flat UUID collections match scalar formatting and preserve fallback layouts
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$db->exec("CREATE TABLE parcel AS SELECT i, CASE WHEN i % 7 = 0 THEN NULL ELSE md5('parcel-' || i::VARCHAR)::UUID END AS id FROM range(4099) r(i)");
$sql = <<<'SQL'
SELECT id, [id, NULL, '00000000-0000-0000-0000-000000000000'::UUID],
       [id, 'ffffffff-ffff-ffff-ffff-ffffffffffff'::UUID, NULL]::UUID[3],
       [[id], []::UUID[]], {'id': id}, union_value(id := id),
       CASE WHEN id IS NOT NULL THEN MAP([id], [id]) END,
       [i::HUGEINT, NULL], ['{"id":1}'::JSON, NULL]
FROM parcel ORDER BY i
SQL;
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $i = 0;
    $saved = null;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$id, $list, $fixed, $nested, $structure, $union, $map, $different, $json] = $row;
        $expected = $i % 7 === 0 ? null : vsprintf('%s%s-%s-%s-%s-%s%s%s', str_split(md5("parcel-$i"), 4));
        if ($id !== $expected || $list->value !== [$id, null, '00000000-0000-0000-0000-000000000000']
            || $list->type !== 'UUID[]' || $fixed->type !== 'UUID[3]'
            || $fixed->value !== [$id, 'ffffffff-ffff-ffff-ffff-ffffffffffff', null]
            || $nested->value !== [[$id], []] || $structure->value !== ['id' => $id]
            || $union->value !== ['tag' => 'id', 'value' => $id]
            || ($id === null ? $map !== null : $map->value !== [['key' => $id, 'value' => $id]])
            || $different->value !== [(string)$i, null] || $json->value[0]['type'] !== 'JSON') {
            throw new RuntimeException("Unexpected row $i: " . var_export($row, true));
        }
        if ($i === 1) $saved = $list;
        $i++;
    }
    $stmt->closeCursor();
    if ($i !== 4099 || $saved->value[0] !== vsprintf('%s%s-%s-%s-%s-%s%s%s', str_split(md5('parcel-1'), 4))) {
        throw new RuntimeException('Retained UUID or row count changed');
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $i);
}
var_dump($db->query('SELECT []::UUID[]')->fetchColumn()->value);
foreach ([127, 128] as $depth) {
    try {
        $payload = $db->query('SELECT ' . str_repeat('[', $depth)
            . "'80000000-0000-0000-0000-000000000001'::UUID" . str_repeat(']', $depth))->fetchColumn()->value;
        if ($depth === 128) throw new RuntimeException('Expected depth error');
        for ($level = 0; $level < $depth; $level++) $payload = $payload[0];
        if ($payload !== '80000000-0000-0000-0000-000000000001') throw new RuntimeException('Unexpected deepest UUID');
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
