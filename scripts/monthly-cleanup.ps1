<#
  monthly-cleanup.ps1 (PowerShell 7) - clears temporary data once a month and asks about the rest.

  monthly-cleanup.ps1             clean, write last-report.json, message.txt and cleanup.log, and send the message to Telegram
  monthly-cleanup.ps1 -WhatIf     same, but delete nothing and send nothing (add -Send to send it anyway)
  monthly-cleanup.ps1 -Delete 1,3 delete those numbers from the last report's questions
  monthly-cleanup.ps1 -Keep 2     never ask about that one again (keep.txt)

  Doruk answers in Telegram ("delete 1 3, keep 2"); the bot chat runs -Delete / -Keep for him.

  Deleted without asking: Temp items idle for 7+ days, Claude chat scratch folders idle for 30+ days,
  crash dumps, pip's download cache, shader cache files unused for 30+ days, old app updater downloads,
  caches of apps that are closed, Recycle Bin items deleted 30+ days ago.
  System files (Windows\Temp, MEMORY.DMP, NVIDIA driver downloads) are done by monthly-cleanup-admin.ps1.

  Asked about: large Temp and Claude folders used recently, old installers in Downloads, and any other
  large folder whose name looks temporary. Links are never followed. WhatsApp/Amethyst data, OneDrive
  and installer stores that Windows needs are never touched or listed.
#>
param([switch]$WhatIf, [switch]$Send, [string[]]$Delete, [string[]]$Keep)

# Numbers are read as text: with "pwsh -File", "1,3" arrives as one string, which [int] would turn into 13.
function Get-Ids($v) { @([regex]::Matches(($v -join ' '), '\d+') | ForEach-Object { [int]$_.Value } | Select-Object -Unique) }
$deleteIds = Get-Ids $Delete; $keepIds = Get-Ids $Keep

$ErrorActionPreference = 'SilentlyContinue'
$dir     = $PSScriptRoot
$log     = Join-Path $dir 'cleanup.log'
$repFile = Join-Path $dir 'last-report.json'
$keepFile= Join-Path $dir 'keep.txt'
$L = $env:LOCALAPPDATA; $R = $env:APPDATA; $U = $env:USERPROFILE
$tempDir = [IO.Path]::GetFullPath("$L\Temp")

Add-Type -TypeDefinition @"
using System; using System.IO; using System.Collections.Generic; using System.Collections.Concurrent;
using System.Text.RegularExpressions; using System.Threading.Tasks;
public class Info { public long Size, Newest; public int Files; public Dictionary<string,long> Ext = new Dictionary<string,long>(StringComparer.OrdinalIgnoreCase); }
public class Found { public string Path; public long Size, Newest; }
public static class Mc {
  static readonly EnumerationOptions O = new EnumerationOptions { AttributesToSkip = 0 };
  static bool Link(FileSystemInfo e) { return ((int)e.Attributes & 0x400) != 0; }
  static long Stamp(FileSystemInfo f) { return Math.Max(f.LastWriteTimeUtc.Ticks, f.CreationTimeUtc.Ticks); }
  public static Info Measure(string p) { var i = new Info(); if (File.Exists(p)) Add(new FileInfo(p), i); else M(p, i); return i; }
  static void Add(FileInfo f, Info i) { i.Size += f.Length; i.Files++; i.Newest = Math.Max(i.Newest, Stamp(f)); long v; i.Ext.TryGetValue(f.Extension, out v); i.Ext[f.Extension] = v + f.Length; }
  static void M(string p, Info i) { try { foreach (var e in new DirectoryInfo(p).EnumerateFileSystemInfos("*", O)) { if (Link(e)) continue; var f = e as FileInfo; if (f != null) Add(f, i); else M(e.FullName, i); } } catch { } }
  // Deletes files older than the cut-off, then folders left empty. Links are skipped, files in use stay.
  public static long Purge(string p, long cut, bool dry, bool byAccess, bool root) {
    long n = 0; try { var d = new DirectoryInfo(p); if (!d.Exists || Link(d)) return 0;
      foreach (var e in new List<FileSystemInfo>(d.EnumerateFileSystemInfos("*", O))) { if (Link(e)) continue;
        var f = e as FileInfo;
        if (f == null) { n += Purge(e.FullName, cut, dry, byAccess, false); continue; }
        long t = Stamp(f); if (byAccess) t = Math.Max(t, f.LastAccessTimeUtc.Ticks);
        if (t >= cut) continue; long s = f.Length;
        if (!dry) { try { f.Attributes = FileAttributes.Normal; f.Delete(); } catch { continue; } } n += s; }
      if (!dry && !root) { try { d.Delete(false); } catch { } } } catch { } return n; }
  // Deletes a whole folder. A link inside is removed itself, never what it points to.
  public static long Kill(string p) { long n = 0;
    if (File.Exists(p)) { try { var f = new FileInfo(p); long s = f.Length; f.Attributes = FileAttributes.Normal; f.Delete(); return s; } catch { return 0; } }
    try { var d = new DirectoryInfo(p); if (!d.Exists) return 0; if (Link(d)) { d.Delete(false); return 0; }
      foreach (var e in new List<FileSystemInfo>(d.EnumerateFileSystemInfos("*", O))) {
        if (Link(e)) { try { e.Delete(); } catch { } } else n += Kill(e.FullName); }
      try { d.Attributes = FileAttributes.Normal; d.Delete(false); } catch { } } catch { } return n; }
  public static ConcurrentBag<Found> Hits = new ConcurrentBag<Found>();
  static Regex N, X;
  public static void Search(string root, string names, string skip, long min) { N = new Regex(names, RegexOptions.IgnoreCase); X = new Regex(skip, RegexOptions.IgnoreCase); S(root, 0, min); }
  static void S(string p, int depth, long min) { var subs = new List<string>();
    try { foreach (var e in new DirectoryInfo(p).EnumerateDirectories("*", O)) { if (Link(e) || X.IsMatch(e.FullName)) continue;
      if (N.IsMatch(e.Name)) { var i = Measure(e.FullName); if (i.Size >= min) Hits.Add(new Found { Path = e.FullName, Size = i.Size, Newest = i.Newest }); }
      else subs.Add(e.FullName); } } catch { }
    if (depth < 3) Parallel.ForEach(subs, new ParallelOptions { MaxDegreeOfParallelism = 4 }, x => S(x, depth + 1, min));
    else foreach (var x in subs) S(x, depth + 1, min); }
}
"@

