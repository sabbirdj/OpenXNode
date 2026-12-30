<!-- h3, because GitHub draws a line under bigger headings -->
<div align="center">
<img src="docs/images/icon.png" width="112" alt="">
<h3>OpenXNode</h3>

A small Windows app that sends the apps you choose, or the whole PC, through OpenVPN.<br>
Different apps can use different VPNs at the same time, and a VPN can go through another VPN.<br>
It can also join Wi-Fi, Ethernet and a phone's network, for speed or as a backup for each other.

**[Download for Windows](https://github.com/sabbirdj/OpenXNode/releases/latest)** · [xeroxviper.tech](https://xeroxviper.tech/apps/openxnode)

</div>

![Two VPNs at once: Firefox and Telegram use Amsterdam, Steam and Discord use Tokyo.](docs/images/hero.png)

Its window is a canvas of nodes joined by wires: a VPN profile goes into a group of apps, and the apps go into Connect.

| | |
|---|---|
| ![A wire being dragged from the Tokyo profile to the Games apps.](docs/images/wires.png) | ![One VPN lost its connection: its wires are broken and its apps wait. The other one carries on.](docs/images/lost.png) |
| ![Two profiles wired into a multi-hop node: Amsterdam first, and then Tokyo, which is what sites see.](docs/images/multihop.png) | ![The settings: kill switch, start with Windows, keep running in the tray, reconnect, notifications, animations and automatic updates.](docs/images/settings.png) |
| ![Ethernet, Wi-Fi and a phone's network wired into a Combine node, which Steam and Firefox use.](docs/images/combine.png) | ![The profile library: a folder on GitHub, with a check mark at each profile that is saved, and one of them being dragged onto the canvas.](docs/images/library.png) |

## Install it

Get `OpenXNode-Setup.exe` from the [newest release](https://github.com/sabbirdj/OpenXNode/releases/latest) and run it. It puts OpenXNode in Program Files and the Start menu, and downloads OpenVPN 2.7 from openvpn.net if this PC doesn't have it. It then keeps itself up to date (see Settings below). Remove OpenXNode in Windows Settings, under Installed apps; your canvas and settings are kept unless you tick the box to delete them.

Setup is not code-signed, so Windows may warn about it on other PCs. `/S` installs without asking (`/nodesktop` and `/nopath` leave out the desktop shortcut and the entry in PATH), and `Uninstall.exe /S` removes it the same way.

## Use it

1. Open OpenXNode and allow the administrator prompt.
2. Choose your `.ovpn` file on the VPN profile node, and add programs to the Apps node.
3. Press Connect. If the VPN needs a sign-in, Windows asks for it and can remember it. The Connect node then shows for how long it has been on.

Apps that are already open need no restart: their older connections are ended, and they make new ones through the VPN.

OpenVPN's own window (OpenVPN GUI) doesn't need to run. To use OpenXNode without Setup, install OpenVPN 2.7 yourself and keep `WinDivert.dll` and `WinDivert64.sys` beside `OpenXNode.exe`.

## The canvas

| To | Do this |
|---|---|
| Wire two nodes | Drag from one plug to another. Plugs that fit light up. |
| Unplug a wire | Pull its end off and let go in the open. |
| Add a node | Double-click or right-click the background, press Add, or drop a new wire in the open. |
| Add VPN profiles from files | Drop `.ovpn` files on the canvas. Each one gets a node of its own, or fills the empty profile node you drop it on. |
| Add apps | Press Add app, or drop programs or their shortcuts on a group of apps. Dropped elsewhere, they get a new group. |
| Put the whole PC on a VPN | Press Add app on an empty group and choose Whole PC, or Add, Whole PC. |
| Keep an app off that VPN | Press Keep an app out, or drop the program on the Whole PC node. |
| Send a VPN through another VPN | Press Add, Multi-hop. Wire your profiles into it, and it into a group of apps. |
| Get profiles from GitHub or a folder | Press Library ([more](#profile-library)). |
| Choose the network that apps use | Press Add, Network, and wire it into a group of apps, or into a VPN profile. |
| Join several networks | Press Add, Combine networks ([more](#networks-and-combine)). |
| Rename a node | Click its name. A profile's own file keeps its name; clear the box to show that again. |
| Select several nodes | Drag a rectangle over them on the background. Shift or Ctrl adds to the selection, and Ctrl+A selects everything. |
| Move, duplicate or delete what is selected | Drag one of the nodes, right-click one, or press Delete. |
| Delete a whole row | Click "..." on one of its nodes, then Delete whole row twice. What another row uses stays. |
| Move around | Drag with the right or middle mouse button, or with the left one while you hold the space bar. The wheel works too (Shift for sideways, Ctrl to zoom). F fits everything. |
| Undo | Ctrl+Z |

- One profile can feed several groups of apps, and one Connect node can switch on several groups at once.
- Changes take effect at once, even while connected. Plug a running group into another profile and its apps move to that VPN.
- Unplugging a running group puts its apps back on your normal internet, and the bar at the bottom says so.
- Wires show what is going on: amber dashes while connecting, dots while there is traffic, and a broken wire when the VPN is lost.
- Animations stop when nothing is happening, and follow Windows' "Animation effects" setting.

## Kill switch

From the moment you press Connect until you turn the VPN off, its apps only have internet through the VPN. They never fall back to your real IP address:

| If | Then its apps |
|---|---|
| The VPN drops | wait until it is back. OpenXNode reconnects by itself. |
| The VPN can't connect | stay offline until you press Try again or Turn off, or choose another file. |
| OpenXNode crashes or is ended | are blocked by Windows itself, until you open OpenXNode again or restart Windows. OpenXNode then switches the same VPNs on again. |
| OpenXNode restarts for an update | are blocked until the new version is connected. |

- Other VPNs and other apps are not affected, and devices on your own network stay reachable.
- Quitting OpenXNode yourself turns its VPNs off, so its apps go back to your normal internet.
- While OpenXNode isn't running, Windows may still look up site names for a blocked app. The app can't reach those sites.
- With the kill switch off in Settings, apps go back to your normal internet if their VPN can't connect or OpenXNode crashes. An app whose VPN drops still waits.

## Multi-hop

A Multi-hop node sends one VPN through another. The first server knows your IP address but not the sites you visit, and the last one knows the sites but not your IP address. Sites see the address of the last one.

- Wire two or more profiles into it. The arrow moves a profile up, and the last one in the list is the one that sites see.
- The profiles connect one after the other. If one of them fails, everything behind it waits.
- Apps always go through all of them, even those that pick a network adapter themselves, as torrent programs do.
- It is as slow as the slowest server on the way, and each one adds its delay.
- A profile in a Multi-hop node can also have apps of its own. With the same Connect node, both share one VPN.
- The servers must give this PC different addresses. If two give the same one, OpenXNode connects again by itself to get another.

## Profile library

The library shows all the profiles in a folder on GitHub, and gets those that you want. Press **Library** and paste a link, such as `github.com/name/profiles/tree/main/asia`.

- Click a profile to put it on the canvas, or drag it to where you want it. It is saved on this PC first.
- The arrow at its end only saves it, and **Download all** saves everything in the folder. A check mark means that it is on this PC, where it works without GitHub.
- The search narrows the list down, and **Download** then gets what it found.
- It also takes a link to one `.ovpn` file, or a folder on this PC such as `C:\VPN`. Dropping such a folder on the window does the same.
- Each file is checked before it is saved. Pages that aren't profiles are refused, and scripts in a profile never run.
- Saved profiles are in `%APPDATA%\OpenXNode\library`.

What it can't do:

- Private folders. OpenXNode doesn't sign in to GitHub.
- More than the first 1000 things in one folder, because GitHub's page lists no more. Subfolders are separate.
- Tell you whether a server can be trusted, or still works. **Whoever runs a VPN server can see which sites its users open**, so be careful with profiles from strangers.

If you share profiles yourself: most have a private key inside, and some a password. In a public folder, everyone can use them.

## Networks and Combine

A **Network** node is one of this PC's own networks: Ethernet, Wi-Fi, a phone that shares its internet by cable, Wi-Fi or Bluetooth, or any other that leads to the internet. Wire it into a group of apps, and they use that network only. Wire it into a VPN profile, and that VPN goes out over it.

A **Combine** node joins up to 8 of them. Its button chooses how:

| Mode | What it does | Good for |
|---|---|---|
| All at once | Each new connection takes the network with the most room. | Many downloads at once |
| One per site | The same, but a site stays on one network. Very big sites may still get two. | Browsing, and sites with a sign-in |
| Backup | The first network in the list is used, and the next one only if it fails. | Work, calls and anything important |

In every mode, a network that fails is left out and the others take over. If it is unplugged, that happens at once. If it is still connected but its internet is dead, new connections get through after about 3 seconds, and after 7 at most everything is as quick as before. When it is back, it is used again.

### What Combine can and can't speed up

One connection always stays on one network. Only a special server on the internet could put a split one back together. In a test with networks of 4, 2 and 1 MB/s, six downloads at once got 7 MB/s together, two got 6, and a single one got 4. So:

| | Faster? |
|---|---|
| Torrents, and download managers that open several connections | **Yes**, close to the speed of all networks together |
| Several downloads at the same time, game downloads in Steam and the like | **Yes** |
| Opening web pages with many parts | A little |
| One file downloaded in a browser | **No.** It uses the speed of one network. |
| Streaming a film or music (YouTube, Netflix, Twitch) | **No**, mostly. A stream is one connection or a few. Two people watching at once may gain. |
| Video calls, voice calls | **No.** A call stays on one network. |
| Online games | **No.** It doesn't lower the ping either. |
| Live streaming and other uploads of one file | **No** |
| Wi-Fi and Ethernet of the same router | **No.** Both share one internet line, so they only help if the cable or the Wi-Fi itself fails. The Connect node tells you. |
| A VPN over a Combine node | **No.** A VPN is one connection. It is only a backup there. |

Also good to know:

- **When a network fails, what was running on it is cut off.** A connection can't move to another network. Most apps connect again by themselves: a page loads after a moment, and a call or a stream may stop for up to 7 seconds. A download in a browser may have to be resumed.
- **Sites can see more than one address of yours.** Some banks, shops and games then ask you to sign in again, or refuse. Use One per site or Backup for them.
- **It hides nothing.** Without a VPN, sites and your internet providers see what they always see, and the kill switch doesn't apply.
- Chosen apps use IPv4 only.
- A phone's internet may cost money. In the first two modes it is used like the others, and as a backup only if it is needed.
- To know whether a network works, OpenXNode asks 1.1.1.1 and 8.8.8.8 for a connection over it: every 2 seconds while it is in use and quiet, and every 15 seconds while it waits. That is less than 1 MB an hour. If a network blocks both, it counts as failed while another one answers.
- Windows may leave Wi-Fi off while a cable is plugged in. Connect it in Windows yourself, and it stays on.
- Virtual machines, WSL and devices on this PC's hotspot are not covered.

## The whole PC

A Whole PC node sends everything through its VPN, as an ordinary VPN program does:

- Every app uses it, and so do Windows itself, site lookups (DNS) and ping. An app in another group keeps the VPN of that group, and apps that you keep out use your normal internet. That also goes for apps that pick a network adapter themselves, as torrent programs do.
- The PC has no internet while the VPN is connecting, has dropped or has failed. Without the kill switch, your normal internet carries on until the VPN is connected.
- IPv6, and anything else that can't go through the VPN, is blocked while it is on. Ping works, but `tracert` only shows its last step.
- An app that you keep out still relies on Windows for a few things, such as checking certificates. Windows does those through the VPN.
- Only one VPN at a time can have the whole PC.
- Virtual machines, WSL and phones that use this PC's hotspot are not covered.

## Settings

Open them with the sliders button at the bottom right, Ctrl+comma, or the tray icon.

| Setting | What it does | At first |
|---|---|---|
| Kill switch | Keeps apps offline if their VPN can't connect or OpenXNode crashes ([more](#kill-switch)) | on |
| Start with Windows | Opens in the tray when you sign in, without the administrator prompt | off |
| Keep running in the tray | Closing the window leaves the app and your VPNs running. Quit from the tray icon. | on |
| Reconnect when it opens | Turns on the VPNs that were on last time | off |
| Notifications | Tells you when a VPN connects, drops or fails while you are doing something else | on |
| Animations | Moving wires and fades | on |
| Update automatically | Looks for a new release when the app opens and every 6 hours, and downloads it. It goes in when you quit or next open the app, so it never cuts off a VPN you are using. | on |

Starting with Windows and updating need the copy that Setup installed. Any other copy shows a link to the new version instead.

## Open one app through its VPN

A shortcut can open an app with its VPN and turn the VPN off afterwards, without the OpenXNode window. Click "..." on a group of apps and choose **Desktop shortcut**, or make a shortcut to `xnode.exe` yourself:

    "C:\Program Files\OpenXNode\bin\xnode.exe" "C:\Users\you\AppData\Local\Programs\Opera\opera.exe" /s

- The first time, it asks for the `.ovpn` file, remembers it on the canvas, and Windows asks for permission once. After that it needs no clicks.
- The app opens once the VPN is connected, never before. If the VPN fails, the app stays closed and you see why.
- When the app closes, the VPN goes off. OpenXNode closes too if the shortcut started it.
- The app gets no administrator rights.

In a terminal, if Setup added `xnode` to PATH:

| Command | What it does |
|---|---|
| `xnode opera` | Opens it, and shows a small window while it connects |
| `xnode opera /s` | The same, showing nothing unless something goes wrong |
| `xnode opera /profile C:\vpn\tokyo.ovpn` | The VPN to use the first time, instead of asking |
| `xnode firefox -- -private-window` | Passes on everything after `--` |
| `xnode /shortcut opera` | Puts a shortcut on the desktop |
| `xnode /off opera`, `xnode /off` | Switches off its VPN, or all of them |
| `xnode /status` | Shows what is on |

It takes a name that Windows' Run box knows, or a path. Exit codes: 0 done, 1 it didn't work, 2 cancelled, 3 wrong use.

## Good to know

- Site lookups (DNS) made for chosen apps go through the VPN, to the VPN's own DNS server or to 1.1.1.1 if it has none. Other apps' lookups stay on your normal connection. An answer Windows already has saved is shared by all apps.
- If you turned on encrypted DNS in Windows, nobody can tell which app a lookup is for. Those of single apps then use your normal connection, and only a Whole PC node takes them along. A browser's own secure DNS goes through the VPN.
- Names on your home network, such as `nas` or `tv.local`, are still looked up at home.
- Chosen apps use IPv4 only while the VPN is on. Devices on your own network stay reachable directly.
- Programs that a chosen app starts from its own folder use the VPN too.
- Scripts and plugins in a profile are ignored, because they would run as administrator.
- Up to 16 VPNs can run at once, and each Network or Combine node in use counts as one. An app can only use one of them at a time.
- Each VPN gets its own network adapter, "OpenXNode 1" and so on. It is made when you connect and removed when you disconnect, or at the next start if OpenXNode crashed.
- Torrent programs and a few others use every network adapter that they find. So they also use VPNs that you turned on for other apps, unless they are in a group themselves or a Whole PC node is on.
- Two servers may give this PC the same address. OpenXNode then tries a few times to get another one. If a server only ever gives that one, the two cannot run together.
- Some antivirus and game anti-cheat tools object to the WinDivert driver. It is unloaded when the last VPN disconnects.
- TAP (bridged) profiles are not supported.

## Build and test

`pwsh -File build.ps1` builds `dist\OpenXNode.exe`, and `build-installer.ps1` builds that and `dist\OpenXNode-Setup.exe`. `test.ps1` runs all the tests that need no VPN. `icon/make-icon.ps1` redraws the app icon.

Everything is written in [Blood](https://github.com/anomalyco/blood): the app, `xnode.exe`, the installer, their tests, and the tool that puts the installer together.

You need Windows 10 or 11, PowerShell 7, Node.js 22.15 or newer, and Visual Studio's C++ tools with the Windows SDK, whose libraries every Windows program is linked with. `pwsh -File get-tools.ps1` gets the rest: Blood 0.0.25, LLVM 23.1.7 and WinDivert 2.2.2, each checked before it is used.

### Building on Linux

`linux/get-tools.sh` and then `linux/build.sh` build the same programs on Ubuntu, without Windows and without Microsoft's libraries: `linux/functions.txt` says which part of Windows holds each function, and `linux/start.ll` starts a program. Trying them out still needs Windows.

### Making a release

On GitHub, open Actions, choose **Build and release**, press **Run workflow**, and type the new version (or leave it empty for the next one). GitHub then builds and tests it, installs and removes it on a clean PC, saves the new number in `package.blood`, and publishes the release. Installed copies pick it up by themselves. If any step fails, nothing is published.

It works the same way on a site that only has Linux, such as gitx. There it can't be tried out, so test it on Windows first.

Every push to `main` is built and tested the same way, without a release.

Anyone who can publish a release here can put a program on every PC that updates itself, so protect the GitHub account with two-factor sign-in.

| Path | What it does |
|---|---|
| `src/main.blood` | input, menus, undo, and keeping the VPNs in step with the wires |
| `src/graph.blood` | the nodes and wires: rules, saving and layout |
| `src/rope.blood` | how wires hang and swing |
| `src/state.blood`, `src/draw.blood` | what the window remembers, its motion, and its drawing |
| `src/shortcuts.blood` | opening one app through its VPN, for `xnode.exe` |
| `src/options.blood` | the choices in Settings |
| `src/profile.blood` | keeps only safe options from an `.ovpn` file |
| `src/native.blood` | what the canvas uses from the files below |
| `src/window.blood` | the window and drawing, without the graphics driver |
| `src/engine.blood`, `src/session.blood` | run OpenVPN and make the adapters |
| `src/match.blood`, `src/dns.blood` | find which app owns a connection, or asked for a site lookup |
| `src/networks.blood` | finds this PC's networks, and watches those that are in use |
| `src/library.blood`, `src/shelf.blood`, `src/fetch.blood` | the profile library: its links and lists, its panel, and downloading and saving |
| `src/route.blood`, `src/packets.blood`, `src/relay.blood` | move chosen apps' traffic to their VPN or network |
| `src/guard.blood` | the kill switch: Windows' own rules for when the app itself is gone |
| `src/update.blood` | finds, checks and starts new versions |
| `src/startup.blood` | starts the app without an administrator prompt: with Windows, or for a shortcut |
| `src/remote.blood`, `src/shortcut.blood` | the pipe to `xnode.exe`, and desktop shortcuts |
| `src/win.blood` | what they all share: Windows' functions, memory, text and files |
| `src/xnode.blood`, `src/open.blood` | `xnode.exe` |
| `src/setup.blood`, `src/install.blood` | the installer and uninstaller |
| `src/pack.blood` | puts the files into the installer when it is built |
| `linux/` | the same build on Linux |
| `src/guest.blood`, `src/lower.blood` | stand-ins for the test with a real VPN, `setup/try-shortcut.ps1` |

## Privacy

No account, no ads, no statistics. [What stays on your PC and what doesn't](PRIVACY.md).

## License

OpenXNode is free software under the [GNU General Public License, version 3](LICENSE).

It uses [WinDivert](https://github.com/basil00/WinDivert), which has its own license (LGPL-3.0 or GPL-2.0), and runs [OpenVPN](https://openvpn.net/community/) as a separate program. OpenXNode is not made or endorsed by OpenVPN Inc.
