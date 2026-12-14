--TEST--
pdo_duckdb: native FLOAT lists and DOUBLE arrays retain values across chunks
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
declare(strict_types=1);
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$sql = <<<'SQL'
WITH src AS (
  SELECT
    CASE i % 7 WHEN 0 THEN NULL WHEN 1 THEN '-0'::FLOAT
      WHEN 2 THEN 'Infinity'::FLOAT WHEN 3 THEN '-Infinity'::FLOAT
      WHEN 4 THEN 'NaN'::FLOAT ELSE (i / 33.0)::FLOAT END AS f,
    CASE i % 7 WHEN 0 THEN NULL WHEN 1 THEN '-0'::DOUBLE
      WHEN 2 THEN 'Infinity'::DOUBLE WHEN 3 THEN '-Infinity'::DOUBLE
      WHEN 4 THEN 'NaN'::DOUBLE ELSE i / 33.0 END AS d
  FROM range(4099) t(i)
)
SELECT f, d, [f, NULL] AS samples, [d, NULL]::DOUBLE[2] AS pair,
       struct_pack(detail := struct_pack(measurement := d), samples := [f]) AS summary,
       MAP(['reading'], [f]) AS named
FROM src
SQL;
function bits(?float $value): ?string {
    // Raw double bytes distinguish signed zero and let NaNs compare exactly.
    return $value === null ? null : bin2hex(pack('E', $value));
}
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $seen = 0;
    $kinds = [];
    $sawNaN = false;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$f, $d, $samples, $pair, $summary, $named] = $row;
        if (($f !== null && !is_float($f)) || ($d !== null && !is_float($d))
            || $samples->type !== 'FLOAT[]' || $pair->type !== 'DOUBLE[2]'
            || $samples->value[1] !== null || $pair->value[1] !== null
            || bits($samples->value[0]) !== bits($f) || bits($pair->value[0]) !== bits($d)
            || bits($summary->value['detail']['measurement']) !== bits($d)
            || bits($summary->value['samples'][0]) !== bits($f)
            || $named->value[0]['key'] !== 'reading' || bits($named->value[0]['value']) !== bits($f)) {
            throw new RuntimeException("Unexpected floating-point payload at row $seen");
        }
        $kinds[bits($f) ?? 'NULL'] = true;
        $sawNaN = $sawNaN || ($f !== null && is_nan($f));
        $seen++;
    }
    if (!isset($kinds['NULL'], $kinds['8000000000000000'], $kinds['7ff0000000000000'],
               $kinds['fff0000000000000']) || !$sawNaN) {
        throw new RuntimeException('Missing floating-point input cases');
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $seen);
}
if ($db->query('SELECT []::FLOAT[]')->fetchColumn()->value !== []) {
    throw new RuntimeException('Unexpected empty floating-point list');
}
foreach ([127, 128] as $depth) {
    $literal = str_repeat('[', $depth) . '0.125::DOUBLE' . str_repeat(']', $depth);
    try {
        $value = $db->query('SELECT ' . $literal)->fetchColumn()->value;
        if ($depth === 128) throw new RuntimeException('Expected native depth error');
        for ($level = 0; $level < $depth; $level++) {
            $value = $value[0];
        }
        if ($value !== 0.125) throw new RuntimeException('Unexpected deepest scalar');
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
depth limit preserved
