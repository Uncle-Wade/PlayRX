# Play RX: puts the RTL8812BU USB Wi-Fi adapters on Windows' generic WinUSB driver, so Play RX can use them as
# receivers, and keeps them on it in every USB port. Run by setup-adapters.cmd (which gets administrator rights).
#
# Why more than Zadig: these adapters have no serial number, so Windows makes a new device for every USB port one is
# plugged into, and again when Play RX switches it to USB 3 (it comes back on a SuperSpeed port). Each new device gets
# the best-ranked driver in the driver store, and Realtek's Wi-Fi driver (Microsoft-signed, from Windows Update) always
# outranks a WinUSB driver signed with libwdi's own certificate. So WinUSB set on one port was lost on the next.
# This script:
#   1. puts WinUSB on the adapters plugged in now, and into the driver store for any plugged in later
#      (libwdi's wdi-simple, the library behind Zadig); skipped when that is already done
#   2. backs up, then removes from the driver store, the other driver packages that claim these adapters (Realtek's
#      Wi-Fi driver), never one that also drives another device in use, so WinUSB is the only driver left for them
#   3. forgets the adapters' old per-port devices that are not on WinUSB, so a port picks its driver again next time
#   4. checks the adapters plugged in now
# Safe to run again (Start menu > Play RX - Set up adapters): if Windows Update brings the Wi-Fi driver back, it goes again.
#
#   setup-adapters.ps1 [-Quiet]   exit 0: adapters plugged in, all on WinUSB; 1: none plugged in (the driver is ready
#                                 for them); 2: needs administrator rights; 3: an adapter is not on WinUSB (see the log)
#   setup-adapters.ps1 -Restore   the reverse: the adapters become Wi-Fi adapters again
# Log: %ProgramData%\Play RX\setup-adapters.log   Wi-Fi driver backups: %ProgramData%\Play RX\wifi-driver-backup
param([switch]$Quiet, [switch]$Restore)

$ErrorActionPreference = 'Continue'

# The adapters Play RX supports (RTL8812BU): Realtek's own ID (Cudy AC1300 and most others) and TP-Link's. Keep this
# list the same as the IDs the app opens (wifi-sdr's model_pid in receiver.h)
$Adapters = @(
  @{ Vid = '0BDA'; Prod = 'B812'; Name = 'RTL8812BU' },
  @{ Vid = '2357'; Prod = '0115'; Name = 'TP-Link Archer T4U v3 / T4U Plus' },
  @{ Vid = '2357'; Prod = '012D'; Name = 'TP-Link Archer T3U' },
  @{ Vid = '2357'; Prod = '0138'; Name = 'TP-Link Archer T3U Plus' }
)
# any of their hardware IDs, as written in an INF or a device instance ID (case does not matter to -match)
$IdCore = 'VID_(?:' + (($Adapters | ForEach-Object { $_.Vid + '&PID_' + $_.Prod }) -join '|') + ')(?![0-9A-Fa-f])'

$Win = $env:SystemRoot
# a 32-bit PowerShell (from the 32-bit installer) would not find pnputil in System32: use the 64-bit one through Sysnative
$Sys = Join-Path $Win 'System32'
if ([Environment]::Is64BitOperatingSystem -and -not [Environment]::Is64BitProcess) { $Sys = Join-Path $Win 'Sysnative' }
$PnpUtil = Join-Path $Sys 'pnputil.exe'
$Wdi = Join-Path $PSScriptRoot 'wdi-simple.exe'
$DataDir = Join-Path $env:ProgramData 'Play RX'
$LogFile = Join-Path $DataDir 'setup-adapters.log'
$BackupDir = Join-Path $DataDir 'wifi-driver-backup'

$IsAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $IsAdmin) {
  Write-Host 'This needs administrator rights: run it from the Start menu (Play RX - Set up adapters).'
  exit 2
}
New-Item -ItemType Directory -Force -Path $DataDir | Out-Null

