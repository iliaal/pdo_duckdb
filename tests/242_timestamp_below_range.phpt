--TEST--
pdo_duckdb: a timestamp before DuckDB's range fails the fetch or renders, scalar or nested, instead of aborting
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
/* Values computed from a column reach the fetch; constants fail in the query.
 * DuckDB 1.5 and 2.0.0 cannot render them, 2.0.1 can. */
$cases = [
    'TIMESTAMP' => ['make_timestamp(x)', -9223372022400000001, '290309-12-21 (BC) 23:59:59.999999'],
    'TIMESTAMPTZ' => ['to_timestamp(x)', -9223372030000, '290309-12-21 (BC) 21:53:20+00'],
    'TIMESTAMP_S' => ['make_timestamp(x)::TIMESTAMP_S', -9223372024000000000, '290309-12-21 (BC) 23:33:20'],
    'TIMESTAMP_MS' => ['epoch_ms(x)::TIMESTAMP_MS', -9223372030000000, '290309-12-21 (BC) 21:53:20'],
];
$shapes = [
    'scalar' => ['%s', false],
    'list' => ['[%s]', false],
    'struct' => ['struct_pack(a := %s)', false],
    'map' => ['MAP([1], [%s])', false],
    'native list' => ['[%s]', true],
];

$db = new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
foreach ($cases as $type => [$expr, $value, $text]) {
    foreach ($shapes as $shape => [$format, $native]) {
        $db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, $native);
        $sql = 'SELECT ' . sprintf($format, $expr) . " FROM (VALUES ($value)) t(x)";
        try {
            $got = $db->query($sql)->fetchColumn();
            $got = $native ? $got->value[0] : $got;
            $ok = str_contains($got, $text);
        } catch (PDOException $e) {
            $got = $e->getMessage();
            $ok = str_ends_with($got, ' Conversion Error: Date out of range in timestamp conversion');
        }
        if (!$ok) {
            echo "$type $shape: $got\n";
        }
    }
    echo "$type done\n";
}

/* The ends of the range and the rows around a failing one still read. */
$db->setAttribute(PDO::DUCKDB_ATTR_NATIVE_STRUCTURES, false);
$stmt = $db->query("SELECT make_timestamp(x), [make_timestamp(x)] FROM (VALUES
    (-9223372022400000000), (9223372036854775806), (NULL)) t(x)");
foreach ($stmt->fetchAll(PDO::FETCH_NUM) as $row) {
    echo implode(' ', array_map(fn ($v) => $v ?? 'NULL', $row)), "\n";
}
var_dump($db->query("SELECT '-infinity'::TIMESTAMP, 'infinity'::TIMESTAMPTZ,
    '-infinity'::TIMESTAMP_S, ['infinity'::TIMESTAMP_MS]")->fetch(PDO::FETCH_NUM));

$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_SILENT);
$stmt = $db->query('SELECT n, make_timestamp(x) FROM (VALUES
    (1, 0), (2, -9223372022400000001), (3, 1)) t(n, x) ORDER BY n');
var_dump($stmt->fetch(PDO::FETCH_NUM)[0]);
$row = $stmt->fetch(PDO::FETCH_NUM);
var_dump($row === false ? $stmt->errorCode() === 'HY000' : $row[1] === '290309-12-21 (BC) 23:59:59.999999');
var_dump($stmt->fetch(PDO::FETCH_NUM));
?>
--EXPECT--
TIMESTAMP done
TIMESTAMPTZ done
TIMESTAMP_S done
TIMESTAMP_MS done
290309-12-22 (BC) 00:00:00 ['290309-12-22 (BC) 00:00:00']
294247-01-10 04:00:54.775806 ['294247-01-10 04:00:54.775806']
NULL [NULL]
array(4) {
  [0]=>
  string(9) "-infinity"
  [1]=>
  string(8) "infinity"
  [2]=>
  string(9) "-infinity"
  [3]=>
  string(10) "[infinity]"
}
int(1)
bool(true)
array(2) {
  [0]=>
  int(3)
  [1]=>
  string(26) "1970-01-01 00:00:00.000001"
}
