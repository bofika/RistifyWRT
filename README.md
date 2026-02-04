# ristgw (OpenWrt RTMP/SRT → RIST gateway)

This project provides a small OpenWrt-friendly gateway that accepts RTMP or SRT ingest on the LAN, repackages to MPEG-TS (no transcoding), and sends to a remote MistServer over RIST with multi-link support (one peer per upstream interface).

Design choices:
- Ingest/mux via `ffmpeg` for maximum compatibility on constrained routers.
- RIST send via a tiny C sender (`ristgw_sender`) that reads TS from stdin and uses librist multi-peer APIs.
- UCI configuration (`/etc/config/ristgw`) and procd init service.
- Interface binding via `SO_BINDTODEVICE` on each RIST peer socket.

## File Tree

- `src/ristgw_sender.c`
- `scripts/ristgw`
- `scripts/ingest_ffmpeg.sh`
- `scripts/ingest_ffmpeg_udp.sh`
- `scripts/iface_util.sh`
- `openwrt/ristgw.init`
- `openwrt/ristgw.hotplug`
- `openwrt/ristgw.uci`
- `conf/ristgw.example.uci`
- `package/Makefile`

## Requirements

OpenWrt packages:
- `ffmpeg` (built with `librist` support is not required because we use librist directly)
- `librist`
- `ip` (ip-full) for interface inspection
- `libpthread`

## Quick Start (librist bonding)

1. Build and install `ristgw_sender` (librist sender binary). See "Build ristgw_sender".
2. Set `sender_backend` to `librist` and define one `config link` per uplink interface (interface names, not IPs).
3. Restart `ristgw`, then validate traffic on each interface with `tcpdump`.

## Final Cleanup + Validation Checklist

1. Disable policy routing (librist bonding does not need it).
2. Remove old policy routing rules and nft table entries.
3. Confirm only one pipeline is running.
4. Confirm both links carry traffic.

Suggested commands:

```
uci set ristgw.core.policy_routing='0'
uci set ristgw.core.policy_mark_ports='0'
uci set ristgw.core.policy_mark_daddr='0'
uci commit ristgw

/usr/bin/ristgw cleanup-rules
/etc/init.d/ristgw restart

ps w | grep -E 'ristgw_sender|ffmpeg|ingest_ffmpeg' | grep -v grep
tcpdump -i br-wan udp port 6002 -c 10
tcpdump -i eth1 udp port 6002 -c 10
```

## Build ristgw_sender

You have two options:

### Option A: Build on the router (if -dev headers are available)

```
opkg update
opkg install gcc make libc-dev librist-dev
scp src/ristgw_sender.c root@ROUTER:/tmp/
ssh root@ROUTER '
  gcc -O2 -Wall /tmp/ristgw_sender.c -lrist -lpthread -o /usr/bin/ristgw_sender
'
```

If `librist-dev` is not available, use Option B.

### Option B: Build with OpenWrt SDK in Docker (Linux toolchain)

```
SDK=/path/to/openwrt-sdk-24.10.2-<target>   # Linux SDK
PROJ=/path/to/GstreamerRIST

docker run --rm -it \
  -v "$SDK":/sdk \
  -v "$PROJ":/proj \
  -w /proj \
  ubuntu:22.04 bash -lc '
    apt-get update && apt-get install -y build-essential
    TOOLCHAIN=$(ls -d /sdk/staging_dir/toolchain-* | head -n 1)
    TARGET=$(ls -d /sdk/staging_dir/target-* | head -n 1)
    CC="$TOOLCHAIN/bin/aarch64-openwrt-linux-musl-gcc"
    $CC -O2 -Wall -I"$TARGET/usr/include" /proj/src/ristgw_sender.c \
      -L"$TARGET/usr/lib" -lrist -lpthread -o /proj/ristgw_sender
  '
```

Then copy `/proj/ristgw_sender` to `/usr/bin/ristgw_sender` on the router.

## Build (OpenWrt SDK)

1. Add this repo under your OpenWrt SDK tree as `package/ristgw`.
2. Enable packages:

```sh
make menuconfig
# Network -> ristgw
```

3. Build:

```sh
make package/ristgw/compile V=s
```

Artifacts will appear under `bin/packages/.../ristgw*.ipk`.

## Install (on router)

```sh
opkg update
opkg install ristgw
```

## Configuration (UCI)

Copy the example and edit:

```sh
cp /etc/config/ristgw /etc/config/ristgw
```

