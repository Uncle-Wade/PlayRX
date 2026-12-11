<#
  Play RX diagnostics: one zip with what helps find out why Play RX misbehaved on this PC, to attach to a bug report.
  scripts\test\Collect-Diagnostics.bat runs it (or: powershell -ExecutionPolicy Bypass -File collect-diagnostics.ps1).
  Writes diag\PlayRX-diagnostics-<date>-<time>.zip at the top of the repository (-OutDir: elsewhere) and shows it.
  Nothing is sent anywhere.

  In it:
    summary.txt   Play RX's version (this repository's and the installed one); Windows, the processor and memory, the
                  power mode; each RTL8812BU adapter plugged in: its driver and the USB speed it is connected at, with
                  what the adapter and the port could do; Play RX's crashes and hangs in Windows' event log; the CPU's
                  load, speed and temperature over a few seconds, the busiest programs, and any throttling.
    logs\         log*.txt and radio-log*.txt from %APPDATA%\Play RX (this run's and the last one's, the simulator's)
    settings\     playrx_settings.cfg and playrx_adapters.cfg, with passwords, user names, addresses and keys taken
                  out (the feeds file, playrx_feeds.cfg, is left out: it holds stream addresses and keys)
  Streaming addresses (rtmp://...) and anything that looks like a password or key are also taken out of the logs.
  Have a look through it before posting it in public.
#>
param([string]$OutDir = '')

$ErrorActionPreference = 'Continue'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $OutDir) { $OutDir = Join-Path $root 'diag' }
$data = Join-Path $env:APPDATA 'Play RX'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$work = Join-Path ([IO.Path]::GetTempPath()) "PlayRX-diagnostics-$stamp"
New-Item -ItemType Directory -Force -Path $work, (Join-Path $work 'logs'), (Join-Path $work 'settings') | Out-Null
$summary = New-Object System.Collections.Generic.List[string]
function Say([string]$line) { $summary.Add($line); Write-Host $line }
function Section([string]$title) { Say ''; Say "=== $title" }

# what may not leave this PC: passwords, user names, addresses, keys
function Redact-Line([string]$line) {
  $line = $line -replace '(?i)\b(rtmps?|srt|rtsp|https?)://\S+', '$1://<removed>'
  $line = $line -replace '(?i)\b(pass(word)?|pwd|user(name)?|token|secret|stream_?key|api_?key)\s*[=:]\s*\S+', '$1=<removed>'
  return $line
}
function Redact-Settings([string]$line) {
  if ($line -match '^\s*([A-Za-z0-9_]*(pass|user|url|host|key|token|secret|nodes|node_name)[A-Za-z0-9_]*)\s*=') { return "$($matches[1])=<removed>" }
  return (Redact-Line $line)
}

$usbProbeSource = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

public class PlayRxUsbPort {
    public string HubPath;
    public int Port;
    public int Speed;          // 0 low, 1 full, 2 high, 3 super
    public int BcdUsb;
    public int Vid;
    public int Pid;
    public int Address;
    public bool IsHub;
    public bool HaveV2;
    public bool PortUsb110, PortUsb200, PortUsb300;
    public bool OpSuper, CapSuper, OpSuperPlus, CapSuperPlus;
    public string DriverKey;
}

public static class PlayRxUsbProbe {
    [StructLayout(LayoutKind.Sequential)]
    struct SP_DEVICE_INTERFACE_DATA { public int cbSize; public Guid InterfaceClassGuid; public int Flags; public IntPtr Reserved; }

    [DllImport("setupapi.dll", SetLastError = true)]
    static extern IntPtr SetupDiGetClassDevs(ref Guid ClassGuid, IntPtr Enumerator, IntPtr hwndParent, int Flags);
    [DllImport("setupapi.dll", SetLastError = true)]
    static extern bool SetupDiEnumDeviceInterfaces(IntPtr DeviceInfoSet, IntPtr DeviceInfoData, ref Guid InterfaceClassGuid, int MemberIndex, ref SP_DEVICE_INTERFACE_DATA DeviceInterfaceData);
    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr DeviceInfoSet, ref SP_DEVICE_INTERFACE_DATA DeviceInterfaceData, IntPtr DeviceInterfaceDetailData, int DeviceInterfaceDetailDataSize, out int RequiredSize, IntPtr DeviceInfoData);
    [DllImport("setupapi.dll")]
    static extern bool SetupDiDestroyDeviceInfoList(IntPtr DeviceInfoSet);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr sec, uint disp, uint flags, IntPtr tmpl);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] inBuf, int inSize, byte[] outBuf, int outSize, out int returned, IntPtr ovl);

    const uint IOCTL_USB_GET_NODE_INFORMATION                 = 0x220408;
    const uint IOCTL_USB_GET_NODE_CONNECTION_DRIVERKEY_NAME   = 0x220420;
    const uint IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX   = 0x220448;
    const uint IOCTL_USB_GET_HUB_INFORMATION_EX               = 0x220454;
    const uint IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2 = 0x22045C;

    static readonly Guid GUID_DEVINTERFACE_USB_HUB = new Guid("f18a0e88-c30c-11d0-8815-00a0c906bed8");

    public static List<PlayRxUsbPort> Scan() {
        List<PlayRxUsbPort> list = new List<PlayRxUsbPort>();
        Guid g = GUID_DEVINTERFACE_USB_HUB;
        IntPtr h = SetupDiGetClassDevs(ref g, IntPtr.Zero, IntPtr.Zero, 0x02 | 0x10); // PRESENT | DEVICEINTERFACE
        if (h == new IntPtr(-1)) return list;
        try {
            for (int i = 0; ; i++) {
                SP_DEVICE_INTERFACE_DATA did = new SP_DEVICE_INTERFACE_DATA();
                did.cbSize = Marshal.SizeOf(did);
                if (!SetupDiEnumDeviceInterfaces(h, IntPtr.Zero, ref g, i, ref did)) break;
                int req;
                SetupDiGetDeviceInterfaceDetail(h, ref did, IntPtr.Zero, 0, out req, IntPtr.Zero);
                if (req <= 0) continue;
                IntPtr buf = Marshal.AllocHGlobal(req);
                try {
                    Marshal.WriteInt32(buf, IntPtr.Size == 8 ? 8 : 6);
                    if (!SetupDiGetDeviceInterfaceDetail(h, ref did, buf, req, out req, IntPtr.Zero)) continue;
                    string path = Marshal.PtrToStringUni(new IntPtr(buf.ToInt64() + 4));
                    ScanHub(path, list);
                } finally { Marshal.FreeHGlobal(buf); }
            }
        } finally { SetupDiDestroyDeviceInfoList(h); }
        return list;
    }

    static int GetPortCount(SafeFileHandle hub) {
        int ret;
        byte[] b = new byte[512];
        if (DeviceIoControl(hub, IOCTL_USB_GET_HUB_INFORMATION_EX, b, b.Length, b, b.Length, out ret, IntPtr.Zero) && ret >= 6) {
            int n = BitConverter.ToUInt16(b, 4);
            if (n > 0) return n;
        }
        b = new byte[512];
        if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION, b, b.Length, b, b.Length, out ret, IntPtr.Zero) && ret >= 7) {
            return b[6];
        }
        return 0;
    }

    static void ScanHub(string path, List<PlayRxUsbPort> list) {
        using (SafeFileHandle hub = CreateFile(path, 0x40000000, 0x2, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (hub.IsInvalid) return;
            int ports = GetPortCount(hub);
            for (int p = 1; p <= ports; p++) {
                int ret;
                byte[] b = new byte[4096];
                BitConverter.GetBytes(p).CopyTo(b, 0);
                if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, b, b.Length, b, b.Length, out ret, IntPtr.Zero)) continue;
                if (ret < 35) continue;
                int status = BitConverter.ToInt32(b, 31);
                if (status != 1) continue;               // 1 = DeviceConnected
                if (b[4] != 18 || b[5] != 1) continue;    // sanity check on device descriptor

                PlayRxUsbPort info = new PlayRxUsbPort();
                info.HubPath = path;
                info.Port = p;
                info.BcdUsb = BitConverter.ToUInt16(b, 6);
                info.Vid = BitConverter.ToUInt16(b, 12);
                info.Pid = BitConverter.ToUInt16(b, 14);
                info.Speed = b[23];
                info.IsHub = b[24] != 0;
                info.Address = BitConverter.ToUInt16(b, 25);

                byte[] v = new byte[16];
                BitConverter.GetBytes(p).CopyTo(v, 0);
                BitConverter.GetBytes(16).CopyTo(v, 4);
                BitConverter.GetBytes(7).CopyTo(v, 8);
                if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2, v, 16, v, 16, out ret, IntPtr.Zero)) {
                    int proto = BitConverter.ToInt32(v, 8);
                    int flags = BitConverter.ToInt32(v, 12);
                    info.HaveV2 = true;
                    info.PortUsb110 = (proto & 1) != 0;
                    info.PortUsb200 = (proto & 2) != 0;
                    info.PortUsb300 = (proto & 4) != 0;
                    info.OpSuper = (flags & 1) != 0;
                    info.CapSuper = (flags & 2) != 0;
                    info.OpSuperPlus = (flags & 4) != 0;
                    info.CapSuperPlus = (flags & 8) != 0;
                }

                byte[] d = new byte[1024];
                BitConverter.GetBytes(p).CopyTo(d, 0);
                if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_DRIVERKEY_NAME, d, d.Length, d, d.Length, out ret, IntPtr.Zero) && ret > 8) {
                    info.DriverKey = Encoding.Unicode.GetString(d, 8, ret - 8).TrimEnd('\0');
                }
                list.Add(info);
            }
        }
    }
}
'@

