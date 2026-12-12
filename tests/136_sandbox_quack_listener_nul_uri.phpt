--TEST--
pdo_duckdb: refusing a quack handle stops every listener, including one whose URI holds a NUL byte
--EXTENSIONS--
pdo
pdo_duckdb
--SKIPIF--
<?php
try {
    $db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
    if ($dir = getenv('PDO_DUCKDB_TEST_EXTENSION_DIR')) {
        $db->exec('SET extension_directory=' . $db->quote($dir));
    }
    $db->exec('INSTALL httpfs; INSTALL quack; LOAD httpfs; LOAD quack');
} catch (PDOException $e) {
    die('skip quack extension not available: ' . strtok($e->getMessage(), "\n"));
}
?>
--FILE--
<?php
function listening(int $port): bool {
    $c = @stream_socket_client("tcp://127.0.0.1:$port", $errno, $errstr, 2);
    if ($c) {
        fclose($c);
        return true;
    }
    return false;
}

$db = new PDO('duckdb::memory:', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
if ($dir = getenv('PDO_DUCKDB_TEST_EXTENSION_DIR')) {
    $db->exec('SET extension_directory=' . $db->quote($dir));
}
$db->exec('LOAD httpfs; LOAD quack');

// quack_server_list() has no defined order (the tested builds list newest
// first), so plain listeners go on both sides of the NUL-embedded one.
$ports = $reservations = [];
foreach (['first plain', 'NUL-embedded', 'last plain'] as $label) {
    $socket = stream_socket_server('tcp://127.0.0.1:0', $errno, $errstr);
    if (!$socket) {
        throw new RuntimeException("Cannot reserve loopback port: $errstr");
    }
    $reservations[$label] = $socket;
    $ports[$label] = (int) substr(strrchr(stream_socket_get_name($socket, false), ':'), 1);
}
echo 'distinct ports: ', count(array_unique($ports)), "\n";
foreach ($ports as $label => $port) {
    $uri = "'quack:127.0.0.1:$port'" . ($label === 'NUL-embedded' ? " || chr(0) || 'x'" : '');
    fclose($reservations[$label]);
    $db->query("CALL quack_serve($uri, token='tttt', disable_ssl=true)")->fetchAll();
}
foreach ($ports as $label => $port) {
    echo "$label before: ", listening($port) ? 'listening' : 'absent', "\n";
}

ini_set('open_basedir', __DIR__);

try {
    $db->query('SELECT 1')->fetchAll();
    echo "SELECT: ALLOWED\n";
} catch (PDOException $e) {
    echo 'SELECT: ', str_contains($e->getMessage(), 'not contained by it (quack)') ? 'refused' : 'other error', "\n";
}
foreach ($ports as $label => $port) {
    echo "$label after: ", listening($port) ? 'STILL LISTENING' : 'stopped', "\n";
}
?>
--EXPECT--
distinct ports: 3
first plain before: listening
NUL-embedded before: listening
last plain before: listening
SELECT: refused
first plain after: stopped
NUL-embedded after: stopped
last plain after: stopped
