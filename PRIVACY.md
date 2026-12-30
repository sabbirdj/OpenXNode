# Privacy policy

From version 0.1.0, 28 December 2026.

OpenXNode has no account, no ads and no statistics. Nobody but you learns which apps, VPNs or websites you use from it, and the project has no server of its own.

## What stays on your PC

- Your canvas and settings: the names, the places of your `.ovpn` files and of the apps you chose. They are in `%APPDATA%\OpenXNode`.
- Your VPN's username and password, only if you tick the box to remember them. Windows keeps them in its Credential Manager.
- To send the right traffic to the right VPN, OpenXNode sees which app opens which connection and looks up which name. It uses this at that moment and saves none of it.

Uninstalling keeps your canvas, settings and saved sign-ins unless you tick the box to delete them.

## What goes over the internet

| When | To whom | What |
|---|---|---|
| A VPN is on | Your VPN provider | The traffic of the apps you chose, or of the whole PC if you chose that, with the site lookups. Also that of apps that use the VPN's network adapter by themselves, as torrent programs do. Your provider's own privacy policy applies. |
| A VPN is on and names no DNS server | Cloudflare (1.1.1.1), through the VPN | The same site lookups |
| When the app opens and every 6 hours, unless you turn off **Update automatically** | GitHub | A request for the newest version, and for the file if there is one. Like every web request, it shows GitHub your IP address. |
| Setup runs and OpenVPN is missing or old | openvpn.net | A download of OpenVPN |

Everything that apps outside your VPNs do is left alone.

## Questions

[Open an issue](https://github.com/sabbirdj/OpenXNode/issues) on GitHub.