Example `/etc/config/ristgw` (librist bonding):

```
config core 'core'
    option ingest_type 'rtmp'
    option ingest_url 'rtmp://0.0.0.0:1935/live/main'
    option output_url 'rist://MIST_IP:6002'
    option sender_backend 'librist'
    option peer_params 'bandwidth=2560000&buffer-min=245&buffer-max=1000&rtt-min=40&rtt-max=500&reorder-buffer=60&congestion-control=1&keepalive=500'
    option param_bandwidth '2560000'
    option param_buffer_min '245'
    option param_buffer_max '1000'
    option param_rtt_min '40'
    option param_rtt_max '500'
    option param_reorder_buffer '60'
    option param_congestion_control '1'
    option param_aes_type '128'
    option param_secret 'SecretPassPhrase'
    option param_keepalive '500'
    option param_retx '3'
    option param_fec '0'
    option pat_ms '100'
    option pmt_ms '100'
    option profile 'main'
    option log_level 'info'
    option stats_interval '5'
    option rist_stats_interval_ms '1000'
    option hotplug_restart '1'

config link 'wan1'
    option ifname 'br-wan'
    option weight '5'
    option cname 'wan1'
    option param_bandwidth '6000'
    option param_aes_type '128'
    option param_secret 'SecretPassPhrase'

config link 'wan2'
    option ifname 'eth1'
    option weight '1'
    option cname 'wan2'
    option param_bandwidth '2000'
```

### URL params (librist)

The gateway uses librist URL parameters. Set them in `peer_params` (global) or `link.params` (per link). From the ristsender examples you provided, the following sender‑side params are supported by this gateway (passed verbatim in the RIST URL):

- `cname` (peer name)
- `bandwidth` (kbps; pacing target)
- `buffer-min` (ms)
- `buffer-max` (ms)
- `rtt-min` (ms)
- `rtt-max` (ms)
- `reorder-buffer` (ms)
- `congestion-control` (0/1)
- `aes-type` (e.g., 128)
- `secret` (pre‑shared key)
- `keepalive` (ms)
- `retx` (max retransmissions)
- `fec` (0/1)

These are appended to the RIST URL before creating each peer. Any other librist URL params are also accepted as‑is.

### Sender backend selection

By default, `ristgw` uses the built-in `ristgw_sender` (librist API). If `ristsender` is present on the router, you can switch to the CLI backend:

```
config core 'core'
    option sender_backend 'ristsender'
```

In `ristsender` mode, the ingest is sent to a local UDP port and `ristsender` reads from it:

- `option ingest_udp_port '8192'`
- `option ingest_udp_pktsize '1316'`

### Auto-weight (librist bonding)

The sender can adapt link weights based on per-peer quality stats. This helps reduce the impact of a lossy link without fully removing it.

UCI options (all optional, defaults shown):

```
option auto_weight '1'            # enable/disable (1/0)
option auto_weight_low '95'       # reduce weight when quality < 95
option auto_weight_disable '90'   # reduce weight to 1 when quality < 90
option auto_weight_recover '98'   # restore base weight after recovery
option auto_weight_recover_sec '30'
```

Note: librist treats weight=0 as duplication, not disable. The auto-weight logic reduces lossy links to weight=1 and restores the base weight after sustained recovery.

### Tailscale transport (NAT/CGNAT safe)

If your uplinks can be double‑NATed, CGNAT, or ISP‑filtered for UDP, RIST handshakes may fail because RTCP/SDES replies never reach the sender. In that case, run RIST over Tailscale (or WireGuard) so traffic stays inside the overlay network.

Steps:

1. Install and log in Tailscale on both OpenWrt and the Mist server.
2. Set the Mist input to listen on a Tailscale‑reachable port (e.g., `rist://@:55000`).
3. Point `output_url` at the Mist Tailscale IP (e.g., `rist://100.121.159.24:55000`).
4. Use a single `link` bound to `tailscale0` (no WAN bonding in this mode).

Example UCI:

```
config core 'core'
    option output_url 'rist://100.121.159.24:55000'
    option sender_backend 'librist'

config link 'ts'
    option ifname 'tailscale0'
    option weight '1'
    option cname 'ts'
```

This keeps the RIST session stable regardless of which physical uplink you plug in.

### ristsender CLI options

These map to `ristsender` flags:

