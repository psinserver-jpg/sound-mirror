#Requires -Version 5.1
<#
.SYNOPSIS
    GitHub Actions 윈도우 러너(사운드 카드 없음)에 가상 출력 장치 2개를 준비한다.

.DESCRIPTION
    LABSN/sound-ci-helpers 태그 v1.0.5의 windows/setup_sound.ps1 방식을 따른다.
    (그 저장소의 글은 참고 자료로만 읽었고, 이 스크립트는 새로 썼다.)

    1. 오디오 서비스(AudioEndpointBuilder, Audiosrv)를 자동 시작으로 바꾸고 켠다.
    2. 버전이 고정된 주소에서 devcon.exe, vbcable.cer, VB-CABLE 드라이버 팩(Pack46)을 받고 해시를 확인한다.
    3. devcon으로 win10 드라이버를 설치한다. 장치 상태가 OK가 아니면 장치를 지우고,
       VB-Audio 인증서를 TrustedPublisher에 넣은 뒤 win7 드라이버로 다시 설치한다.
    4. 오디오 서비스를 다시 시작하고, 활성 출력 장치가 2개 이상 될 때까지 기다린다.
    5. 출력 장치 목록을 출력한다. 모자라면 종료 코드 1.

    VB-CABLE Pack46 드라이버 하나가 출력(렌더) 장치 2개를 만든다.
        Speakers (VB-Audio Virtual Cable)
        CABLE In 16 Ch (VB-Audio Virtual Cable)
    2026-11-30 LABSN CI의 windows-2022, windows-2025 로그에서 확인했다. 두 장치의 순서는 이미지마다 다르다.
    두 장치는 같은 드라이버라 클럭이 같다. 그래서 e2e는 클럭 차이 보정이 아니라 복사 경로 자체를 검증한다.

    화면 출력은 CI 로그가 깨지지 않게 ASCII 영어로만 쓴다.

.NOTES
    관리자 권한이 필요하다 (GitHub 호스트 러너는 관리자로 돈다).
    Windows PowerShell 5.1과 PowerShell 7 모두에서 돈다.
    5.1이 한국어 주석을 바르게 읽도록 이 파일은 UTF-8 BOM으로 저장한다.
#>
[CmdletBinding()]
param(
    # 이만큼 활성 출력 장치가 있어야 성공이다.
    [int]$MinOutputDevices = 2,
    # 서비스를 다시 시작한 뒤 장치가 나타나기를 기다리는 최대 시간(초).
    [int]$WaitSeconds = 60
)

$ErrorActionPreference = 'Stop'
# 5.1의 Invoke-WebRequest는 진행 표시 때문에 다운로드가 크게 느려진다.
$ProgressPreference = 'SilentlyContinue'
# .NET 기본값이 오래됐을 때를 대비해 TLS 1.2를 켠다 (5.1용, 7에서는 영향 없음).
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

# ---- 버전이 고정된 다운로드 ----
# LABSN/sound-ci-helpers 태그 v1.0.5의 커밋. raw 주소에 커밋 SHA를 넣어 내용이 바뀌지 않게 한다.
$LabsnCommit = '8d23f568d34e481a2ce2bc94445795476d29b53a'
$LabsnRaw = "https://raw.githubusercontent.com/LABSN/sound-ci-helpers/$LabsnCommit/windows"

