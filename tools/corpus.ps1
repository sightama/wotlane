# Regression corpus for the VU1 vs native check: snapshots (.vu1snap) named after what they show, kept outside the repo, and a
# check that runs them all in seconds (tools\vu1cmp.ps1) and writes a CSV comparable with the one from before a change in native/.
#   tools\corpus.ps1 -Capture [-Dir <folder>] [-Only menus,luta_centro,...]
#       writes to <runtime>\corpus (default): menus.vu1snap (one frame per menu screen; menus.txt holds g_frame=screen),
#       luta_centro.vu1snap (1 player + 1 AI, stage 1, g_frame 300), luta_3ia.vu1snap (3 AIs, stage 2), luta_hud.vu1snap (like luta_centro, g_frame 1200, with the HUD on screen), destrocos.vu1snap
#       (first debris system drawn, fx:13, 6-frame burst; the electric arc already shows up in the fights). Each session is one run of the
#       runtime (build_dev) of up to -Secs seconds; one that never triggers gets no file (the script warns). menus needs the runtime
#       folder's pad_script.ps1 and is skipped with a warning without it. The ISO comes from PS2X_CD_IMAGE, else <runtime>\.wotm_iso,
#       else run_live.ps1's $setupIso, else the first .iso in ISO\; -Check alone needs no ISO.
#   tools\corpus.ps1 -Check [-Dir <folder>] [-Baseline <resumo.csv>] [-NoPng]
#       runs vu1cmp on every .vu1snap in the folder and writes <Dir>\resumo_<date_time>.csv (one row per frame: matched, missing,
#       extra, texture, particles, inventory and differing pixels). With -Baseline, compares against that CSV and lists what got worse.
#       -NoPng skips the images and the per-pixel diff (faster).
param(
    [switch]$Capture,
    [switch]$Check,
    [string]$Dir = '',
    [string]$Only = '',
    [string]$Baseline = '',
    [switch]$NoPng,
    [int]$Secs = 90
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$runtime = if ($env:WOTM_RECOMP_DIR) { $env:WOTM_RECOMP_DIR } elseif (Test-Path "$repo\.wotm_recomp_dir") { (Get-Content "$repo\.wotm_recomp_dir" -TotalCount 1).Trim() } else { '' }
if (-not $runtime -or -not (Test-Path "$runtime\build_dev\ps2xRuntime\ps2EntryRunner.exe")) { throw "Runtime not found: set WOTM_RECOMP_DIR or run build_runtime.bat." }
if (-not $Dir) { $Dir = Join-Path $runtime 'corpus' }
New-Item -ItemType Directory -Force $Dir | Out-Null
if (-not $Capture -and -not $Check) { Write-Host "Use -Capture and/or -Check (see the script header)."; exit 2 }

# The game reads raw disc sectors from the ISO (PS2X_CD_IMAGE): the caller's, else the one setup used (<runtime>\.wotm_iso, or the
# $setupIso line that setup_runtime.ps1 writes into run_live.ps1), else the first .iso in ISO\ (as gamecheck.py and run_live)
function Find-Iso {
    # absolute: the runtime starts in discroot, where a relative path would point elsewhere
    if ($env:PS2X_CD_IMAGE) { return (Resolve-Path -LiteralPath $env:PS2X_CD_IMAGE).Path }
    $saved = Join-Path $runtime '.wotm_iso'   # written by setup_runtime.sh; the .ps1 setup writes $setupIso instead
    if (Test-Path $saved) {
        $line = Get-Content $saved -TotalCount 1
        if ($line -and $line.Trim() -and (Test-Path -LiteralPath $line.Trim())) { return $line.Trim() }
    }
    $live = Join-Path $runtime 'run_live.ps1'
    if ((Test-Path $live) -and ((Get-Content $live -Raw) -match "(?m)^\`$setupIso = '((?:[^']|'')+)'")) {
        $p = $Matches[1].Replace("''", "'"); if (Test-Path -LiteralPath $p) { return $p }
    }
    $iso = Get-ChildItem (Join-Path $repo 'ISO') -Filter *.iso -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($iso) { return $iso.FullName }
    throw "No ISO found: set PS2X_CD_IMAGE or put the .iso in $repo\ISO"
}

# One runtime session with the given variables; writes <name>.vu1snap (+ <name>.txt with g_frame=screen) to $Dir.
function Run-Session([string]$name, [hashtable]$vars, [int]$secs) {
    $disc = "$runtime\discroot"
    $saved = @{}
    foreach ($k in 'PS2X_PAD','PS2X_FMV','PS2X_SKIP_MOVIES','PS2X_SKIP_CMOVIE','PS2X_NO_VU1','PS2X_NO_VIF1','PS2X_NO_GS','PS2X_SCENE','PS2X_CD_IMAGE','WOTM_REPO','WOTM_MATCH','WOTM_AIVSAI','WOTM_VU1CHECK','WOTM_VU1CHECK_WHEN','WOTM_VU1CHECK_SHOTS','WOTM_VU1CHECK_SNAP','WOTM_VU1CHECK_SNAP_MAX','WOTM_VU1CHECK_BURST') {
        $saved[$k] = [Environment]::GetEnvironmentVariable($k)
        Remove-Item "Env:$k" -ErrorAction SilentlyContinue
    }
    $env:PS2X_SKIP_MOVIES = '1'; $env:PS2X_SKIP_CMOVIE = '1'
    $env:PS2X_NO_VU1 = '1'; $env:PS2X_NO_VIF1 = '1'; $env:PS2X_NO_GS = '1'; $env:PS2X_SCENE = '1'
    $env:PS2X_CD_IMAGE = $isoPath
    $env:WOTM_REPO = $repo
    $env:WOTM_SETTINGS = '0'   # without the panel/launcher settings.ini
    $env:WOTM_PROMPTS = 'original'   # the game's 3D icons, as in the reference
    $env:WOTM_VU1CHECK = '1'
    $env:WOTM_VU1CHECK_SNAP = Join-Path $Dir "cap_$name"
    $env:WOTM_VU1CHECK_SNAP_MAX = '1024'
    foreach ($k in $vars.Keys) { [Environment]::SetEnvironmentVariable($k, [string]$vars[$k]) }
    Remove-Item (Join-Path $Dir "cap_$name*.vu1snap") -ErrorAction SilentlyContinue
    $err = Join-Path $Dir "$name.err.log"
    Write-Host ("[{0}] up to {1} s..." -f $name, $secs)
    $p = Start-Process -FilePath "$runtime\build_dev\ps2xRuntime\ps2EntryRunner.exe" -ArgumentList "`"$disc\SCUS_971.97`"" -WorkingDirectory $disc -NoNewWindow -PassThru `
        -RedirectStandardError $err -RedirectStandardOutput (Join-Path $Dir "$name.out.log")
    if (-not $p.WaitForExit($secs * 1000)) { Stop-Process -Id $p.Id -Force; $p.WaitForExit(15000) | Out-Null }
    # Remove-Item, not SetEnvironmentVariable($k, $null): PowerShell passes the $null as "" and the variable stays defined but empty;
    # the runtime only tests getenv != nullptr, and an empty PS2X_NO_GS turned off the reference GS in the next -Check (black
    # references, high px)
    foreach ($k in $saved.Keys) { if ($null -eq $saved[$k]) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue } else { Set-Item "Env:$k" $saved[$k] } }
    $cap = Get-ChildItem $Dir -Filter "cap_$name*.vu1snap" | Select-Object -First 1
    if (-not $cap) { Write-Host ("[{0}] never triggered (no snapshot)" -f $name) -ForegroundColor Yellow; return }
    for ($try = 0; $try -lt 20; $try++) {   # the killed process may hold the file for a moment
        try { Move-Item $cap.FullName (Join-Path $Dir "$name.vu1snap") -Force; break } catch { Start-Sleep -Seconds 1 }
    }
    # sidecar: g_frame=screen for each sampled frame (the snapshot only stores g_frame)
    $shots = Get-Content $err | ForEach-Object { if ($_ -match 'sampled frame: g_frame (\d+), currScreen (\d+)') { '{0}={1}' -f $Matches[1], $Matches[2] } }
    Set-Content (Join-Path $Dir "$name.txt") ($shots -join "`n") -Encoding ASCII
    Remove-Item (Join-Path $Dir "$name.out.log") -ErrorAction SilentlyContinue
    Write-Host ("[{0}] {1} frame(s), {2} MB" -f $name, @($shots).Count, [int]((Get-Item (Join-Path $Dir "$name.vu1snap")).Length / 1MB))
}

