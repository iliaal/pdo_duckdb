--TEST--
pdo_duckdb: backtick-quoted identifiers and EXPLAIN options preserve transaction classification
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
require __DIR__ . '/duckdb_v2.inc';
if (!pdo_duckdb_v2_headers()) die('skip DuckDB 2.0 backtick identifiers required');
?>
--FILE--
<?php
function runBatch(string $identifier, bool $backtick, string $kind): array {
    $db = new PDO('duckdb::memory:');
    $db->exec('CREATE TABLE t (id INTEGER)');
    $quote = $backtick ? '`' : '"';
    $ident = $quote . str_replace($quote, $quote . $quote, $identifier) . $quote;
    $select = "SELECT 1 AS $ident";
    $insert = 'INSERT INTO t VALUES (1), (2)';
    $sql = match ($kind) {
        'plain' => "$select; $insert",
        'reverse' => "$insert; $select",
        'open' => "BEGIN; $select; $insert",
        'late-open' => "$select; BEGIN; $insert",
        'late-begin' => "$select; BEGIN",
        'commit' => "BEGIN; $select; $insert; COMMIT",
        'rollback' => "BEGIN; $select; $insert; ROLLBACK",
    };
    $count = $db->exec($sql);
    $active = $db->inTransaction();
    $rows = $db->query('SELECT id FROM t ORDER BY id')->fetchAll(PDO::FETCH_COLUMN);
    if ($active) $db->rollBack();
    return [$count, $active, $rows];
}
foreach (['x;COMMIT;z', 'x;BEGIN;z', 'x;ROLLBACK;z', 'x;END;z', 'x;ABORT;z',
          'x;START;z', 'x`;COMMIT;z', 'x";ROLLBACK;z', 'x(;COMMIT;z',
          'x);COMMIT;z', 'x;EXPLAIN ANALYZE COMMIT;z', 'plain'] as $name) {
    foreach (['plain', 'reverse', 'open', 'late-open', 'late-begin', 'commit', 'rollback'] as $kind) {
        $double = runBatch($name, false, $kind);
        $backtick = runBatch($name, true, $kind);
        $expected = match ($kind) {
            'open', 'late-open' => [2, true, [1, 2]],
            'late-begin' => [0, true, []],
            'rollback' => [0, false, []],
            default => [0, false, [1, 2]],
        };
        if ($double !== $expected || $backtick !== $expected) {
            echo json_encode([$name, $kind, $double, $backtick]), "\n";
        }
    }
}
// The same tokenizer serves the single-statement prepared and direct paths.
foreach (['ANALYZE', 'analyze'] as $option) {
    foreach (['"', '`'] as $quote) {
        foreach (['exec', 'query', 'prepare', 'unbuffered'] as $mode) {
            foreach (['BEGIN', 'COMMIT', 'ROLLBACK'] as $operation) {
                $db = new PDO('duckdb::memory:');
                $opens = $operation === 'BEGIN';
                if (!$opens) $db->beginTransaction();
                $sql = "EXPLAIN ($quote$option$quote) $operation";
                if ($mode === 'exec') {
                    $db->exec($sql);
                } elseif ($mode === 'query') {
                    $db->query($sql)->fetchAll();
                } else {
                    if ($mode === 'unbuffered') $db->setAttribute(PDO::DUCKDB_ATTR_UNBUFFERED, true);
                    $stmt = $db->prepare($sql);
                    $stmt->execute();
                    $stmt->closeCursor();
                    unset($stmt);
                }
                if ($db->inTransaction() !== $opens) {
                    echo "$mode $sql state mismatch\n";
                }
                if ($opens && $db->inTransaction()) $db->rollBack();
            }
        }
    }
}
echo "done\n";
?>
--EXPECT--
done
