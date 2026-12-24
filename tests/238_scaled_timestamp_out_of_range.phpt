--TEST--
pdo_duckdb: a stored TIMESTAMP_S or TIMESTAMP_MS value outside DuckDB's range fails the fetch instead of aborting
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
/* SQL casts refuse these values, so the database is a file written by the
 * DuckDB 1.5.6 C API (ATTACH with BLOCK_SIZE 16384), kept as its non-zero runs.
 * Table t(n, s TIMESTAMP_S, m TIMESTAMP_MS): odd rows hold s, even rows m,
 * each one step past the microsecond range, below it in rows 1-2 and above it
 * in rows 3-4. */
$runs = [
    0 => '942d895a816e8f0f4455434b40',
    52 => '76312e352e36',
    84 => '30363963633966396235',
    4096 => '77568a2704a150be01',
    4127 => '2b02',
    4137 => '40000000000000000800000000000001',
    8192 => '377fc6decfd20bd3',
    8208 => 'ffffffffffffffffffffffffffffffff',
    8233 => '40000000000000000800000000000001',
    8276 => '30363963633966396235',
    12288 => '2fe996529d36283bffffffffffffffff6400026300026400016400026600046d61696e690000ffffffff630001640001640001650001666600046d61696e690000c8000174c9006400036400016e650064000dffff670000680000ffff640001736500640011ffff670000680000ffff6400016d6500640012ffff670000680000ffffffffffff65006400808080808080808002650060ffff660004670000680000ffffffff',
    12551 => '026400016500046600640001ffff67000168006400006500016600006700c800640001650001ffffc900640001650004ffffffffffffffff6500640001650004660064007fffff67000268006400006500016600006700ffffffffffffffffffff6400016500046600640001650010ffff67000368006400006500016600006700c800640001650089cabea1c8f37dffffc9006400016500f7b5c1deb78c02ffffffffffffffff65006400016500046600640001650030ffff67000168006400016500016600006700ffffffffffffffffffff64000165000466006400016500b002ffff670003680064000065000166',
    12799 => '03006700c800640001650088d8f2d0c5ecce6fffffc9006400016500f8a78dafba93b110ffffffffffffffff650064000165000466006400016500d002ffff67000168006400016500016600006700ffffffffffffffffffff6400030164006400006500016600046700c800640001650001ffffc900640001650004ffffffffffff6500016400046500046600016400016500911848594c4c',
    13047 => '04',
    13261 => '01',
    13295 => '05',
    13543 => '06',
    13757 => '01',
    13791 => '07',
    13861 => '01',
    14039 => '08',
    14287 => '09',
    14535 => '0a',
    14783 => '0b',
    15031 => '0c',
    15279 => '0d',
    15527 => '0e',
    15775 => '0f',
    15941 => '01',
    16023 => '10',
    16141 => 'ffffffffffff0164006400016500016600026700c800640001650089cabea1c8f37dffffc9006400016500f7b5c1deb78c02ffffffffffff6500016400046500046600016400016500911848594c4c',
    16271 => '11',
    16519 => '12',
    16767 => '13',
    17015 => '14',
    17263 => '15',
    17425 => '01',
    17511 => '16',
    17759 => '17',
    18007 => '18',
    18255 => '19',
    18465 => '01',
    18503 => '1a',
    18751 => '1b',
    18999 => '1c',
    19247 => '1d',
    19409 => 'ffffffffffff0164006400016500016600026700c800640001650088d8f2d0c5ecce6fffffc9006400016500f8a78dafba93b110ffffffffffff650001640004650004660001640001650091184859000000000000001e4c4c',
    19743 => '1f',
    19991 => '20',
    20239 => '21',
    20487 => '22',
    20599 => '02',
    20735 => '23',
    20983 => '24',
    21231 => '25',
    21479 => '26',
    21727 => '27',
    21975 => '28',
    22039 => '05',
    22223 => '29',
    22471 => '2a',
    22679 => 'ffffffffffff65000164000165',
    22701 => 'ffff650001c8008010ffffffffffffffffffffffff01000000000000006400006500046600036400808080808080808001650008ffff6400808080808080808001650068ffff64008080808080808080016500da01ffff670000ffff',
    22960 => 'ffffffffffffffff',
    22976 => '010000000000000001000000000000000500000001',
    23017 => 'f0ffff',
    28672 => '67879ee342f99b8401000000020000000300000004000000180000000000000009a52f849cf7fffff75ad07b630800000200020000000000f5ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff180000000000000008ac1c5a643bdffff853e3a59bc420000300010000000000faffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff',
];
$image = str_repeat("\0", 45056);
foreach ($runs as $offset => $hex) {
    $image = substr_replace($image, hex2bin($hex), $offset, strlen($hex) / 2);
}
$file = __DIR__ . '/238_range.duckdb';
file_put_contents($file, $image);

$db = new PDO("duckdb:$file");
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
foreach ([1 => 's', 2 => 'm', 3 => 's', 4 => 'm'] as $n => $column) {
    try {
        $db->query("SELECT $column FROM t WHERE n = $n")->fetch();
        echo "row $n: fetched\n";
    } catch (PDOException $e) {
        echo "row $n: ", preg_replace('/^.*(Could not convert .*\))$/', '$1', $e->getMessage()), "\n";
    }
}
/* The other column of each row is NULL and still reads. */
var_dump($db->query('SELECT m, s IS NULL FROM t WHERE n = 1')->fetch(PDO::FETCH_NUM) === [null, 0]);
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_SILENT);
$stmt = $db->query('SELECT s FROM t WHERE n = 1');
var_dump($stmt->fetch(), $stmt->errorCode());
?>
--CLEAN--
<?php
@unlink(__DIR__ . '/238_range.duckdb');
@unlink(__DIR__ . '/238_range.duckdb.wal');
?>
--EXPECT--
row 1: Could not convert Timestamp(S) to Timestamp(US)
row 2: Could not convert Timestamp(MS) to Timestamp(US)
row 3: Could not convert Timestamp(S) to Timestamp(US)
row 4: Could not convert Timestamp(MS) to Timestamp(US)
bool(true)
bool(false)
string(5) "HY000"
