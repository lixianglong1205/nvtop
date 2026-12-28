param(
    [double]$Interval = 1.0,
    [int]$Count = 0
)

$ErrorActionPreference = 'Stop'

function Test-IsAdmin {
    try {
        $id = [Security.Principal.WindowsIdentity]::GetCurrent()
        $p = New-Object Security.Principal.WindowsPrincipal($id)
        return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    } catch {
        return $false
    }
}

$script:Backend = $null
$script:SourceDesc = ''
$script:Lenovo = $null
$script:LhmNamespace = $null

function Find-LhmCpuSensor([string]$Namespace) {
    $all = Get-CimInstance -Namespace $Namespace -ClassName Sensor -Filter "SensorType='Temperature'" -ErrorAction Stop
    $best = $null
    $bestScore = -9999
    foreach ($s in $all) {
        if ($null -eq $s.Value) { continue }
        $lname = ([string]$s.Name).ToLowerInvariant()
        if ($lname -match 'gpu|nvme|ssd|drive|ambient|motherboard|vrm|pch|battery') { continue }
        $score = 0
        if ($lname -match 'package') { $score += 100 }
        if ($lname -match 'tctl') { $score += 95 }
        if ($lname -match 'tdie') { $score += 90 }
        if ($lname -match 'cpu') { $score += 60 }
        if ($lname -match 'core average') { $score += 40 }
        if ($lname -match 'core') { $score += 10 }
        if ($score -gt $bestScore) {
            $bestScore = $score
            $best = $s
        }
    }
    if ($bestScore -le 0) { return $null }
    return $best
}

function Initialize-TemperatureSource {
    # 1) Lenovo Legion/IdeaCentre firmware WMI interface (read-only query method).
    try {
        $o = Get-WmiObject -Namespace root\WMI -Class LENOVO_GAMEZONE_DATA -ErrorAction Stop | Select-Object -First 1
        if (-not $o) { throw 'class has no instance' }
        $r = $o.GetCPUTemp()
        if ($null -ne $r -and $null -ne $r.Data) {
            $v = [double]$r.Data
            if ($v -gt 0 -and $v -lt 150) {
                $script:Lenovo = $o
                $script:Backend = 'lenovo'
                $script:SourceDesc = 'Lenovo GameZone WMI (LENOVO_GAMEZONE_DATA.GetCPUTemp)'
                return $true
            }
            Write-Host ("[init] Lenovo GameZone returned unexpected value: " + $r.Data)
        } else {
            Write-Host '[init] Lenovo GameZone GetCPUTemp returned no data'
        }
    } catch {
        Write-Host ("[init] Lenovo GameZone WMI unavailable: " + $_.Exception.Message)
    }

    # 2) LibreHardwareMonitor / OpenHardwareMonitor WMI provider.
    foreach ($ns in @('root/LibreHardwareMonitor', 'root/OpenHardwareMonitor')) {
        try {
            $sensor = Find-LhmCpuSensor $ns
            if ($sensor) {
                $script:Backend = 'lhm'
                $script:LhmNamespace = $ns
                $script:SourceDesc = "$ns Sensor '$($sensor.Name)'"
                return $true
            }
            Write-Host ("[init] $ns has no usable CPU temperature sensor")
        } catch {
            Write-Host ("[init] $ns unavailable: " + $_.Exception.Message)
        }
    }

    # 3) ACPI thermal zone (tenths of Kelvin).
    try {
        $tz = @(Get-CimInstance -Namespace root\WMI -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction Stop)
        if ($tz.Count -gt 0) {
            $script:Backend = 'acpi'
            $script:SourceDesc = 'ACPI MSAcpi_ThermalZoneTemperature'
            return $true
        }
        Write-Host '[init] MSAcpi_ThermalZoneTemperature: no instances'
    } catch {
        Write-Host ("[init] MSAcpi_ThermalZoneTemperature unavailable: " + $_.Exception.Message)
    }

    # 4) Windows performance counter "Thermal Zone Information" (Kelvin).
    try {
        $pc = Get-Counter '\Thermal Zone Information(*)\High Precision Temperature' -ErrorAction Stop
        if ($pc.CounterSamples -and $pc.CounterSamples.Count -gt 0) {
            $script:Backend = 'perf'
            $script:SourceDesc = 'Perf counter Thermal Zone Information(*)\High Precision Temperature'
            return $true
        }
        Write-Host '[init] Thermal Zone Information counter: no instances'
    } catch {
        Write-Host ("[init] Thermal Zone Information counter unavailable: " + $_.Exception.Message)
    }

    return $false
}

function Read-CpuTemperature {
    switch ($script:Backend) {
        'lenovo' {
            $r = $script:Lenovo.GetCPUTemp()
            if ($null -eq $r -or $null -eq $r.Data) { throw 'GetCPUTemp returned no data' }
            return [double]$r.Data
        }
        'lhm' {
            $sensor = Find-LhmCpuSensor $script:LhmNamespace
            if (-not $sensor) { throw 'no CPU temperature sensor found' }
            return [double]$sensor.Value
        }
        'acpi' {
            $tz = @(Get-CimInstance -Namespace root\WMI -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction Stop)
            if ($tz.Count -eq 0) { throw 'no thermal zone instance' }
            return (([double]$tz[0].CurrentTemperature) / 10.0) - 273.15
        }
        'perf' {
            $pc = Get-Counter '\Thermal Zone Information(*)\High Precision Temperature' -ErrorAction Stop
            $sample = $pc.CounterSamples | Select-Object -First 1
            if (-not $sample) { throw 'no thermal zone counter sample' }
            return ([double]$sample.CookedValue) - 273.15
        }
        default {
            throw 'no temperature backend initialized'
        }
    }
}

$isAdmin = Test-IsAdmin
Write-Host ("CPU temperature reader | " + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
Write-Host ("Running as administrator: " + $isAdmin)

if (-not (Initialize-TemperatureSource)) {
    Write-Host ''
    Write-Host 'No usable CPU temperature source found.'
    if (-not $isAdmin) {
        Write-Host 'Hint: Lenovo GameZone WMI requires administrator rights. Right-click Command Prompt -> Run as administrator, then run this script again.'
    } else {
        Write-Host 'Hint: Install and run LibreHardwareMonitor (as administrator) to expose root\LibreHardwareMonitor, or check whether this machine exposes any thermal sensor.'
    }
    exit 2
}

if ($Interval -lt 0.2) { $Interval = 0.2 }

$unit = [string][char]0x2103
Write-Host ("Source: " + $script:SourceDesc)
Write-Host ("Sampling every {0} s, count={1} (0 = until Ctrl+C)." -f $Interval, $Count)
Write-Host ''

$i = 0
while ($true) {
    $ts = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'
    try {
        $t = Read-CpuTemperature
        Write-Host ("[{0}] CPU {1:F1} {2}" -f $ts, $t, $unit)
    } catch {
        Write-Host ("[{0}] read failed: {1}" -f $ts, $_.Exception.Message) -ForegroundColor Yellow
    }
    $i++
    if ($Count -gt 0 -and $i -ge $Count) { break }
    Start-Sleep -Milliseconds ([int]($Interval * 1000))
}
