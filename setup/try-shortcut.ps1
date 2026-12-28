# Part of try-setup.ps1: opens a program with xnode.exe through a real VPN, whose server runs on this PC.
$ErrorActionPreference = 'Stop'
if (-not $env:CI) { throw 'This is meant for a throwaway machine.' }
$app = "$env:ProgramFiles\OpenXNode"
$xnode = "$app\bin\xnode.exe"
$ovpn = "$env:ProgramFiles\OpenVPN\bin\openvpn.exe"
$dir = New-Item -ItemType Directory -Force "$env:SystemDrive\xnode-test" | ForEach-Object FullName
icacls $dir /grant "$([Security.Principal.WindowsIdentity]::GetCurrent().User.Value | ForEach-Object { "*$_" }):(OI)(CI)F" | Out-Null # the program writes here without administrator rights
if ($LASTEXITCODE) { throw 'icacls failed' }
$openssl = Get-ChildItem "$env:ProgramFiles\Git\*\bin\openssl.exe" | Select-Object -First 1 -ExpandProperty FullName
function Note($text) { $text; if ($env:GITHUB_STEP_SUMMARY) { "- $text" >> $env:GITHUB_STEP_SUMMARY } }
function Assert($what, $ok) { if (-not $ok) { Show-All; throw "FAILED: $what" }; Note "ok: $what"; $script:passed += "$what. " }
$passed = ''
function Show-All {
    foreach ($f in 'server.log') { if (Test-Path "$dir\$f") { "--- $f"; Get-Content "$dir\$f" -Tail 12 } }
    "--- status: $(& $xnode /status | Out-String)"
    $open = Get-CimInstance Win32_Process | Where-Object Name -in 'OpenXNode.exe', 'xnode.exe', 'openvpn.exe', 'guest.exe', 'WerFault.exe', 'conhost.exe' | ForEach-Object { "$($_.Name) in session $($_.SessionId)" }
    $task = schtasks /query /tn 'OpenXNode shortcuts' /fo list /v 2>&1 | Select-String 'Status|Last Result|Logon Mode' | Out-String
    # Shown on the run's page, also to people who can't open the log.
    "::error title=Shortcut test::$(($open -join ', ')), this session $((Get-Process -Id $PID).SessionId). $($task -replace '\s+', ' ') Notes: $((Get-Guest) -join '; '). Stages: $((Get-ChildItem stage-*.txt | Sort-Object Name | ForEach-Object { $_.Name -replace '^stage-0*|\.txt$', '' }) -join ', '). Counter: $((Get-Settled) / 1KB) KB. Program: $(Get-Process guest -ErrorAction Ignore | ForEach-Object { "$($_.Threads.Count) threads, $($_.Threads[0].ThreadState) $($_.Threads[0].WaitReason), $($_.MainWindowTitle)" })"
}
function Wait-For($seconds, $test) { for ($i = 0; $i -lt $seconds * 5; $i++) { if (& $test) { return $true }; Start-Sleep -Milliseconds 200 }; $false }

# A server with a made-up key. It takes traffic in and drops it, so what counts is how much arrives.
Push-Location $dir
foreach ($n in 'server', 'client') {
    & $openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 2 -subj "/CN=$n" -keyout "$n.key" -out "$n.crt" 2>$null
    if ($LASTEXITCODE) { throw 'openssl failed' }
}
$print = @{}
foreach ($n in 'server', 'client') { $print[$n] = ((& $openssl x509 -in "$n.crt" -noout -fingerprint -sha256) -split '=')[1] }
Set-Content server.conf ("port 51999", "proto udp4", "local 127.0.0.1", "dev null", "mode server", "tls-server", "duplicate-cn", "ifconfig-noexec", "topology subnet",
    "ifconfig 10.77.0.1 255.255.255.0", 'push "topology subnet"', 'push "route-gateway 10.77.0.1"', 'push "ifconfig 10.77.0.2 255.255.255.0"', 'push "redirect-gateway def1"',
    "dh none", "cert server.crt", "key server.key", "peer-fingerprint `"$($print.client)`"", "keepalive 2 8", "status server.status 1", "verb 3")
Set-Content test.ovpn ("client", "dev tun", "proto udp4", "remote 127.0.0.1 51999", "nobind", "peer-fingerprint `"$($print.server)`"",
    "<cert>", (Get-Content client.crt -Raw).Trim(), "</cert>", "<key>", (Get-Content client.key -Raw).Trim(), "</key>")
