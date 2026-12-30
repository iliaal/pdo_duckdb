--TEST--
pdo_duckdb: native common keys preserve values, exact field spelling, and retained map memory
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:;threads=1', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => true]);
$db->exec("CREATE TABLE shipments AS SELECT i, MAP(range(16), list_transform(range(16), lambda x: CASE WHEN x % 7 = 0 THEN NULL ELSE i+x END)) AS v FROM range(1024) r(i)");
foreach ([false, true] as $unbuffered) {
    $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, $unbuffered);
    $st = $db->query('SELECT v FROM shipments ORDER BY i');
    $before = memory_get_usage();
    $rows = $st->fetchAll(PDO::FETCH_COLUMN);
    $memory = memory_get_usage() - $before;
    if (count($rows) !== 1024) throw new RuntimeException('row count');
    if (PHP_INT_SIZE === 8 && !PHP_DEBUG && getenv("USE_ZEND_ALLOC") !== "0" && $memory > 0 && $memory >= 7600000) {
        throw new RuntimeException("retained map memory: $memory");
    }
    $st->closeCursor();
    unset($st);
    foreach ($rows as $i => $row) {
        $expected = [];
        foreach (range(0, 15) as $j) $expected[] = ['key'=>$j, 'value'=>$j % 7 === 0 ? null : $i+$j];
        if (array_keys(get_object_vars($row)) !== ['type','value'] || $row->value !== $expected) {
            throw new RuntimeException("map row $i");
        }
    }
    $rows[0]->value[1]['key'] = -1;
    if ($rows[1]->value[1]['key'] !== 1) throw new RuntimeException('map key changed across rows');
    unset($rows);
}
echo "map keys and retained memory OK\n";
$db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, false);
$fields = $db->query("SELECT {'key': 1,'value': 2,'type': 3,'keyx': 4,'ValueX': 5,'13': 6,'013': 7,'tyPeX': 8,'KEY_': 9,'foo': 10,'kind': 11,'other': 12,'ke': 13,'typ': 14,'valu': 15}")->fetchColumn();
$want = ['key'=>1,'value'=>2,'type'=>3,'keyx'=>4,'ValueX'=>5,13=>6,'013'=>7,'tyPeX'=>8,'KEY_'=>9,'foo'=>10,'kind'=>11,'other'=>12,'ke'=>13,'typ'=>14,'valu'=>15];
if ($fields->value !== $want) throw new RuntimeException(var_export($fields,true));
$fields->value['key'] = 55;
$want['key'] = 55;
if ($fields->value !== $want) throw new RuntimeException('field mutation');
$st = $db->prepare('SELECT CAST(? AS JSON)');
$st->execute(['{"key":1,"key":null,"value":{"type":true,"Key":false},"typex":"data"}']);
$json = $st->fetchColumn();
$want = ['type'=>'JSON','value'=>['type'=>'object','value'=>[
    ['key'=>'key','value'=>['type'=>'number','value'=>'1']],
    ['key'=>'key','value'=>null],
    ['key'=>'value','value'=>['type'=>'object','value'=>[
        ['key'=>'type','value'=>true], ['key'=>'Key','value'=>false],
    ]]],
    ['key'=>'typex','value'=>'data'],
]]];
if (get_object_vars($json) !== $want) throw new RuntimeException(var_export($json,true));
$st = $db->query("SELECT union_value(value := 47)");
if ($st->fetchColumn()->value !== ['tag'=>'value','value'=>47]) throw new RuntimeException('union');
echo "struct, JSON and union keys OK\n";
?>
--EXPECT--
map keys and retained memory OK
struct, JSON and union keys OK