$lines = [Collections.Generic.List[string]]::new()
$done  = [Collections.Generic.List[object]]::new()
$asks  = [Collections.Generic.List[object]]::new()
$notes = [Collections.Generic.List[string]]::new()
function Say($m) { $lines.Add(('{0:yyyy-MM-dd HH:mm}  {1}' -f (Get-Date), $m)) }
function Save-Log { $old = if (Test-Path $log) { Get-Content $log -Tail 500 } else { @() }; Set-Content $log (@($old) + $lines) -Encoding utf8; $lines }
function Size($b) { if ($b -ge 1GB) { '{0:N1} GB' -f ($b / 1GB) } else { '{0:N0} MB' -f ($b / 1MB) } }
function Cut([double]$days) { (Get-Date).ToUniversalTime().AddDays(-$days).Ticks }
function Date($ticks) { if ($ticks) { [datetime]::new($ticks, 'Utc').ToLocalTime().ToString('d MMM yyyy', [cultureinfo]::InvariantCulture) } else { 'unknown' } }
function Note-Done($label, [long]$bytes) { Say ('{0,-34} {1,10}' -f $label, (Size $bytes)); if ($bytes -gt 0) { $done.Add([pscustomobject]@{ Label = $label; Bytes = $bytes }) } }
function Purge($label, $paths, $days, [switch]$ByAccess) {
    $n = 0L; foreach ($p in $paths) { if (Test-Path -LiteralPath $p) { $n += [Mc]::Purge($p, (Cut $days), [bool]$WhatIf, [bool]$ByAccess, $true) } }
    Note-Done $label $n
}
function Get-Keep { @(if (Test-Path $keepFile) { Get-Content $keepFile | Where-Object { $_ -and $_ -notlike '#*' } | ForEach-Object { [Environment]::ExpandEnvironmentVariables($_).TrimEnd('\') } }) }
function Ask($path, $why) {
    if ($path.TrimEnd('\') -in $script:kept) { return }
    $i = [Mc]::Measure($path)
    $types = ($i.Ext.GetEnumerator() | Sort-Object Value -Descending | Select-Object -First 3 | ForEach-Object { '{0} {1}' -f $(if ($_.Key) { $_.Key } else { 'no type' }), (Size $_.Value) }) -join ', '
    $inside = ''
    if (Test-Path -LiteralPath $path -PathType Container) {
        $d = $path; 1..3 | ForEach-Object { $c = @(Get-ChildItem -LiteralPath $d -Force); if ($c.Count -eq 1 -and $c[0].PSIsContainer) { $d = $c[0].FullName } }
        $inside = (@(Get-ChildItem -LiteralPath $d -Force | Sort-Object @{ e = 'PSIsContainer'; Descending = $true }, @{ e = 'LastWriteTime'; Descending = $true } | Select-Object -First 6).Name) -join ', '
    }
    $asks.Add([pscustomobject]@{ Id = 0; Path = $path; Bytes = $i.Size; Newest = $i.Newest; Files = $i.Files; Types = $types; Inside = $inside; Why = $why })
}

# ---- answers to the last report -------------------------------------------------------------------
if ($PSBoundParameters.ContainsKey('Delete') -or $PSBoundParameters.ContainsKey('Keep')) {
    if (-not ($deleteIds -or $keepIds)) { 'No numbers given, nothing done.'; exit 1 }
    $both = @($deleteIds | Where-Object { $_ -in $keepIds }); if ($both) { "Number $($both -join ', ') is in both lists, nothing done."; exit 1 }
    $rep = Get-Content $repFile -Raw | ConvertFrom-Json
    foreach ($id in $keepIds) { $a = $rep.Asks | Where-Object Id -eq $id; if ($a) { Add-Content $keepFile $a.Path; Say "keep always: $($a.Path)" } else { Say "no number $id in the last report" } }
    foreach ($id in $deleteIds) {
        $a = $rep.Asks | Where-Object Id -eq $id
        if (-not $a) { Say "no number $id in the last report"; continue }
        if (-not (Test-Path -LiteralPath $a.Path)) { Say "$id already gone: $($a.Path)"; continue }
        if ([Mc]::Measure($a.Path).Newest -gt [long]$a.Newest) { Say "$id NOT deleted, it changed after the report: $($a.Path)"; continue }
        if (Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($a.Path, 'OrdinalIgnoreCase') }) { Say "$id NOT deleted, a program in it is running: $($a.Path)"; continue }
        if ($WhatIf) { Say "$id would be deleted: $($a.Path)"; continue }
        $n = [Mc]::Kill($a.Path)
        Say ("$id deleted $(Size $n): $($a.Path)" + $(if (Test-Path -LiteralPath $a.Path) { ' (some files were in use and stayed)' }))
    }
    Save-Log; exit
}

# ---- monthly run ----------------------------------------------------------------------------------
$kept = Get-Keep
$before = (Get-PSDrive C).Free
Say ('--- start{0}' -f $(if ($WhatIf) { ' (WhatIf: nothing deleted)' }))

# Temp: an item goes only when nothing in it changed for 7 days, so half-used folders stay whole.
$running = @(Get-Process | Where-Object Path | ForEach-Object Path)
$n = 0L
foreach ($i in Get-ChildItem -LiteralPath $tempDir -Force | Where-Object { $_.Name -ne 'claude' -and -not ($_.Attributes -band 1024) }) {
    $m = [Mc]::Measure($i.FullName); $newest = [math]::Max($m.Newest, $(if ($m.Files) { 0 } else { $i.LastWriteTimeUtc.Ticks }))
    $busy = $running | Where-Object { $_.StartsWith($i.FullName, 'OrdinalIgnoreCase') }
    if ($newest -lt (Cut 7) -and -not $busy) { if ($WhatIf) { $n += $m.Size } else { $n += [Mc]::Kill($i.FullName) } }
    elseif ($m.Size -ge 200MB) { Ask $i.FullName 'In Temp, but used in the last 7 days' }
}
Note-Done 'Temp folder' $n

# Claude's scratch folders: one per chat. Old ones go, big recent ones are asked about.
$n = 0L
foreach ($g in Get-ChildItem -LiteralPath "$tempDir\claude" -Directory -Force) { foreach ($i in Get-ChildItem -LiteralPath $g.FullName -Directory -Force) {
    if ($i.Attributes -band 1024) { continue }
    $m = [Mc]::Measure($i.FullName); $busy = $running | Where-Object { $_.StartsWith($i.FullName, 'OrdinalIgnoreCase') }
    if ($m.Files -and $m.Newest -lt (Cut 30) -and -not $busy) { if ($WhatIf) { $n += $m.Size } else { $n += [Mc]::Kill($i.FullName) } }
    elseif ($m.Size -ge 200MB) {
        $chat = Get-ChildItem "$U\.claude\projects\*\$($i.Name).jsonl" | Select-Object -First 1
        $title = if ($chat) { (Select-String -LiteralPath $chat.FullName -Pattern '"customTitle":"([^"]{1,80})"' | Select-Object -Last 1).Matches.Groups[1].Value }
        Ask $i.FullName ('Work files of ' + $(if ($title) { "the Claude chat `"$title`"" } else { 'a Claude chat' })) }
} }
Note-Done 'Old Claude chat files' $n

Purge 'Crash dumps' @("$L\CrashDumps", "$R\Code\Crashpad\reports") 7
Purge 'Python download cache' @("$L\pip\cache") 1
Purge 'Shader caches, unused 30+ days' @("$L\NVIDIA\DXCache", "$L\NVIDIA\GLCache", "$U\AppData\LocalLow\NVIDIA\DXCache", "$L\AMD\DxCache", "$L\AMD\DxcCache", "$U\AppData\LocalLow\AMD\DxCache", "$L\D3DSCache") 30 -ByAccess
Purge 'Old app update downloads' @(Get-ChildItem $L -Directory -Force | Where-Object Name -match '[- ]updater$' | ForEach-Object FullName) 30

# App caches, only while the app is closed. No history, logins or cookies.
$apps = @(
    @{ N = 'Brave';    P = 'brave';    D = "$L\BraveSoftware\Brave-Browser\User Data"; B = $true }
    @{ N = 'Chrome';   P = 'chrome';   D = "$L\Google\Chrome\User Data"; B = $true }
    @{ N = 'Edge';     P = 'msedge';   D = "$L\Microsoft\Edge\User Data"; B = $true }
    @{ N = 'Spotify';  P = 'Spotify';  D = "$L\Spotify\Data" }
    @{ N = 'Discord';  P = 'Discord';  D = "$R\discord\Cache", "$R\discord\Code Cache" }
    @{ N = 'Steam';    P = 'steam';    D = "$L\Steam\htmlcache\Default\Cache", "$L\Steam\htmlcache\Default\Code Cache" }
    @{ N = 'Obsidian'; P = 'Obsidian'; D = "$R\obsidian\Cache", "$R\obsidian\Code Cache" }
    @{ N = 'VS Code';  P = 'Code';     D = "$R\Code\CachedData", "$R\Code\CachedExtensionVSIXs", "$R\Code\Cache" }
    @{ N = 'Riot';     P = 'RiotClientServices'; D = "$R\Riot Client\Cache" }
)
$open = @()
foreach ($a in $apps) {
    if (Get-Process $a.P) { $open += $a.N; Say "$($a.N) cache skipped (open)"; continue }
    $d = if ($a.B) { Get-ChildItem $a.D -Directory -Force | Where-Object { $_.Name -eq 'Default' -or $_.Name -like 'Profile *' } | ForEach-Object { foreach ($s in 'Cache', 'Code Cache', 'GPUCache') { Join-Path $_.FullName $s } } } else { $a.D }
    if ($d) { Purge "$($a.N) cache" $d 0 }
}
if ($open) { $notes.Add("Skipped because the app was open: $($open -join ', ')") }

try {
    $bin = (New-Object -ComObject Shell.Application).NameSpace(10); $n = 0L
    foreach ($i in @($bin.Items())) { $t = $i.ExtendedProperty('System.Recycle.DateDeleted')
        if ($t -and ([datetime]$t) -lt (Get-Date).AddDays(-30)) { $s = [long]$i.ExtendedProperty('System.Size'); if (-not $WhatIf) { [void][Mc]::Kill($i.Path) }; $n += $s } }
    Note-Done 'Recycle Bin, 30+ days old' $n
} catch { Say "Recycle Bin failed: $($_.Exception.Message)" }

# Questions: old installers in Downloads, then anything else that looks temporary.
Get-ChildItem "$U\Downloads" -File -Force | Where-Object { $_.Extension -match '^\.(exe|msi|msix|msixbundle|appx|iso)$' -and $_.Length -ge 20MB -and $_.CreationTime -lt (Get-Date).AddDays(-30) } |
    ForEach-Object { Ask $_.FullName 'Old installer in Downloads' }

$names = '^(temp|tmp|\.?caches?|.*[ _-]?cache|cached.*|.*\.tmp|logs?|crash.*|.*dumps?|.*installers?\d*|downloads|ota-artifacts|windows\.old|_?trash)$'
$rule  = @("$L\Temp", "$L\CrashDumps", "$L\pip", "$L\NVIDIA", "$L\AMD", "$U\AppData\LocalLow\NVIDIA", "$U\AppData\LocalLow\AMD", "$L\D3DSCache", "$U\Downloads", "$L\Google\Chrome", "$L\Microsoft\Edge", "$L\BraveSoftware", "$L\Spotify", "$R\discord", "$L\Steam", "$R\obsidian", "$R\Code", "$R\Riot Client",
    "$U\.amethyst", "$L\Packages", "$L\Claude-Data", "$L\Claude", "$L\Microsoft", "$L\Package Cache", 'C:\ProgramData\Package Cache', 'C:\ProgramData\Packages', 'C:\ProgramData\NVIDIA Corporation', 'C:\ProgramData\Microsoft', 'C:\Program Files', 'C:\Program Files (x86)', 'C:\Windows', 'C:\System Volume Information', 'C:\$Recycle.Bin', 'C:\Recovery')
$skip = '^(' + (($rule | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')(\\|$)|\\(node_modules|\.git|site-packages|OneDrive[^\\]*)(\\|$)|WhatsApp'
[Mc]::Search('C:\', $names, $skip, 200MB)
foreach ($h in [Mc]::Hits) { if (-not ($asks | Where-Object { $h.Path.StartsWith($_.Path, 'OrdinalIgnoreCase') })) { Ask $h.Path 'Looks temporary by its name; not sure' } }

# What the admin part did, if it ran in the last 2 days.
$adm = Get-Content 'C:\ProgramData\MonthlyCleanup\admin.json' -Raw | ConvertFrom-Json
if ($adm -and ([datetime]$adm.When) -gt (Get-Date).AddDays(-2)) { foreach ($d in $adm.Done) { Note-Done $d.Label $d.Bytes }; if ($adm.WhatIf) { $notes.Add('The system part was only a test run.') } }
else { $notes.Add('The system part (Windows Temp, crash file, NVIDIA installers) did not run.') }

$id = 0; $asks = @($asks | Sort-Object Bytes -Descending); foreach ($a in $asks) { $a.Id = ++$id }
$total = ($done | Measure-Object Bytes -Sum).Sum; $free = (Get-PSDrive C).Free
Say ('--- done: {0} counted, free {1} -> {2}, {3} questions' -f (Size $total), (Size $before), (Size $free), $asks.Count)

$verb = if ($WhatIf) { 'would be deleted (test run)' } else { 'deleted' }
$msg = @("🧹 Laptop cleanup", "$(Size $total) $verb, $(Size $free) free")
$msg += @($notes | ForEach-Object { $_ })
if ($asks) {
    $max = 15   # Telegram allows 4096 characters
    $msg += '', $(if ($asks.Count -eq 1) { 'Not sure about this one:' } else { "Not sure about these $($asks.Count):" })
    foreach ($a in $asks | Select-Object -First $max) {
        $msg += '', "$($a.Id). $(Size $a.Bytes) - $($a.Why)"
        if ($a.Why -notlike 'Work files of*') { $msg += $(if ($a.Path.Length -gt 120) { '...' + $a.Path.Substring($a.Path.Length - 117) } else { $a.Path }) }
        $msg += "Last used $(Date $a.Newest), mostly $(($a.Types -split ', (?=\.|no type)')[0])"
    }
    if ($asks.Count -gt $max) { $msg += '', "+ $($asks.Count - $max) smaller ones, listed in last-report.json" }
    $msg += '', $(if ($asks.Count -eq 1) { 'Reply "delete 1" or "keep 1".' } else { 'Reply for example "delete 1 3, keep 2".' }), 'Keep = never ask again. No reply = nothing deleted.'
}
$msgFile = Join-Path $dir 'message.txt'
Set-Content $msgFile $msg -Encoding utf8
[pscustomobject]@{ When = (Get-Date -Format s); WhatIf = [bool]$WhatIf; Bytes = $total; Asks = $asks } | ConvertTo-Json -Depth 5 | Set-Content $repFile -Encoding utf8

# Telegram: right after waking up there may be no internet yet, so try for about 10 minutes.
# The error text isn't logged, because it could contain the bot's address.
if ($Send -or -not $WhatIf) {
    $sent = $false
    foreach ($wait in 0, 15, 45, 120, 180, 240) {
        Start-Sleep $wait
        try { $sent = "$(& "$U\.claude\morning\send-telegram.ps1" $msgFile)" -like 'sent*' } catch { $sent = $false }
        if ($sent) { break }
    }
    Say $(if ($sent) { 'Telegram message sent' } else { 'Telegram message NOT sent' })
}
Save-Log
