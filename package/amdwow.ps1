# Starts an AMDWoW server from a ready-made Windows package, and updates it: stop the server, unpack the newer package over
# this folder, run amdwow.bat again. Keeps accounts, characters, user.env and your own configs\*.conf.
# Safe to run again after any stop.  -NoStart: only the back-up and database update.
param([switch]$NoStart)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
function Stop-Here($m) { Write-Host ""; Write-Host $m; exit 1 }
function Write-Text($path, $lines) { [IO.File]::WriteAllLines((Join-Path $PWD $path), [string[]]$lines) }   # no byte order mark

if (-not (Test-Path user.env)) {
    Write-Text user.env @('# Your settings, one per line, no quotes. An update never touches this file.',
        'DB_HOST=127.0.0.1', 'DB_PORT=3306', '# a MySQL user with all rights on the acore_* databases', 'DB_USER=acore', 'DB_PASSWORD=',
        '# the address players put in "set realmlist"', 'REALM_ADDRESS=127.0.0.1')
    Stop-Here 'Made user.env: put your database password in it (see PACKAGE.md), then run this again.'
}
$cfg = @{ DB_HOST = '127.0.0.1'; DB_PORT = '3306'; DB_USER = 'acore'; DB_PASSWORD = ''; REALM_ADDRESS = '127.0.0.1'; WORLD_PORT = '8085'; AC_DATA_DIR = 'data' }
foreach ($file in 'amdwow.env', 'user.env') {
    foreach ($line in Get-Content $file) {
        if ($line -match '^([A-Za-z_]\w*)=(.*)$') { $cfg[$Matches[1]] = $Matches[2].TrimEnd() }
    }
}
foreach ($k in $cfg.Keys) { [Environment]::SetEnvironmentVariable($k, $cfg[$k]) }
if (-not $cfg.DB_PASSWORD) { Stop-Here 'Set DB_PASSWORD in user.env.' }

$exe = if ($env:OS -eq 'Windows_NT') { '.exe' } else { '' }
$bin = if (Test-Path "bin/dbimport$exe") { './bin' } else { '.' }   # the Windows package keeps the programs at its top
function Tool($name) {
    $p = if ($cfg.MYSQL_BIN) { Join-Path $cfg.MYSQL_BIN "$name$exe" } else { "$name$exe" }
    $c = Get-Command $p -ErrorAction SilentlyContinue
    if (-not $c) { Stop-Here "$name not found: set MYSQL_BIN=<the bin folder of your MySQL server> in user.env." }
    $c.Source
}
$mysql = Tool mysql; $dump = Tool mysqldump
if (Get-Process worldserver -ErrorAction SilentlyContinue) { Stop-Here 'A world server is running. Stop it first.' }

$version = (Get-Content VERSION -Raw).Trim()
$have = if (Test-Path installed-version) { (Get-Content installed-version -Raw).Trim() } else { '' }
$env:MYSQL_PWD = $cfg.DB_PASSWORD
$login = @("-h$($cfg.DB_HOST)", "-P$($cfg.DB_PORT)", "-u$($cfg.DB_USER)", '--protocol=TCP')
function Sql([string]$query, [string]$db) {
    $out = if ($db) { & $mysql @login -N $db -e $query } else { & $mysql @login -N -e $query }
    if ($LASTEXITCODE -ne 0) { Stop-Here 'The database does not answer with the login in user.env. Nothing was changed.' }
    $out
}
Sql 'SELECT 1' | Out-Null

$env:AC_SOURCE_DIRECTORY = (Join-Path $PWD "db/$version") -replace '\\', '/'
$env:AC_MY_SQL_EXECUTABLE = $mysql -replace '\\', '/'
$env:AC_DISABLE_INTERACTIVE = '1'
$to = @{ LOGIN = 'auth'; WORLD = 'world'; CHARACTER = 'characters'; PLAYERBOTS = 'playerbots' }
foreach ($k in $to.Keys) {
    [Environment]::SetEnvironmentVariable("AC_${k}_DATABASE_INFO", "$($cfg.DB_HOST);$($cfg.DB_PORT);$($cfg.DB_USER);$($cfg.DB_PASSWORD);acore_$($to[$k])")
}
foreach ($c in 'authserver', 'worldserver', 'dbimport') {
    if (-not (Test-Path "configs/$c.conf")) { Copy-Item "configs/$c.conf.dist" "configs/$c.conf" }
}

if ($version -ne $have) {
    if ($have -and ([version]$version -lt [version]$have)) { Stop-Here "This package ($version) is older than the installed server ($have). To go back, see PACKAGE.md." }
    Write-Host '== Checking the package'
    foreach ($line in Get-Content MANIFEST) {
        $hash, $path = $line -split '  ', 2
        if (-not (Test-Path -LiteralPath $path) -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $hash) {
            Stop-Here "$path is missing or damaged: unpack the package again. Nothing was changed."
        }
    }
    $dbs = @(Sql "SHOW DATABASES LIKE 'acore\_%'")
    $held = [int](Sql "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema LIKE 'acore\_%'")
    $backup = ''
    if ($held -ne 0) {
        Write-Host '== Backing up the database'
        New-Item -ItemType Directory -Force backups | Out-Null
        Remove-Item backups/*.part
        $backup = "backups/before-$version-$(Get-Date -Format yyyyMMdd-HHmmss).sql"
        # --result-file: PowerShell would rewrite the bytes of a redirected dump
        & $dump @login --single-transaction --routines --triggers --events --no-tablespaces "--result-file=$backup.part" --databases @dbs
        if ($LASTEXITCODE -ne 0 -or -not ((Get-Content "$backup.part" -Tail 3) -match 'Dump completed')) {
            Stop-Here 'The backup is not complete (disk full?). Nothing was changed.'
        }
        Move-Item "$backup.part" $backup
        Write-Host "Backup: $backup"
    }
    Write-Host "== Updating the database to $version"
    & "$bin/dbimport$exe" -c configs/dbimport.conf
    if ($LASTEXITCODE -ne 0) { Stop-Here "The database update stopped before the end. Fix what it names above and run this again. $backup" }
    Write-Text installed-version @($version)
}
$address = $cfg.REALM_ADDRESS -replace "'", ''
Sql "UPDATE realmlist SET address='$address', port=$([int]$cfg.WORLD_PORT) WHERE id=1" acore_auth | Out-Null
Remove-Item Env:MYSQL_PWD
if ($NoStart) { exit 0 }
Write-Host "== Starting (two windows; type 'server exit' in the world server window to stop)"
Start-Process "$bin/authserver$exe" -ArgumentList '-c', 'configs/authserver.conf'
Start-Sleep 3
& "$bin/worldserver$exe" -c configs/worldserver.conf