function Add-Log([string]$Text) {
  try { Add-Content -LiteralPath $LogFile -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '  ' + $Text) -Encoding UTF8 } catch { }
}
function Say([string]$Text) {
  Add-Log $Text
  Write-Host $Text
}
function Invoke-Tool([string]$Exe, [string[]]$ToolArgs) {
  $out = & $Exe @ToolArgs 2>&1 | Out-String
  $rc = $LASTEXITCODE
  Add-Log ((Split-Path -Leaf $Exe) + ' ' + ($ToolArgs -join ' ') + ' -> ' + $rc + "`r`n" + $out.Trim())
  return $rc
}

# The driver packages in the driver store (oemNN.inf) that name one of the adapters' hardware IDs
function Get-AdapterPackages {
  foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Win 'INF') -Filter 'oem*.inf' -ErrorAction SilentlyContinue) {
    try { $text = [IO.File]::ReadAllText($f.FullName) } catch { continue }  # reads UTF-16 and UTF-8 INFs alike
    if ($text -notmatch $IdCore) { continue }
    $ids = @([regex]::Matches($text, $IdCore, 'IgnoreCase') | ForEach-Object { $_.Value.ToUpper() } | Sort-Object -Unique)
    $class = ''; if ($text -match '(?im)^\s*Class\s*=\s*"?([A-Za-z0-9_]+)') { $class = $Matches[1] }
    $provider = ''; if ($text -match '(?im)^\s*Provider\s*=\s*"?([^"\r\n;]+)') { $provider = $Matches[1].Trim() }
    [pscustomobject]@{
      Inf = $f.Name; Ids = $ids; Class = $class; Provider = $provider
      WinUsb = [bool]($text -match '(?im)^\s*Include\s*=.*\bwinusb\.inf\b')  # libwdi's (and Zadig's) WinUSB packages
    }
  }
}

# Every device Windows has made for the adapters: plugged in now, and the ones from other ports (not present)
function Get-AdapterDevices {
  @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match ('^USB\\' + $IdCore) })
}
function Test-Present($Dev) {
  if ($null -ne $Dev.Present) { return [bool]$Dev.Present }
  return $Dev.Status -ne 'Unknown'
}
function Get-DeviceService($Dev) {
  $s = $Dev.Service
  if (-not $s) {
    $p = Get-PnpDeviceProperty -InstanceId $Dev.InstanceId -KeyName 'DEVPKEY_Device_Service' -ErrorAction SilentlyContinue
    if ($p) { $s = $p.Data }
  }
  return [string]$s
}

