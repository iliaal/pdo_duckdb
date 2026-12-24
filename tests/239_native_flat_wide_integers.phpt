--TEST--
pdo_duckdb: wider flat native integer collections preserve exact values and nulls
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$sql = <<<'SQL'
WITH src AS (
    SELECT i, CASE WHEN i % 13 = 0 THEN NULL ELSE (65535 - i)::USMALLINT END AS us,
           CASE WHEN i % 11 = 0 THEN NULL ELSE (4294967295 - i)::UINTEGER END AS ui,
           CASE WHEN i % 7 = 0 THEN NULL ELSE (-80000000000 + i)::BIGINT END AS b
    FROM range(4099) t(i)
)
SELECT i, [us, 0::USMALLINT, 65535::USMALLINT, NULL] AS usl,
       [NULL, us]::USMALLINT[2] AS usa,
       [ui, 0::UINTEGER, 2147483647::UINTEGER, 2147483648::UINTEGER, 4294967295::UINTEGER, NULL] AS uil,
       [NULL, ui]::UINTEGER[2] AS uia,
       [b, '-9223372036854775808'::BIGINT, '9223372036854775807'::BIGINT, 2147483647::BIGINT, '-2147483649'::BIGINT, NULL] AS bl,
       [NULL, b]::BIGINT[2] AS ba,
       [[us], [NULL::USMALLINT]] AS nested,
       [[ui], [NULL::UINTEGER]] AS nested_ui,
       [[b], [NULL::BIGINT]] AS nested_big,
       struct_pack(codes := [us], parcels := [ui], accounts := [b]) AS rec,
       [i::INTEGER, NULL] AS control
FROM src
SQL;
function nativeInt(string $s): int|string {
    $i = (int) $s;
    return (string)$i === $s ? $i : $s;
}
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $stmt = $db->query($sql);
    $seen = 0;
    while ($row = $stmt->fetch(PDO::FETCH_NUM)) {
        [$i, $usl, $usa, $uil, $uia, $bl, $ba, $nested, $nestedUi, $nestedBig, $rec, $control] = $row;
        $us = $i % 13 === 0 ? null : 65535 - $i;
        $ui = $i % 11 === 0 ? null : nativeInt(sprintf('%.0f', 4294967295 - $i));
        $b = $i % 7 === 0 ? null : nativeInt(sprintf('%.0f', -80000000000 + $i));
        if ($i !== $seen || $usl->type !== 'USMALLINT[]' || $usl->value !== [$us, 0, 65535, null]
            || $usa->type !== 'USMALLINT[2]' || $usa->value !== [null, $us]
            || $uil->type !== 'UINTEGER[]' || $uil->value !== [$ui, 0, 2147483647, nativeInt('2147483648'), nativeInt('4294967295'), null]
            || $uia->type !== 'UINTEGER[2]' || $uia->value !== [null, $ui]
            || $bl->type !== 'BIGINT[]' || $bl->value !== [$b, nativeInt('-9223372036854775808'), nativeInt('9223372036854775807'), 2147483647, nativeInt('-2147483649'), null]
            || $ba->type !== 'BIGINT[2]' || $ba->value !== [null, $b]
            || $nested->value !== [[$us], [null]]
            || $nestedUi->value !== [[$ui], [null]] || $nestedBig->value !== [[$b], [null]]
            || $rec->value !== ['codes' => [$us], 'parcels' => [$ui], 'accounts' => [$b]]
            || $control->value !== [$i, null]) {
            throw new RuntimeException("Unexpected wide integer payload at row $seen");
        }
        ++$seen;
    }
    printf("%s: %d rows\n", $unbuffered ? 'streamed' : 'buffered', $seen);
}
foreach (['USMALLINT', 'UINTEGER', 'BIGINT'] as $type) {
    var_dump($db->query("SELECT []::$type"."[]")->fetchColumn()->value);
}
?>
--EXPECT--
buffered: 4099 rows
streamed: 4099 rows
array(0) {
}
array(0) {
}
array(0) {
}