- `ristsender_stats_ms` → `-S` (stats interval)
- `ristsender_verbose` → `-v` (verbosity)
- `ristsender_buffer` → `-b` (default buffer)
- `ristsender_secret` → `-s` (default secret)
- `ristsender_encryption_type` → `-e` (encryption type)
- `ristsender_null_packet_deletion` → `-n`
- `ristsender_fast_start` → `-f`
- `ristsender_srpfile` → `-F`
- `ristsender_remote_logging` → `-r`

Note: the OpenWrt `ristsender` build (0.2.7) does not accept URL params like `keepalive`, `retx`, `fec`, or `localaddress`. Use `keepalive-interval`, `min-retries`, and `max-retries` instead. The wrapper filters unsupported params automatically when `sender_backend='ristsender'`. If you switch back to the librist API backend, those parameters are accepted again.

### Policy routing (optional)

If you want per-interface binding with `ristsender`, use policy routing and per-link `local_ip`:

```
config core 'core'
    option policy_routing '1'
    option policy_table_base '200'

config link 'wan1'
    option ifname 'eth1'
    option local_ip '192.0.2.10'
```

`ristgw` will add `ip rule` and `ip route` entries to steer traffic from each `local_ip` out its interface. This is the most reliable way to bind flows to specific uplinks on OpenWrt.

Policy routing rules are not automatically removed on stop/restart. Use:

```sh
ristgw cleanup-rules
```

if you need to remove them manually.

### Port-based marking for ristsender (nftables)

Because `ristsender` does not support `localaddress`, per‑link binding requires routing by UDP source port. `ristgw` can do this automatically when `policy_mark_ports=1`.

```
config core 'core'
    option policy_routing '1'
    option policy_mark_ports '1'
    option policy_mark_pid_index '1'
    option policy_mark_table '201'
    option policy_mark_iface 'eth1'
    option policy_mark_gw '192.168.100.1'
```

Notes:
- Requires `nft` (`opkg install nftables`) because `iptables` may be absent.
- `policy_mark_pid_index` selects which ristsender PID to mark (0 or 1). Use 1 to mark the second peer.
- If `policy_mark_iface`/`policy_mark_gw` are not set, ristgw will use the **secondary** default route.

### Auto-discovery (optional)

If you don’t want to hardcode interfaces, enable auto‑discovery:

```
config core 'core'
    option auto_discover '1'
    option auto_set_localaddress '1'
    option auto_include_non_default '0'
```

Behavior:
- Discovers interfaces that are `up` and have `carrier=1`
- Requires an IPv4 address on the interface
- By default, only includes interfaces that have a `default` route
- If `auto_include_non_default=1`, includes any up+carrier interface with IPv4
- If `auto_set_localaddress=1`, appends `localaddress=<iface_ip>` to the RIST URL
- Auto‑discovery is used only when no `config link` sections are present

This is especially useful when moving the same config to a different router.

### Typed UCI params (optional)

You can set typed parameters in UCI instead of embedding them in a URL string. These are merged into the final URL and validated:

Global (under `config core`):
- `param_bandwidth`
- `param_buffer_min`
- `param_buffer_max`
- `param_rtt_min`
- `param_rtt_max`
- `param_reorder_buffer`
- `param_congestion_control`
- `param_aes_type`
- `param_secret`
- `param_keepalive`
- `param_retx`
- `param_fec`

Per-link (under `config link`):
- `param_bandwidth`
- `param_buffer_min`
- `param_buffer_max`
- `param_rtt_min`
- `param_rtt_max`
- `param_reorder_buffer`
- `param_congestion_control`
- `param_aes_type`
- `param_secret`
- `param_keepalive`
- `param_retx`
- `param_fec`

These are merged after `peer_params` / `link.params`. If both are set, the typed params are appended.

### Mapping ristsender examples to UCI

- `-o rist://...?...` → `option output_url` + `option peer_params` (global) or `option params` (per link)
- `cname=...` → `option cname` (per link) or include in `peer_params`
- `bandwidth=...` → `peer_params` or `link.params`
- `buffer-min/max`, `rtt-min/max`, `reorder-buffer`, `congestion-control` → `peer_params` or `link.params`
- `aes-type`, `secret` → `peer_params` or `link.params`
- `weight=...` → `option weight` (per link)
- Multiple targets (comma‑separated `-o`) → create multiple `config link` sections with different `option url`
- Sender listen mode (`rist://@...`) → include `@` in `option output_url` or per‑link `option url`

