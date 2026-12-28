# Aqua Voice for Omarchy

Voice dictation with a native Omarchy panel, a floating recording overlay, and automatic paste.

**Unofficial community project. The Aqua Voice team is working on an official Linux client.** Requires an Aqua Voice account.

<img src="preview.png" alt="Aqua Voice settings panel" width="640">

<details>
<summary>Recording overlay</summary>

![Recording overlay](assets/recording-overlay.png)

</details>

## Backend 1.1.1

The resident service and its control client are native Blood executables built from the same source. Blood owns the session lifecycle, hotkeys, audio framing, timeouts, recovery decisions and final delivery. A C adapter uses GLib and libsoup 3 for Linux I/O and verified WebSocket connections. The same native binary handles desktop commands, settings, authentication, history and HTTP recovery. No Bun, Node.js or Electron installation is required.

## Install directly from Git

**No marketplace listing is required.** Omarchy can install this plugin straight from its GitHub repository.

Requires Omarchy with Lua Hyprland bindings, PipeWire, and a working Secret Service keyring.

Install [Blood 0.0.20](https://github.com/anomalyco/blood/releases/tag/v0.0.20) for compilation. The compiler is pre-alpha and newer versions may change syntax. Required Arch packages include `libsoup3`, `glib-networking`, `base-devel`, `glib2-devel`, `pkgconf`, `jq`, `wl-clipboard`, `pipewire-audio`, `libsecret`, and `xdg-utils`.

Run:

```bash
omarchy plugin add https://github.com/Frank-III/omarchy-aqua-voice.git --enable
```

Click the Aqua bar icon, review the setup summary, then **Install and enable**. If another app handles Aqua login links, an unchecked option lets you switch them to this client. Missing dependencies appear in the panel.

Terminal alternative: `bash ~/.config/omarchy/plugins/frankmi.aqua-voice/install.sh`.

## Use

1. Open **Aqua Voice** from App Finder or the bar.
2. Sign in under **Account**.
3. Choose your microphone and shortcut under **Settings**.
4. Double-tap to record; tap once to finish and paste. **Escape** cancels.

Aqua targets the focused window when you stop recording. If you change windows while the transcript is being prepared, Aqua leaves the text on the clipboard. Use Super+V to paste it. If the clipboard cannot be confirmed, the transcript remains available in the Aqua panel.

The panel also has start/finish buttons. The microphone picker affects Aqua only; **System default** follows your desktop input. **Dictionary** manages words, replacements, and writing instructions; **History** keeps your last 20 dictations.

Global shortcuts require read access to keyboard devices in `/dev/input/`. The `input` group can provide this, but grants access to other keyboard events too. Access is never granted automatically; panel buttons work without it.

Preferences live in `~/.config/aqua-voice/settings.json`; previous `~/.config/Aqua Voice/settings.json` files are never changed by the default client.

Audio goes to Aqua for transcription and is not saved locally. Login uses the keyring. Browser callbacks use D-Bus and stdin rather than process arguments; realtime authentication uses an Authorization header, not a URL token. Browser callbacks require direct desktop-portal/D-Bus support (current Chromium-based browsers). Setup refreshes activation and migrates this plugin’s old portal entry. Generic xdg-open callback launching is not supported. **Privacy Mode** stops new local history entries.

## Update

Run while not dictating:

```bash
omarchy plugin update frankmi.aqua-voice
cd ~/.config/omarchy/plugins/frankmi.aqua-voice
./install.sh
systemctl --user restart aqua-voice.service
```

The Blood compiler is only needed when installing or rebuilding.

## Remove

Sign out in **Account** first to remove your saved login, then:

```bash
systemctl --user disable --now aqua-voice.service
omarchy plugin remove frankmi.aqua-voice
```

To restore a replaced login handler, run `aqua-voice-control restore-login-handler` before removal. It preserves any newer handler choice you made.

This leaves local settings/history, backend files in `~/.local/lib/aqua-voice`, the control script, and desktop entries in place.

## Troubleshooting & development

```bash
aqua-voice-control status
journalctl --user -u aqua-voice.service -n 50 --no-pager
(cd backend && blood test && blood check && blood lint && blood build --release --opt z -o aqua)
python -m unittest discover -s tests
omarchy plugin validate .
```

[Implementation notes](AQUA_UI.md) · [Release checks and known limits](RELEASE_CHECKLIST.md) · [MIT license](LICENSE)

Thanks to the [Aqua Voice team](https://aquavoice.com) for building Aqua Voice and providing protocol guidance and feedback that helped improve this community client.

Aqua Voice branding belongs to Aqua Voice; the orb comes from [their website](https://aquavoice.com/images/icons/orb-128.png).

## Compact release

Run `./scripts/package.sh` from a Git checkout to build a versioned archive in `dist/`. It contains the QML plugin, icon, backend, helper sources, installer, desktop files and license. The installer compiles the daemon locally and uses the system’s Quickshell. No standalone JavaScript files or browser runtime are bundled. Screenshots, tests and development files stay in the repository.

For a fresh manual installation, extract the archive into `~/.config/omarchy/plugins/` and enable `frankmi.aqua-voice` in Omarchy. Follow the same backend setup steps as above. Keep using Git updates for Git installations. Never unpack over a customized plugin.
