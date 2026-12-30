# Part of try-setup.ps1: opens a program with xnode.exe through a real VPN, whose server runs on this PC. Then it puts the
# whole PC on that VPN, lets VPNs and OpenXNode itself fail, runs two VPNs side by side, and sends one through another.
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
# What left over the normal connection to the test's addresses, or to `$pattern`: Windows' own packet counter, on the main adapter only.
function Get-Leaked($pattern = '> 203\.0\.113\.', $adapter = (Get-NetAdapter -Physical -ErrorAction Ignore | Where-Object Status -eq 'Up' | Select-Object -First 1)) {
    pktmon stop 2>&1 | Out-Null
    pktmon etl2txt watch.etl --out watch.txt 2>&1 | Out-Null
    if (-not $adapter) { throw 'There is no adapter to watch.' }
    # Each packet has a line of its own that begins with "[", and then what is in it.
    @((Get-Content watch.txt -Raw) -split '(?m)^(?=\[)' | Where-Object { $_ -match $pattern -and $_ -match $adapter.MacAddress }).Count
}
function Watch-Leaks { pktmon filter remove 2>&1 | Out-Null; pktmon filter add -i 203.0.113.0/24 2>&1 | Out-Null; pktmon filter add -p 53 2>&1 | Out-Null; pktmon start --capture --pkt-size 128 --file-name watch.etl 2>&1 | Out-Null }
function Get-Guest { @(Get-ChildItem notes-*.txt | Sort-Object Name | ForEach-Object { Get-Content $_ -ErrorAction Ignore }) }

# Otherwise a newer release would take the place of the copy that is being tested.
New-Item -ItemType Directory -Force "$env:APPDATA\OpenXNode" | Out-Null
Set-Content "$env:APPDATA\OpenXNode\options.txt" 'update=0'

try {
    Assert 'the test VPN server is ready' (Wait-For 20 { Find-Lines server.log 'Initialization Sequence Completed' })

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
    $rules = Get-Rules
    Assert "with no rules left ($rules)" ($rules -eq 0)
    "::notice title=Programs, the whole PC, failures, two VPNs and a multi-hop through a real VPN::$passed"
} finally {
    Stop-Process -Id $server.Id -Force -ErrorAction Ignore
    if ($second) { Stop-Process -Id $second.Id -Force -ErrorAction Ignore }
    if ($pools) { $pools | Stop-Process -Force -ErrorAction Ignore }
    Pop-Location
}
