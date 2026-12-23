# KRQL 설치 프로그램을 실제로 설치하고 제거해 본다. 사용자의 시작 메뉴와 PATH를 잠시 바꾸므로
# ctest에 넣지 않고 직접 실행한다. KRQL이 설치되어 있거나 문서\KRQL이 있으면 시작하지 않는다.
# 사용법: powershell -ExecutionPolicy Bypass -File installer_test.ps1 <설치 프로그램> [결과 파일]
param([Parameter(Mandatory)][string]$Setup, [string]$Report)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$OutputEncoding = New-Object Text.UTF8Encoding $false
$app = "$env:LOCALAPPDATA\Programs\KRQL"
$docs = [Environment]::GetFolderPath('MyDocuments') + '\KRQL'
$menu = [Environment]::GetFolderPath('Programs') + '\KRQL.lnk'
$desktop = [Environment]::GetFolderPath('Desktop') + '\KRQL.lnk'
$entry = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{7C0B5C0E-3B0A-4E0B-9C61-5D1F7B8A2E43}_is1'
$script:failed = 0
$lines = New-Object Collections.Generic.List[string]

function Write-Result($text) { $lines.Add($text); Write-Host $text }
function Test-That($name, $ok) {
    if ($ok) { Write-Result "통과  $name" } else { Write-Result "실패  $name"; $script:failed++ }
}
function Get-UserPath { (Get-Item 'HKCU:\Environment').GetValue('Path', '', 'DoNotExpandEnvironmentNames') }
function Get-UserPathKind { (Get-Item 'HKCU:\Environment').GetValueKind('Path').ToString() }
function Get-PathCount { @((Get-UserPath) -split ';' | Where-Object { $_ -eq $app }).Count }
function Invoke-Setup($tasks) {
    $arguments = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
    if ($null -ne $tasks) { $arguments += " /TASKS=`"$tasks`"" }
    (Start-Process $Setup $arguments -Wait -PassThru).ExitCode
}
# 제거 프로그램은 자신을 임시 폴더에 복사해 실행하므로 끝날 때까지 따로 기다린다.
function Invoke-Uninstall {
    $code = (Start-Process "$app\unins000.exe" '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -Wait -PassThru).ExitCode
    for ($i = 0; $i -lt 50 -and $code -eq 0 -and (Test-Path $app); $i++) { Start-Sleep -Milliseconds 100 }
    $code
}
# 개발 도구가 없는 PATH에서 문장을 실행한다.
function Invoke-Krql($text) {
    $saved = $env:PATH
    $env:PATH = "$env:SystemRoot\System32;$app"
    Push-Location $docs
    try { ($text | & krql.exe) -join "`n" } finally { Pop-Location; $env:PATH = $saved }
}

if ((Test-Path $app) -or (Test-Path $entry) -or (Test-Path $docs) -or (Test-Path $menu) -or
    (Test-Path $desktop)) {
    Write-Result '중단: KRQL이 이미 설치되어 있거나 문서\KRQL이 있습니다'
    if ($Report) { $lines | Set-Content -Encoding UTF8 $Report }
    exit 2
}
$path = Get-UserPath
$kind = Get-UserPathKind
try {
    Test-That '설치' ((Invoke-Setup) -eq 0)
    Test-That '실행 파일 3개' (@('krql', 'krql-check', 'krql-wal' | Where-Object { Test-Path "$app\$_.exe" }).Count -eq 3)
    Test-That 'PATH에 한 번 추가하고 나머지는 그대로' ((Get-UserPath).StartsWith($path) -and (Get-PathCount) -eq 1)
    Test-That 'PATH의 종류 유지' ((Get-UserPathKind) -eq $kind)
    $link = (New-Object -ComObject WScript.Shell).CreateShortcut($menu)
    Test-That '시작 메뉴 바로 가기' ((Test-Path $menu) -and $link.TargetPath -eq "$app\krql.exe" -and $link.WorkingDirectory -eq $docs)
    Test-That '바탕 화면은 기본으로 만들지 않음' (-not (Test-Path $desktop))
    Test-That '작업 폴더' (Test-Path $docs)
    Test-That '제거 항목의 버전' ((Get-ItemProperty $entry).DisplayVersion -eq (Get-Item $Setup).VersionInfo.ProductVersion.Trim())

    Push-Location $docs
    & "$app\krql.exe" --create | Out-Null
    Pop-Location
    $made = Invoke-Krql "테이블 [표]를 생성 ([번호] 정수 기본키, [글] 문자열(20)); [표]에 (1, '한글')을 삽입; '하나'로 백업;"
    Test-That '실행과 백업' ($made -match '1행 삽입' -and (Test-Path "$docs\backup\하나\krql.db"))

    $info = New-Object Diagnostics.ProcessStartInfo "$app\krql.exe"
    $info.WorkingDirectory = $docs
    $info.UseShellExecute = $false
    $info.RedirectStandardInput = $true
    $running = [Diagnostics.Process]::Start($info)
    Start-Sleep -Milliseconds 300
    Test-That '실행 중이면 설치하지 않음' ((Invoke-Setup) -ne 0)
    Test-That '실행 중이면 제거하지 않음' ((Invoke-Uninstall) -ne 0 -and (Test-Path "$app\krql.exe"))
    Test-That '실행 중인 krql을 끝내지 않음' (-not $running.HasExited)
    $running.StandardInput.Close()
    $running.WaitForExit()

    $rows = "번호 | 글`n1 | 한글`n(1행)"
    Test-That '덮어 설치' ((Invoke-Setup) -eq 0 -and (Get-PathCount) -eq 1)
    Test-That '덮어 설치한 뒤 데이터' ((Invoke-Krql '[표]에서 모든 행을 조회;') -eq $rows)

    Test-That '제거' ((Invoke-Uninstall) -eq 0)
    Test-That '프로그램, 바로 가기, 제거 항목이 없음' (-not ((Test-Path $app) -or (Test-Path $menu) -or (Test-Path $entry)))
    Test-That 'PATH가 처음과 같음' ((Get-UserPath) -ceq $path -and (Get-UserPathKind) -eq $kind)
    Test-That '데이터와 백업이 남음' ((Test-Path "$docs\data\krql.db") -and (Test-Path "$docs\backup\하나\krql.wal"))

    Test-That 'PATH 없이, 바탕 화면과 함께 설치' ((Invoke-Setup 'desktop') -eq 0 -and (Test-Path $desktop) -and (Get-UserPath) -ceq $path)
    Test-That '다시 설치한 뒤 데이터' ((Invoke-Krql '[표]에서 모든 행을 조회;') -eq $rows)
    Test-That '제거하면 바탕 화면도 없음' ((Invoke-Uninstall) -eq 0 -and -not (Test-Path $desktop) -and (Get-UserPath) -ceq $path)

    # 사용자의 PATH가 다른 모양일 때. 끝나면 처음 값으로 되돌린다.
    foreach ($case in @(@('끝에 구분자', 'C:\a;'), @('한 개', 'C:\a'), @('변수', '%USERPROFILE%\bin;C:\b'))) {
        [Microsoft.Win32.Registry]::SetValue('HKEY_CURRENT_USER\Environment', 'Path', $case[1], 'ExpandString')
        $installed = (Invoke-Setup) -eq 0 -and (Get-PathCount) -eq 1
        Test-That "PATH $($case[0]): 처음과 같음" ($installed -and (Invoke-Uninstall) -eq 0 -and (Get-UserPath) -ceq $case[1])
    }
    [Microsoft.Win32.Registry]::SetValue('HKEY_CURRENT_USER\Environment', 'Path', "C:\a;$app;C:\b", 'ExpandString')
    $installed = (Invoke-Setup) -eq 0 -and (Get-PathCount) -eq 1
    Test-That 'PATH에 직접 추가한 것은 남김' ($installed -and (Invoke-Uninstall) -eq 0 -and (Get-UserPath) -ceq "C:\a;$app;C:\b")
    [Microsoft.Win32.Registry]::SetValue('HKEY_CURRENT_USER\Environment', 'Path', 'C:\a', 'ExpandString')
    $first = (Invoke-Setup) -eq 0
    [Microsoft.Win32.Registry]::SetValue('HKEY_CURRENT_USER\Environment', 'Path', "$(Get-UserPath);C:\b", 'ExpandString')
    Test-That '뒤에 다른 것이 추가돼도 우리 것만 뺌' ($first -and (Invoke-Uninstall) -eq 0 -and (Get-UserPath) -ceq 'C:\a;C:\b')
    [Microsoft.Win32.Registry]::SetValue('HKEY_CURRENT_USER\Environment', 'Path', 'C:\a', 'ExpandString')
    $both = (Invoke-Setup 'path') -eq 0 -and (Get-PathCount) -eq 1 -and (Invoke-Setup '') -eq 0
    Test-That '덮어 설치할 때 PATH를 빼면 지움' ($both -and (Get-UserPath) -ceq 'C:\a' -and (Invoke-Uninstall) -eq 0)
} catch {
    Write-Result "실패  예외: $_ (줄 $($_.InvocationInfo.ScriptLineNumber))"
    $script:failed++
} finally {
    if ($running -and -not $running.HasExited) { $running.Kill() }
    if (Test-Path "$app\unins000.exe") { Invoke-Uninstall | Out-Null }
    [Microsoft.Win32.Registry]::SetValue('HKEY_CURRENT_USER\Environment', 'Path', $path, $kind)
    # 시작할 때 없던 폴더이므로 이 시험이 만든 것이다.
    if (Test-Path $docs) { Remove-Item -Recurse -Force $docs }
}
Write-Result "실패 $($script:failed)개"
if ($Report) { $lines | Set-Content -Encoding UTF8 $Report }
exit [int]($script:failed -gt 0)
