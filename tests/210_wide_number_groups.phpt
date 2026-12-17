--TEST--
pdo_duckdb: wide scalar decimal strings keep signed limits and inner zero groups
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);

$cases = [
    ['UHUGEINT', '0'],
    ['UHUGEINT', '18446744073709551615'],
    ['UHUGEINT', '18446744073709551616'],
    ['UHUGEINT', '1000000000000000000000000001'],
    // Leading groups of one and nine digits, with zero-padded inner groups.
    ['UHUGEINT', '1000000000000000000000000000'],
    ['UHUGEINT', '987654321000000001020304050'],
    ['UHUGEINT', '123456789009080706000000000'],
    ['HUGEINT', '-123456789009080706000000000'],
    ['UHUGEINT', '340282366920938463463374607431768211455'],
    ['HUGEINT', '18446744073709551616'],
    ['HUGEINT', '-18446744073709551616'],
    ['HUGEINT', '170141183460469231731687303715884105727'],
    ['HUGEINT', '-170141183460469231731687303715884105728'],
    ['DECIMAL(38,0)', '-99999999999999999999999999999999999999'],
    ['DECIMAL(38,4)', '1844674407370955.1615'],
    ['DECIMAL(38,4)', '1844674407370955.1616'],
    ['DECIMAL(38,4)', '-1000000000000000000000000.0001'],
    ['DECIMAL(38,38)', '-0.10000000000000000000000000000000000001'],
    ['DECIMAL(38,38)', '0.00000000000000000000000000000000000001'],
];

foreach ($cases as [$type, $input]) {
    // A scale equal to the precision uses DuckDB's no-leading-zero form.
    $expected = $type === 'DECIMAL(38,38)'
        ? str_replace('0.', '.', $input)
        : $input;
    $stmt = $db->prepare("SELECT CAST(? AS $type)");
    $stmt->execute([$input]);
    if ($stmt->fetchColumn() !== $expected) {
        throw new RuntimeException("Incorrect scalar $type: $expected");
    }

    // The nested renderer is separate; a one-element list must stay identical.
    $nested = $db->query("SELECT [CAST('$input' AS $type)]")->fetchColumn();
    if ($nested !== "[$expected]") {
        throw new RuntimeException("Incorrect nested $type: $expected");
    }
}
echo "OK\n";
?>
--EXPECT--
OK
