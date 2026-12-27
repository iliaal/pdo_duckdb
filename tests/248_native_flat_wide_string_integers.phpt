--TEST--
pdo_duckdb: native flat wide integer collections preserve exact decimal strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$types = [
    'UBIGINT' => ['0', '9223372036854775808', '18446744073709551615'],
    'HUGEINT' => ['-170141183460469231731687303715884105728', '-1', '170141183460469231731687303715884105727'],
    'UHUGEINT' => ['0', '18446744073709551616', '340282366920938463463374607431768211455'],
];
foreach ($types as $type => $values) {
    $literals = implode(',', array_map(fn($v) => "'$v'::$type", $values));
    $db->exec("CREATE OR REPLACE TABLE t AS SELECT i, CASE WHEN i % 4 = 0 THEN NULL ELSE [$literals][(i % 4)::INTEGER] END AS v FROM range(4099) r(i)");
    foreach ([false, true] as $unbuffered) {
        $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
        $s = $db->query("SELECT i, v, [v, NULL, $literals], array_value(v, NULL::$type), [[v], []::{$type}[]], {'v': v}, CASE WHEN v IS NOT NULL THEN MAP([v], [v]) END, [v::VARCHAR], ['{}'::JSON] FROM t ORDER BY i");
        $i = 0;
        while ($row = $s->fetch(PDO::FETCH_NUM)) {
            [$id, $v, $list, $fixed, $nested, $struct, $map, $text, $json] = $row;
            $want = $i % 4 ? $values[$i % 4 - 1] : null;
            if ($id !== $i || $v !== $want || $list->type !== "{$type}[]" ||
                $list->value !== [$want, null, ...$values] ||
                $fixed->value !== [$want, null] || $fixed->type !== "{$type}[2]" ||
                $nested->value !== [[$want], []] || $struct->value !== ['v' => $want] ||
                ($want === null ? $map !== null : $map->value !== [['key' => $want, 'value' => $want]]) ||
                $text->value !== [$want] || $json->value[0]['type'] !== 'JSON') {
                throw new RuntimeException("Unexpected $type row $i: " . var_export($row, true));
            }
            if ($i === 1) $saved = $list;
            $i++;
        }
        $s->closeCursor();
        if ($i !== 4099 || $saved->value[0] !== $values[0]) throw new RuntimeException("Retained $type changed");
    }
    if ($db->query("SELECT []::{$type}[]")->fetchColumn()->value !== []) throw new RuntimeException('empty list');
    foreach ([127, 128] as $depth) {
        try {
            $v = $db->query('SELECT ' . str_repeat('[', $depth) . "'{$values[2]}'::$type" . str_repeat(']', $depth))->fetchColumn()->value;
            if ($depth === 128) throw new RuntimeException('expected depth error');
            for ($d = 0; $d < $depth; $d++) $v = $v[0];
            if ($v !== $values[2]) throw new RuntimeException('deepest value changed');
        } catch (PDOException $e) {
            if ($depth !== 128 || $e->getCode() !== 'HY000' || !str_contains($e->getMessage(), 'DuckDB value exceeds the maximum nesting depth (128)')) throw $e;
        }
    }
    echo "$type: buffered and streamed, depth preserved\n";
}
?>
--EXPECT--
UBIGINT: buffered and streamed, depth preserved
HUGEINT: buffered and streamed, depth preserved
UHUGEINT: buffered and streamed, depth preserved