if (-not ('PlayRxUsbProbe' -as [type])) {
  try { Add-Type -TypeDefinition $usbProbeSource -Language CSharp } catch { }
}
$speedName = @{
  0 = 'USB 1.x Low Speed (1.5 Mbps)'
  1 = 'USB 1.1 Full Speed (12 Mbps)'
  2 = 'USB 2.0 High Speed (480 Mbps)'
  3 = 'USB 3.x SuperSpeed (5 Gbps)'
  4 = 'USB 3.2 SuperSpeed+ (10 Gbps)'
}
function Get-OpRank($p) {
  if ($p.HaveV2 -and $p.OpSuperPlus) { return 4 }
  if (($p.HaveV2 -and $p.OpSuper) -or $p.Speed -ge 3) { return 3 }
  return [int]$p.Speed
}
function Get-DeviceMaxRank($p) {
  if ($p.HaveV2 -and $p.CapSuperPlus) { return 4 }
  if (($p.HaveV2 -and $p.CapSuper) -or $p.BcdUsb -ge 0x300) { return 3 }
  if ($p.BcdUsb -ge 0x200) { return 2 }
  return 1
}
function Get-PortMaxRank($p) {
  if (-not $p.HaveV2) { return $null }
  if ($p.PortUsb300) { return 3 }
  if ($p.PortUsb200) { return 2 }
  return 1
}

