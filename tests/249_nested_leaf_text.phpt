--TEST--
pdo_duckdb: nested BLOB, BIT, INTERVAL, TIMETZ, TIME_NS and ENUM leaves match CAST(... AS VARCHAR)
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$labels = ['new', '', 'null', ' lead', 'trail ', "it's", 'a\\b', 'x:y', 'é', str_repeat('long ', 20) . "'"];
$db->exec("CREATE TYPE label AS ENUM ('" . implode("', '", array_map(fn($s) => str_replace("'", "''", $s), $labels)) . "')");
$db->exec("CREATE TYPE wide AS ENUM (SELECT 'v:' || i FROM range(300) t(i))");
$db->exec("CREATE TYPE large AS ENUM (SELECT 'w' || i FROM range(1025) t(i))");
$values = [
    'label' => array_map(fn($i) => "enum_range(NULL::label)[$i]::label", range(1, count($labels))),
    'wide' => ["'v:0'", "'v:255'", "'v:256'", "'v:299'"],
    'large' => ["'w0'", "'w1024'"],
    'BLOB' => ["'plain'", "''", "'null'", "' '", "'k: v'", "' a\\x00'", "'a\\x00 '", "'a\\x00b'", "'a,\\x00'", "'\\x1F \\x7E\\x7F'",
        "'\\x22\\x27\\x5C'", "'\\x00\\xAB\\xFF'", "repeat('\\x00', 101) || 'aaa\\x00'", "repeat('\\x00', 300)::BLOB", "repeat('a:\\x80', 400)::BLOB"],
    'BIT' => ["'1'", "'0'", "'10110'", "'0000000011111111'"],
    'INTERVAL' => ["INTERVAL 3 DAY", "INTERVAL 0 DAY", "INTERVAL '-14 months'", "INTERVAL '1 day -00:00:01.5'", "INTERVAL '2562047788 hours'"],
    'TIMETZ' => ["'10:00:00+00'", "'10:00:00.5-05:30'", "'10:00:00+09:00:01'", "'10:00:00-00:00:59'", "'23:59:59.999999+15:59:59'"],
    'TIME_NS' => ["'10:00:00'", "'10:00:00.123456789'", "'24:00:00'"],
];
$shapes = ['[%1$s, NULL, %1$s]', '[%1$s, NULL]::%2$s[2]', "{'a': %1\$s, 'b': 1}", 'MAP {%1$s: %1$s}', 'MAP {1: %1$s, 2: NULL}',
    '[[%1$s]]', 'union_value(u := %1$s)', '[union_value(u := %1$s)]', "{'u': union_value(u := %1\$s)}"];
$checked = 0;
foreach ($values as $type => $literals) {
    foreach ($literals as $literal) {
        foreach ($shapes as $shape) {
            $expr = sprintf($shape, "($literal)::$type", $type);
            $row = $db->query("SELECT v, CAST(v AS VARCHAR), typeof(v) FROM (SELECT $expr AS v) CROSS JOIN range(2)")->fetchAll(PDO::FETCH_NUM);
            foreach ($row as [$got, $want]) {
                $checked++;
                if ($got !== $want) {
                    echo "$expr\n  got      ", json_encode($got), "\n  expected ", json_encode($want), "\n";
                }
            }
        }
    }
}
echo "$checked values checked\n";
echo $db->query("SELECT [e, e2, e] FROM (SELECT 'x:y'::label e, ''::label e2)")->fetchColumn(), "\n";
echo $db->query("SELECT ['a b'::BLOB, 'a, b'::BLOB]")->fetchColumn(), "\n";
?>
--EXPECT--
864 values checked
['x:y', '', 'x:y']
[a b, 'a, b']
