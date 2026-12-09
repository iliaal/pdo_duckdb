--TEST--
pdo_duckdb: scalar fetch fast path keeps canonical and native values across result changes
--EXTENSIONS--
pdo
pdo_duckdb
--FILE--
<?php
foreach ([false, true] as $native) {
    $db = new PDO('duckdb::memory:', null, null, [PDO::DUCKDB_ATTR_NATIVE_STRUCTURES => $native]);
    $db->exec('CREATE TABLE projection (id INTEGER, payload INTEGER)');
    $db->exec('INSERT INTO projection VALUES (1, 7)');
    $stmt = $db->prepare('SELECT * FROM projection');
    $stmt->execute();
    if ($stmt->fetch(PDO::FETCH_NUM) !== [1, 7]) throw new Exception('scalar result');
    $stmt->closeCursor();

    $db->exec('ALTER TABLE projection ALTER payload TYPE INTEGER[] USING [payload, NULL]');
    $stmt->execute();
    [$id, $value] = $stmt->fetch(PDO::FETCH_NUM);
    if ($id !== 1 || ($native
            ? !($value instanceof stdClass) || get_object_vars($value) !== ['type' => 'INTEGER[]', 'value' => [7, null]]
            : $value !== '[7, NULL]')) {
        throw new Exception('list result after re-execution');
    }
    $stmt->closeCursor();

    $db->exec("ALTER TABLE projection ALTER payload TYPE JSON USING CAST('8' AS JSON)");
    $stmt->execute();
    [$id, $value] = $stmt->fetch(PDO::FETCH_NUM);
    if ($id !== 1 || ($native
            ? !($value instanceof stdClass) || get_object_vars($value) !== ['type' => 'JSON', 'value' => ['type' => 'number', 'value' => '8']]
            : $value !== '8')) {
        throw new Exception('JSON result after re-execution');
    }
    $stmt->closeCursor();

    $db->exec("ALTER TABLE projection ALTER payload TYPE INTEGER USING 9");
    $stmt->execute();
    if ($stmt->fetch(PDO::FETCH_NUM) !== [1, 9]) throw new Exception('scalar result after re-execution');
    $stmt->closeCursor();

    $value = $db->query("SELECT 'archived'::ENUM('open', 'archived')")->fetchColumn();
    if ($value !== 'archived') throw new Exception('canonical enum');
    echo $native ? "native results unchanged\n" : "default results unchanged\n";
}
?>
--EXPECT--
default results unchanged
native results unchanged
