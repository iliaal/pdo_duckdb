--TEST--
pdo_duckdb: Appender casts strings without the CAST probe, and a bad TIMETZ string keeps the appender alive
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
// The query log records each run of the CAST probe. A string that casts must
// append without one, and an uncastable string runs it once for its message.
$db = PHP_VERSION_ID >= 80400 ? PDO::connect('duckdb::memory:') : new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$v1 = str_starts_with($db->query('SELECT version()')->fetchColumn(), 'v1.');
$db->exec("CALL enable_logging('QueryLog')");
$probes = fn () => (int) $db->query("SELECT count(*) FROM duckdb_logs WHERE type = 'QueryLog'"
    . " AND message LIKE 'SELECT CAST(? AS %'")->fetchColumn();
$cases = [
    'BOOLEAN' => [['true', 'F', '1', 'No'], ['maybe', '']],
    'INTEGER' => [['1e3', ' 7'], ['2147483648']],
    'DATE' => [['2024/1/2'], ['2024-02-30']],
    'TIME' => [['12:34:56.789', '1:02:03', '24:00:00'], ['24:00:01', '12:60:00']],
    'TIME_NS' => [['12:34:56.123456789'], ['noon']],
    'TIMETZ' => [['12:34:56', '12:34:56.5-08', '01:02:03+05:30'], ['25:00:00+02', '12:34:56+16', 'noon', '']],
    'TIMESTAMP' => [['2024-01-02T03:04:05', '2024-01-02T03:04:05Z'], ['2024-01-02T25:00:00']],
    'UUID' => [['0123ABCD-4567-89ab-cdef-0123456789ab', '{0123abcd-4567-89ab-cdef-0123456789ab}'],
        ['0123abcd-4567-89ab-cdef-0123456789a', '0123abcd-4567-89ab-cdef-0123456789ag']],
    'BIT' => [['0101'], ['012']],
    // DuckDB 1.5 casts the bad strings of these three types to values it can't
    // read back, so they still take the probe there.
    'TIMESTAMP_S' => [['2024-01-02 03:04:05'], ['294247-01-10 04:00:54.775806']],
    'TIMESTAMP_MS' => [['2024-01-02 03:04:05.678'], ['294247-01-10 04:00:54.775806']],
    'TIMESTAMP_NS' => [['2024-01-02 03:04:05.123456789'], [$v1 ? '1677-09-21 00:12:44' : '1677-09-21 00:12:43']],
];
foreach ($cases as $type => [$good, $bad]) {
    $db->exec("CREATE TABLE t_$type (id INTEGER, v $type)");
    $app = $db->duckdbAppender("t_$type");
    $id = 0;
    foreach ($good as $value) {
        $before = $probes();
        $app->appendRow(++$id, $value);
        $ran = $probes() - $before;
        $want = $v1 && in_array($type, ['TIMESTAMP_S', 'TIMESTAMP_MS', 'TIMESTAMP_NS'], true) ? 1 : 0;
        if ($ran !== $want) {
            echo "$type '$value': $ran probes, expected $want\n";
        }
    }
    foreach ($bad as $value) {
        $before = $probes();
        try {
            $app->appendRow(++$id, $value);
            echo "$type '$value': accepted\n";
        } catch (Throwable $e) {
            $ran = $probes() - $before;
            if ($ran !== 1 || !($e instanceof PDOException)
                || !str_starts_with($e->getMessage(), 'Failed to append value: Conversion Error: ')) {
                echo "$type '$value': $ran probes, ", $e->getMessage(), "\n";
            }
        }
    }
    try {
        // The rejected strings left the appender and its buffered rows alone.
        $app->appendRow(99, null);
        $app->close();
    } catch (Error $e) {
        echo "$type: ", $e->getMessage(), "\n";
    }
    $rows = $db->query("SELECT id, v::VARCHAR FROM t_$type ORDER BY id")->fetchAll(PDO::FETCH_NUM);
    echo "$type: ", implode(' | ', array_map(fn ($r) => $r[0] . '=' . ($r[1] ?? 'NULL'), $rows)), "\n";
}
?>
--EXPECT--
BOOLEAN: 1=true | 2=false | 3=true | 4=false | 99=NULL
INTEGER: 1=1000 | 2=7 | 99=NULL
DATE: 1=2024-01-02 | 99=NULL
TIME: 1=12:34:56.789 | 2=01:02:03 | 3=24:00:00 | 99=NULL
TIME_NS: 1=12:34:56.123456789 | 99=NULL
TIMETZ: 1=12:34:56+00 | 2=12:34:56.5-08 | 3=01:02:03+05:30 | 99=NULL
TIMESTAMP: 1=2024-01-02 03:04:05 | 2=2024-01-02 03:04:05 | 99=NULL
UUID: 1=0123abcd-4567-89ab-cdef-0123456789ab | 2=0123abcd-4567-89ab-cdef-0123456789ab | 99=NULL
BIT: 1=0101 | 99=NULL
TIMESTAMP_S: 1=2024-01-02 03:04:05 | 99=NULL
TIMESTAMP_MS: 1=2024-01-02 03:04:05.678 | 99=NULL
TIMESTAMP_NS: 1=2024-01-02 03:04:05.123456789 | 99=NULL