$server = Start-Process $ovpn '--config server.conf --log server.log' -WindowStyle Hidden -PassThru

# The program: notes how much it may do, sends 400 KB, and stays open until it is told to close.
Set-Content guest.c @'
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
static void stage(const char *what) { char name[60]; snprintf(name, sizeof name, "stage-%020llu-%s.txt", GetTickCount64(), what); FILE *f = fopen(name, "w"); if (f) fclose(f); }
int main(int n, char **a) {
    stage("started");
    BYTE room[100]; DWORD got; HANDLE t; WSADATA w; char data[1000] = { 0 };
    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t);
    GetTokenInformation(t, TokenIntegrityLevel, room, sizeof room, &got);
    DWORD level = *GetSidSubAuthority(((TOKEN_MANDATORY_LABEL *)room)->Label.Sid, 0);
    WSAStartup(MAKEWORD(2, 2), &w);
    stage("network");
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9999) };
    inet_pton(AF_INET, "203.0.113.5", &to.sin_addr);
    for (int i = 0; i < 400; i++) { sendto(s, data, sizeof data, 0, (struct sockaddr *)&to, sizeof to); if (i % 10 == 9) Sleep(5); }
    stage("sent");
    char name[60]; // a new file each time: one from an earlier run may belong to an administrator
    snprintf(name, sizeof name, "notes-%020llu.txt", GetTickCount64());
    FILE *f = fopen(name, "w");
    if (!f) return 80;
    fprintf(f, "%s level %lu args %d %s\n", strrchr(a[0], '\\') + 1, level, n, n > 1 ? a[1] : "");
    fclose(f);
    for (int i = 0; i < 600 && GetFileAttributesA("close") == INVALID_FILE_ATTRIBUTES && !strstr(a[0], "other"); i++) Sleep(100);
}
'@
& "$PSScriptRoot\..\.tools\llvm\bin\clang.exe" -w -D_CRT_SECURE_NO_WARNINGS guest.c -lws2_32 -ladvapi32 -fuse-ld=lld '-Wl,/SUBSYSTEM:WINDOWS,/ENTRY:mainCRTStartup' -o guest.exe # without a terminal, like most apps
Copy-Item guest.exe other.exe
# Starts a program with the rights that people normally have: what Windows itself does for an administrator who hasn't approved anything.
Set-Content lower.c @'
#include <windows.h>
#include <sddl.h>
int wmain(int n, wchar_t **a) {
    HANDLE me, low; PSID medium; STARTUPINFOW si = { .cb = sizeof si }; PROCESS_INFORMATION pi; DWORD code = 99;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &me) || !CreateRestrictedToken(me, LUA_TOKEN, 0, NULL, 0, NULL, 0, NULL, &low)) return 91;
    ConvertStringSidToSidW(L"S-1-16-8192", &medium);
    TOKEN_MANDATORY_LABEL label = { { medium, SE_GROUP_INTEGRITY } };
    if (!SetTokenInformation(low, TokenIntegrityLevel, &label, sizeof label + GetLengthSid(medium))) return 92;
    if (!CreateProcessAsUserW(low, NULL, a[1], NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 93;
    WaitForSingleObject(pi.hProcess, 90000);
    GetExitCodeProcess(pi.hProcess, &code);
    return code;
}
'@
& "$PSScriptRoot\..\.tools\llvm\bin\clang.exe" -w -municode lower.c -ladvapi32 -fuse-ld=lld -o lower.exe
if ($LASTEXITCODE) { throw 'lower.c could not be compiled' }
function Get-Arrived { $l = Select-String -Path server.status -Pattern '^client,' -ErrorAction Ignore | Select-Object -First 1; if ($l) { [int64]$l.Line.Split(',')[2] } else { 0 } }
# The server counts once a second, so this waits until the number stands still.
function Get-Settled { $was = -1; for ($i = 0; $i -lt 20; $i++) { Start-Sleep -Milliseconds 1300; $now = Get-Arrived; if ($now -eq $was) { break }; $was = $now }; $now }
# What leaves over the normal connection to the test's address: Windows' own packet counter, on the main adapter only.
function Get-Leaked {
    pktmon stop 2>&1 | Out-Null
    pktmon etl2txt watch.etl --out watch.txt 2>&1 | Out-Null
    $main = (Get-NetAdapter -Physical -ErrorAction Ignore | Where-Object Status -eq 'Up' | Select-Object -First 1).MacAddress
    @(Select-String -Path watch.txt -Pattern '> 203\.0\.113\.5' -Context 2, 0 -ErrorAction Ignore | Where-Object { "$($_.Context.PreContext) $($_.Line)" -match $main }).Count
}
function Watch-Leaks { pktmon filter remove 2>&1 | Out-Null; pktmon filter add -i 203.0.113.5 2>&1 | Out-Null; pktmon start --capture --pkt-size 64 --file-name watch.etl 2>&1 | Out-Null }
function Get-Guest { @(Get-ChildItem notes-*.txt | Sort-Object Name | ForEach-Object { Get-Content $_ -ErrorAction Ignore }) }

try {
    Assert 'the test VPN server is ready' (Wait-For 20 { Select-String -Path server.log -Pattern 'Initialization Sequence Completed' -Quiet -ErrorAction Ignore })

    # The first time, with permission: the app opens, sets the VPN up and makes its task.
    Watch-Leaks
    $p = Start-Process $xnode "`"$dir\guest.exe`" /s /profile `"$dir\test.ovpn`" -- `"first time`"" -PassThru; $null = $p.Handle
    Assert 'xnode opens the program the first time' ($p.WaitForExit(90000) -and $p.ExitCode -eq 0)
    Assert 'the program got its arguments' (Wait-For 10 { @(Get-Guest)[-1] -like '*args 2 first time' })
    $a = Get-Settled
    $leaked = Get-Leaked
    Assert "none of its 400 packets left over the normal connection ($leaked)" ($leaked -eq 0)
    Assert "its traffic went through the VPN ($([int]($a / 1KB)) KB)" ($a -gt 400KB)
    Assert 'xnode says that it is on' ((& $xnode /status | Out-String) -match 'Connected: guest through test')
    Watch-Leaks
    Start-Process .\other.exe -Wait
    $b = (Get-Settled) - $a
    $normal = Get-Leaked
    Assert "another program's traffic did not ($([int]($b / 1KB)) KB)" ($b -lt 40KB)
    Assert "it left over the normal connection instead ($normal packets)" ($normal -gt 300)
    Set-Content close ''
    Assert 'the VPN goes off when the program closes' (Wait-For 40 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    Assert 'OpenXNode closes by itself' (Wait-For 40 { -not (Get-Process OpenXNode -ErrorAction Ignore) })
    Assert 'the task for shortcuts is there' ((schtasks /query /tn 'OpenXNode shortcuts' 2>&1 | Out-String) -match 'OpenXNode shortcuts')
    Remove-Item close

    # From then on, as a shortcut does it: without administrator rights, and without a prompt.
    $before = @(Get-Guest).Count
    $p = Start-Process .\lower.exe "`"\`"$xnode\`" \`"$dir\guest.exe\`" /s`"" -PassThru; $null = $p.Handle
    Assert 'xnode works without administrator rights' ($p.WaitForExit(100000) -and $p.ExitCode -eq 0)
    Assert 'and opens the program, without a prompt' (Wait-For 60 { @(Get-Guest | Where-Object { $_ -like 'guest*' }).Count -gt ($before - 1) })
    $last = Get-Guest | Where-Object { $_ -like 'guest*' } | Select-Object -Last 1
    Assert "the program has none either ($last)" ($last -match 'level (\d+)' -and [int]$Matches[1] -lt 12288)
    Set-Content close ''
    Assert 'and everything closes again' (Wait-For 60 { -not (Get-Process OpenXNode -ErrorAction Ignore) -and -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    "::notice title=A program through a real VPN::$passed"
} finally {
    Stop-Process -Id $server.Id -Force -ErrorAction Ignore
    Pop-Location
}
