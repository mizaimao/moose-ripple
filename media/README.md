# media

Images for the project README.

Used by README.md and docs/snow-leopard/README.md. The PNGs come from the M5 paired captures, the GIFs are
real-time recordings of the display:

| File | Shows |
|---|---|
| `dashboard-ripple-utm.gif` | The Calculator widget added to the Dashboard on moose-ripple: the ripple, in Snow Leopard in a UTM window on an Apple-silicon Mac, recorded from the Mac's screen (GIF, 880 px wide, 5 s, made with tools/gifmake). On the main page and in docs/snow-leopard/README.md. |
| `dashboard-vnc.webp` | The Dashboard with widgets on moose-ripple, in Proxmox's VNC console (WebP, 1600 px wide). The README's first picture. |
| `menubar-compare.webp` | The menu bar twice: Apple's software rendering above, moose-ripple's translucent one below. |
| `dashboard-widget-drop-ours.gif` | A widget added to the Dashboard on moose-ripple: the ripple. Recorded through QEMU's VNC server on the Proxmox host. Next to the software one, on the main page and the Snow Leopard page. |
| `dashboard-widget-drop-software.gif` | The same with Apple's software rendering. |
| `gears-menu-bar.webp` | gl-gears running in a window, with the translucent menu bar in the same shot. |
| `real-racing-2-utm.webp` | Real Racing 2 in a race, in the UTM window on an Apple-silicon Mac: a screenshot of the host, cropped to the window (WebP, 1280 px wide, transparent corners). |


Capture rules: a clean guest user account (new user, default wallpaper, no network shares, no
personal files or apps visible). Screenshots of the development VMs stay in the git-ignored
`docs/re/img/`.
