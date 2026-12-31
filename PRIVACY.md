# Privacy policy

From version 0.1.0, 28 December 2026.

OpenXNode has no account, no ads and no statistics. Nobody but you learns which apps, VPNs or websites you use from it, and the project has no server of its own.

## What stays on your PC

- Your canvas and settings: the names, the places of your `.ovpn` files and of the apps you chose. They are in `%APPDATA%\OpenXNode`, with up to 30 earlier copies.
- Canvas files (`.xnode`) that you save, wherever you put them. They hold your VPN profiles and are encrypted, but without a password: anyone who has such a file and OpenXNode can open it.
- The profile library: the links you added, their lists, and the profiles you saved. They are in the `library` folder there.
- Your VPN's username and password, only if you tick the box to remember them. Windows keeps them in its Credential Manager.
- To send the right traffic to the right VPN, OpenXNode sees which app opens which connection and looks up which name. It uses this at that moment and saves none of it.

- The names of the Wi-Fi networks around you, only while you have their list open. They are not saved. A Wi-Fi password that you type goes to Windows, which keeps it.

Uninstalling keeps your canvas, settings, profile library and saved sign-ins unless you tick the box to delete them.

## What goes over the internet

| When | To whom | What |
|---|---|---|
| A VPN is on | Your VPN provider | The traffic of the apps you chose, or of the whole PC if you chose that, with the site lookups. Also that of apps that use the VPN's network adapter by themselves, as torrent programs do. Your provider's own privacy policy applies. |
| A VPN is on and names no DNS server | Cloudflare (1.1.1.1), through the VPN | The same site lookups |
| Apps have a DNS server node | The server that you chose | Those apps' site lookups. They go through the apps' VPN if they have one, and otherwise the server sees your IP address with them. The servers in the app's list are then asked encrypted. |
| A DNS server that you typed is on, without a VPN | 203.0.113.53, which belongs to nobody | The question for example.com, every 5 minutes, to see whether your network answers in the place of other servers |
| When the app opens and every 6 hours, unless you turn off **Update automatically** | GitHub | A request for the newest version, and for the file if there is one. Like every web request, it shows GitHub your IP address. |
| You open a GitHub link in the profile library, or save a profile from it | GitHub, or the site of the link | A request for that folder or file. Like every web request, it shows them your IP address. |
| Apps use a Network or Combine node | The sites they open, over the networks you chose | Their usual traffic, without a VPN. Sites can see the address of each network that is used. |
| A Combine node is on | Cloudflare (1.1.1.1) and Google (8.8.8.8) | An empty connection over each of its networks every few seconds, to see whether it works. Site lookups go to 1.1.1.1 if a network names no DNS server. |
| Setup runs and OpenVPN is missing or old | openvpn.net | A download of OpenVPN |

Everything that apps outside your VPNs do is left alone.

## Questions

[Open an issue](https://github.com/sabbirdj/OpenXNode/issues) on GitHub.
