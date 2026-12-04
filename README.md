# Milla

[![CI](https://github.com/Destiouj/aura/actions/workflows/ci.yml/badge.svg)](https://github.com/Destiouj/aura/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Destiouj/aura)](https://github.com/Destiouj/aura/releases)
[![License: MIT](https://img.shields.io/github/license/Destiouj/aura)](LICENSE)

> **Fork note (`Destiouj/aura`):** **Milla** is a fork of [matjam/aura](https://github.com/matjam/aura) for Mac OS 9 that adds embedded QuickTime 6 HTTP MP4/H.264/AAC video streaming (using [smithwicks-red/h264-classic](https://github.com/smithwicks-red/h264-classic)) and publishes plain-HTTP Mac OS 9 downloads at **http://os94ever.arph.org/**.

A lightweight web browser for retro computers and legacy operating
systems, with its engine written from scratch in portable C: HTML parser,
CSS, layout, rasterizer and networking. It uses two third-party
libraries, QuickJS-ng for JavaScript and Mbed TLS for TLS.

![Aura on Mac OS 9.2.2 showing Wikipedia's Kookaburra article](docs/images/aura-kookaburra.png)

Aura's first platform is Mac OS 9 on PowerPC. The goal is a browser that
lets old machines use today's web, with each port looking and behaving
like a native application of its system.

Aura also builds for mainstream systems. These ports exist to help
development, not to compete with modern browsers: they let the engine be
tested, debugged and compared against other browsers on a current
machine, so that what works there can be made to work on the old one.

| Platform | Kind | Status |
|---|---|---|
| Mac OS 9.1 to 9.2.2 on PowerPC | legacy | in development, released |
| Linux with GTK4 | mainstream, for testing | in development, `.deb` and AppImage |
| Amiga with an accelerated 68k processor | legacy | planned |
| macOS 11 or later | mainstream, for testing | in development, universal zip from CI |

Aura is in early development. It loads web pages over HTTP and HTTPS
(TLS 1.3 and 1.2), runs JavaScript, keeps cookies, blocks trackers with
downloaded blocklists, and downloads files. Many sites do not work yet.

## AI use disclosure

Aura was written almost entirely with AI (Anthropic's Claude), working
under my direction. I am not writing a browser engine by hand for an
operating system from 1999: that would be crazy. The HTML parser, CSS,
layout, painting, fonts, image decoders, networking and the Mac OS 9
application were all written that way, against the web standards and
Apple's old documentation, and then tested until things held up.

Does it work? It loads real sites, as the screenshot shows. Everything
here was tested with a few hundred automated test areas on a modern
machine, with fuzzers on the parsers, and in an emulator (QEMU) running
Mac OS 9.2.2. What has not happened yet:

- It has not run on a real Mac.
- It has not been used day to day for any length of time.
- Nobody has reviewed the code for security.

Every effort has been made to make Aura a secure browser: it checks
certificates, speaks TLS 1.3, treats everything a server sends as
hostile, and its parsers are fuzzed. But it is effectively vibecoded,
and it reads whatever a web server sends it on a system with no memory
protection. So you might want to do some auditing of your own before
you use it for sensitive tasks. It may eat your dog, copy your homework
or burn your house down. No warranty; see `LICENSE`.

I am fine with vibecoded, or whatever other name you like, as long as
it works and breaks nothing. If you try it on real
hardware, I would like to hear how it went, good or bad: please open an
issue. `CONTRIBUTING.md` says what is most useful to report.

## Performance

This is a browser written to use the modern web on machines that are
over 20 years old. Some things are just not going to work well.

Websites with highly unoptimized JavaScript will be slow to load and
use. Aura has web tracker blocking built in to help with that, because a
large share of slow page loads comes from third-party tracking.

That said, even well optimized sites are just heavy, so do not expect
Google Docs or Gmail to work well, if they work at all. They expect to
run on machines with 8 GB or more of RAM, not machines with 256 MB.

So your mileage may vary. We do as much as we can to optimize for
memory and CPU, but there is only so much we can do there.

## Video Streaming (Mac OS 9)

Milla embeds QuickTime 6's `MovieController` directly inside the browser window for `http://` MP4/MOV/M4A streams and `<video>` elements:

- **Direct `http://` `.mp4` / `.m4v` / `.mov` / `.m4a` links:** Fetches only the remote `moov` box (skipping `mdat` via HTTP `Range`), rewrites it into a QuickTime 6 reference movie (`url ` data references + QuickTime v1 `mp4a` `wave`/`esds` audio, with explicit HE-AAC downgraded to its AAC-LC core), and streams inside the tab.
- **HTML5 `<video>` elements:** Renders a Play overlay on `<video>` boxes and streams inline inside the page when clicked.

**Requirements for H.264 + AAC / Opus playback:**
- **QuickTime 6.0.3** for Mac OS 9 (stock Mac OS 9.2.2 ships with QuickTime 5.0.2, which cannot parse MP4/AAC).
- **H264-Classic 1.0** (`H264 Decoder 1.0` + `AVCDecLib` placed in `System Folder:Extensions`), available on the plain-HTTP download portal below or from [smithwicks-red/h264-classic](https://github.com/smithwicks-red/h264-classic).
- **Opus Decoder 1.0** (`opus-sdec/`, single-file QuickTime 6 `'sdec'` component powered by fixed-point [libopus 1.5.2](https://opus-codec.org/) placed in `System Folder:Extensions`), for lighter Opus audio tracks in `.mp4`/`.mov`/`.m4a`.

## Download

- **Plain HTTP portal (for Classic Mac OS 9 browsers):** **http://os94ever.arph.org/** — hosts the latest Milla `.hqx` / `.sea.bin` builds alongside the `H264-Classic 1.0` setup files over plain `http://` (works in IE 5, Netscape, Classilla, and MacSurf).
- **GitHub Releases:** [Destiouj/aura releases](https://github.com/Destiouj/aura/releases) (upstream: [matjam/aura](https://github.com/matjam/aura/releases)).

For Mac OS 9, each release has one self-extracting archive in two forms:

- `Milla-VERSION.hqx`, BinHex text, which survives any transfer. Decode it
  on the Mac with StuffIt Expander (part of Mac OS 9).
- `Milla-VERSION.sea.bin`, MacBinary, for tools that keep resource forks.

Either gives the application "Milla VERSION Installer". Open it on Mac OS
9.1 to 9.2.2 and choose where the Milla folder goes. The folder holds
Milla, its fonts, the root certificates and the licences (Milla's own is
MIT, in `Licences`). The fonts cover Chinese, Japanese and Korean text. The build of every
commit is attached to its
[CI run](https://github.com/Destiouj/aura/actions/workflows/ci.yml) in the
same two forms.

For Linux, each release has a `.deb` and an AppImage. Both need GTK 4.12
or later installed from your distribution. `docs/gtk.md` describes the
port.

For current macOS, every CI run has a universal `Aura-VERSION-macos.zip`.
It is not notarized: Control-click the application and choose Open the
first time. `docs/cocoa.md` describes the port.

## Build

To build and test on the development machine, then build the Mac OS 9
application, run:

```bash
./build.sh
```

The Mac OS 9 build needs Retro68's PowerPC toolchain. To install it in
`~/.local/opt/retro68`, run `toolchain/build.sh`. To use one you already
have, set `RETRO68` to its folder. `docs/building.md` has the details,
and `CLAUDE.md` names the document for each part of the code.
`docs/porting.md` describes how Aura is divided between the shared engine
and each platform, for anyone adding a port.

The build leaves the application in `build/ppc/dist/Milla`, beside a
`Fonts` folder, a `Licences` folder and `aura-roots`, the certificate
authorities HTTPS trusts (Mozilla's root set), and packs that folder as
`build/ppc/dist/Milla-VERSION.hqx` and `Milla-VERSION.sea.bin`. Keep the
folder's files together; without `aura-roots` no HTTPS site loads. Milla needs Open Transport with TCP/IP
configured. In the fonts folder: Aura draws pages with your
system's fonts first and uses these open source fonts (Liberation-based
Aura Sans, Serif and Mono, Inter, DejaVu Sans, Noto Sans SC and KR for
Chinese, Japanese and Korean, Noto Emoji and the colour emoji font
Twemoji Mozilla) for families and characters the system lacks.
Each font's licence is in its folder; `assets/fonts/README.md` lists their
sources. Pages can also bring their own fonts with `@font-face` (WOFF2,
WOFF or TrueType, variable fonts included).

## Licence & Credits

Aura's own code is under the MIT licence; see `LICENSE`. QuickJS-ng,
Mbed TLS (Apache-2.0), the bundled fonts, the root certificates and the Public Suffix
List keep their own licences: see `third_party/README.md`,
`assets/fonts/README.md` and Aura's About box.

H.264 QuickTime 6 video support and the `moov` reference-movie / `mp4a` rewriter (`src/media/mp4ref.c`, based on `H264Stream.c` / `MP4Fix.c`) are credited to **Smithwicks** ([smithwicks-red/h264-classic](https://github.com/smithwicks-red/h264-classic) — MIT for `H264Stream`/`MP4Fix`/`H264 Decoder 1.0`, LGPL 2.1+ for `AVCDecLib`).
