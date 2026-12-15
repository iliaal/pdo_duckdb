--TEST--
pdo_duckdb: Appender skips the CAST probe only for plain integer, date and timestamp strings
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
// Plain strings append without the probe. Strings just outside the plain
// shapes still take the probe: castable ones append, and uncastable ones throw
// the probe's error without invalidating the appender or its buffered rows.
$cases = [
    ['TINYINT', ['99', '-99', '-0', '00', '-128', '127', '+1', '1e2'], ['128', '-129', '1e3']],
    ['SMALLINT', ['9999', '-9999', '-32768', '32767', '1.0', '1.'], ['32768', '1..']],
    ['INTEGER', ['999999999', '-999999999', '2147483647', '-2147483648', ' 7'], ['2147483648', '1-', '']],
    ['BIGINT', ['999999999999999999', '-999999999999999999', '9223372036854775807'], ['9223372036854775808', '--1']],
    ['HUGEINT', [str_repeat('9', 38), '-' . str_repeat('9', 38), '0' . str_repeat('9', 38)], [str_repeat('9', 39), '-']],
    ['UTINYINT', ['99', '00', '255'], ['256', '-1']],
    ['USMALLINT', ['9999', '65535'], ['65536', '-0x']],
    ['UINTEGER', ['999999999', '4294967295'], ['4294967296', 'x']],
    ['UBIGINT', ['9999999999999999999', '18446744073709551615'], ['18446744073709551616', '-1']],
    ['UHUGEINT', [str_repeat('9', 38), '0' . str_repeat('9', 38)], [str_repeat('9', 39), '-1']],
    ['DATE', ['2024-02-29', '2000-02-29', '0001-01-01', '9999-12-31', '2024-2-9', '2024-01-01 ', '0000-02-29', '2024/01/01'],
        ['2023-02-29', '1900-02-29', '2024-04-31', '2024-13-01', '2024-00-10', '2024-01-00',
         '2024x01-01', '2024-01x01', '20x4-01-01', '2024-0x-01', '2024-01-0x', '2024-0:-01', '2024-01-0:',
         '2024-01-01x']],
    ['TIMESTAMP', ['2024-02-29 23:59:59', '9999-12-31 23:59:59.999999', '0001-01-01 00:00:00.1',
        '2024-01-01T01:02:03', '2024-01-01 00:00:00.1234567', '2024-01-01 1:02:03', '2024-01-01 00:00:00.',
        '0000-01-01 00:00:00', '9999-12-31 23:59:59.' . str_repeat('9', 1000)],
        ['2023-02-29 00:00:00', '2024-01-01 24:00:01', '2024-01-01 00:60:00', '2024-01-01 00:00:61',
         '2024-01-01 00:00:00.12x', '2024-01-01x01:02:03', '2024-01-01 01x02:03', '2024-01-01 01:02x03',
         '2024-01-01 0x:02:03', '2024-01-01 01:0x:03', '2024-01-01 01:02:0x', '2024-01-01 00:00:00x',
         '2024-01-01 0;:02:03', '2024-01-01 01:0;:03', '2024-01-01 01:02:0;']],
];
foreach ($cases as [$type, $good, $bad]) {
    $db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
    $db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
    $db->exec("CREATE TABLE t (id INTEGER, v $type)");
    $app = $db->duckdbAppender('t');
    $id = 0;
    foreach ($good as $value) {
        $app->appendRow(++$id, $value);
    }
    foreach ($bad as $value) {
        try {
            $app->appendRow(++$id, $value);
            echo "$type ", var_export($value, true), ": accepted\n";
        } catch (PDOException $e) {
            $probe = str_contains($e->getMessage(), 'SELECT CAST(? AS ') ? 'probe' : 'native';
            echo "$type ", var_export($value, true), ": $probe\n";
        }
    }
    $app->appendRow(++$id, $good[0]);
    $app->close();
    $rows = $db->query('SELECT id, v::VARCHAR FROM t ORDER BY id')->fetchAll(PDO::FETCH_NUM);
    echo "$type: ", implode(' ', array_map(fn ($r) => "$r[0]=$r[1]", $rows)), "\n";
}
?>
--EXPECT--
TINYINT '128': probe
TINYINT '-129': probe
TINYINT '1e3': probe
TINYINT: 1=99 2=-99 3=0 4=0 5=-128 6=127 7=1 8=100 12=99
SMALLINT '32768': probe
SMALLINT '1..': probe
SMALLINT: 1=9999 2=-9999 3=-32768 4=32767 5=1 6=1 9=9999
INTEGER '2147483648': probe
INTEGER '1-': probe
INTEGER '': probe
INTEGER: 1=999999999 2=-999999999 3=2147483647 4=-2147483648 5=7 9=999999999
BIGINT '9223372036854775808': probe
BIGINT '--1': probe
BIGINT: 1=999999999999999999 2=-999999999999999999 3=9223372036854775807 6=999999999999999999
HUGEINT '999999999999999999999999999999999999999': probe
HUGEINT '-': probe
HUGEINT: 1=99999999999999999999999999999999999999 2=-99999999999999999999999999999999999999 3=99999999999999999999999999999999999999 6=99999999999999999999999999999999999999
UTINYINT '256': probe
UTINYINT '-1': probe
UTINYINT: 1=99 2=0 3=255 6=99
USMALLINT '65536': probe
USMALLINT '-0x': probe
USMALLINT: 1=9999 2=65535 5=9999
UINTEGER '4294967296': probe
UINTEGER 'x': probe
UINTEGER: 1=999999999 2=4294967295 5=999999999
UBIGINT '18446744073709551616': probe
UBIGINT '-1': probe
UBIGINT: 1=9999999999999999999 2=18446744073709551615 5=9999999999999999999
UHUGEINT '999999999999999999999999999999999999999': probe
UHUGEINT '-1': probe
UHUGEINT: 1=99999999999999999999999999999999999999 2=99999999999999999999999999999999999999 5=99999999999999999999999999999999999999
DATE '2023-02-29': probe
DATE '1900-02-29': probe
DATE '2024-04-31': probe
DATE '2024-13-01': probe
DATE '2024-00-10': probe
DATE '2024-01-00': probe
DATE '2024x01-01': probe
DATE '2024-01x01': probe
DATE '20x4-01-01': probe
DATE '2024-0x-01': probe
DATE '2024-01-0x': probe
DATE '2024-0:-01': probe
DATE '2024-01-0:': probe
DATE '2024-01-01x': probe
DATE: 1=2024-02-29 2=2000-02-29 3=0001-01-01 4=9999-12-31 5=2024-02-09 6=2024-01-01 7=0001-02-29 (BC) 8=2024-01-01 23=2024-02-29
TIMESTAMP '2023-02-29 00:00:00': probe
TIMESTAMP '2024-01-01 24:00:01': probe
TIMESTAMP '2024-01-01 00:60:00': probe
TIMESTAMP '2024-01-01 00:00:61': probe
TIMESTAMP '2024-01-01 00:00:00.12x': probe
TIMESTAMP '2024-01-01x01:02:03': probe
TIMESTAMP '2024-01-01 01x02:03': probe
TIMESTAMP '2024-01-01 01:02x03': probe
TIMESTAMP '2024-01-01 0x:02:03': probe
TIMESTAMP '2024-01-01 01:0x:03': probe
TIMESTAMP '2024-01-01 01:02:0x': probe
TIMESTAMP '2024-01-01 00:00:00x': probe
TIMESTAMP '2024-01-01 0;:02:03': probe
TIMESTAMP '2024-01-01 01:0;:03': probe
TIMESTAMP '2024-01-01 01:02:0;': probe
TIMESTAMP: 1=2024-02-29 23:59:59 2=9999-12-31 23:59:59.999999 3=0001-01-01 00:00:00.1 4=2024-01-01 01:02:03 5=2024-01-01 00:00:00.123456 6=2024-01-01 01:02:03 7=2024-01-01 00:00:00 8=0001-01-01 (BC) 00:00:00 9=9999-12-31 23:59:59.999999 25=2024-02-29 23:59:59