# GitBlobSha1: 'gh api repos/LABSN/sound-ci-helpers/contents/windows?ref=<커밋>'이 알려 주는 sha (git blob SHA-1).
#   저장소 파일은 릴리스 자산이 아니어서 GitHub API가 SHA256(digest)을 주지 않는다. 그래서 git의 해시로 확인한다.
# Sha256: 받은 파일의 SHA256과 비교한다. 비어 있으면 값을 로그에 남기기만 한다.
#   VB-CABLE 팩은 VB-Audio 사이트에서 받는다. GitHub 릴리스가 아니고 VB-Audio는 해시를 공개하지 않는다.
#   버전은 파일 이름(Pack46)으로 고정한다. 아래 SHA256은 이 파일을 쓰는 공개 저장소 10곳 이상이
#   똑같이 고정해 둔 값이다 (2026-12-16 GitHub 코드 검색으로 확인. 예: SeiyaFunaokaJP/BlueCaster,
#   open-string/Separatit, Cosmos-0118/Sordino). VB-Audio가 같은 이름으로 파일을 바꾸면 여기서 실패하므로,
#   그때는 로그에 찍힌 새 값을 확인한 뒤 고친다. 드라이버 서명은 설치할 때 윈도우가 따로 검사한다.
$Downloads = @(
    @{
        Name        = 'devcon.exe'
        Url         = "$LabsnRaw/devcon.exe"
        GitBlobSha1 = 'ae9a38963a779c1b0f79b3d51d309a6ed42a2e42'
        Sha256      = ''
    },
    @{
        Name        = 'vbcable.cer'
        Url         = "$LabsnRaw/vbcable.cer"
        GitBlobSha1 = 'ca48f14686363968efba3d8c5cee080b3711e33c'
        Sha256      = ''
    },
    @{
        Name        = 'VBCABLE_Driver_Pack46.zip'
        Url         = 'https://download.vb-audio.com/Download_CABLE/VBCABLE_Driver_Pack46.zip'
        GitBlobSha1 = ''
        Sha256      = 'bc44e8974191a5a2427d6c979e2dab08dbb09925f3f435dfa2f0ba3e45b6eb90'
    }
)

# devcon이 만들 VB-CABLE 장치의 하드웨어 ID (드라이버 inf에 적힌 값).
$VbHardwareId = 'VBAudioVACWDM'
# Audiosrv가 AudioEndpointBuilder에 의존하므로 이 순서로 다룬다.
$AudioServices = @('AudioEndpointBuilder', 'Audiosrv')

function Write-Section {
    param([string]$Title)
    Write-Host ''
    Write-Host "=== $Title ==="
}

function Assert-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Run this script as Administrator (it installs a driver).'
    }
}

function Show-AudioServices {
    foreach ($name in $AudioServices) {
        $svc = Get-Service -Name $name
        Write-Host ('{0}: {1} (start type {2})' -f $name, $svc.Status, $svc.StartType)
    }
}

function Start-AudioServices {
    foreach ($name in $AudioServices) {
        $svc = Get-Service -Name $name
        if ("$($svc.StartType)" -ne 'Automatic') {
            try {
                Set-Service -Name $name -StartupType Automatic
            } catch {
                Write-Warning ('Could not set {0} to Automatic: {1}' -f $name, $_.Exception.Message)
            }
        }
        if ("$($svc.Status)" -ne 'Running') {
            Start-Service -Name $name
        }
    }
    Show-AudioServices
}

function Restart-AudioServices {
    # 새 장치가 바로 목록에 나오도록 다시 시작한다 (LABSN 방식).
    # AudioEndpointBuilder를 멈추면 거기에 의존하는 Audiosrv도 같이 멈춘다.
    foreach ($name in $AudioServices) {
        try {
            Restart-Service -Name $name -Force
        } catch {
            Write-Warning ('Could not restart {0}: {1}' -f $name, $_.Exception.Message)
        }
    }
    # 의존 관계 때문에 멈춘 채 남은 서비스가 있으면 다시 켠다.
    foreach ($name in $AudioServices) {
        Start-Service -Name $name
    }
    Show-AudioServices
}

function Invoke-Native {
    param([string]$FilePath, [string[]]$ArgumentList)
    # 5.1에서는 네이티브 프로그램의 stderr 줄이 오류 레코드가 되어 'Stop' 설정 때문에 스크립트가 멈출 수 있다.
    # 그래서 이 호출 동안만 'Continue'로 두고, 출력은 모두 화면에 옮긴다. 종료 코드를 돌려준다.
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $FilePath @ArgumentList 2>&1 | ForEach-Object { Write-Host "  $_" }
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $saved
    }
    Write-Host ('  ({0} exit code {1})' -f [System.IO.Path]::GetFileName($FilePath), $code)
    return $code
}