# ------------------------------------------------------------------------------------------------- Play RX
Section 'Play RX'
Say ("collected   {0}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz'))
$verFile = Join-Path $root 'VERSION'
if (Test-Path $verFile) {
  $commit = ''
  $head = Join-Path $root '.git\HEAD'
  if (Test-Path $head) {
    $h = (Get-Content $head -TotalCount 1).Trim()
    if ($h -match '^ref: (.+)$') {
      $ref = $matches[1]
      $refFile = Join-Path $root ('.git\' + ($ref -replace '/', '\'))
      if (Test-Path $refFile) { $commit = (Get-Content $refFile -TotalCount 1).Trim() }
      else {
        $packed = Join-Path $root '.git\packed-refs'
        if (Test-Path $packed) {
          $line = Get-Content $packed | Where-Object { $_ -match (' ' + [regex]::Escape($ref) + '$') } | Select-Object -First 1
          if ($line) { $commit = ($line -split ' ')[0] }
        }
      }
      $commit = "{0} on {1}" -f $(if ($commit.Length -ge 7) { $commit.Substring(0, 7) } else { '?' }), ($ref -replace '^refs/heads/', '')
    } else { $commit = $h.Substring(0, [Math]::Min(7, $h.Length)) + ' (detached)' }
  }
  Say ("this repo   {0}  {1}" -f (Get-Content $verFile -TotalCount 1).Trim(), $commit)
}
$runExe = Join-Path $root 'run\PlayRX.exe'
if (Test-Path $runExe) { Say ("run\PlayRX.exe built {0}" -f (Get-Item $runExe).LastWriteTime.ToString('yyyy-MM-dd HH:mm')) }
else { Say 'run\PlayRX.exe  not built' }
$un = Get-ItemProperty 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PlayRX' -ErrorAction SilentlyContinue
if ($un) { Say ("installed   {0} in {1}" -f $un.DisplayVersion, $un.InstallLocation) } else { Say 'installed   no' }
$running = @(Get-Process PlayRX, PlayRX_sim -ErrorAction SilentlyContinue)
foreach ($p in $running) { Say ("running     {0} (started {1}): {2}" -f $p.ProcessName, $p.StartTime.ToString('HH:mm:ss'), $p.Path) }

# ------------------------------------------------------------------------------------------------- this PC
Section 'This PC'
$os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
if ($os) {
  Say ("Windows     {0} ({1}, build {2})" -f $os.Caption, $os.Version, $os.BuildNumber)
  Say ("memory      {0:N1} GB, {1:N1} GB free" -f ($os.TotalVisibleMemorySize / 1MB), ($os.FreePhysicalMemory / 1MB))
  Say ("up since    {0}" -f $os.LastBootUpTime.ToString('yyyy-MM-dd HH:mm'))
}
foreach ($c in @(Get-CimInstance Win32_Processor -ErrorAction SilentlyContinue)) {
  Say ("processor   {0} ({1} cores, {2} threads, {3} MHz)" -f $c.Name.Trim(), $c.NumberOfCores, $c.NumberOfLogicalProcessors, $c.MaxClockSpeed)
}
$cs = Get-CimInstance Win32_ComputerSystem -ErrorAction SilentlyContinue
if ($cs) { Say ("model       {0} {1}" -f $cs.Manufacturer, $cs.Model) }
$bat = @(Get-CimInstance Win32_Battery -ErrorAction SilentlyContinue)
foreach ($b in $bat) { Say ("battery     {0} %, {1}" -f $b.EstimatedChargeRemaining, $(if ($b.BatteryStatus -eq 2) { 'on mains power' } else { 'on battery' })) }
$overlay = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Power\User\PowerSchemes' -ErrorAction SilentlyContinue
$modes = @{ '961cc777-2547-4f9d-8174-7d86181b8a7a' = 'best power efficiency'; '00000000-0000-0000-0000-000000000000' = 'balanced';
            'ded574b5-45a0-4f42-8737-46345c09c238' = 'best performance' }
if ($overlay) {
  $ac = [string]$overlay.ActiveOverlayAcPowerScheme; $dc = [string]$overlay.ActiveOverlayDcPowerScheme
  Say ("power mode  plugged in: {0}; on battery: {1}" -f $(if ($modes[$ac]) { $modes[$ac] } else { $ac }), $(if ($modes[$dc]) { $modes[$dc] } else { $dc }))
}
$plan = (powercfg /getactivescheme 2>$null | Out-String).Trim()
if ($plan) { Say ("power plan  {0}" -f ($plan -replace '^.*:\s*', '')) }

# ------------------------------------------------------------------------------------------------- the adapters
Section 'RTL8812BU adapters'
$ids = @(
  @{ Vid = 0x0BDA; Pid = 0xB812; Name = 'RTL8812BU (Realtek id)' },
  @{ Vid = 0x2357; Pid = 0x0115; Name = 'RTL8812BU (TP-Link Archer T4U v3 / T4U Plus id)' },
  @{ Vid = 0x2357; Pid = 0x012D; Name = 'RTL8812BU (TP-Link Archer T3U id)' },
  @{ Vid = 0x2357; Pid = 0x0138; Name = 'RTL8812BU (TP-Link Archer T3U Plus id)' }
)
$scan = @()
if ('PlayRxUsbProbe' -as [type]) { try { $scan = [PlayRxUsbProbe]::Scan() } catch { Say "(the USB speed check failed: $_)" } }
$any = $false
foreach ($id in $ids) {
  $pattern = ('USB\VID_{0:X4}&PID_{1:X4}*' -f $id.Vid, $id.Pid)
  $pnp = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -like $pattern -and $_.PNPDeviceID -notlike '*&MI_*' })
  foreach ($d in $pnp) {
    $any = $true
    Say ''
    Say ("{0}  {1}" -f $id.Name, $d.PNPDeviceID)
    Say ("  name      {0}" -f $d.Name)
    Say ("  driver    {0}{1}" -f $d.Service, $(if ($d.Service -ne 'WinUSB') { '   <- Play RX needs WinUSB here (the installer sets it up; or Zadig)' } else { '' }))
    Say ("  status    {0}{1}" -f $d.Status, $(if ($d.ConfigManagerErrorCode) { " (device error code $($d.ConfigManagerErrorCode))" } else { '' }))
  }
  $ports = @($scan | Where-Object { $_.Vid -eq $id.Vid -and $_.Pid -eq $id.Pid -and -not $_.IsHub })
  foreach ($p in $ports) {
    $op = Get-OpRank $p; $dev = Get-DeviceMaxRank $p; $port = Get-PortMaxRank $p
    Say ("  USB link  {0} (hub port {1})" -f $speedName[$op], $p.Port)
    Say ("  adapter   up to {0}; the port: {1}" -f $speedName[$dev], $(if ($port -ne $null) { 'up to ' + $speedName[$port] } else { 'unknown' }))
    if ($op -lt 2) { Say '  NOTE      a USB 1 link: a bad cable or extension, an old hub, or a driver problem' }
    elseif ($op -lt 3 -and $port -ne $null -and $port -ge 3) {
      Say '  NOTE      on USB 2 in a USB 3 port: fine at 20 MS/s; 40 MS/s needs USB 3 (Play RX switches the adapter to it,'
      Say '            Settings > USB 3 recovery; a USB 2 cable, hub or extension in between keeps it on USB 2)'
    }
  }
}
if (-not $any) { Say 'none plugged in' }

