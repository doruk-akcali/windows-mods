<#
  monthly-cleanup-admin.ps1 - the part of the monthly cleanup that needs administrator rights.
  Installed to C:\Program Files\MonthlyCleanup, where only an administrator can change it.
  Takes no input from user files. Result: C:\ProgramData\MonthlyCleanup\admin.json
  The small dumps in C:\Windows\Minidump are kept: they are enough to look into a crash later.
#>
param([switch]$WhatIf)
$ErrorActionPreference = 'SilentlyContinue'
$done = @()
function Purge($label, $path, $days, $filter = '*') {
    $n = 0L; $cut = (Get-Date).AddDays(-$days); $stack = New-Object Collections.Stack
    $root = Get-Item -LiteralPath $path -Force
    if (-not $root -or ($root.Attributes -band 1024)) { return }
    if (-not $root.PSIsContainer) { $files = @($root) } else {
        $files = @(); $dirs = @(); $stack.Push($root)
        while ($stack.Count) { $d = $stack.Pop()
            foreach ($e in Get-ChildItem -LiteralPath $d.FullName -Force) {
                if ($e.Attributes -band 1024) { continue }   # never follow links
                if ($e.PSIsContainer) { $stack.Push($e); $dirs += $e.FullName } elseif ($e.Name -like $filter) { $files += $e } } } }
    foreach ($f in $files) { if ($f.LastWriteTime -lt $cut -and $f.CreationTime -lt $cut) { $s = $f.Length
        if ($WhatIf) { $n += $s } else { try { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction Stop; $n += $s } catch { } } } }
    if (-not $WhatIf) { $dirs | Sort-Object Length -Descending | ForEach-Object { try { [IO.Directory]::Delete($_, $false) } catch { } } }
    $script:done += [pscustomobject]@{ Label = $label; Bytes = $n }
}
Purge 'Windows Temp folder' 'C:\Windows\Temp' 7
Purge 'Windows crash file' 'C:\Windows\MEMORY.DMP' 7
Purge 'Windows driver crash reports' 'C:\Windows\LiveKernelReports' 7 '*.dmp'
Purge 'Old Windows error reports' 'C:\ProgramData\Microsoft\Windows\WER\ReportArchive' 7
Purge 'Used NVIDIA driver installers' 'C:\ProgramData\NVIDIA Corporation\NVIDIA App\UpdateFramework\ota-artifacts' 7
Purge 'Old Windows Update downloads' 'C:\Windows\SoftwareDistribution\Download' 30
$out = 'C:\ProgramData\MonthlyCleanup'
New-Item -ItemType Directory -Force $out | Out-Null
[pscustomobject]@{ When = (Get-Date -Format s); WhatIf = [bool]$WhatIf; Done = $done } | ConvertTo-Json -Depth 4 | Set-Content "$out\admin.json" -Encoding UTF8
$done | ForEach-Object { '{0,-32} {1,8:N0} MB' -f $_.Label, ($_.Bytes / 1MB) }
