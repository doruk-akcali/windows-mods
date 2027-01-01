<#
  Registers the monthly cleanup tasks for the current user. Both run on the 1st of every month, or as
  soon as possible afterwards if the laptop was off. Started through `conhost --headless`: no window.

  install-monthly-cleanup.ps1          "Monthly Cleanup", 13:00, normal rights
  install-monthly-cleanup.ps1 -Admin   "Monthly Cleanup (admin)", 12:45, system files. Run elevated: it copies
                                       the script to C:\Program Files\MonthlyCleanup and runs it once.
#>
param([switch]$Admin)

$user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
$esc  = [System.Security.SecurityElement]
if ($Admin) {
    $dir = "$env:ProgramFiles\MonthlyCleanup"
    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item (Join-Path $PSScriptRoot 'monthly-cleanup-admin.ps1') $dir -Force -ErrorAction Stop
    $name = 'Monthly Cleanup (admin)'; $level = 'HighestAvailable'; $time = '12:45:00'
    $exe = "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"; $script = "$dir\monthly-cleanup-admin.ps1"
    $description = 'Clears system temp data: Windows Temp, crash file, NVIDIA driver downloads, old update downloads.'
} else {
    $name = 'Monthly Cleanup'; $level = 'LeastPrivilege'; $time = '13:00:00'
    $exe = (Get-Command pwsh).Source; $script = Join-Path $PSScriptRoot 'monthly-cleanup.ps1'
    $description = 'Clears temporary data and lists what it is not sure about. Log: cleanup.log next to the script.'
}
$taskArgs = "--headless `"$exe`" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$script`""

# Monthly triggers aren't available through New-ScheduledTaskTrigger, so the task is defined as XML.
$xml = @"
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo>
    <Description>$($esc::Escape($description))</Description>
  </RegistrationInfo>
  <Triggers>
    <CalendarTrigger>
      <StartBoundary>2027-01-01T$time</StartBoundary>
      <Enabled>true</Enabled>
      <ScheduleByMonth>
        <DaysOfMonth><Day>1</Day></DaysOfMonth>
        <Months><January/><February/><March/><April/><May/><June/><July/><August/><September/><October/><November/><December/></Months>
      </ScheduleByMonth>
    </CalendarTrigger>
  </Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>$($esc::Escape($user))</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>$level</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <StartWhenAvailable>true</StartWhenAvailable>
    <ExecutionTimeLimit>PT30M</ExecutionTimeLimit>
    <Enabled>true</Enabled>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>conhost.exe</Command>
      <Arguments>$($esc::Escape($taskArgs))</Arguments>
    </Exec>
  </Actions>
</Task>
"@

Register-ScheduledTask -TaskName $name -Xml $xml -Force -ErrorAction Stop | Out-Null
if ($Admin) { Start-ScheduledTask -TaskName $name }
Get-ScheduledTask -TaskName $name | Get-ScheduledTaskInfo | Select-Object TaskName, NextRunTime
