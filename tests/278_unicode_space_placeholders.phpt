--TEST--
pdo_duckdb: a Unicode space separates placeholders and literals from the preceding token
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);

function run(PDO $db, string $sql, array $params): string
{
    try {
        $stmt = $db->prepare($sql);
        $stmt->execute($params);
        return json_encode($stmt->fetch(PDO::FETCH_NUM));
    } catch (PDOException $e) {
        return $e->getMessage();
    }
}

foreach (['NBSP' => "\u{A0}", 'U+2003' => "\u{2003}", 'U+3000' => "\u{3000}", 'BOM' => "\u{FEFF}"] as $name => $space) {
    echo $name,
        ' ', run($db, "SELECT 1 WHERE 7 =$space:id", ['id' => 7]),
        ' ', run($db, "SELECT$space:id", ['id' => 7]),
        ' ', run($db, "SELECT{$space}E'it\\'s ?'", []),
        ' ', run($db, "SELECT$space\$\$:x ?\$\$", []),
        "\n";
}
?>
--EXPECT--
NBSP [1] ["7"] ["it's ?"] [":x ?"]
U+2003 [1] ["7"] ["it's ?"] [":x ?"]
U+3000 [1] ["7"] ["it's ?"] [":x ?"]
BOM [1] ["7"] ["it's ?"] [":x ?"]
