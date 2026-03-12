# VDisplay Install -- Self-signed UMDF driver (no test signing needed)
# Run as Administrator in PowerShell

$ErrorActionPreference = "Stop"
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $dir

$certName = "VDisplay Driver"
$dllPath  = "$dir\VDisplay.dll"
$infPath  = "$dir\VDisplay.inf"
$catPath  = "$dir\VDisplay.cat"

# --- Auto-detect signtool ---
$signtool = $null
foreach ($root in @("${env:ProgramFiles(x86)}", "$env:ProgramFiles")) {
    $base = "$root\Windows Kits\10\bin"
    if (Test-Path $base) {
        Get-ChildItem $base -Directory | Sort-Object Name -Descending | ForEach-Object {
            $candidate = "$($_.FullName)\x64\signtool.exe"
            if ((-not $signtool) -and (Test-Path $candidate)) {
                $signtool = $candidate
            }
        }
    }
}
if (-not $signtool) {
    throw "signtool.exe not found. Install Windows SDK."
}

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

Write-Host "[Build] signtool=$signtool" -ForegroundColor Gray
if ($devcon) { Write-Host "[Build] devcon=$devcon" -ForegroundColor Gray }
else         { Write-Host "[Build] devcon not found, will use pnputil" -ForegroundColor Gray }

# --- Step 1: Create self-signed cert (if not already in store) ---
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq "CN=$certName" } | Select-Object -First 1

if (-not $cert) {
    Write-Host "[1/6] Creating self-signed certificate..." -ForegroundColor Cyan
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject "CN=$certName" `
        -CertStoreLocation Cert:\LocalMachine\My `
        -NotAfter (Get-Date).AddYears(10)

    # Trust the cert
    $store = New-Object System.Security.Cryptography.X509Certificates.X509Store("TrustedPublisher", "LocalMachine")
    $store.Open("ReadWrite")
    $store.Add($cert)
    $store.Close()

    $store = New-Object System.Security.Cryptography.X509Certificates.X509Store("Root", "LocalMachine")
    $store.Open("ReadWrite")
    $store.Add($cert)
    $store.Close()

    Write-Host "  Certificate created and trusted: $($cert.Thumbprint)" -ForegroundColor Green
} else {
    Write-Host "[1/6] Using existing certificate: $($cert.Thumbprint)" -ForegroundColor Green
}

$thumbprint = $cert.Thumbprint

# --- Step 2: Sign the DLL ---
Write-Host "[2/6] Signing VDisplay.dll..." -ForegroundColor Cyan
& $signtool sign /fd SHA256 /sha1 $thumbprint /sm $dllPath
if ($LASTEXITCODE -ne 0) { throw "signtool failed on DLL" }

# --- Step 3: Create catalog + sign ---
Write-Host "[3/6] Creating and signing catalog..." -ForegroundColor Cyan
if (Test-Path $catPath) { Remove-Item $catPath -Force }
New-FileCatalog -Path $dir -CatalogFilePath $catPath -CatalogVersion 2.0 | Out-Null
& $signtool sign /fd SHA256 /sha1 $thumbprint /sm $catPath
if ($LASTEXITCODE -ne 0) { throw "signtool failed on catalog" }

# --- Step 4: Remove old driver if present ---
Write-Host "[4/6] Removing old driver if present..." -ForegroundColor Cyan
$oldDev = Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -like "*VDisplay*" }
if ($oldDev) {
    if ($devcon) {
        & $devcon remove "Root\VDisplay" 2>$null
    } else {
        pnputil /remove-device $oldDev.InstanceId /subtree 2>$null
    }
}
# Remove old driver package
$oemInf = pnputil /enum-drivers 2>$null | Select-String -Pattern "vdisplay" -Context 1 | ForEach-Object {
    $_.Context.PreContext | Select-String -Pattern "oem\d+\.inf" | ForEach-Object { $_.Matches[0].Value }
}
if ($oemInf) {
    pnputil /delete-driver $oemInf /force 2>$null
}

# --- Step 5: Install driver ---
Write-Host "[5/6] Installing VDisplay driver..." -ForegroundColor Cyan
if ($devcon) {
    & $devcon install $infPath "Root\VDisplay"
} else {
    Write-Host "  devcon not found, using pnputil..." -ForegroundColor Yellow
    pnputil /add-driver $infPath /install
}

# --- Step 6: Verify ---
Write-Host "[6/6] Verifying..." -ForegroundColor Cyan
Start-Sleep 2
$dev = Get-PnpDevice | Where-Object { $_.HardwareID -like "*VDisplay*" } | Select-Object -First 1
if ($dev -and $dev.Status -eq "OK") {
    Write-Host "  SUCCESS: $($dev.FriendlyName) - Status: $($dev.Status)" -ForegroundColor Green
} elseif ($dev) {
    Write-Host "  WARNING: $($dev.FriendlyName) - Status: $($dev.Status)" -ForegroundColor Yellow
} else {
    Write-Host "Device not found. Check Device Manager." -ForegroundColor Yellow
}

Write-Host "Done. To remove: .\uninstall.ps1" -ForegroundColor Cyan