# ------------------------------------------------------------------------------------------------- crashes
Section "Play RX in Windows' event log (crashes and hangs, newest first)"
$events = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1002 } -MaxEvents 500 -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match 'PlayRX' } | Select-Object -First 10)
if ($events.Count -eq 0) { Say 'none' }
foreach ($e in $events) {
  $kind = if ($e.Id -eq 1002) { 'hang' } else { 'crash' }
  $lines = @($e.Message -split "`r?`n" | Where-Object { $_ -match 'Faulting module name|Exception code|Fault offset|Faulting application path|^The program' } | ForEach-Object { $_.Trim() })
  Say ("{0}  {1}: {2}" -f $e.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'), $kind, ($lines -join '; '))
}

# ------------------------------------------------------------------------------------------------- load
Section 'CPU over 5 s (load %, speed % of base, MHz)'
for ($i = 0; $i -lt 5; $i++) {
  $c = Get-Counter '\Processor Information(_Total)\% Processor Time', '\Processor Information(_Total)\% Processor Performance', '\Processor Information(_Total)\Processor Frequency' -SampleInterval 1 -MaxSamples 1 -ErrorAction SilentlyContinue
  if (-not $c) { Say '(performance counters not available)'; break }
  $v = @($c.CounterSamples | ForEach-Object { [math]::Round($_.CookedValue, 0) })
  Say ("load {0,3} %   speed {1,3} %   {2} MHz" -f $v[0], $v[1], $v[2])
}
$tz = @(Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction SilentlyContinue)
foreach ($t in $tz) { Say ("temperature {0}  {1:N0} C" -f $t.InstanceName, ($t.CurrentTemperature / 10 - 273.15)) }
Section 'Busiest programs over 2 s (% of one core)'
$s = Get-Counter '\Process(*)\% Processor Time' -SampleInterval 2 -MaxSamples 1 -ErrorAction SilentlyContinue
if ($s) {
  $s.CounterSamples | Where-Object { $_.InstanceName -notin @('_total', 'idle') } | Sort-Object CookedValue -Descending |
    Select-Object -First 10 | ForEach-Object { Say ("{0,-30} {1,4:N0}" -f $_.InstanceName, $_.CookedValue) }
}
Section 'Throttling (Kernel-Processor-Power 37, the last 5)'
$th = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Processor-Power'; Id = 37 } -MaxEvents 5 -ErrorAction SilentlyContinue)
if ($th.Count -eq 0) { Say 'none' }
foreach ($e in $th) { Say ("{0}  {1}" -f $e.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss'), ($e.Message -split "`n")[0].Trim()) }

# ------------------------------------------------------------------------------------------------- the files
Section 'Files'
if (Test-Path $data) {
  foreach ($f in @(Get-ChildItem $data -File -Filter '*log*.txt' -ErrorAction SilentlyContinue)) {
    $out = Join-Path $work ('logs\' + $f.Name)
    # (shared read: Play RX may be writing it)
    try {
      $fs = [IO.File]::Open($f.FullName, 'Open', 'Read', 'ReadWrite, Delete')
      $rd = New-Object IO.StreamReader($fs)
      $wr = New-Object IO.StreamWriter($out, $false, (New-Object Text.UTF8Encoding($false)))
      while ($null -ne ($line = $rd.ReadLine())) { $wr.WriteLine((Redact-Line $line)) }
      $wr.Close(); $rd.Close()
      Say ("logs\{0}  ({1:N0} kB, {2})" -f $f.Name, ($f.Length / 1KB), $f.LastWriteTime.ToString('yyyy-MM-dd HH:mm'))
    } catch { Say ("logs\{0}: could not be read ({1})" -f $f.Name, $_.Exception.Message) }
  }
  foreach ($n in @('playrx_settings.cfg', 'playrx_adapters.cfg')) {
    $f = Join-Path $data $n
    if (Test-Path $f) {
      Get-Content $f | ForEach-Object { Redact-Settings $_ } | Set-Content -Encoding ASCII (Join-Path $work ('settings\' + $n))
      Say ("settings\{0}" -f $n)
    }
  }
} else { Say "no Play RX data folder ($data): Play RX has not run on this PC as this user" }

$summary | Set-Content -Encoding UTF8 (Join-Path $work 'summary.txt')
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$zip = Join-Path (Resolve-Path $OutDir).Path "PlayRX-diagnostics-$stamp.zip"
Compress-Archive -Path (Join-Path $work '*') -DestinationPath $zip -Force
Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
Write-Host ''
Write-Host "Written: $zip" -ForegroundColor Green
Write-Host 'Have a look through it before posting it in public (passwords, keys and stream addresses are taken out).'
if (-not $env:PLAYRX_DIAG_NO_EXPLORER) { Start-Process explorer.exe -ArgumentList "/select,`"$zip`"" }