if ($Capture) {
    # only a capture runs the game, so only it needs the ISO (before Run-Session, which clears PS2X_CD_IMAGE to set its own)
    $isoPath = Find-Iso
    # pad_script.ps1 (run_live's pad script, Get-PadScript) lives in the runtime folder only on some setups; without it the menus
    # session is skipped and the fights are still captured
    $padScript = Join-Path $runtime 'pad_script.ps1'
    $hasPad = Test-Path $padScript
    if ($hasPad) { . $padScript }
    $sessions = [ordered]@{
        # menus: run_live's script (X skips the intro movies); the old -First 12 pressed Start before screen 20 accepted it
        menus      = @{ PS2X_PAD = $(if ($hasPad) { Get-PadScript -SkipFrom 3 -First 9 -Step 1.5 } else { '' }); WOTM_VU1CHECK_WHEN = 'mem:0x6F8464' }
        luta_centro = @{ WOTM_MATCH = '1,2,1'; WOTM_AIVSAI = '1'; WOTM_VU1CHECK_WHEN = 'frame:300-100000'; WOTM_VU1CHECK_SHOTS = '1' }
        luta_3ia    = @{ WOTM_MATCH = '1,2,3,4,2'; WOTM_AIVSAI = '1'; WOTM_VU1CHECK_WHEN = 'frame:300-100000'; WOTM_VU1CHECK_SHOTS = '1' }
        luta_hud    = @{ WOTM_MATCH = '1,2,1'; WOTM_AIVSAI = '1'; WOTM_VU1CHECK_WHEN = 'frame:1200-100000'; WOTM_VU1CHECK_SHOTS = '1' }
        destrocos   = @{ WOTM_MATCH = '1,2,1'; WOTM_AIVSAI = '1'; WOTM_VU1CHECK_WHEN = 'fx:13'; WOTM_VU1CHECK_SHOTS = '1'; WOTM_VU1CHECK_BURST = '6' }
    }
    $wanted = if ($Only) { @($Only -split ',' | ForEach-Object { $_.Trim() }) } else { @($sessions.Keys) }
    if (-not $hasPad -and @($wanted | Where-Object { $_ -ne 'menus' }).Count -eq 0) { throw "-Only menus needs $padScript (run_live's pad script)" }
    foreach ($name in $sessions.Keys) {
        if ($wanted -notcontains $name) { continue }
        if ($name -eq 'menus' -and -not $hasPad) { Write-Host "[menus] skipped: $padScript does not exist" -ForegroundColor Yellow; continue }
        Run-Session $name $sessions[$name] $(if ($name -eq 'menus') { [Math]::Min($Secs, 75) } else { $Secs })
    }
}

