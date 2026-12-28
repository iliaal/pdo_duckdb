--TEST--
pdo_duckdb: native decimal collections preserve retained values across buffered and streamed structured fetches
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$types = [
    'DECIMAL(4,2)' => ['-99.99', '0.00', '99.99'],
    'DECIMAL(9,4)' => ['-99999.9999', '0.0000', '99999.9999'],
    'DECIMAL(18,6)' => ['-999999999999.999999', '0.000000', '999999999999.999999'],
    'DECIMAL(38,18)' => ['-99999999999999999999.999999999999999999', '0.000000000000000000', '99999999999999999999.999999999999999999'],
    'DECIMAL(38,38)' => ['-.99999999999999999999999999999999999999', '.00000000000000000000000000000000000000', '.99999999999999999999999999999999999999'],
    'DECIMAL(18,0)' => ['-999999999999999999', '0', '999999999999999999'],
];
foreach ($types as $type => $values) {
    $literals = implode(',', array_map(fn($v) => "'$v'::$type", $values));
    $db->exec("CREATE OR REPLACE TABLE t AS SELECT i, CASE WHEN i % 4 = 0 THEN NULL ELSE [$literals][(i % 4)::INTEGER] END AS v FROM range(2051) r(i)");
    foreach ([false, true] as $unbuffered) {
        $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
        $s = $db->query("SELECT i, v, [v, NULL, $literals], array_value(v, NULL::$type),
            [[v], []::{$type}[]], {'v': v}, CASE WHEN v IS NOT NULL THEN MAP([v], [v]) END,
            [v::VARCHAR], ['{}'::JSON] FROM t ORDER BY i");
        $i = 0;
        while ($row = $s->fetch(PDO::FETCH_NUM)) {
            [$id, $v, $list, $fixed, $nested, $struct, $map, $text, $json] = $row;
            $want = $i % 4 ? $values[$i % 4 - 1] : null;
            if ($id !== $i || $v !== $want || $list->value !== [$want, null, ...$values]
                || $fixed->value !== [$want, null] || $nested->value !== [[$want], []]
                || $struct->value !== ['v' => $want]
                || ($want === null ? $map !== null : $map->value !== [['key' => $want, 'value' => $want]])
                || $text->value !== [$want] || $json->value[0]['type'] !== 'JSON') {
                throw new RuntimeException("Unexpected $type row $i: " . var_export($row, true));
            }
            if ($i === 1) $saved = $list;
            $i++;
        }
        $s->closeCursor();
        if ($i !== 2051 || $saved->value[0] !== $values[0]) throw new RuntimeException("Retained $type changed");
    }
    echo "$type: buffered and streamed\n";
}
?>
--EXPECT--
DECIMAL(4,2): buffered and streamed
DECIMAL(9,4): buffered and streamed
DECIMAL(18,6): buffered and streamed
DECIMAL(38,18): buffered and streamed
DECIMAL(38,38): buffered and streamed
DECIMAL(18,0): buffered and streamed
