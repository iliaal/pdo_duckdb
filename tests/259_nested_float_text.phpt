--TEST--
pdo_duckdb: nested FLOAT and DOUBLE leaves match CAST(... AS VARCHAR)
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$values = [
    'DOUBLE' => ['0', '-0.0', 'nan', 'inf', '-inf', '1', '-1.5', '19.99', '0.1', '1e15', '9999999999999998', '1e16', '1e17', '1e23',
        '0.0001', '0.00001', '0.00012345678901234567', '-1.2345678901234567e-300', '1.7976931348623157e308', '2.2250738585072014e-308', '5e-324'],
    'FLOAT' => ['0', '-0.0', 'nan', 'inf', '-inf', '1', '-1.5', '19.99', '0.1', '16777216', '1e16', '1e17',
        '0.0001', '0.00001', '0.00012345678', '-1.2345678e-30', '3.4028235e38', '1.1754944e-38', '1e-45'],
];
$shapes = ['[%1$s, NULL, %1$s]', '[%1$s, NULL]::%2$s[2]', "{'a': %1\$s, 'b': 1}", 'MAP([%1$s, %1$s + 1], [%1$s, NULL])', '[[%1$s]]',
    'union_value(u := %1$s)', '[union_value(u := %1$s)]'];
$checked = 0;
foreach ($values as $type => $literals) {
    foreach ($literals as $literal) {
        foreach ($shapes as $i => $shape) {
            if ($i === 3 && !in_array($literal, ['0', '1', '-1.5', '19.99', '0.1'], true)) {
                continue; /* The two keys must differ. */
            }
            $expr = sprintf($shape, "('$literal'::$type)", $type);
            [$got, $want] = $db->query("SELECT v, CAST(v AS VARCHAR) FROM (SELECT $expr AS v)")->fetch(PDO::FETCH_NUM);
            $checked++;
            if ($got !== $want) {
                echo "$expr\n  got      ", json_encode($got), "\n  expected ", json_encode($want), "\n";
            }
        }
    }
}
echo "$checked values checked\n";
foreach (['FLOAT' => '0.1,16777216,1e17,-1.2345678e-30', 'DOUBLE' => '0.1,9999999999999998,1e16,-1.2345678901234567e-300,nan,-0.0'] as $type => $list) {
    echo $db->query("SELECT string_split('$list', ',')::{$type}[]")->fetchColumn(), "\n";
}
?>
--EXPECT--
250 values checked
[0.1, 16777216.0, 1e+17, -1.2345678e-30]
[0.1, 9999999999999998.0, 1e+16, -1.2345678901234568e-300, nan, -0.0]
