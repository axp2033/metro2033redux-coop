# Two-copy smoke test for ONE install started through a dinput8.dll loader (copy 1 loads metro_coop\, copy 2 loads
# metro_coop2\), for the Steam exe that the launcher/injector can't handle. Same 8 checks as smoke_test.ps1, plus:
#   - both games run on another Windows virtual desktop (METRO_COOP_DESKTOP, moved by the loader), so the owner can
#     keep using the PC;
#   - the Steam save folder is backed up first, and the run FAILS if any save that is not the mod's own (coop_*)
#     changed. The backup is restored by hand with -Restore <backup dir>.
#   - METRO_COOP_TEST is set, so the mod writes every save as coop_test_<name> (never the player's own slots).
# The host starts Hunter straight from the console (map 2033\l01_hunter), no save needed; -Save loads one instead.
# The client starts only after the host's engine log shows the host is up.
# usage: smoke_loader.ps1 -GameDir <install> [-Save <name>] [-Wait 120] [-BackupRoot <dir>] [-Keep]
param([Parameter(Mandatory)][string]$GameDir, [string]$Save = '', [int]$Wait = 120,
      [string]$BackupRoot = "$GameDir\..\save_backups", [switch]$Keep, [string]$Restore, [switch]$PvP, [switch]$SameDesktop)  # -PvP: the client turns to the host and shoots; checks the hit is blocked
$ErrorActionPreference = 'Stop'

# --- the Steam save folder of app 286690 (one Steam user expected)
$steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam').SteamPath -replace '/', '\'
$saves = @(Get-ChildItem "$steam\userdata\*\286690\remote" -Directory -ErrorAction SilentlyContinue)
if ($saves.Count -ne 1) { throw "expected one Steam save folder for app 286690, found $($saves.Count)" }
$saves = $saves[0].FullName
if ($Restore) { Copy-Item "$Restore\*" $saves -Force; "restored $Restore -> save folder"; exit 0 }

function SaveHashes { $h = @{}; Get-ChildItem $saves -File | Where-Object Name -notmatch '^2033_coop_' |
    ForEach-Object { $h[$_.Name] = (Get-FileHash $_.FullName).Hash }
    # the player's graphics settings (%LOCALAPPDATA%\4A Games\Metro 2033\<id>\user.cfg), shared with the real install
    $localCfg | ForEach-Object { $h["local:$($_.FullName)"] = (Get-FileHash $_.FullName).Hash }; $h }
$localCfg = @(Get-ChildItem "$env:LOCALAPPDATA\4A Games\Metro 2033\*\user.cfg" -ErrorAction SilentlyContinue)
if (Get-Process metro -ErrorAction SilentlyContinue) { throw 'close every metro.exe first' }
$stamp = Get-Date -Format 'yyyy-MM-dd_HH-mm-ss'
$backup = Join-Path $BackupRoot $stamp
New-Item -ItemType Directory -Force $backup | Out-Null
Copy-Item "$saves\*" $backup
$localCfg | ForEach-Object { Copy-Item $_.FullName (Join-Path $backup "local_$($_.Directory.Name)_user.cfg") }
$before = SaveHashes
"saves backed up: $backup ($((Get-ChildItem $backup -File).Count) files)"

# --- a virtual desktop the owner is not looking at
$vd = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VirtualDesktops'
$cur = [guid]::new([byte[]]$vd.CurrentVirtualDesktop); $ids = $vd.VirtualDesktopIDs; $other = $null
for ($i = 0; $i -lt $ids.Length; $i += 16) { $g = [guid]::new([byte[]]$ids[$i..($i + 15)]); if ($g -ne $cur) { $other = $g; break } }
if (-not $other -and -not $SameDesktop) { throw 'create a second virtual desktop (Win+Ctrl+D) first' }

