--TEST--
pdo_duckdb: fractional seconds preserve leading zeros and trim trailing zeros
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$db->exec("SET TimeZone='UTC'");
$cases = [
    "TIME '00:00:00'" => "00:00:00",
    "TIME '00:00:00.100000'" => "00:00:00.1",
    "TIME '01:02:03.000001'" => "01:02:03.000001",
    "TIME '23:59:59.999999'" => "23:59:59.999999",
    "TIME_NS '01:02:03.100000000'" => "01:02:03.1",
    "TIME_NS '01:02:03.000000001'" => "01:02:03.000000001",
    "TIME_NS '01:02:03.100020030'" => "01:02:03.10002003",
    "TIME_NS '23:59:59.999999999'" => "23:59:59.999999999",
    "TIMETZ '01:02:03.000120+02:30:15'" => "01:02:03.00012+02:30:15",
    "TIMESTAMP '1969-12-31 23:59:59.999990'" => "1969-12-31 23:59:59.99999",
    "TIMESTAMPTZ '2026-01-02 03:04:05.000010+01'" => "2026-01-02 02:04:05.00001+00",
    "INTERVAL '-1 microsecond'" => "-00:00:00.000001",
    "to_days(1)" => "1 day",
    "to_days(-1)" => "-1 day",
    "to_days(2147483647)" => "2147483647 days",
    "to_days((-2147483648)::INTEGER)" => "-2147483648 days",
    "INTERVAL '-1 day 1 microsecond'" => "-1 day 00:00:00.000001",
    "INTERVAL '2 days 3 hours 120 microseconds'" => "2 days 03:00:00.00012",
    "INTERVAL '1 month 120 microseconds'" => "1 month 00:00:00.00012",
    "INTERVAL '0 microseconds'" => "00:00:00",
    "INTERVAL '99 hours 59 minutes 59 seconds 999999 microseconds'" => "99:59:59.999999",
    "INTERVAL '100 hours 1 minute 2 seconds 30 microseconds'" => "100:01:02.00003",
    "INTERVAL '1 day -101 hours -2 minutes -3 seconds -4 microseconds'" => "1 day -101:02:03.000004",
    "to_microseconds(9223372036854775807::BIGINT)" => "2562047788:00:54.775807",
    "NULL::TIME_NS" => null,
];
foreach ($cases as $expr => $want) {
    [$got, $cast] = $db->query("SELECT $expr, CAST($expr AS VARCHAR)")->fetch(PDO::FETCH_NUM);
    if ($got !== $want || $cast !== $want) {
        throw new RuntimeException("$expr: " . var_export([$got, $cast, $want], true));
    }
}
$expr = "[TIME '01:02:03.000120', TIME '00:00:00.1', NULL]";
[$got, $cast] = $db->query("SELECT $expr, CAST($expr AS VARCHAR)")->fetch(PDO::FETCH_NUM);
var_dump($got === $cast);
echo count($cases), " scalar cases matched\n";
?>
--EXPECT--
bool(true)
25 scalar cases matched