if ($Check) {
    $files = Get-ChildItem $Dir -Filter '*.vu1snap' | Sort-Object Name
    if (-not $files) { throw "No .vu1snap in $Dir" }
    # One runtime run for the whole corpus (it used to be one powershell + one runtime per file, and launching cost more than comparing);
    # each file's output starts at "[vu1cmp] file <path>"
    $cmpArgs = '--vu1cmp ' + (($files | ForEach-Object { "`"$($_.FullName)`"" }) -join ' ')
    if ($NoPng) { $cmpArgs += ' --nopng' }
    $cmpErr = Join-Path $Dir 'check.err.log'
    Write-Host ("vu1cmp on {0} file(s)..." -f @($files).Count)
    $env:WOTM_SETTINGS = '0'; $env:WOTM_PROMPTS = 'original'   # without settings.ini and with the game's 3D icons, as in the reference
    Start-Process -FilePath "$runtime\build_dev\ps2xRuntime\ps2EntryRunner.exe" -ArgumentList $cmpArgs -WorkingDirectory "$runtime\discroot" -NoNewWindow -Wait `
        -RedirectStandardError $cmpErr -RedirectStandardOutput (Join-Path $Dir 'check.out.log') | Out-Null
    $byFile = @{}
    $curList = $null
    foreach ($l in (Get-Content $cmpErr)) {
        if ($l -match '^\[vu1cmp\] file (.+)$') { $curList = New-Object System.Collections.Generic.List[string]; $byFile[$Matches[1]] = $curList; continue }
        if ($null -ne $curList) { $curList.Add(($l -replace '^\[vu1check\] ', '')) }
    }
    $rows = @()
    foreach ($f in $files) {
        $name = $f.BaseName
        $screens = @{}
        if (Test-Path (Join-Path $Dir "$name.txt")) { Get-Content (Join-Path $Dir "$name.txt") | ForEach-Object { if ($_ -match '^(\d+)=(\d+)$') { $screens[$Matches[1]] = $Matches[2] } } }
        $lines = if ($byFile.ContainsKey($f.FullName)) { $byFile[$f.FullName] } else { @() }
        if (-not ($lines -match ': [1-9]\d* frame\(s\) compared$')) {
            Write-Host ("{0}: failed" -f $name) -ForegroundColor Yellow
            $lines | Where-Object { $_ -match '\[vu1cmp\]' } | ForEach-Object { Write-Host "  $_" -ForegroundColor Yellow }
        }
        $cur = $null
        foreach ($l in $lines) {
            if ($l -match '^g=(\d+) objects .* matched ([\d.]+)% missing (\d+) extra (\d+) .* texture differs (\d+)') {
                $cur = [ordered]@{ arquivo = $name; quadro = [int]$Matches[1]; tela = $screens[$Matches[1]]; casados = [double]$Matches[2]; faltam = [int]$Matches[3]; sobram = [int]$Matches[4]; textura = [int]$Matches[5]; fx_casados = ''; inv_ref = ''; inv_nat = ''; px = '' }
                $rows += [pscustomobject]$cur
            } elseif ($cur -and $l -match '^g=\d+ particles: .* quads vu (\d+) .* matched ([\d.]+)%') { if ([int]$Matches[1] -gt 0) { $rows[-1].fx_casados = [double]$Matches[2] } }
            elseif ($cur -and $l -match '^inv g=\d+ reference only: \d+ groups, (\d+) primitives .* native only: (\d+) objects, (\d+) tris') { $rows[-1].inv_ref = [int]$Matches[1]; $rows[-1].inv_nat = [int]$Matches[3] }
            elseif ($cur -and $l -match 'differing pixels (\d+)') { $rows[-1].px = [int]$Matches[1] }
        }
        Write-Host ("{0}: {1} frame(s)" -f $name, @($rows | Where-Object { $_.arquivo -eq $name }).Count)
    }
    $out = Join-Path $Dir ('resumo_' + (Get-Date -Format 'yyyy-MM-dd_HHmmss') + '.csv')
    $rows | Export-Csv $out -NoTypeInformation -Encoding ASCII
    Write-Host "summary: $out"
    $rows | Format-Table arquivo, quadro, tela, casados, faltam, sobram, textura, fx_casados, inv_ref, inv_nat, px -AutoSize | Out-String -Width 200 | Write-Host
    if ($Baseline) {
        $base = @{}
        Import-Csv $Baseline | ForEach-Object { $base[$_.arquivo + '#' + $_.quadro] = $_ }
        # The CSV is written in the Windows culture (pt-BR: "99,9"); [double]"99,9" would give 999. Num reads both formats.
        function Num($v) { [double]::Parse(([string]$v).Replace(",", "."), [Globalization.CultureInfo]::InvariantCulture) }
        $worse = 0
        foreach ($r in $rows) {
            $b = $base[$r.arquivo + '#' + $r.quadro]
            if (-not $b) { Write-Host ("{0} g={1}: new (no baseline)" -f $r.arquivo, $r.quadro); continue }
            $msgs = @()
            if ((Num $r.casados) -lt (Num $b.casados) - 0.1) { $msgs += ('casados {0}% -> {1}%' -f $b.casados, $r.casados) }
            foreach ($k in 'faltam','sobram','textura','inv_ref','inv_nat','px') {
                if ($r.$k -ne '' -and $b.$k -ne '' -and (Num $r.$k) -gt (Num $b.$k) * 1.05 + 2) { $msgs += ('{0} {1} -> {2}' -f $k, $b.$k, $r.$k) }
            }
            if ($r.fx_casados -ne '' -and $b.fx_casados -ne '' -and (Num $r.fx_casados) -lt (Num $b.fx_casados) - 0.1) { $msgs += ('fx_casados {0}% -> {1}%' -f $b.fx_casados, $r.fx_casados) }
            if ($msgs) { $worse++; Write-Host ("WORSE {0} g={1} (screen {2}): {3}" -f $r.arquivo, $r.quadro, $r.tela, ($msgs -join '; ')) -ForegroundColor Yellow }
        }
        if (-not $worse) { Write-Host "Nothing got worse compared with $Baseline" -ForegroundColor Green }
    }
}