# --- test scripts in both inis (originals restored at the end)
$hostIni = "$GameDir\metro_coop\metro_coop.ini"; $cliIni = "$GameDir\metro_coop2\metro_coop.ini"
$hostOrig = Get-Content $hostIni; $cliOrig = Get-Content $cliIni
function SetKey($lines, $k, $v) { @($lines | Where-Object { $_ -notmatch "^\s*$k\s*=" }) + "$k = $v" }
# small window + low graphics (less load on the owner's PC); the game reloads its settings at the menu, so applied again later
$win = 'r_vsync on;r_enable_res_change 1;r_fullscreen off;r_res_hor 960;r_res_vert 540;r_quality_level 0;r_dx11_tess 0;r_ssgi 0;r_reset'
$title = "@wait_log playing video 30;$win;@wait 3"  # no title-screen pad presses: they started a New Game (which writes the player's own saves)
# host: title screen, load the start save, (mode=host hosts by itself after the load), strafe 2 s ~55 s later
$load = if ($Save) { "@pad 1000 0 0 200;@wait 4;gameload $Save;@wait_log load save bin 30" } else { 'disconnect;server;map 2033\l01_hunter;@wait_log mapstate_loaded_and_waiting 90' }
$hostRun = "$title;@wait 2;$load;@wait 1;@finish_load;@wait 1;@unpause_all;@wait 2;$win;@wait 2;@host;@wait 50;@pad 0 -32000 0 2000;@wait 45;@pad 0 32000 0 2000;@wait 60"
Set-Content $hostIni (SetKey (SetKey (SetKey $hostOrig 'exec_on_start' $hostRun) 'exec_delay_s' '0') 'mode' '')
if ($PvP) { $hostRun = $hostRun -replace ';@wait 60$', ';@wait 5;@aim s1 3000;@wait 4;@pad 0 0 0 3000 0 0 0 255;@wait 3;@aim s1 2000;@wait 3;@pad 0 0 0 3000 0 0 0 255;@wait 30' }
Set-Content $hostIni (SetKey (SetKey (SetKey $hostOrig 'exec_on_start' $hostRun) 'exec_delay_s' '0') 'mode' '')
$cliRun = if ($PvP) { "$title;@wait 20;$win;@wait 2;@aim s0 3000;@wait 4;@pad 0 0 0 3000 0 0 0 255;@wait 2;@aim s0 2000;@wait 3;@pad 0 0 0 3000 0 0 0 255" } else { "$title;@wait 30;$win" }
Set-Content $cliIni (SetKey (SetKey $cliOrig 'exec_on_start' $cliRun) 'exec_delay_s' '0')
$start = Get-Date
try {
    if (-not $SameDesktop) { $env:METRO_COOP_DESKTOP = '{' + $other + '}' }  # -SameDesktop: the owner watches
    Remove-Item Env:METRO_COOP_COPY -ErrorAction SilentlyContinue
    $logs = @("$GameDir\metro_coop\metro_coop.log", "$GameDir\metro_coop2\metro_coop.log")
    $mark = @($logs | ForEach-Object { if (Test-Path $_) { (Get-Content $_).Count } else { 0 } })
    $env:METRO_COOP_TEST = '1'
    $elog = "$GameDir\metro_coop\engine.log"
    $emark = if (Test-Path $elog) { (Get-Content $elog).Count } else { 0 }
    Start-Process "$GameDir\metro.exe" -WorkingDirectory $GameDir
    $t0 = Get-Date
    do { Start-Sleep 2; $up = (Test-Path $elog) -and (Get-Item $elog).LastWriteTime -gt $t0 -and [bool]((Get-Content $elog) -match '\[net\] starting host on 0:1000') }
    until ($up -or ((Get-Date) - $t0).TotalSeconds -gt 180)
    "host up: $up after $([int]((Get-Date) - $t0).TotalSeconds) s"
    Start-Sleep 5
    Start-Process "$GameDir\metro.exe" -WorkingDirectory $GameDir
    "started both copies on desktop $other; waiting $Wait s"
    Start-Sleep $Wait

    function Slots($line) {
        $r = @{}
        foreach ($m in [regex]::Matches($line, 's(\d)=([0-9A-F]+)/(\d)/\(([-\d.]+),([-\d.]+),([-\d.]+)\)')) {
            $r[[int]$m.Groups[1].Value] = @{ id = $m.Groups[2].Value; st = [int]$m.Groups[3].Value
                x = [double]$m.Groups[4].Value; y = [double]$m.Groups[5].Value; z = [double]$m.Groups[6].Value }
        }
        $r
    }
    function NewLines($n) { @(Get-Content $logs[$n] | Select-Object -Skip $mark[$n]) }
    function Near($a, $b) { $a -and $b -and [math]::Abs($a.x - $b.x) -lt 0.3 -and [math]::Abs($a.z - $b.z) -lt 0.3 }
    $hlines = NewLines 0; $clines = NewLines 1
    $hb = @($hlines | Where-Object { $_ -match 'heartbeat: .*s1=' }); $cb = @($clines | Where-Object { $_ -match 'heartbeat: .*s1=' })
    $hl = if ($hb.Count) { Slots $hb[-1] } else { @{} }
    $cl = if ($cb.Count) { Slots $cb[-1] } else { @{} }
    $c0 = if ($cb.Count) { Slots $cb[0] } else { @{} }
    $alive = @(Get-Process metro -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$GameDir\metro.exe" }).Count
    $crashes = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $start } -ErrorAction SilentlyContinue |
        Where-Object { $_.Message -match 'metro\.exe' }).Count
    $after = SaveHashes
    $changed = @($before.Keys | Where-Object { $after[$_] -ne $before[$_] }) + @($after.Keys | Where-Object { -not $before.ContainsKey($_) })
    $checks = [ordered]@{
        'both instances alive'                = $alive -eq 2
        'no crash (event 1000)'               = $crashes -eq 0
        'no AV in the mod logs'               = -not (($hlines + $clines) -match 'AV rip')
        'host spawned a body for slot 1'      = [bool]($hlines -match 'spawn_player \d+ entities, root new id')
        'slot 1 linked on both sides'         = $hl[1].st -eq 5 -and $cl[1].st -eq 5 -and $hl[1].id -eq $cl[1].id
        'client controls its body'            = $cb.Count -and $cb[-1] -match "ctl=$($cl[1].id)@"
        'host moved and the client saw it'    = $c0[0] -and $cl[0] -and [math]::Abs($cl[0].z - $c0[0].z) + [math]::Abs($cl[0].x - $c0[0].x) -gt 0.5
        'slot 0 position equal on both sides' = Near $hl[0] $cl[0]
        'slot 1 position equal on both sides' = Near $hl[1] $cl[1]
        'owner saves untouched'               = $changed.Count -eq 0
    }
    if ($PvP) {
        $pv = @(($hlines + $clines) -match 'pvp: hit on slot')
        $checks['partner hit seen by the pvp hook'] = $pv.Count -gt 0
        $checks['every partner hit BLOCKED'] = $pv.Count -gt 0 -and -not ($pv -match 'from slot -1')
        if ($pv.Count) { $pv | Select-Object -First 6 | ForEach-Object { "  $_" } }
    }
    $fail = 0
    foreach ($k in $checks.Keys) { $ok = [bool]$checks[$k]; if (-not $ok) { $fail++ }; "{0}  {1}" -f ($(if ($ok) { 'PASS' } else { 'FAIL' })), $k }
    if ($changed.Count) { "changed saves: $($changed -join ', ') -> restore with -Restore `"$backup`"" }
    "host  last: $(if ($hb.Count) { $hb[-1] -replace '.*(s0=.*?) net=.*', '$1' })"
    "client last: $(if ($cb.Count) { $cb[-1] -replace '.*(s0=.*?) net=.*', '$1' })"
    $g = "$GameDir\metro_coop\save_guard.txt"; if (Test-Path $g) { "save guard:"; Get-Content $g | Select-Object -Last 15 }
    "RESULT: $(if ($fail) { "FAIL ($fail of $($checks.Count))" } else { "PASS ($($checks.Count) checks)" })"
} finally {
    if (-not $Keep) { Get-Process metro -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq "$GameDir\metro.exe" } | Stop-Process -Force }
    Set-Content $hostIni $hostOrig; Set-Content $cliIni $cliOrig
    Remove-Item Env:METRO_COOP_DESKTOP, Env:METRO_COOP_TEST -ErrorAction SilentlyContinue
}
exit $fail
