--TEST--
pdo_duckdb: native temporal lists and fixed arrays preserve scalar rendering including fallback values
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true, PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
$db->exec("SET TimeZone='UTC'");
$types = [
    'DATE' => ['0001-01-01','4000-01-01 (BC)','2024-02-29','10000-01-01','infinity','-infinity'],
    'TIME' => ['00:00:00','12:34:56.123456','23:59:59.999999','24:00:00'],
    'TIME_NS' => ['00:00:00','12:34:56.123456789','23:59:59.999999999'],
    'TIMETZ' => ['00:00:00+00','12:34:56.123456+05:30','23:59:59.999999-15:59:59'],
    'TIMESTAMP' => ['0001-01-01','2024-02-29 12:34:56.123456','0001-01-01 (BC)','infinity','-infinity'],
    'TIMESTAMP_S' => ['1970-01-01','2024-02-29 12:34:56','0001-01-01 (BC)','infinity','-infinity'],
    'TIMESTAMP_MS' => ['1969-12-31 23:59:59.999','2024-02-29 12:34:56.123','0001-01-01 (BC)','infinity','-infinity'],
    'TIMESTAMP_NS' => ['1677-09-22 00:00:00.000000001','1969-12-31 23:59:59.999999999','2024-02-29 12:34:56.123456789','infinity','-infinity'],
    'TIMESTAMPTZ' => ['1969-12-31 23:59:59.999999+00','2024-02-29 12:34:56.123456+05:30','infinity','-infinity'],
    'INTERVAL' => ['0 days','-5 days','1 year -1 month 3 days 10:00:00.5','-00:00:00.000001'],
];
if (str_starts_with($db->query('SELECT version()')->fetchColumn(), 'v2.')) {
    $types['TIMESTAMPTZ_NS'] = ['1969-12-31 23:59:59.999999999+00','2024-02-29 12:34:56.123456789+05:30','infinity','-infinity'];
}
foreach ($types as $type => $literals) {
    $values = implode(',', array_map(fn($v) => "'$v'::$type", $literals));
    $n = count($literals) + 1;
    $db->exec("CREATE OR REPLACE TABLE t AS SELECT i, CASE WHEN i % $n = 0 THEN NULL ELSE [$values][(i % $n)::INTEGER] END AS v FROM range(4099) r(i)");
    foreach ([false,true] as $stream) {
        $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED,$stream);
        $st = $db->query("SELECT i, v, [v, NULL, $values], array_value(v,NULL::$type), [[v],[]::{$type}[]], {'v': v}, CASE WHEN v IS NOT NULL THEN MAP([v],[v]) END FROM t ORDER BY i");
        $want = [];
        for ($i=0; ($row=$st->fetch(PDO::FETCH_NUM))!==false; $i++) {
            [$id,$v,$list,$fixed,$nested,$struct,$map]=$row;
            if ($i===0) $literalStrings=array_slice($list->value,2);
            if ($id!==$i || $list->value!==[$v,null,...$literalStrings] || $fixed->value!==[$v,null] ||
                $nested->value!==[[$v],[]] || $struct->value!==['v'=>$v] ||
                ($v===null ? $map!==null : $map->value!==[['key'=>$v,'value'=>$v]]) ||
                ($i%$n ? $v!==$literalStrings[$i%$n-1] : $v!==null)) {
                throw new RuntimeException("Unexpected $type row $i: ".var_export($row,true));
            }
            if ($i===1) $saved=$list;
        }
        $st->closeCursor();
        if ($i!==4099 || $saved->value!==[$literalStrings[0],null,...$literalStrings]) throw new RuntimeException("Retained $type changed");
    }
    if ($db->query("SELECT []::{$type}[]")->fetchColumn()->value!==[]) throw new RuntimeException('empty list');
}
echo "temporal values and collection lifetime OK\n";
$db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED,false);
foreach ([127,128] as $depth) {
    try {
        $value = $db->query('SELECT '.str_repeat('[',$depth)."DATE '2024-02-29'".str_repeat(']',$depth))->fetchColumn()->value;
        if ($depth===128) throw new RuntimeException('expected depth failure');
        for ($i=0;$i<$depth;$i++) $value=$value[0];
        if ($value!=='2024-02-29') throw new RuntimeException('deepest value changed');
    } catch (PDOException $e) {
        if ($depth!==128 || $e->getCode()!=='HY000' || !str_contains($e->getMessage(),'maximum nesting depth (128)')) throw $e;
    }
}
echo "depth preserved\n";
/* Rendering an exceptional stored timestamp after a preceding valid cell
 * must retain the engine's error or exact string, then leave the next row usable. */
$db->setAttribute(PDO::ATTR_ERRMODE,PDO::ERRMODE_SILENT);
$db->exec("CREATE TABLE bad_time AS SELECT i, [TIMESTAMP '2024-01-01', make_timestamp(x), NULL, TIMESTAMP '2025-01-01'] AS v
    FROM (VALUES (1,0),(2,-9223372022400000001),(3,1)) t(i,x)");
$st=$db->query("SELECT i, v FROM bad_time ORDER BY i");
$first=$st->fetch(PDO::FETCH_NUM);
if ($first[0]!==1 || $first[1]->value!==['2024-01-01 00:00:00','1970-01-01 00:00:00',null,'2025-01-01 00:00:00']) throw new RuntimeException('first row');
$second=$st->fetch(PDO::FETCH_NUM);
if ($second===false) {
    if ($st->errorCode()!=='HY000' || !str_contains($st->errorInfo()[2],'Date out of range in timestamp conversion')) throw new RuntimeException('unexpected error');
} elseif ($second[0]!==2 || $second[1]->value!==['2024-01-01 00:00:00','290309-12-21 (BC) 23:59:59.999999',null,'2025-01-01 00:00:00']) {
    throw new RuntimeException('unexpected fallback result');
}
$third=$st->fetch(PDO::FETCH_NUM);
if ($third[0]!==3 || $third[1]->value!==['2024-01-01 00:00:00','1970-01-01 00:00:00.000001',null,'2025-01-01 00:00:00']) throw new RuntimeException('next row');
echo "fallback error and following row preserved\n";

?>
--EXPECT--
temporal values and collection lifetime OK
depth preserved
fallback error and following row preserved
