--TEST--
pdo_duckdb: native enum lists and fixed arrays preserve binary labels and wide dictionary indices
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:;threads=1', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$db->exec("CREATE TYPE shipment AS ENUM(SELECT s FROM (VALUES ('READY-FOR-DISPATCH'), ('HELD'), (chr(0)||'X'), (chr(233)), (''), ('a''b')) t(s))");
$db->exec("CREATE TYPE medium_enum AS ENUM(SELECT printf('label-%05d',i) FROM range(257) t(i))");
$db->exec("CREATE TYPE large_enum AS ENUM(SELECT printf('label-%05d',i) FROM range(65537) t(i))");
$labels = ['READY-FOR-DISPATCH', 'HELD', "\0X", "é", '', "a'b"];
foreach ([false,true] as $streamed) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $streamed);
    $st = $db->query("SELECT i, list_transform(range(0,6), lambda j: CASE (i+j)%6
        WHEN 0 THEN 'READY-FOR-DISPATCH' WHEN 1 THEN 'HELD' WHEN 2 THEN chr(0)||'X'
        WHEN 3 THEN chr(233) WHEN 4 THEN '' ELSE 'a''b' END::shipment) AS payload,
        ['HELD'::shipment, NULL, (chr(0)||'X')::shipment]::shipment[3] AS fixed,
        ['label-00256'::medium_enum, NULL, 'label-00000'::medium_enum] AS medium,
        ['label-65536'::large_enum, NULL, 'label-00000'::large_enum] AS large,
        {'status': ['HELD'::shipment,NULL]} AS nested
        FROM range(4099) t(i)");
    for ($i=0;$i<4099;$i++) {
        $row=$st->fetch(PDO::FETCH_NUM);
        $expected=[];
        for($j=0;$j<6;$j++) $expected[]=$labels[($i+$j)%6];
        if ($row[0] !== $i || $row[1]->value !== $expected ||
            $row[2]->value !== ['HELD',null,"\0X"] ||
            $row[3]->value !== ['label-00256',null,'label-00000'] ||
            $row[4]->value !== ['label-65536',null,'label-00000'] ||
            $row[5]->value !== ['status'=>['HELD',null]]) throw new RuntimeException("bad enum row $i");
        if ($i===0) $saved=$row;
    }
    if ($st->fetch()!==false) throw new RuntimeException('unexpected row');
    $st->closeCursor();
    if ($saved[1]->value !== $labels || $saved[4]->value[0] !== 'label-65536') throw new RuntimeException('retained row changed');
    echo $streamed ? "streamed OK\n" : "buffered OK\n";
}
if ($db->query("SELECT []::shipment[]")->fetchColumn()->value !== []) throw new RuntimeException('empty enum list');
$db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, false);
foreach ([127,128] as $depth) {
    try {
        $v=$db->query('SELECT '.str_repeat('[',$depth)."'HELD'::shipment".str_repeat(']',$depth))->fetchColumn()->value;
        if ($depth===128) throw new RuntimeException('expected depth error');
        for($i=0;$i<$depth;$i++) $v=$v[0];
        if($v!=='HELD')throw new RuntimeException('deep enum');
    } catch(PDOException $e) {
        if($depth!==128 || !str_contains($e->getMessage(), 'maximum nesting depth (128)')) throw $e;
    }
}
echo "empty and depth OK\n";
?>
--EXPECT--
buffered OK
streamed OK
empty and depth OK
