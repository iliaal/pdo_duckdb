--TEST--
pdo_duckdb: PDO::quote and expanded bound strings double quotes on both sides of the 64-byte one-pass limit; expanded LOBs keep their bytes
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
require __DIR__ . '/duckdb_v2.inc';
$db = new PDO('duckdb::memory:');
$db->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);

// Lengths on both sides of the 64-byte one-pass limit, with quotes at the
// start, the end, back to back, and none at all.
$inputs = [];
foreach ([0, 1, 63, 64, 65, 200] as $n) {
    $inputs["plain $n"] = str_repeat('x', $n);
    $inputs["quotes $n"] = str_repeat("'", $n);
}
foreach ([64, 65, 200] as $n) {
    $inputs["first $n"] = "'" . str_repeat('x', $n - 1);
    $inputs["last $n"] = str_repeat('x', $n - 1) . "'";
    $inputs["pairs $n"] = substr(str_repeat("ab''", $n), 0, $n);
}

// With DuckDB 2.0 headers, $sv beside a PDO parameter makes execute() expand
// :t into the SQL text; older headers bind it natively.
$sv = pdo_duckdb_v2_headers() ? '$sv' : "getvariable('sv')";
$db->exec('SET VARIABLE sv = 1');
$stmt = $db->prepare("SELECT :t, $sv");
foreach ($inputs as $name => $s) {
    $quoted = $db->quote($s);
    $expected = "'" . str_replace("'", "''", $s) . "'";
    $stmt->execute(['t' => $s]);
    printf("%-10s %s %s %s\n", $name,
        $quoted === $expected ? 'quote=ok' : 'quote=BAD ' . $quoted,
        $db->query("SELECT $quoted")->fetchColumn() === $s ? 'select=ok' : 'select=BAD',
        $stmt->fetchColumn() === $s ? 'bound=ok' : 'bound=BAD');
}

// Expanded LOBs and NUL-holding strings are written as hex.
$lob = $db->prepare("SELECT :b::BLOB, $sv");
foreach (['empty' => '', 'bytes' => "\x00\x01\x0f\x10\x7f\x80\xf0\xff'", 'all' => implode('', array_map('chr', range(0, 255)))] as $name => $b) {
    $lob->bindValue('b', $b, PDO::PARAM_LOB);
    $lob->execute();
    $got = $lob->fetchColumn();
    $got = is_resource($got) ? stream_get_contents($got) : $got;
    echo "lob $name ", $got === $b ? "ok\n" : 'BAD ' . bin2hex($got) . "\n";
}
$stmt->execute(['t' => "a\0'b"]);
echo 'nul ', $stmt->fetchColumn() === "a\0'b" ? "ok\n" : "BAD\n";
?>
--EXPECT--
plain 0    quote=ok select=ok bound=ok
quotes 0   quote=ok select=ok bound=ok
plain 1    quote=ok select=ok bound=ok
quotes 1   quote=ok select=ok bound=ok
plain 63   quote=ok select=ok bound=ok
quotes 63  quote=ok select=ok bound=ok
plain 64   quote=ok select=ok bound=ok
quotes 64  quote=ok select=ok bound=ok
plain 65   quote=ok select=ok bound=ok
quotes 65  quote=ok select=ok bound=ok
plain 200  quote=ok select=ok bound=ok
quotes 200 quote=ok select=ok bound=ok
first 64   quote=ok select=ok bound=ok
last 64    quote=ok select=ok bound=ok
pairs 64   quote=ok select=ok bound=ok
first 65   quote=ok select=ok bound=ok
last 65    quote=ok select=ok bound=ok
pairs 65   quote=ok select=ok bound=ok
first 200  quote=ok select=ok bound=ok
last 200   quote=ok select=ok bound=ok
pairs 200  quote=ok select=ok bound=ok
lob empty ok
lob bytes ok
lob all ok
nul ok
