--TEST--
pdo_duckdb: native flat VARCHAR and BLOB collections preserve bytes, JSON aliases and depth limits
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$sql = <<<'SQL'
WITH input AS (
    SELECT i, CASE i % 4 WHEN 0 THEN NULL WHEN 1 THEN ''
           WHEN 2 THEN 'a' || chr(0) || 'b'
           ELSE 'shipment-é-' || i::VARCHAR || chr(0) || '-reference' END AS text
    FROM range(4099) t(i)
)
SELECT [text, NULL, ''] AS texts, [encode(text), encode('')]::BLOB[2] AS bytes,
       struct_pack(detail := struct_pack(text := text, bytes := encode(text))) AS details,
       MAP(['key'], [encode(text)]) AS mapped,
       union_value(text := text) AS choice,
       struct_pack(text := text, json := '{"key":1}'::JSON, bits_val := '0101'::BIT) AS other,
       [[text, NULL], []::VARCHAR[]] AS nested, [text]::VARCHAR[1] AS fixed_text,
       ['{"key":1}'::JSON, NULL] AS json_list, ['{"key":1}'::JSON, NULL]::JSON[2] AS json_array
FROM input
SQL;
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $i = 0;
    $saved = null;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        $text = match ($i % 4) {
            0 => null, 1 => '', 2 => "a\0b", 3 => "shipment-é-$i\0-reference",
        };
        [$texts, $bytes, $details, $mapped, $choice, $other, $nested, $fixed, $jsonList, $jsonArray] = $row;
        if ($texts->type !== 'VARCHAR[]' || $texts->value !== [$text, null, '']
            || $bytes->type !== 'BLOB[2]' || $bytes->value !== [$text, '']
            || $details->value !== ['detail' => ['text' => $text, 'bytes' => $text]]
            || $mapped->value !== [['key' => 'key', 'value' => $text]]
            || $choice->value !== ['tag' => 'text', 'value' => $text]
            || $nested->value !== [[$text, null], []] || $fixed->value !== [$text]
            || $jsonList->value !== [$other->value['json'], null] || $jsonArray->value !== [$other->value['json'], null]
            || $other->value !== ['text' => $text, 'json' => ['type' => 'JSON', 'value' =>
                ['type' => 'object', 'value' => [['key' => 'key', 'value' => ['type' => 'number', 'value' => '1']]]]],
                'bits_val' => '0101']) {
            throw new RuntimeException("Unexpected native leaf at row $i: " . var_export($row, true));
        }
        if ($i === 3) $saved = $row;
        $i++;
    }
    $stmt->closeCursor();
    if ($i !== 4099 || $saved[0]->value[0] !== "shipment-é-3\0-reference"
        || $saved[1]->value[0] !== "shipment-é-3\0-reference") {
        throw new RuntimeException('Lost retained row or incorrect row count');
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $i);
}
var_dump($db->query('SELECT []::VARCHAR[]')->fetchColumn()->value);
foreach ([127, 128] as $depth) {
    try {
        $payload = $db->query('SELECT ' . str_repeat('[', $depth) . "'parcel'" . str_repeat(']', $depth))->fetchColumn()->value;
        if ($depth === 128) throw new RuntimeException('Expected depth error');
        for ($level = 0; $level < $depth; $level++) $payload = $payload[0];
        if ($payload !== 'parcel') throw new RuntimeException('Unexpected deepest string');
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
