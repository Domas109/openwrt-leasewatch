# leasewatch

A small C program for OpenWrt that watches dnsmasq's DHCP lease file and reports changes as syslog events. It runs as a procd service, is configured with UCI and writes the active leases to `/var/run/leasewatch.state`.

Tested on OpenWrt 25.12.6 (x86-64, VirtualBox).

## How it works

- Every N seconds it reads the lease file (default `/tmp/dhcp.leases`). Each line is `<expiry> <mac> <ip> <hostname> [<clientid>]`.
- Expired leases are ignored; expiry `0` means the lease never expires. Malformed and duplicate lines are skipped.
- It compares the leases with the previous poll and logs an event to syslog (`logread -e leasewatch`):

| Event    | Meaning                                                   |
| -------- | --------------------------------------------------------- |
| `add`    | A new lease appeared, or its IP, MAC or hostname changed  |
| `renew`  | Same IP, MAC and hostname, but the expiry time changed    |
| `remove` | The lease disappeared before its expiry time              |
| `expire` | The lease reached its expiry time                         |

- In service mode it writes the lease table to a temp file and renames it, so a reader never sees a half-written file. The header's `updated=` timestamp doubles as a heartbeat.
- The first poll only sets a baseline, so existing leases do not produce events at startup.
- If the lease file is missing it starts empty and picks the file up later.
- On stop it removes the state file and logs `stopping`.

## Project layout

```
Makefile                     OpenWrt package Makefile (used by the SDK)
src/leasewatch.c             the program
src/Makefile                 plain Makefile for building on Linux / WSL
files/leasewatch.init        procd init script  -> /etc/init.d/leasewatch
files/leasewatch.config      UCI config         -> /etc/config/leasewatch
screenshots/                 OpenWrt test screenshots
```

## Build and install (OpenWrt SDK)

The repo is an OpenWrt package. The SDK cross-compiles it for the router's target and packs the binary, init script and config into one package. OpenWrt 25.12 uses apk, so the result is an `.apk` file.

Use the SDK for the same release and target as the router (`cat /etc/openwrt_release`), for example `openwrt-sdk-25.12.6-x86-64_gcc-14.3.0_musl.Linux-x86_64.tar.zst` from [downloads.openwrt.org](https://downloads.openwrt.org/releases/).

On Ubuntu, install the host tools first:

```sh
sudo apt install build-essential libncurses-dev unzip zstd gawk python3 rsync file wget
```

Then cross-compile the package:

```sh
tar -xf openwrt-sdk-*.tar.zst
cd openwrt-sdk-*/
git clone <your-repo-url> package/leasewatch
make defconfig
make package/leasewatch/compile V=s
```

The package ends up in `bin/packages/x86_64/base/`. Copy it to the router and install it:

```sh
scp -O bin/packages/x86_64/base/leasewatch-*.apk root@192.168.56.2:/tmp/
ssh root@192.168.56.2 'apk add --allow-untrusted /tmp/leasewatch-*.apk'
```

`--allow-untrusted` is needed because the package is not signed with the official OpenWrt key. Then enable and start the service:

```sh
/etc/init.d/leasewatch enable
/etc/init.d/leasewatch restart
```

`/etc/config/leasewatch` is marked as a conffile: if you already changed it, `apk` keeps your version and puts the default next to it as `/etc/config/leasewatch.apk-new`.

## Build without the SDK

For a local test build, or a quick static binary for an x86_64 router:

```sh
make -C src           # normal gcc build for Linux / WSL
make -C src static    # static musl build (needs musl-tools)
```

## Usage

List active leases once, sorted by IP:

```sh
leasewatch
```

```text
IP              MAC               HOSTNAME                 EXPIRES
192.168.20.50   08:00:27:c5:d2:c4 guest-client             4102444800
192.168.20.51   52:54:00:12:34:56 laptop                   4102444800
192.168.20.52   aa:bb:cc:dd:ee:ff printer                  never
```

Print events in the foreground:

```sh
leasewatch -f -l /tmp/dhcp.leases -n 2
```

```text
add ip=192.168.20.51 mac=52:54:00:12:34:56 host=laptop expires=4102444800
renew ip=192.168.20.51 mac=52:54:00:12:34:56 host=laptop expires=4102448400
remove ip=192.168.20.51 mac=52:54:00:12:34:56 host=laptop expires=4102448400
```

Service settings live in `/etc/config/leasewatch` (`enabled`, `leasefile`, `statefile`, `interval`):

```sh
uci set leasewatch.main.interval='5'
uci commit leasewatch
reload_config
# or: /etc/init.d/leasewatch restart
```

The state file is tab-separated. The header has the version, update time and active count:

```text
# leasewatch v1 updated=4102444800 active=3
ip	mac	hostname	expires
192.168.20.50	08:00:27:c5:d2:c4	guest-client	4102444800
192.168.20.51	52:54:00:12:34:56	laptop	4102444800
192.168.20.52	aa:bb:cc:dd:ee:ff	printer	0
```

## Testing

OpenWrt version and board: `cat /etc/openwrt_release` and `ubus call system board`:

![OpenWrt version](screenshots/01-openwrt-version.png)

Installed package, files and UCI config:

![Package installed](screenshots/02-package-installed.png)

One-shot list: expired leases are filtered out, expiry `0` is shown as `never`, and rows are sorted by IP:

![One-shot list](screenshots/03-one-shot.png)

Running as a service: `logread -e leasewatch` shows events and the state file lists the active leases:

![Service events](screenshots/04-service-events.png)

Foreground mode: `leasewatch -f -l /tmp/dhcp.leases -n 2` while the lease file changes in another SSH session:

![Foreground mode](screenshots/05-foreground.png)

procd restarts the daemon after a crash (`kill -9` gives a new PID), and `reload_config` applies the new interval:

![Respawn and reload](screenshots/06-respawn-reload.png)

Clean stop: the service logs `stopping` and removes the state file:

![Clean stop](screenshots/07-clean-stop.png)

## What went wrong

- The lab LAN interface got `192.168.56.2/32` because the netmask was not set, so `scp` from Windows timed out. Setting `network.lan.netmask='255.255.255.0'` fixed it.
- The first install on the router still had an older build with a five-column state file. The SDK had an old copy of the package directory, so I unpacked a fresh copy, ran `make package/leasewatch/clean`, rebuilt and reinstalled it.
- The SDK used stale object files after unzipping over an existing package folder. Running the clean target before compiling fixed it.

## What I learned

- How a procd service is built: respawn, stderr, reload triggers and reading UCI options in the init script.
- Parsing dnsmasq's lease file in C and tracking changes between polls.
- Signals and clean shutdown, and atomic state updates with `rename()`.
- Cross-compiling an OpenWrt package with the SDK and installing it with `apk` on OpenWrt 25.12.
