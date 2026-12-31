# Part of try-setup.ps1: opens a program with xnode.exe through a real VPN, whose server runs on this PC. Then it puts the
# whole PC on that VPN, lets VPNs and OpenXNode itself fail, runs two VPNs side by side, sends one through another, gives
# programs a DNS server of their own, and has two VPNs take turns.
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
    foreach ($f in 'server.log', 'server2.log', 'second.log', 'pool2.log') { if (Test-Path "$dir\$f") { "--- $f"; Get-Content "$dir\$f" -Tail 12 } }
    "--- status: $(& $xnode /status | Out-String)"
    $open = Get-CimInstance Win32_Process | Where-Object Name -in 'OpenXNode.exe', 'xnode.exe', 'openvpn.exe', 'guest.exe', 'WerFault.exe', 'conhost.exe' | ForEach-Object { "$($_.Name) in session $($_.SessionId)" }
    $task = schtasks /query /tn 'OpenXNode shortcuts' /fo list /v 2>&1 | Select-String 'Status|Last Result|Logon Mode' | Out-String
    # Shown on the run's page, also to people who can't open the log.
    "::error title=Shortcut test::$(($open -join ', ')), this session $((Get-Process -Id $PID).SessionId). $($task -replace '\s+', ' ') Notes: $((Get-Guest) -join '; '). Stages: $((Get-ChildItem stage-*.txt | Sort-Object Name | ForEach-Object { $_.Name -replace '^stage-0*|\.txt$', '' }) -join ', '). Counter: $((Get-Settled) / 1KB) KB. Program: $(Get-Process guest -ErrorAction Ignore | ForEach-Object { "$($_.Threads.Count) threads, $($_.Threads[0].ThreadState) $($_.Threads[0].WaitReason), $($_.MainWindowTitle)" })"
}
function Find-Lines($file, $pattern) { if (Test-Path $file) { Select-String -Path $file -Pattern $pattern } }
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
$client = ("client", "dev tun", "proto udp4", "remote 127.0.0.1 51999", "nobind", "peer-fingerprint `"$($print.server)`"",
    "<cert>", (Get-Content client.crt -Raw).Trim(), "</cert>", "<key>", (Get-Content client.key -Raw).Trim(), "</key>")
Set-Content test.ovpn $client
# The same server by its name, which has to be looked up. Some networks answer with more addresses than that, so its number comes after.
Set-Content name.ovpn (($client -replace '127.0.0.1 51999', 'localtest.me 51999') + 'remote 127.0.0.1 51999' + 'server-poll-timeout 4' + 'hand-window 4')
Set-Content far.ovpn (($client -replace '127.0.0.1 51999', '203.0.113.9 1194') + 'remote hop.xnode-leak.example.com 1194' + 'server-poll-timeout 4' + 'hand-window 4') # servers that nobody has
Set-Content fails.ovpn (($client -replace ' 51999', ' 51998') + 'hand-window 4' + 'connect-retry-max 1') # nobody listens there, and it gives up
# Another server like the first one, with other addresses.
Set-Content second.conf ((Get-Content server.conf) -replace '51999', '51997' -replace '10\.77\.', '10.78.' -replace 'server\.status', 'second.status')
Set-Content second.ovpn ($client -replace ' 51999', ' 51997')
$server = Start-Process $ovpn '--config server.conf --log server.log' -WindowStyle Hidden -PassThru

. "$PSScriptRoot\tools.ps1"
Build-Program openxnode.guest.main "$dir\guest.exe" # the program: notes how much it may do, sends 400 KB, and stays open until it is told to close
Copy-Item guest.exe other.exe
Copy-Item guest.exe other-pc.exe
Build-Program openxnode.lower.main "$dir\lower.exe" # starts a program with the rights that people normally have
function Get-Arrived($status = 'server.status') { $l = Find-Lines $status '^client,' | Sort-Object { $_.Line.Split(',')[4] } | Select-Object -Last 1; if ($l) { [int64]$l.Line.Split(',')[2] } else { 0 } }
# The server counts once a second, and lists a connection that has ended for a while longer. The newest one counts.
# This waits until the number nearly stands still: with the whole PC on the VPN, Windows itself always sends a little.
function Get-Settled($status = 'server.status') { $was = -1; for ($i = 0; $i -lt 20; $i++) { Start-Sleep -Milliseconds 1300; $now = Get-Arrived $status; if ($was -ge 0 -and $now - $was -lt 3KB) { break }; $was = $now }; $now }
# The adapter of the normal connection. GitHub's machines can have two for the same network, and only one has the address.
function Get-Main {
    for ($i = 0; $i -lt 20; $i++) {
        foreach ($a in Get-NetAdapter -Physical -ErrorAction Ignore | Where-Object Status -eq 'Up') { if (Get-NetIPAddress -InterfaceIndex $a.ifIndex -AddressFamily IPv4 -ErrorAction Ignore) { return $a } }
        Start-Sleep -Milliseconds 500
    }
    throw 'There is no adapter with an address.'
}
# What left over the normal connection to the test's addresses, or to `$pattern`: Windows' own packet counter, on the main adapter only.
function Get-Leaked($pattern = '> 203\.0\.113\.', $adapter = (Get-Main)) {
    pktmon stop 2>&1 | Out-Null
    pktmon etl2txt watch.etl --out watch.txt 2>&1 | Out-Null
    # Each packet has a line of its own that begins with "[", and then what is in it.
    @((Get-Content watch.txt -Raw) -split '(?m)^(?=\[)' | Where-Object { $_ -match $pattern -and $_ -match $adapter.MacAddress }).Count
}
function Watch-Leaks { pktmon filter remove 2>&1 | Out-Null; pktmon filter add -i 203.0.113.0/24 2>&1 | Out-Null; pktmon filter add -i 198.51.100.0/24 2>&1 | Out-Null; pktmon filter add -p 53 2>&1 | Out-Null; pktmon start --capture --pkt-size 128 --file-name watch.etl 2>&1 | Out-Null }
# Answers the question that OpenXNode asks before an app gets a profile that it didn't have. True if it asked.
Add-Type -Namespace Try -Name Box -MemberDefinition @'
[DllImport("user32", CharSet = CharSet.Unicode)] public static extern System.IntPtr FindWindow(string kind, string title);
[DllImport("user32")] public static extern bool PostMessage(System.IntPtr w, uint what, System.IntPtr a, System.IntPtr b);
'@
function Answer-Question($yes) {
    if (-not (Wait-For 60 { [Try.Box]::FindWindow('#32770', 'OpenXNode') -ne 0 })) { return $false }
    Start-Sleep -Milliseconds 300
    $null = [Try.Box]::PostMessage([Try.Box]::FindWindow('#32770', 'OpenXNode'), 0x111, $(if ($yes) { 6 } else { 7 }), 0)
    $true
}
# xnode shows a small window if something goes wrong. Closes it, and gives xnode's exit code.
function Close-Failed($p) {
    $null = Wait-For 60 { $p.Refresh(); $p.HasExited -or $p.MainWindowHandle -ne 0 }
    Start-Sleep -Milliseconds 500
    if (-not $p.HasExited) { $null = $p.CloseMainWindow() }
    if ($p.WaitForExit(20000)) { $p.ExitCode } else { $p.Kill(); 'it did not close' }
}
function Get-Guest { @(Get-ChildItem notes-*.txt | Sort-Object Name | ForEach-Object { Get-Content $_ -ErrorAction Ignore }) }

# Otherwise a newer release would take the place of the copy that is being tested.
New-Item -ItemType Directory -Force "$env:APPDATA\OpenXNode" | Out-Null
Set-Content "$env:APPDATA\OpenXNode\options.txt" 'update=0'

try {
    Assert 'the test VPN server is ready' (Wait-For 20 { Find-Lines server.log 'Initialization Sequence Completed' })

    # Any program can ask OpenXNode for this, so nothing happens without the user's yes.
    $p = Start-Process $xnode "`"$dir\guest.exe`" /s /profile `"$dir\test.ovpn`"" -PassThru; $null = $p.Handle
    Assert 'OpenXNode asks before an app gets a new profile' (Answer-Question $false)
    $code = Close-Failed $p
    Assert "and a No is a no ($code)" ($code -eq 1 -and -not (Get-Guest) -and -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore))

    # The first time, with permission: the app opens, sets the VPN up and makes its task.
    Watch-Leaks
    $p = Start-Process $xnode "`"$dir\guest.exe`" /s /profile `"$dir\test.ovpn`" -- `"first time`"" -PassThru; $null = $p.Handle
    Assert 'it asks again the next time' (Answer-Question $true)
    Assert 'xnode opens the program the first time' ($p.WaitForExit(90000) -and $p.ExitCode -eq 0)
    Assert 'the program got its arguments' (Wait-For 10 { @(Get-Guest)[-1] -like '*args 2 first time' })
    $a = Get-Settled
    $leaked = Get-Leaked
    Assert "none of its 400 packets left over the normal connection ($leaked)" ($leaked -eq 0)
    Assert "its traffic went through the VPN ($([int]($a / 1KB)) KB)" ($a -gt 400KB)
    Assert 'xnode says that it is on' ((& $xnode /status | Out-String) -match 'Connected: guest through test')
    # If a program listens before there is a rule for it, Windows asks the user, and blocks the program until they agree.
    $asked = @((netsh advfirewall firewall show rule name=all dir=in verbose | Out-String) -split '(?m)^(?=Rule Name:)' | Where-Object { $_ -match 'openxnode\.exe' -and $_ -notmatch 'OpenXNode relay' }).Count
    Assert "Windows Firewall didn't have to ask about it ($asked rules)" ($asked -eq 0)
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

    # The whole PC: every app without a VPN of its own, except for one that is kept out. GitHub's own programs are kept
    # out as well, so that this machine stays in touch with it.
    Remove-Item close
    Copy-Item guest.exe other-out.exe
    $out = @("$dir\other-out.exe") + @(Get-Process Runner.*, provisioner, hosted-compute-agent -ErrorAction Ignore | ForEach-Object Path | Where-Object { $_ } | Sort-Object -Unique)
    # Opens OpenXNode with this canvas, and the Connect node with this number switched on.
    function Open-Canvas($on, $lines) {
        Get-Process OpenXNode -ErrorAction Ignore | Stop-Process -Force
        Set-Content "$env:APPDATA\OpenXNode\settings.txt" (@('graph=1') + $lines)
        Set-Content "$env:APPDATA\OpenXNode\options.txt" 'update=0', 'resume=1', "on=$on"
        Start-Process "$app\OpenXNode.exe" --tray
    }
    function Get-Rules { netsh wfp show filters verbose=on file="$dir\rules.xml" | Out-Null; ([regex]::Matches((Get-Content rules.xml -Raw), 'OpenXNode kill switch')).Count }
    function Get-Status { & $xnode /status | Out-String }
    function Start-Traffic { # over UDP, TCP, ping and DNS, to addresses that nobody has
        Start-Process .\other.exe -Wait
        $c = [Net.Sockets.TcpClient]::new(); $null = $c.BeginConnect('203.0.113.6', 80, $null, $null)
        1..4 | ForEach-Object { Start-Process ping '-n 5 -l 1400 -w 100 203.0.113.7' -WindowStyle Hidden -PassThru } | Wait-Process
        $null = [Net.Dns]::BeginGetHostAddresses("$args.xnode-leak.example.com", $null, $null); Start-Sleep 2
        $c.Dispose()
    }
    $before = [Net.Sockets.TcpClient]::new('example.com', 80)
    ipconfig /flushdns | Out-Null
    Watch-Leaks
    Open-Canvas 3 (@('node=1 profile 0 0', "path=$dir\name.ovpn", 'node=2 apps 306 0', 'name=Whole PC', 'all=1') + @($out | ForEach-Object { "app=$_" }) + @('node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    Assert 'the whole PC goes on the VPN' (Wait-For 90 { (Get-Status) -match 'Connected: the whole PC except other-out' })
    $asked = Get-Leaked 'localtest\.me'
    Assert "OpenVPN may look up its server while everything else waits ($asked packets)" ($asked -gt 0)
    $ended = Wait-For 15 { try { $before.GetStream().Write([byte[]](13, 10), 0, 2); $false } catch { $true } }
    Assert 'a connection from before is ended' $ended
    $a = Get-Settled
    Watch-Leaks
    Start-Traffic one
    $leaked = Get-Leaked
    $asked = Get-Leaked 'xnode-leak'
    $b = (Get-Settled) - $a
    Assert "nothing left over the normal connection ($leaked packets, $asked lookups)" ($leaked -eq 0 -and $asked -eq 0)
    Assert "it all went through the VPN ($([int]($b / 1KB)) KB)" ($b -gt 440KB) # 400 KB, and then the pings
    Watch-Leaks
    Start-Process .\other-out.exe -Wait
    $normal = Get-Leaked
    Assert "the program that is kept out used the normal connection ($normal packets)" ($normal -gt 300)
    Stop-Process -Id $server.Id -Force
    Assert 'the loss of the VPN is noticed' (Wait-For 60 { (Get-Status) -match 'Reconnecting: the whole PC' })
    Watch-Leaks
    Start-Traffic two
    $leaked = Get-Leaked
    $asked = Get-Leaked 'xnode-leak'
    Assert "nothing gets out until it is back ($leaked packets, $asked lookups)" ($leaked -eq 0 -and $asked -eq 0)
    $server = Start-Process $ovpn '--config server.conf --log server2.log' -WindowStyle Hidden -PassThru
    Assert 'and then it comes back by itself' (Wait-For 90 { (Get-Status) -match 'Connected: the whole PC' })

    # OpenXNode itself is killed. Windows' filter engine blocks the PC from then on, and the next start takes over. Windows
    # also ends the connections that were open then, and nothing of that may get to their servers.
    $open = 1..10 | ForEach-Object { $c = [Net.Sockets.TcpClient]::new(); $c.Connect('203.0.113.8', 80); $c }
    Watch-Leaks
    Stop-Process -Name OpenXNode -Force
    Start-Traffic three
    $leaked = Get-Leaked
    $open | ForEach-Object Dispose
    Assert "nothing gets out after OpenXNode was killed ($leaked packets)" ($leaked -eq 0)
    Watch-Leaks
    Start-Process .\other-out.exe -Wait
    $normal = Get-Leaked
    Assert "except from the program that is kept out ($normal packets)" ($normal -gt 300)
    Start-Process "$app\OpenXNode.exe" --tray
    Assert 'the next start goes on with the same VPN' (Wait-For 90 { (Get-Status) -match 'Connected: the whole PC' })
    & $xnode /off
    Assert 'the whole PC goes off the VPN' (Wait-For 40 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    $rules = Get-Rules
    Assert "and no rules are left ($rules)" ($rules -eq 0)
    Watch-Leaks
    Start-Traffic four
    $normal = Get-Leaked
    Assert "it is back on its normal connection ($normal packets)" ($normal -gt 300)
    Assert 'with the internet working' ([Net.Sockets.TcpClient]::new('example.com', 80).Connected)

    # A VPN that can't connect: its app stays offline until the user switches it off.
    $group = 'name=Tests', "app=$dir\other.exe"
    Open-Canvas 3 (@('node=1 profile 0 0', "path=$dir\fails.ovpn", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    Assert "a VPN that can't connect says so" (Wait-For 60 { (Get-Status) -match "Couldn't connect: other through fails" })
    Watch-Leaks
    Start-Process .\other.exe -Wait
    $leaked = Get-Leaked
    Assert "and its program stays offline ($leaked packets)" ($leaked -eq 0)
    Watch-Leaks
    Start-Process .\other-out.exe -Wait
    $normal = Get-Leaked
    Assert "while others go on ($normal packets)" ($normal -gt 300)
    Stop-Process -Name OpenXNode -Force
    Watch-Leaks
    Start-Process .\other.exe -Wait
    $leaked = Get-Leaked
    Assert "also after OpenXNode was killed ($leaked packets)" ($leaked -eq 0)

    # The same if its file is gone or no profile at all: OpenXNode can't even try, and the program still waits.
    Set-Content nonsense.ovpn 'this is no profile'
    foreach ($file in 'gone.ovpn', 'nonsense.ovpn') {
        Open-Canvas 3 (@('node=1 profile 0 0', "path=$dir\$file", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
        Assert "a VPN with $file says that it can't connect" (Wait-For 60 { (Get-Status) -match "Couldn't connect: other through" })
        Watch-Leaks
        Start-Process .\other.exe -Wait
        $leaked = Get-Leaked
        Assert "and its program stays offline ($leaked packets)" ($leaked -eq 0)
    }

    # A server that wants half of the internet on its adapter, and with it what other programs send there.
    Set-Content wide.conf ((Get-Content server.conf) -replace '51999', '51996' -replace 'server\.status', 'wide.status' -replace 'ifconfig 10\.77\.0\.2 255\.255\.255\.0', 'ifconfig 200.1.0.2 128.0.0.0')
    Set-Content wide.ovpn ($client -replace ' 51999', ' 51996')
    $wide = Start-Process $ovpn '--config wide.conf --log wide.log' -WindowStyle Hidden -PassThru
    Open-Canvas 3 (@('node=1 profile 0 0', "path=$dir\wide.ovpn", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    Assert 'a VPN whose network is too wide is not used' (Wait-For 60 { (Get-Status) -match "Couldn't connect: other through wide" })
    Assert 'and has no adapter any more' (Wait-For 20 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    Stop-Process -Id $wide.Id -Force

    # Programs that send one thing and close at once: Windows can't say any more whose it was. Each round is a new program.
    Open-Canvas 3 (@('node=1 profile 0 0', "path=$dir\fails.ovpn", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    Assert 'its VPN is down' (Wait-For 60 { (Get-Status) -match "Couldn't connect: other through fails" })
    Watch-Leaks
    1..15 | ForEach-Object { Start-Process .\other.exe once -Wait }
    $leaked = Get-Leaked
    Assert "a program that is gone at once doesn't get out either ($leaked packets of 300)" ($leaked -eq 0)
    Watch-Leaks
    1..5 | ForEach-Object { Start-Process .\other-out.exe once -Wait }
    $normal = Get-Leaked
    Assert "while others do ($normal packets of 100)" ($normal -gt 90)

    # A program without administrator rights says that it is OpenXNode, and that a VPN is on. xnode must not believe it.
    Get-Process OpenXNode -ErrorAction Ignore | Stop-Process -Force
    Start-Sleep 1
    Remove-Item stage-*false* -ErrorAction Ignore
    Start-Process .\lower.exe "`"\`"$dir\other.exe\`" false`""
    Assert 'a false OpenXNode is there' (Wait-For 30 { Test-Path '*false ready*' })
    $before = @(Get-Guest).Count
    $p = Start-Process $xnode "`"$dir\guest.exe`" /s" -PassThru; $null = $p.Handle
    $code = Close-Failed $p
    Assert "xnode doesn't believe it ($code)" ($code -eq 1 -and @(Get-Guest).Count -eq $before -and -not (Test-Path '*false asked*'))
    Get-Process other -ErrorAction Ignore | Stop-Process -Force

    # Two VPNs side by side: the second one has the whole PC. Some programs, such as those for torrents, send from every
    # adapter that they find, also a VPN's. That must not decide which VPN their traffic goes through.
    $second = Start-Process $ovpn '--config second.conf --log second.log' -WindowStyle Hidden -PassThru
    Open-Canvas '3 6' (@('node=1 profile 0 0', "path=$dir\test.ovpn", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'node=4 profile 0 200', "path=$dir\second.ovpn", 'node=5 apps 306 200', 'name=Whole PC', 'all=1') + @($out | ForEach-Object { "app=$_" }) + @('node=6 connect 612 200', 'wire=1 2', 'wire=2 3', 'wire=4 5', 'wire=5 6'))
    Assert 'two VPNs run side by side' (Wait-For 90 { ($s = Get-Status) -match 'Connected: other through test' -and $s -match 'Connected: the whole PC' })
    # Runs a program that sends from an adapter's own address. Gives how many KB came out of the first and of the second VPN.
    function Send-From($program, $address) {
        $a = Get-Settled; $b = Get-Settled second.status
        Watch-Leaks
        Start-Process $program $address -Wait
        [int](((Get-Settled) - $a) / 1KB), [int](((Get-Settled second.status) - $b) / 1KB), (Get-Leaked)
    }
    $first, $last, $leaked = Send-From .\other-pc.exe 10.77.0.2
    Assert "a program goes through the whole PC's VPN, also when it sends from another VPN's adapter ($last KB there, $first KB past it, $leaked packets outside)" ($last -gt 400 -and $first -lt 40 -and $leaked -eq 0)
    $first, $last, $leaked = Send-From .\other.exe 10.78.0.2
    Assert "and one with a VPN of its own through that one ($first KB there, $last KB past it, $leaked packets outside)" ($first -gt 400 -and $last -lt 40 -and $leaked -eq 0)
    $first, $last, $leaked = Send-From .\other-pc.exe 10.78.0.2
    Assert "a VPN's own programs may use its adapter ($last KB)" ($last -gt 400 -and $first -lt 40)
    $first, $last, $leaked = Send-From .\other-out.exe 10.77.0.2
    Assert "and one that is kept out may use neither ($first and $last KB)" ($first -lt 40 -and $last -lt 40)
    # The same with a connection. It must leave on the second VPN's adapter, and on no other.
    $adapters = @{}
    foreach ($n in 77, 78) { $adapters[$n] = Get-NetAdapter -Name (Get-NetIPAddress -IPAddress "10.$n.0.2").InterfaceAlias }
    foreach ($from in '10.77.0.2', '10.78.0.2', '0.0.0.0') {
        Watch-Leaks
        $c = [Net.Sockets.Socket]::new('InterNetwork', 'Stream', 'Tcp')
        $c.Bind([Net.IPEndPoint]::new([Net.IPAddress]$from, 0))
        $null = $c.BeginConnect('203.0.113.6', 80, $null, $null)
        Start-Sleep 2
        $c.Dispose()
        $right = Get-Leaked '> 203\.0\.113\.6\.80' $adapters[78]
        $wrong = Get-Leaked '> 203\.0\.113\.6\.80' $adapters[77]
        $outside = Get-Leaked '> 203\.0\.113\.6\.80'
        Assert "a connection from $from takes the whole PC's VPN ($right packets, $wrong on the other one, $outside outside)" ($right -gt 0 -and $wrong -eq 0 -and $outside -eq 0)
    }
    & $xnode /off
    Assert 'and both go off as well' (Wait-For 40 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })

    # A program in two groups that are both on goes with the one that was connected last, and goes back when that is turned off,
    # if the first group is still on for another program. First between two VPNs. It keeps sending, and nothing may get out.
    $more = 'node=5 apps 306 200', 'name=Now and then', "app=$dir\other.exe", 'node=6 connect 612 200', 'wire=1 2', 'wire=2 3', 'wire=4 5', 'wire=5 6'
    Open-Canvas '3 6' (@('node=1 profile 0 0', "path=$dir\test.ovpn", 'node=2 apps 306 0') + $group + @("app=$dir\other-pc.exe", 'node=3 connect 612 0', 'node=4 profile 0 200', "path=$dir\second.ovpn") + $more)
    Assert 'the group that was connected last gets the program' (Wait-For 90 { (Get-Status) -match 'Connected: other through second' })
    $first, $last, $leaked = Send-From .\other.exe
    Assert "its traffic goes there ($last KB, $first KB elsewhere, $leaked packets outside)" ($last -gt 400 -and $first -lt 40 -and $leaked -eq 0)
    $a = (Get-Settled) + (Get-Settled second.status)
    Watch-Leaks
    $busy = Start-Process (Get-Process -Id $PID).Path "-NoProfile -Command `"Set-Location '$dir'; 1..40 | ForEach-Object { & .\other.exe once | Out-Null; Start-Sleep -Milliseconds 200 }`"" -WindowStyle Hidden -PassThru
    Start-Sleep 1
    & $xnode /off "$dir\other.exe"
    Assert 'when that is turned off, it goes back to the first group' (Wait-For 60 { (Get-Status) -match 'Connected: other, other-pc through test' -and (Get-Status) -match 'Off: other through second' })
    $null = $busy.WaitForExit(60000)
    $leaked = Get-Leaked
    $b = (Get-Settled) + (Get-Settled second.status) - $a
    Assert "nothing got out in between ($leaked packets), while the VPNs got $([int]($b / 1KB)) KB of it" ($leaked -eq 0 -and $b -gt 20KB)
    $first, $last, $leaked = Send-From .\other.exe
    Assert "and its traffic is there again ($first KB, $last KB elsewhere, $leaked packets outside)" ($first -gt 400 -and $last -lt 40 -and $leaked -eq 0)
    # The first VPN's OpenVPN crashes while the program sends all the time. Its adapter is gone at once, and what is on its way
    # with the VPN's address must not take the normal connection.
    $loop = "-NoProfile -Command `"Set-Location '$dir'; 1..16 | ForEach-Object { & .\other.exe | Out-Null }`""
    Watch-Leaks
    $busy = Start-Process (Get-Process -Id $PID).Path $loop -WindowStyle Hidden -PassThru
    Start-Sleep 2
    $mine = (Get-Process OpenXNode).Id
    Get-CimInstance Win32_Process -Filter "Name='openvpn.exe'" | Where-Object ParentProcessId -eq $mine | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }
    $null = $busy.WaitForExit(60000)
    $leaked = Get-Leaked
    Assert "nothing gets out when OpenVPN crashes ($leaked packets)" ($leaked -eq 0)
    Assert 'and that is noticed' ((Get-Status) -match 'VPN lost: other, other-pc through test')
    # And from a network without a VPN to a VPN. That group has nothing else, so connecting the second one ends it.
    $name = (Get-Main).Name
    Open-Canvas '3 6' (@('node=1 net 0 0', "path=$name", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'node=4 profile 0 200', "path=$dir\second.ovpn") + $more)
    Assert 'the same with a group that has no VPN' (Wait-For 90 { (Get-Status) -match 'Connected: other through second' })
    $first, $last, $leaked = Send-From .\other.exe
    Assert "the program uses the VPN ($last KB, $leaked packets outside)" ($last -gt 400 -and $leaked -eq 0)
    Assert 'and the first group is disconnected' ((Get-Status) -match "Off: other through $name")
    & $xnode /off "$dir\other.exe"
    Assert 'both are off then' (Wait-For 60 { -not (Get-Status).Contains('Connected') -and -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    Watch-Leaks
    Start-Process .\other.exe -Wait
    $normal = Get-Leaked
    Assert "and the program is back on the normal connection ($normal packets)" ($normal -gt 300)
    & $xnode /off
    Assert 'and all of it goes off' (Wait-For 40 { -not (Get-Status).Contains('Connected') })
    Stop-Process -Id $second.Id -Force

    # Two servers that both give this PC the same address at first. Whichever comes second has to ask for another one.
    foreach ($n in 1, 2) {
        Set-Content "pool$n.conf" (@((Get-Content server.conf) -notmatch 'push "ifconfig' -replace '51999', "5199$n" -replace 'server\.status', "pool$n.status") + 'ifconfig-pool 10.77.0.2 10.77.0.20 255.255.255.0')
        Set-Content "pool$n.ovpn" ($client -replace ' 51999', " 5199$n")
    }
    $pools = 1, 2 | ForEach-Object { Start-Process $ovpn "--config pool$_.conf --log pool$_.log" -WindowStyle Hidden -PassThru }
    Open-Canvas '3 6' (@('node=1 profile 0 0', "path=$dir\pool1.ovpn", 'node=2 apps 306 0') + $group + @('node=3 connect 612 0', 'node=4 profile 0 200', "path=$dir\pool2.ovpn", 'node=5 apps 306 200', 'name=More', "app=$dir\other-pc.exe", 'node=6 connect 612 200', 'wire=1 2', 'wire=2 3', 'wire=4 5', 'wire=5 6'))
    Assert 'two servers that give the same address can be used together' (Wait-For 60 { ([regex]::Matches((Get-Status), '(?m)^Connected: ')).Count -eq 2 })
    $addresses = @(Get-NetIPAddress -InterfaceAlias 'OpenXNode *' -AddressFamily IPv4 | ForEach-Object IPAddress | Sort-Object)
    Assert "because the second one got another ($($addresses -join ' and '))" ($addresses.Count -eq 2 -and $addresses[0] -ne $addresses[1])
    & $xnode /off
    Assert 'and they go off' (Wait-For 40 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    $pools | Stop-Process -Force

    # A VPN with a username and a password, again and again. OpenVPN asks for them just as OpenXNode begins to talk to it, and
    # if one of the two misses something there, the VPN never starts.
    Set-Content sign-in.ovpn ($client + 'auth-user-pass')
    [uint32]$sum = 2166136261 # under this name OpenXNode keeps a sign-in (cred_tag in session.blood)
    foreach ($b in [Text.Encoding]::UTF8.GetBytes("$dir|sign-in.ovpn".ToLower())) { $sum = [uint32](([uint64]($sum -bxor $b) * 16777619) -band 0xFFFFFFFFL) }
    $saved = "OpenXNode/sign-in.ovpn#$($sum.ToString('x8'))"
    cmdkey "/generic:$saved" /user:someone "/pass:$([guid]::NewGuid())" | Out-Null
    Open-Canvas 0 (@('node=1 profile 0 0', "path=$dir\sign-in.ovpn", 'node=2 apps 306 0', 'name=Tests', "app=$dir\guest.exe", 'node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    $null = Wait-For 30 { (Get-Status) -match 'guest through sign-in' }
    $slow = 0
    $longest = 1..12 | ForEach-Object {
        Remove-Item close -ErrorAction Ignore
        $took = [Diagnostics.Stopwatch]::StartNew()
        $p = Start-Process $xnode "`"$dir\guest.exe`" /s" -PassThru; $null = $p.Handle
        if (-not $p.WaitForExit(9000)) { $slow++; $p.Kill() }
        $took.Elapsed.TotalSeconds
        Set-Content close ''
        & $xnode /off
        $null = Wait-For 20 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) }
    } | Measure-Object -Maximum | ForEach-Object Maximum
    cmdkey "/delete:$saved" | Out-Null
    Remove-Item close
    Assert "a VPN with a password starts every time ($slow of 12 got stuck, the longest took $([math]::Round($longest, 1)) s)" ($slow -eq 0)

    # A VPN through a VPN. The second one's server must only ever hear from the first.
    Open-Canvas 5 (@('node=1 profile 0 0', "path=$dir\test.ovpn", 'node=2 profile 0 150', "path=$dir\far.ovpn", 'node=3 hop 306 0', 'name=Multi-hop', 'node=4 apps 612 0') + $group + @('node=5 connect 918 0', 'wire=1 3', 'wire=2 3', 'wire=3 4', 'wire=4 5'))
    Watch-Leaks
    Assert 'two VPNs start for a multi-hop' (Wait-For 60 { (Get-Status) -match 'Connecting: other through test, then far' -and (Get-NetAdapter -Name 'OpenXNode 1' -ErrorAction Ignore) -and (Get-NetAdapter -Name 'OpenXNode 2' -ErrorAction Ignore) })
    Start-Sleep 12
    Start-Process .\other.exe -Wait
    $leaked = Get-Leaked
    $asked = Get-Leaked 'hop\.xnode-leak'
    $inside = Get-Leaked '> 203\.0\.113\.9\.1194' (Get-NetAdapter -Name 'OpenXNode 1')
    $askedInside = Get-Leaked 'hop\.xnode-leak' (Get-NetAdapter -Name 'OpenXNode 1')
    Assert "the second one's servers are never contacted directly, nor looked up ($leaked packets, $asked lookups)" ($leaked -eq 0 -and $asked -eq 0)
    Assert "but through the first VPN ($inside packets, $askedInside lookups)" ($inside -gt 0 -and $askedInside -gt 0)
    & $xnode /off
    Assert 'and both go off' (Wait-For 40 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })

    # DNS servers of their own. Nobody has these addresses, so what counts is where the questions go.
    Copy-Item "$env:SystemRoot\System32\curl.exe" asks.exe
    Copy-Item asks.exe asks-too.exe
    $dns = 'path=203.0.113.53,203.0.113.54'
    $main = Get-Main
    # Has a program look a new name up. Gives how often the first server was asked for it, the second, and any other.
    function Get-Asked($program, $name, $adapter = $main, $seconds = 2) {
        ipconfig /flushdns | Out-Null
        Watch-Leaks
        Start-Process $program "-s -m $seconds http://$name.xnode-dns.example.com" -Wait -WindowStyle Hidden
        $all = Get-Leaked "$name\.xnode-dns" $adapter
        $first = Get-Leaked "> 203\.0\.113\.53\.53: [\s\S]*$name\.xnode-dns" $adapter
        $spare = Get-Leaked "> 203\.0\.113\.54\.53: [\s\S]*$name\.xnode-dns" $adapter
        $first, $spare, ($all - $first - $spare)
    }
    Open-Canvas 3 (@('node=1 dns 0 0', $dns, 'node=2 apps 306 0', 'name=Lookups', "app=$dir\asks.exe", 'node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    Assert 'a DNS server works without a VPN' (Wait-For 30 { (Get-Status) -match 'Connected: asks asks 203.0.113.53 where sites are' })
    $first, $spare, $other = Get-Asked .\asks.exe one
    Assert "a program's lookups go to its own DNS server ($first there, $other elsewhere)" ($first -gt 0 -and $other -eq 0)
    # Some networks answer for every address on port 53, also for this one. So Windows keeps the questions to it back.
    $null = New-NetFirewallRule -DisplayName 'Test' -Direction Outbound -RemoteAddress 203.0.113.53 -Action Block
    $null = Get-Asked .\asks.exe two $main 8
    $first, $spare, $other = Get-Asked .\asks.exe three
    Remove-NetFirewallRule -DisplayName 'Test'
    Assert "and to its second address when the first doesn't answer ($spare there, $other elsewhere)" ($spare -gt 0 -and $other -eq 0)
    $first, $spare, $other = Get-Asked .\asks-too.exe four
    Assert "another program's lookups do not ($other elsewhere, $($first + $spare) there)" ($other -gt 0 -and $first + $spare -eq 0)
    Watch-Leaks
    Start-Process .\asks.exe '-s -m 2 http://203.0.113.6' -Wait -WindowStyle Hidden
    $normal = Get-Leaked '> 203\.0\.113\.6\.80'
    Assert "and what it sends stays on the normal connection ($normal packets)" ($normal -gt 0)

    Open-Canvas 3 (@('node=1 dns 0 0', $dns, 'node=2 apps 306 0', 'name=Whole PC', 'all=1', "app=$dir\asks-too.exe") + @($out | ForEach-Object { "app=$_" }) + @('node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
    Assert 'the whole PC can have one' (Wait-For 30 { (Get-Status) -match 'Connected: the whole PC except .* asks 203.0.113.53 where sites are' })
    $first, $spare, $other = Get-Asked .\asks.exe five
    Assert "then every program asks it ($($first + $spare) there, $other elsewhere)" ($first + $spare -gt 0 -and $other -eq 0)
    $first, $spare, $other = Get-Asked .\asks-too.exe six
    Assert "except for one that is kept out ($other elsewhere, $($first + $spare) there)" ($other -gt 0 -and $first + $spare -eq 0)

    # The servers in the menu are asked encrypted, so that nobody on the way answers in their place. This one blocks ads.
    $https = & "$env:SystemRoot\System32\curl.exe" -s -m 10 -o NUL -w '%{http_code}' 'https://94.140.14.14/dns-query?dns=AAABAAABAAAAAAAAB2V4YW1wbGUDY29tAAABAAE'
    if ($https -eq '200') {
        Open-Canvas 3 (@('node=1 dns 0 0', 'name=AdGuard', 'path=94.140.14.14,94.140.15.15', 'node=2 apps 306 0', 'name=Lookups', "app=$dir\asks.exe", 'node=3 connect 612 0', 'wire=1 2', 'wire=2 3'))
        Assert 'a DNS server from the menu works' (Wait-For 30 { (Get-Status) -match 'Connected: asks asks AdGuard where sites are' })
        $first, $spare, $other = Get-Asked .\asks.exe ten
        Assert "nobody can read what it is asked ($($first + $spare + $other) open lookups)" ($first + $spare + $other -eq 0)
        ipconfig /flushdns | Out-Null
        $code = & .\asks.exe -s -m 10 -o NUL -w '%{http_code}' http://example.com
        Assert "sites open with it ($code)" ($code -eq '200')
        # The other program first: a name that both ask for within 15 seconds counts as the first one's.
        ipconfig /flushdns | Out-Null
        $normal = & .\asks-too.exe -s -v -m 5 http://doubleclick.net 2>&1 | Out-String
        ipconfig /flushdns | Out-Null
        $blocked = & .\asks.exe -s -v -m 5 http://doubleclick.net 2>&1 | Out-String
        Assert 'it blocks ads for its program, and for no other' ($blocked -match 'Could not resolve|\b0\.0\.0\.0\b' -and $normal -match 'Trying [1-9]')
    } else { Note 'left out: AdGuard over HTTPS, which this network does not let through' }

    Open-Canvas 3 (@('node=1 profile 0 0', "path=$dir\test.ovpn", 'node=2 apps 306 0', 'name=Lookups', "app=$dir\asks.exe", 'node=3 connect 612 0', 'node=4 dns 0 200', $dns, 'wire=1 2', 'wire=4 2', 'wire=2 3'))
    Assert 'a VPN and a DNS server go together' (Wait-For 60 { (Get-Status) -match 'Connected: asks through test, and asks 203.0.113.53 where sites are' })
    $first, $spare, $other = Get-Asked .\asks.exe seven
    Assert "then nobody outside hears of its lookups ($($first + $spare + $other))" ($first + $spare + $other -eq 0)
    $first, $spare, $other = Get-Asked .\asks.exe eight (Get-NetAdapter -Name 'OpenXNode *')
    Assert "because they go through the VPN to that server ($($first + $spare) there, $other elsewhere)" ($first + $spare -gt 0 -and $other -eq 0)
    & $xnode /off
    Assert 'and it all goes off' (Wait-For 40 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    $first, $spare, $other = Get-Asked .\asks.exe nine
    Assert "after that it asks like every other program ($other elsewhere, $($first + $spare) there)" ($other -gt 0 -and $first + $spare -eq 0)

    # Two VPNs that take turns. Each connection has a port of its own, so ports are what is counted.
    $second = Start-Process $ovpn '--config second.conf --log second.log' -WindowStyle Hidden -PassThru
    function Open-Pool($mode) {
        Open-Canvas 5 (@('node=1 profile 0 0', "path=$dir\test.ovpn", 'node=2 profile 0 150', "path=$dir\second.ovpn", 'node=3 pool 306 0', 'name=Rotate VPNs', "mode=$mode", 'node=4 apps 612 0', 'name=Turns', "app=$dir\asks.exe", "app=$dir\other.exe", 'node=5 connect 918 0', 'wire=1 3', 'wire=2 3', 'wire=3 4', 'wire=4 5'))
        Wait-For 90 { (Get-Status) -match 'Connected: asks, other through test or second' -and @(Get-NetIPAddress -IPAddress 10.77.0.2, 10.78.0.2 -AddressFamily IPv4 -ErrorAction Ignore | Where-Object AddressState -eq 'Preferred').Count -eq 2 }
    }
    # Connects to an address this many times. Gives how many of the connections left on the first VPN, the second, and outside.
    function Get-Turns($address, $times) {
        Watch-Leaks
        1..$times | ForEach-Object { Start-Process .\asks.exe "-s -m 0.8 http://$address" -Wait -WindowStyle Hidden }
        $null = Get-Leaked
        $text = Get-Content watch.txt -Raw
        foreach ($from in '10\.77\.0\.2', '10\.78\.0\.2', $main_address) { @([regex]::Matches($text, "$from\.(\d+) > $([regex]::Escape($address))\.80") | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique).Count }
    }
    $main_address = [regex]::Escape((Get-NetIPAddress -InterfaceIndex $main.ifIndex -AddressFamily IPv4 | Select-Object -First 1).IPAddress)
    Assert 'two VPNs run for one group' (Open-Pool turns)
    Start-Sleep 4 # the second one may still be connecting
    $one, $two, $outside = Get-Turns 203.0.113.6 10
    Assert "each new connection takes the other VPN ($one and $two of 10, $outside outside)" ($one -eq 5 -and $two -eq 5 -and $outside -eq 0)
    $first, $last, $leaked = Send-From .\other.exe
    Assert "a program's datagrams from one port stay together ($first and $last KB, $leaked packets outside)" ([Math]::Max($first, $last) -gt 400 -and [Math]::Min($first, $last) -lt 40 -and $leaked -eq 0)
    Assert 'now one VPN for each site' (Open-Pool steady)
    Start-Sleep 4
    $a = Get-Turns 203.0.113.6 6
    $b = Get-Turns 198.51.100.6 6
    $c = Get-Turns 203.0.113.6 4
    Assert "each site keeps its own ($a, then $b, then $c)" ((($a[0] -eq 6 -and $b[1] -eq 6 -and $c[0] -eq 4) -or ($a[1] -eq 6 -and $b[0] -eq 6 -and $c[1] -eq 4)) -and $a[2] + $b[2] + $c[2] -eq 0)
    Assert 'and back to taking turns' (Open-Pool turns)
    Start-Sleep 4
    Stop-Process -Id $second.Id -Force
    Start-Sleep 14 # a VPN counts as lost once its server hasn't answered for 8 seconds
    Assert 'its group stays connected' ((Get-Status) -match 'Connected: asks, other through')
    $one, $two, $outside = Get-Turns 203.0.113.6 6
    Assert "the other one takes all of it ($one and $two of 6, $outside outside)" ($one -eq 6 -and $two -eq 0 -and $outside -eq 0)
    Stop-Process -Id $server.Id -Force
    Assert 'without any of them, its programs wait' (Wait-For 60 { (Get-Status) -match 'Reconnecting: asks, other through' })
    $one, $two, $outside = Get-Turns 203.0.113.6 4
    Assert "and nothing gets out ($one and $two of 4, $outside outside)" ($one + $two + $outside -eq 0)
    Stop-Process -Name OpenXNode -Force
    $one, $two, $outside = Get-Turns 203.0.113.6 4
    Assert "also after OpenXNode was killed ($outside outside)" ($outside -eq 0)
    $server = Start-Process $ovpn '--config server.conf --log server3.log' -WindowStyle Hidden -PassThru
    Start-Process "$app\OpenXNode.exe" --tray
    Assert 'the next start goes on with the one that is there' (Wait-For 90 { (Get-Status) -match 'Connected: asks, other through' })
    & $xnode /off
    Assert 'and everything goes off' (Wait-For 60 { -not (Get-NetAdapter -Name 'OpenXNode *' -ErrorAction Ignore) })
    $rules = Get-Rules
    Assert "with no rules left ($rules)" ($rules -eq 0)
    "::notice title=Programs, the whole PC, failures, two VPNs, a multi-hop, DNS servers and VPNs that take turns::$passed"
} finally {
    Stop-Process -Id $server.Id -Force -ErrorAction Ignore
    if ($second) { Stop-Process -Id $second.Id -Force -ErrorAction Ignore }
    if ($pools) { $pools | Stop-Process -Force -ErrorAction Ignore }
    Pop-Location
}
