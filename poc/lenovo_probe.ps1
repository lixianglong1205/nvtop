$ErrorActionPreference = 'Continue'

function Test-IsAdmin {
    try {
        $id = [Security.Principal.WindowsIdentity]::GetCurrent()
        $p = New-Object Security.Principal.WindowsPrincipal($id)
        return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    } catch {
        return $false
    }
}

function Show-WmiResult([string]$Label, $Result) {
    if ($null -eq $Result) {
        Write-Host ("  {0} -> null" -f $Label)
        return
    }
    $parts = @()
    foreach ($p in $Result.PSObject.Properties) {
        $parts += ($p.Name + '=' + $p.Value)
    }
    Write-Host ("  {0} -> {1}" -f $Label, ($parts -join ' '))
}

Write-Host ("Administrator: " + (Test-IsAdmin))

Write-Host ''
Write-Host '=== LENOVO_GAMEZONE_DATA instances/methods ==='
try {
    $insts = @(Get-WmiObject -Namespace root\WMI -Class LENOVO_GAMEZONE_DATA -ErrorAction Stop)
} catch {
    Write-Host ("Get-WmiObject failed: " + $_.Exception.Message)
    $insts = @()
}

Write-Host ("Instance count: " + $insts.Count)

$methods = @(
    'GetCPUTemp',
    'GetGPUTemp',
    'GetIRTemp',
    'GetThermalMode',
    'GetCpuFrequency'
)

$idx = 0
foreach ($inst in $insts) {
    $idx++
    Write-Host ''
    Write-Host ("=== instance #{0} InstanceName={1} Active={2} ===" -f $idx, $inst.InstanceName, $inst.Active)
    foreach ($m in $methods) {
        try {
            $r = $inst.$m()
            if ($null -eq $r) {
                Write-Host ("  {0,-28} -> null" -f $m)
            } else {
                Write-Host ("  {0,-28} -> ReturnValue={1} Data={2}" -f $m, $r.ReturnValue, $r.Data)
            }
        } catch {
            Write-Host ("  {0,-28} -> ERROR: {1}" -f $m, $_.Exception.Message)
        }
    }
}

Write-Host ''
Write-Host '=== LENOVO_FAN_METHOD.Fan_GetCurrentSensorTemperature (SensorID 0..7) ==='
try {
    $fan = Get-WmiObject -Namespace root\WMI -Class LENOVO_FAN_METHOD -ErrorAction Stop | Select-Object -First 1
    if ($fan) {
        foreach ($id in 0..7) {
            try {
                Show-WmiResult ("SensorID=" + $id) ($fan.Fan_GetCurrentSensorTemperature([byte]$id))
            } catch {
                Write-Host ("  SensorID=" + $id + " -> ERROR: " + $_.Exception.Message)
            }
        }
    } else {
        Write-Host '  no instance'
    }
} catch {
    Write-Host ("  unavailable: " + $_.Exception.Message)
}

Write-Host ''
Write-Host '=== LENOVO_FAN_METHOD.Fan_GetCurrentFanSpeed (FanID 0..3) ==='
try {
    $fan = Get-WmiObject -Namespace root\WMI -Class LENOVO_FAN_METHOD -ErrorAction Stop | Select-Object -First 1
    if ($fan) {
        foreach ($id in 0..3) {
            try {
                Show-WmiResult ("FanID=" + $id) ($fan.Fan_GetCurrentFanSpeed([byte]$id))
            } catch {
                Write-Host ("  FanID=" + $id + " -> ERROR: " + $_.Exception.Message)
            }
        }
    } else {
        Write-Host '  no instance'
    }
} catch {
    Write-Host ("  unavailable: " + $_.Exception.Message)
}

Write-Host ''
Write-Host '=== LENOVO_FAN_TABLE_DATA instances ==='
try {
    $tables = @(Get-WmiObject -Namespace root\WMI -Class LENOVO_FAN_TABLE_DATA -ErrorAction Stop)
    Write-Host ("count: " + $tables.Count)
    foreach ($t in $tables) {
        Write-Host ("  Active={0} Fan_Id={1} Sensor_ID={2} MinSensorTemperature={3} MaxSensorTemperature={4} SensorTemperatureStep={5} SensorTable_Len={6}" -f $t.Active, $t.Fan_Id, $t.Sensor_ID, $t.MinSensorTemperature, $t.MaxSensorTemperature, $t.SensorTemperatureStep, $t.SensorTable_Len)
    }
} catch {
    Write-Host ("  unavailable: " + $_.Exception.Message)
}
