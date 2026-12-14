# Native browser

The browser and its network worker are freestanding echOS programs.
The window server still owns the framebuffer and GPU. The programs have
no host service requirement. Use legacy VirtIO Ethernet or Intel E1000 with DHCP,
an accurate UTC hardware clock and an x86-64 CPU with SSE2 and RDRAND.

## Build and launch

```sh
# Set this first if the rootless tools are in the checkout
export ECHOS_TOOLS="$PWD/.echos-tools"
make live-iso
ECHOS_NET=1 ECHOS_DISK=none ECHOS_ISO=build/echOS-Live.iso scripts/run-qemu.sh bios
```

Use `uefi` for UEFI and `ECHOS_GPU=1` to enable the optional VirtIO GPU.
The QEMU runner requests RDRAND by default. Set `ECHOS_CPU` to override
its CPU model. Open Browser with Ctrl+Space, then Ctrl+L to enter an
address. Bare hostnames use HTTPS. See the [desktop guide](../DESKTOP_USER_GUIDE.md#browser).

## Transport and lifetime

The original SYS_HTTPGET (67) remains available. New native calls use
the same negative errno convention and checked kernel copies.

| Number | Call | Contract |
|---|---|---|
| 68 | SYS_RANDOM | Supply 1–64 bytes from hardware, or fail. No time-based fallback. |
| 69 | SYS_RTC | UTC Unix seconds from a consistent CMOS snapshot, assuming 2000–2099. |
| 70 | SYS_TCP | Open one process-owned IPv4 stream on port 80 or 443, send, nonblocking receive, close. |
| 71 | SYS_POLL | Wait for a bitmask of TCP data or termination, pipe bytes or EOF, and queued GUI messages. |

`poll(events, pipe_fd, timeout_ticks)` probes immediately for a zero
timeout. A window-only wait parks on the caller's message queue until
delivery, a signal or the deadline. Mixed and network waits check once
per scheduler tick (10 ms). None consume events. The graphics server
retains its own input wait. TCP uses a 32 KiB circular receive buffer
and advertises at most 8 KiB at a time to limit packet bursts.
This API targets the single TCP endpoint, not POSIX arrays of sockets.

BROWSER.ELF starts FETCH.ELF with a request pipe and a response pipe.
Connect, DNS, TLS and acknowledged sends can block the worker. The UI
polls for pipe or window readiness, drains bounded chunks and reaps
workers without a blocking wait. Navigation cancels the previous job.
The kernel releases stream ownership on close, exec and process reap.
The browser fetches up to four same-origin image references sequentially.
A scratch mapping bounds decoder memory. Decoded RGBA buffers belong to
the current page and are unmapped on navigation and close. The bundled
font is the only font parsed. Text masks and pixels are clipped to the
client surface. Partial presents use client-relative rectangles validated
by the server. Legacy zero-sized presents still damage the entire client.

## Protocol limits

BearSSL uses TLS 1.2, ECDHE with AEAD, SNI, hostname and chain checks and
13 trust anchors from ISRG, Google Trust Services, DigiCert and Amazon.
There is no insecure mode, certificate revocation service or TLS 1.3.
Unrecognized issuers, IP literals over HTTPS, missing entropy and
invalid clocks can prevent a connection. HTTP remains unencrypted.
Avoid sensitive information on this experimental system.

The client uses HTTP/1.0 GET with identity encoding, supports fixed-length
and basic chunked replies, and allows five redirects (301, 302, 303, 307,
308). HTTPS downgrades are refused. Network responses including headers
are capped at 128 KiB, local text at 32 KiB. There is no JavaScript, cookie
jar, forms, compression or full Unicode support. The single-column layout
supports headings, paragraphs, lists, clickable links, image references
and a subset of inline style declarations. Use integer pixel values for
font-size, margin and padding and six-digit hex colors for color and
background-color. PNG and JPEG inputs are limited to 1024 pixels per
dimension. There is no external stylesheet engine.

## Verification

`make test-web` needs the normal ISO/QEMU tools, Python with Pillow and
cryptography, OpenSSL, and permission to bind 127.0.0.1 port 443.
It generates a short-lived CA in a temporary directory and builds an
isolated image under `build/web-test`. Only that worker includes the
test anchor and synthetic host mapping. Never distribute the test ISO.

The test boots BIOS with VirtIO networking and GPU, then UEFI with
an Intel 82545EM and software rendering. It opens the local guide, loads
a 48 KB TLS response through two redirects and checks CSS, antialiasing,
PNG/JPEG colors, find highlights and scrolling in screenshots. It rejects
a wrong hostname, types and cancels during a delayed GET, then opens a
new stream for a chunked response. Run `make test-web-unit` separately
for URL resolution, origin checks and clock conversion.
It requires successful GPU present, reset and recreation in the GPU case.
The fixture uses a loopback server. This test does not establish public
website compatibility.

![TLS rendering fixture](screenshots/gfx-https.png)

## Vendored dependencies

* BearSSL 0.6, MIT license in `third_party/BearSSL-LICENSE`.
  [Debian source archive](https://deb.debian.org/debian/pool/main/b/bearssl/bearssl_0.6+dfsg.1.orig.tar.xz)
  is pinned by SHA-256 in scripts/build-tls.sh. The normal build needs
  tar, xz, sha256sum, ar, xargs and GCC. It requires no network access
  for the browser dependencies.
* [stb_image 2.34 and stb_truetype 1.28](https://github.com/nothings/stb)
  include their licenses in the vendored headers. Liberation Sans is
  included under user/assets/OFL.txt.
* user/web/roots.inc contains the public subject names and keys generated
  from the Debian Mozilla CA bundle. To refresh the selected anchors
  with Python cryptography installed, run this in Bash from the repo root.

```bash
python3 scripts/web-roots.py /usr/share/ca-certificates/mozilla/{ISRG_Root_X*,GTS_Root_R*,DigiCert_Global_Root*,Amazon_Root_CA_*}.crt > user/web/roots.inc
```