function Save-PinnedFile {
    param([string]$Url, [string]$OutFile)
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        try {
            Write-Host "Downloading $Url"
            Invoke-WebRequest -Uri $Url -OutFile $OutFile -UseBasicParsing -TimeoutSec 180
            return
        } catch {
            if ($attempt -ge 3) { throw }
            Write-Warning ('Download failed (attempt {0}): {1}' -f $attempt, $_.Exception.Message)
            Start-Sleep -Seconds (5 * $attempt)
        }
    }
}

function Get-GitBlobSha1 {
    param([string]$Path)
    # git이 저장소 파일에 붙이는 해시: SHA-1("blob <바이트 수>" + NUL + 내용).
    $content = [System.IO.File]::ReadAllBytes($Path)
    $header = [System.Text.Encoding]::ASCII.GetBytes("blob $($content.Length)`0")
    $sha1 = [System.Security.Cryptography.SHA1]::Create()
    try {
        [void]$sha1.TransformBlock($header, 0, $header.Length, $null, 0)
        [void]$sha1.TransformFinalBlock($content, 0, $content.Length)
        return ([System.BitConverter]::ToString($sha1.Hash) -replace '-', '').ToLowerInvariant()
    } finally {
        $sha1.Dispose()
    }
}

function Confirm-PinnedFile {
    param([hashtable]$Item, [string]$Path)
    $size = (Get-Item -LiteralPath $Path).Length
    $sha256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    Write-Host ('{0}: {1} bytes, sha256 {2}' -f $Item.Name, $size, $sha256)
    $checked = $false
    if ($Item.GitBlobSha1) {
        $blob = Get-GitBlobSha1 -Path $Path
        if ($blob -ne $Item.GitBlobSha1) {
            throw ('{0}: git blob sha1 mismatch: expected {1}, got {2}' -f $Item.Name, $Item.GitBlobSha1, $blob)
        }
        Write-Host ('{0}: git blob sha1 matches the pinned commit' -f $Item.Name)
        $checked = $true
    }
    if ($Item.Sha256) {
        if ($sha256 -ne $Item.Sha256.ToLowerInvariant()) {
            throw ('{0}: sha256 mismatch: expected {1}, got {2}' -f $Item.Name, $Item.Sha256, $sha256)
        }
        Write-Host ('{0}: sha256 matches the pinned value' -f $Item.Name)
        $checked = $true
    }
    if (-not $checked) {
        Write-Host ('{0}: no published hash to compare with; sha256 recorded above' -f $Item.Name)
    }
}

