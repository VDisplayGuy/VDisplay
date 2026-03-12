# VDisplay Uninstall
# Run as Administrator in PowerShell

# --- Auto-detect devcon (optional, from WDK NuGet) ---
$devcon = $null
foreach ($nugetRoot in @("$env:USERPROFILE\.nuget\packages", "$env:HOMEDRIVE$env:HOMEPATH\.nuget\packages")) {
    $wdkPkg = "$nugetRoot\microsoft.windows.wdk.x64"
    if (Test-Path $wdkPkg) {
        Get-ChildItem $wdkPkg -Directory | Sort-Object Name -Descending | ForEach-Object {
            $toolsDir = "$($_.FullName)\c\tools"
            if (Test-Path $toolsDir) {
                Get-ChildItem $toolsDir -Directory | Sort-Object Name -Descending | ForEach-Object {
                    $candidate = "$($_.FullName)\x64\devcon.exe"
                    if ((-not $devcon) -and (Test-Path $candidate)) {
                        $devcon = $candidate
                    }
                }
            }
        }
    }
}

Write-Host "Removing VDisplay driver..." -ForegroundColor Cyan

# Remove device
if ($devcon) {
    & $devcon remove "Root\VDisplay"
} else {
    Get-PnpDevice | Where-Object { $_.HardwareID -like "*VDisplay*" } | ForEach-Object {
        pnputil /remove-device $_.InstanceId /subtree 2>$null
    }
}

# Remove driver package from store
$oemInf = pnputil /enum-drivers 2>$null | Select-String -Pattern "vdisplay" -Context 1 | ForEach-Object {
    $_.Context.PreContext | Select-String -Pattern "oem\d+\.inf" | ForEach-Object { $_.Matches[0].Value }
}
if ($oemInf) {
    pnputil /delete-driver $oemInf /uninstall /force 2>$null
}

# Remove cert (optional — uncomment to also remove the signing certificate)
# Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq "CN=VDisplay Driver" } | Remove-Item

Write-Host "Done." -ForegroundColor Green