Note: `stream-id` and `mux-mode` belong to UDP/SRT input and aren’t used by this gateway (we ingest RTMP/SRT and always output MPEG‑TS to RIST).

### Parameter validation

`ristgw` warns if it sees unknown URL parameters in `peer_params` or `link.params`. This is a guardrail for typos (e.g., `reorderbuffer` vs `reorder-buffer`). Unknown keys are still passed through; the warning is informational.

`ristgw validate-config --strict` fails if any unknown URL parameter keys are found.

### ristsender Example Mappings

Example 1 (Simple profile, bandwidth):

```
config core 'core'
    option output_url 'rist://123.123.123.123:8200'
    option param_bandwidth '2560000'

config link 'wan1'
    option ifname 'eth1'
    option cname 'SENDER01'
```

Example 2 (Tuning for RTT/buffers):

```
config core 'core'
    option output_url 'rist://123.123.123.123:8200'
    option param_bandwidth '2560000'
    option param_buffer_min '245'
    option param_buffer_max '1000'
    option param_rtt_min '40'
    option param_rtt_max '500'
    option param_reorder_buffer '60'
    option param_congestion_control '1'
```

Example 5 (Encryption):

```
config core 'core'
    option output_url 'rist://123.123.123.123:8200'
    option param_aes_type '128'
    option param_secret 'SecretPassPhrase'
```

Example 6 (Multiple targets):

```
config core 'core'
    option output_url 'rist://123.123.123.123:8200'
    option param_aes_type '128'
    option param_secret 'SecretPassPhrase'

config link 'target1'
    option ifname 'eth1'
    option url 'rist://123.123.123.123:8200'
    option param_bandwidth '2560000'

config link 'target2'
    option ifname 'wwan0'
    option url 'rist://123.23.23.23:8400'
    option param_bandwidth '2560000'
    option param_secret 'OtherSecretPassPhrase'
```

## Service Usage

```sh
/etc/init.d/ristgw enable
/etc/init.d/ristgw start
ristgw status
ristgw list-ifaces
ristgw validate-config
ristgw validate-config --strict
```

## End-to-End Example (RTMP ingest, 2 links)

1. Configure `/etc/config/ristgw` as above.
2. Start service:

```sh
/etc/init.d/ristgw restart
```

3. Push RTMP from a LAN host:

```sh
ffmpeg -re -stream_loop -1 -i sample.mp4 -c copy -f flv \
  rtmp://ROUTER_IP:1935/live/app
```

4. Verify packets on each WAN interface:

```sh
tcpdump -i eth1 udp port 6002
tcpdump -i wwan0 udp port 6002
```

## SRT Ingest Examples

Listener (router listens):

```
config core 'core'
    option ingest_type 'srt'
    option ingest_url 'srt://0.0.0.0:9000?mode=listener'
```

Push from LAN host:

```sh
ffmpeg -re -stream_loop -1 -i sample.mp4 -c copy -f mpegts \
  "srt://ROUTER_IP:9000?mode=caller"
```

Caller (router calls a remote SRT listener):

```
config core 'core'
    option ingest_type 'srt'
    option ingest_url 'srt://ENCODER_IP:9000?mode=caller'
```

## Observability

`ristgw_sender` prints:
- periodic bitrate from input (`STATUS: bitrate=...`) every `stats_interval` seconds
- peer count
- RIST per-peer stats (RTT, loss, quality, bandwidth) every `rist_stats_interval_ms` when supported by librist

If your librist build does not include stats support, the gateway will still run but you may not see the `RIST_STATS` lines.

## Notes and Limitations

- Interface binding uses `SO_BINDTODEVICE` via the peer socket. If the underlying librist build uses multiple sockets per peer, only the primary socket is bound; this is still effective in practice.
- WAN IP changes are handled by a hotplug script: `/etc/hotplug.d/iface/80-ristgw`. It restarts the service when a configured interface goes up/down. Disable with `option hotplug_restart '0'`.
- MPEG-TS mux uses `h264_mp4toannexb` to ensure Annex-B for TS and frequent PAT/PMT for Mist stability. On some OpenWrt ffmpeg builds, `-pat_period/-pmt_period` are not supported; the scripts fall back to `-mpegts_flags +pat_pmt_at_frames+resend_headers` only.

## Quick CLI Summary

```sh
ristgw start|stop|restart|status
ristgw list-ifaces
ristgw validate-config
ristgw validate-config --strict
```
