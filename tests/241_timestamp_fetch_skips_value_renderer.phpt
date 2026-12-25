--TEST--
pdo_duckdb: timestamps from year 1 on are fetched without DuckDB's value renderer
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
if (!function_exists('proc_open')) die('skip proc_open() unavailable');
if (getenv('TEST_PHP_EXTRA_ARGS') === false) die('skip needs run-tests.php child arguments');
if (PHP_OS_FAMILY !== 'Linux') die('skip needs the glibc loader');
require __DIR__ . '/bound_symbols.inc';
if (!pdo_duckdb_value_renderers_called("'infinity'::TIMESTAMP_NS")
    || !pdo_duckdb_value_renderers_called("['infinity'::TIMESTAMP_NS]")) {
    die('skip the loader does not log calls into libduckdb');
}
?>
--FILE--
<?php
require __DIR__ . '/bound_symbols.inc';
require __DIR__ . '/duckdb_v2.inc';
$types = ['TIMESTAMP', 'TIMESTAMPTZ', 'TIMESTAMP_S', 'TIMESTAMP_MS', 'TIMESTAMP_NS'];
if (pdo_duckdb_v2_headers()) {
    $types[] = 'TIMESTAMPTZ_NS';
}
foreach ($types as $type) {
    foreach ([['%s', false], ['[%s]', false], ['[%s]', true]] as [$shape, $native]) {
        foreach (['2026-01-02 03:04:05' => 0, 'infinity' => 1] as $literal => $want) {
            $expr = sprintf($shape, "'$literal'::$type");
            $got = pdo_duckdb_value_renderers_called($expr, $native);
            if ($got !== $want) {
                echo "$expr", $native ? ' (native)' : '', " called $got renderers, expected $want\n";
            }
        }
    }
}
echo "done\n";
?>
--EXPECT--
done
