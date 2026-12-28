# PS4 Notepad

A lightweight text editor homebrew application for PlayStation 4, built with OpenOrbis and SDL2.

## Phase 1 scope

- Create a new document.
- Type and edit text with a USB keyboard.
- Open existing text files by entering their path.
- Save and Save As.
- Delete selected text and select all.
- Copy and paste selections within the application.
- Basic cursor navigation, Home/End, Backspace and Delete.
- Wrapped text and automatic vertical scrolling.
- Unsaved-change confirmation before New, Open or Exit.
- DualShock 4 navigation for the toolbar and dialogs.

## Storage

By default, documents are saved in:

\`/data/PS4-Notepad/\`

The Open dialog accepts either an absolute path or a filename in that folder. Save As accepts a filename (the \`.txt\` extension is added when omitted) or an absolute path.

Phase 1 currently limits a document to 4 MiB. Copy/paste uses the application's internal clipboard; system-wide clipboard integration is not part of Phase 1. Text entry requires a USB keyboard. The controller can navigate the toolbar and dialogs.

## Build

Use an OpenOrbis PS4 Toolchain installation that includes the SDL2 sample and set \`OO_PS4_TOOLCHAIN\` to its root directory.

\`\`\`sh
make
\`\`\`

The Makefile reuses the OpenOrbis SDL2 sample's VeraMono font, package icon, rights module and required PRX modules. It creates the PKG named:

\`IV0000-NTPD00001_00-PS4NOTEPAD000000.pkg\`

## Open-source components and attribution

The SDL2 startup, software-renderer setup, FreeType module-loading pattern and package layout are based on the OpenOrbis PS4 Toolchain SDL2 sample:

- https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/tree/master/samples/SDL2
- SDL2 PS4 port: https://github.com/OpenOrbis/SDL-PS4

The VeraMono font is provided by the OpenOrbis sample assets and is distributed under the Bitstream Vera Font License. The required font notice is included in \`assets/fonts/VeraMono-LICENSE.txt\` and in the application package.

This project is licensed under GPL-3.0-or-later. See [LICENSE](LICENSE).

## Testing status

This is the Phase 1 implementation branch. A successful GitHub commit or CI build does not mean the application has been tested on a physical PS4. Hardware validation is required before Phase 1 can be marked complete.

## Rendering credits

- SDL-PS4 GPU rendering backend: [bucanero/SDL-PS4](https://github.com/bucanero/SDL-PS4), used by [AldySan/ps4_remote_pkg_installer_nextgen](https://github.com/AldySan/ps4_remote_pkg_installer_nextgen). The glyph-texture caching approach is adapted from that project's renderer-friendly font drawing design.