# Play RX holds the adapters open: close it first (politely, then for sure), as the build and update scripts do
function Close-PlayRX {
  if (-not (Get-Process -Name 'PlayRX' -ErrorAction SilentlyContinue)) { return }
  Say 'Closing Play RX...'
  & (Join-Path $Sys 'taskkill.exe') /im PlayRX.exe 2>&1 | Out-Null
  for ($i = 0; $i -lt 8 -and (Get-Process -Name 'PlayRX' -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Seconds 1 }
  Get-Process -Name 'PlayRX' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}

# Removes the adapters' devices given, so Windows sets each up again (with the best driver left) when it next appears
function Remove-Devices($Devs) {
  foreach ($d in $Devs) {
    $rc = Invoke-Tool $PnpUtil @('/remove-device', $d.InstanceId)
    if ($rc -ne 0 -and $rc -ne 3010) { Add-Log ('could not remove ' + $d.InstanceId + ' (pnputil /remove-device needs Windows 10 2004 or later)') }
  }
  Invoke-Tool $PnpUtil @('/scan-devices') | Out-Null
}

# an unexpected error: exit 3 (an uncaught one would exit 1, which means "none plugged in")
trap { Say ('Error: ' + $_ + ' - log: ' + $LogFile); exit 3 }

Add-Log ('---- setup-adapters' + $(if ($Restore) { ' -Restore' } else { '' }) + ' (' + [Environment]::OSVersion.VersionString + ')')
Close-PlayRX

if ($Restore) {
  # 1. the WinUSB packages for the adapters leave the driver store
  foreach ($p in @(Get-AdapterPackages | Where-Object { $_.WinUsb })) {
    $rc = Invoke-Tool $PnpUtil @('/delete-driver', $p.Inf, '/uninstall', '/force')
    Say ('Removed the WinUSB driver package ' + $p.Inf + $(if ($rc -eq 0 -or $rc -eq 3010) { '' } else { ' - FAILED (' + $rc + ')' }))
  }
  # 2. the Wi-Fi driver packages this script took out come back
  if (Get-ChildItem -LiteralPath $BackupDir -Filter '*.inf' -Recurse -ErrorAction SilentlyContinue) {
    $rc = Invoke-Tool $PnpUtil @('/add-driver', (Join-Path $BackupDir '*.inf'), '/subdirs', '/install')
    Say ('Put the backed-up Wi-Fi driver back' + $(if ($rc -eq 0 -or $rc -eq 3010) { '' } else { ' - pnputil code ' + $rc + ': see the log' }))
  } else {
    Say 'No Wi-Fi driver backup here: Windows Update (or the adapter maker''s driver) provides it.'
  }
  # 3. every adapter device is set up again, now with the Wi-Fi driver
  Remove-Devices (Get-AdapterDevices)
  Say 'Done: the adapters are Wi-Fi adapters again. If one has no driver yet, unplug it and plug it back in.'
  exit 0
}

# A device-install policy (DenyDeviceIDs, "Prevent installation of devices that match any of these device IDs") naming
# the adapters blocks every driver for them, WinUSB too, in each new USB port: take just those entries out
$DenyKey = 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\DeviceInstall\Restrictions\DenyDeviceIDs'
$deny = Get-ItemProperty -LiteralPath $DenyKey -ErrorAction SilentlyContinue
if ($deny) {
  $hits = @($deny.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' -and [string]$_.Value -match $IdCore })
  if ($hits.Count) {
    Say ('A Windows policy blocks drivers for these adapters (DenyDeviceIDs: ' + (($hits | ForEach-Object { $_.Value }) -join ', ') +
      '). It keeps an adapter from getting WinUSB in a new USB port.')
    $ok = $true
    if (-not $Quiet) { $ok = (Read-Host 'Take these adapters out of that policy? [Y/n]') -notmatch '^\s*n' }
    if ($ok) {
      foreach ($h in $hits) { Remove-ItemProperty -LiteralPath $DenyKey -Name $h.Name -ErrorAction SilentlyContinue }
      Say 'Took the adapters out of the policy.'
    }
  }
}

# 1. WinUSB on the adapters plugged in now, and in the driver store for later
$devs = Get-AdapterDevices
$pkgs = @(Get-AdapterPackages)
foreach ($a in $Adapters) {
  $key = 'VID_' + $a.Vid + '&PID_' + $a.Prod
  $here = @($devs | Where-Object { (Test-Present $_) -and $_.InstanceId -match [regex]::Escape($key) })
  $wrong = @($here | Where-Object { (Get-DeviceService $_) -ne 'WinUSB' })
  $staged = @($pkgs | Where-Object { $_.WinUsb -and ($_.Ids -contains $key) })
  if ($staged.Count -and -not $wrong.Count) {
    Add-Log ($a.Name + ' (' + $key + '): WinUSB already in place (' + (($staged | ForEach-Object { $_.Inf }) -join ', ') + ')')
    continue
  }
  if (-not (Test-Path -LiteralPath $Wdi)) { Say ('wdi-simple.exe is missing beside this script: cannot install WinUSB.'); break }
  Say ('Installing WinUSB for ' + $a.Name + ' (' + $key + ')' + $(if ($here.Count) { ', ' + $here.Count + ' plugged in' } else { ', for when one is plugged in' }) + '...')
  $wargs = @('--vid', ('0x' + $a.Vid), '--pid', ('0x' + $a.Prod), '--type', '0', '--name', 'RTL8812BU (Play RX receiver)',
    '--manufacturer', 'Play RX', '--inf', 'rtl8812bu_winusb.inf', '--dest', (Join-Path $env:TEMP 'play-adapters-driver'))
  $wargs += $(if ($Quiet) { '--silent' } else { '--progressbar' })
  $rc = Invoke-Tool $Wdi $wargs
  if ($rc -ne 0) { Say ('  wdi-simple failed (' + $rc + '): see the log') }
}

# 2. the other drivers that claim the adapters leave the driver store (backed up first), once WinUSB is there to
#    take their place: never leave an adapter with no driver at all
$keptShared = $false
$pkgs = @(Get-AdapterPackages)
$ready = @($pkgs | Where-Object { $_.WinUsb } | ForEach-Object { $_.Ids })
foreach ($p in @($pkgs | Where-Object { -not $_.WinUsb })) {
  $what = $p.Inf + ' (' + $p.Provider + ', ' + $p.Class + ')'
  if (@($p.Ids | Where-Object { $ready -notcontains $_ }).Count) {
    Say ('Kept ' + $what + ': the WinUSB driver is not in place for every adapter it claims (see the log).')
    $keptShared = $true
    continue
  }
  $users = @(Get-CimInstance -ClassName Win32_PnPSignedDriver -Filter ("InfName='" + $p.Inf + "'") -ErrorAction SilentlyContinue)
  $others = @($users | Where-Object { $_.DeviceID -and $_.DeviceID -notmatch ('^USB\\' + $IdCore) })
  if ($others.Count) {
    Say ('Kept ' + $what + ': it also drives ' + (($others | ForEach-Object { if ($_.DeviceName) { $_.DeviceName } else { $_.DeviceID } }) -join ', ') +
      '. An adapter in a new USB port may come up as Wi-Fi then: run this again.')
    $keptShared = $true
    continue
  }
  $dest = Join-Path $BackupDir ([IO.Path]::GetFileNameWithoutExtension($p.Inf))
  New-Item -ItemType Directory -Force -Path $dest | Out-Null
  $rc = Invoke-Tool $PnpUtil @('/export-driver', $p.Inf, $dest)
  if ($rc -ne 0) { Add-Log ('could not back up ' + $p.Inf + ' (' + $rc + '); Windows Update can provide it again') }
  $rc = Invoke-Tool $PnpUtil @('/delete-driver', $p.Inf, '/uninstall', '/force')
  if ($rc -eq 0 -or $rc -eq 3010) { Say ('Removed ' + $what + ' from the driver store, so new USB ports get WinUSB too') }
  else { Say ('Could not remove ' + $what + ' (pnputil code ' + $rc + '): see the log') }
}
# Windows' own (inbox) drivers cannot be removed: say so if one claims the adapters
$inbox = @(Select-String -Path (Join-Path $Win 'INF\net*.inf') -Pattern $IdCore -List -ErrorAction SilentlyContinue | ForEach-Object { $_.Filename })
if ($inbox.Count) {
  Say ('Windows'' own driver ' + ($inbox -join ', ') + ' claims these adapters and cannot be removed: an adapter in a new USB port may come up as Wi-Fi; run this again then.')
}

# 3. forget the adapters' devices from other ports that are not on WinUSB, so they pick WinUSB when next plugged in
$stale = @(Get-AdapterDevices | Where-Object { -not (Test-Present $_) -and (Get-DeviceService $_) -ne 'WinUSB' })
if ($stale.Count) { Add-Log ('forgetting ' + $stale.Count + ' unplugged adapter device(s) not on WinUSB') }
Remove-Devices $stale

# 4. the adapters plugged in now (an adapter whose driver just changed may take a few seconds to settle)
for ($t = 0; $t -lt 10; $t++) {
  $here = @(Get-AdapterDevices | Where-Object { Test-Present $_ })
  if (-not @($here | Where-Object { (Get-DeviceService $_) -ne 'WinUSB' }).Count) { break }
  Start-Sleep -Seconds 1
}
if (-not $here.Count) {
  Say 'No adapter is plugged in. The WinUSB driver is ready: plug them into USB 3 ports and start Play RX.'
  exit 1
}
$bad = 0
foreach ($d in $here) {
  $svc = Get-DeviceService $d
  if ($svc -eq 'WinUSB') { Say ('OK: ' + $d.FriendlyName + ' on WinUSB') }
  else {
    $bad++
    Say ('NOT READY: ' + $d.FriendlyName + ' is on ' + $(if ($svc) { $svc } else { 'no driver' }) + ' (' + $d.InstanceId + ')')
  }
}
if ($bad) {
  Say ('Unplug that adapter, plug it back in, and run this again. Log: ' + $LogFile)
  exit 3
}
Say ('Done: ' + $here.Count + ' adapter(s) on WinUSB' + $(if ($keptShared -or $inbox.Count) { '' } else { ', in any USB port' }) + '. Start Play RX.')
exit 0