function New-WorkDirectory {
    $base = $env:RUNNER_TEMP
    if (-not $base) { $base = [System.IO.Path]::GetTempPath() }
    $dir = Join-Path $base 'sm-virtual-audio'
    if (Test-Path -LiteralPath $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
    [void](New-Item -ItemType Directory -Path $dir)
    return $dir
}

function Find-PackFile {
    param([string]$Dir, [string]$Name)
    $found = @(Get-ChildItem -LiteralPath $Dir -Recurse -File -Filter $Name -ErrorAction SilentlyContinue)
    if ($found.Count -eq 0) { return $null }
    return $found[0].FullName
}

function Show-DriverSignatures {
    param([string]$Dir)
    # 참고용 정보다. 실제 서명 검사는 드라이버를 설치할 때 윈도우가 한다.
    foreach ($cat in @(Get-ChildItem -LiteralPath $Dir -Recurse -File -Filter '*.cat' -ErrorAction SilentlyContinue)) {
        try {
            $sig = Get-AuthenticodeSignature -FilePath $cat.FullName
            $signer = '(none)'
            if ($sig.SignerCertificate) { $signer = $sig.SignerCertificate.Subject }
            Write-Host ('{0}: {1}, signer {2}' -f $cat.Name, $sig.Status, $signer)
        } catch {
            Write-Host ('{0}: signature check failed: {1}' -f $cat.Name, $_.Exception.Message)
        }
    }
}

function Get-VbCableDevices {
    # 맞는 장치가 없으면 Get-PnpDevice가 오류를 쓰므로 조용히 넘긴다.
    Get-PnpDevice -Class MEDIA -ErrorAction SilentlyContinue |
        Where-Object { $_.HardwareID -contains $VbHardwareId }
}

function Test-VbCableReady {
    $devices = @(Get-VbCableDevices)
    if ($devices.Count -eq 0) {
        Write-Host 'No VB-CABLE device node.'
        return $false
    }
    $devices | Format-Table -AutoSize Status, FriendlyName, InstanceId | Out-String -Width 200 | Write-Host
    $notOk = @($devices | Where-Object { $_.Status -ne 'OK' })
    return ($notOk.Count -eq 0)
}

function Install-VbCableDriver {
    param([string]$Devcon, [string]$Inf)
    if (-not $Inf) {
        Write-Host 'This driver inf is not in the pack.'
        return $false
    }
    Write-Host "Installing $Inf"
    [void](Invoke-Native -FilePath $Devcon -ArgumentList @('install', $Inf, $VbHardwareId))
    return (Test-VbCableReady)
}

function Get-OutputDevices {
    # MMDevice가 출력(렌더) 장치를 기록하는 곳. WASAPI의 장치 열거도 이 정보를 쓴다.
    # DeviceState의 아래 4비트: 1 활성, 2 꺼짐, 4 없음, 8 뽑힘.
    $root = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render'
    if (-not (Test-Path -LiteralPath $root)) { return }
    foreach ($key in @(Get-ChildItem -LiteralPath $root -ErrorAction SilentlyContinue)) {
        $values = Get-ItemProperty -LiteralPath $key.PSPath -ErrorAction SilentlyContinue
        if ($null -eq $values -or $null -eq $values.DeviceState) { continue }
        $bits = [int64]$values.DeviceState -band 0xF
        $state = switch ($bits) {
            1 { 'Active' }
            2 { 'Disabled' }
            4 { 'NotPresent' }
            8 { 'Unplugged' }
            default { "State$bits" }
        }
        # 이름 = PKEY_Device_DeviceDesc(예: Speakers) + PKEY_DeviceInterface_FriendlyName(예: VB-Audio Virtual Cable)
        $name = ''
        $props = Get-ItemProperty -LiteralPath "$($key.PSPath)\Properties" -ErrorAction SilentlyContinue
        if ($null -ne $props) {
            $desc = $props.'{a45c254e-df1c-4efd-8020-67d146a850e0},2'
            $iface = $props.'{b3f8fa53-0004-438e-9003-51a46e139bfc},6'
            if ($desc -and $iface) { $name = "$desc ($iface)" }
            elseif ($desc) { $name = "$desc" }
            elseif ($iface) { $name = "$iface" }
        }
        if (-not $name) { $name = '(unknown name)' }
        [pscustomobject]@{
            State = $state
            Name  = $name
            Id    = '{0.0.0.00000000}.' + $key.PSChildName
        }
    }
}

function Get-ActiveOutputCount {
    return @(Get-OutputDevices | Where-Object { $_.State -eq 'Active' }).Count
}

function Wait-ActiveOutputDevices {
    param([int]$Count, [int]$Seconds)
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ($true) {
        $active = Get-ActiveOutputCount
        if ($active -ge $Count -or (Get-Date) -ge $deadline) { return $active }
        Start-Sleep -Seconds 1
    }
}

function Show-OutputDevices {
    $devices = @(Get-OutputDevices | Sort-Object State, Name)
    Write-Host ('Output (render) endpoints in the registry: {0}' -f $devices.Count)
    if ($devices.Count -gt 0) {
        $devices | Format-Table -AutoSize State, Name, Id | Out-String -Width 250 | Write-Host
    }
    # 참고용: 플러그 앤 플레이가 보는 오디오 엔드포인트 (출력과 입력 모두).
    $pnp = @(Get-PnpDevice -Class AudioEndpoint -ErrorAction SilentlyContinue)
    Write-Host ('Audio endpoints known to Plug and Play: {0}' -f $pnp.Count)
    if ($pnp.Count -gt 0) {
        $pnp | Format-Table -AutoSize Status, FriendlyName, InstanceId | Out-String -Width 250 | Write-Host
    }
    Write-Host 'smtest uses WASAPI order for device numbers; see "smtest list".'
}

# ---- 본문 ----
Assert-Administrator

Write-Section 'System'
Write-Host ('OS: {0}' -f [System.Environment]::OSVersion.VersionString)
Write-Host ('PowerShell: {0}' -f $PSVersionTable.PSVersion)

Write-Section 'Start audio services'
Start-AudioServices

$before = Get-ActiveOutputCount
Write-Host ('Active output devices before setup: {0}' -f $before)

if ($before -ge $MinOutputDevices) {
    Write-Host 'Enough output devices already exist; driver install skipped.'
} elseif (Test-VbCableReady) {
    # 이미 설치돼 있으면 다시 설치하지 않는다. devcon install은 부를 때마다 장치 노드를 하나 더 만든다.
    Write-Host 'VB-CABLE is already installed; restarting audio services only.'
    Restart-AudioServices
} else {
    Write-Section 'Download pinned files'
    $work = New-WorkDirectory
    $files = @{}
    foreach ($item in $Downloads) {
        $path = Join-Path $work $item.Name
        Save-PinnedFile -Url $item.Url -OutFile $path
        Confirm-PinnedFile -Item $item -Path $path
        $files[$item.Name] = $path
    }

    Write-Section 'Extract VB-CABLE driver pack'
    $packDir = Join-Path $work 'vbcable'
    Expand-Archive -LiteralPath $files['VBCABLE_Driver_Pack46.zip'] -DestinationPath $packDir -Force
    $win10Inf = Find-PackFile -Dir $packDir -Name 'vbMmeCable64_win10.inf'
    $win7Inf = Find-PackFile -Dir $packDir -Name 'vbMmeCable64_win7.inf'
    Write-Host "win10 inf: $win10Inf"
    Write-Host "win7 inf: $win7Inf"
    if (-not $win10Inf -and -not $win7Inf) {
        throw 'No x64 VB-CABLE inf found in the driver pack.'
    }
    Show-DriverSignatures -Dir $packDir

    Write-Section 'Install VB-CABLE'
    $devcon = $files['devcon.exe']
    # win10 드라이버는 attestation 서명이라 Windows Server가 거부할 수 있다.
    # 그러면 LABSN처럼 장치를 지우고, 인증서를 믿을 수 있는 게시자로 넣은 뒤 win7 드라이버로 설치한다.
    if (-not (Install-VbCableDriver -Devcon $devcon -Inf $win10Inf)) {
        Write-Host 'win10 driver is not OK; falling back to the win7 driver.'
        [void](Invoke-Native -FilePath $devcon -ArgumentList @('remove', $VbHardwareId))
        [void](Invoke-Native -FilePath 'certutil.exe' -ArgumentList @('-addstore', 'TrustedPublisher', $files['vbcable.cer']))
        if (-not (Install-VbCableDriver -Devcon $devcon -Inf $win7Inf)) {
            Write-Warning 'VB-CABLE device does not report OK status.'
        }
    }

    Write-Section 'Restart audio services'
    Restart-AudioServices
}

Write-Section 'Output devices'
$active = Wait-ActiveOutputDevices -Count $MinOutputDevices -Seconds $WaitSeconds
Show-OutputDevices
if ($active -lt $MinOutputDevices) {
    Write-Host ('::error::Only {0} active output device(s); {1} needed.' -f $active, $MinOutputDevices)
    exit 1
}
Write-Host ('OK: {0} active output devices.' -f $active)
exit 0
