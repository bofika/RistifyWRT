#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <librist/librist.h>
#include <librist/peer.h>
#include <librist/sender.h>
#include <librist/logging.h>

#if defined(__has_include)
#if __has_include(<librist/stats.h>)
#define RISTGW_HAVE_STATS 1
#include <librist/stats.h>
#else
#define RISTGW_HAVE_STATS 0
#endif
#else
#define RISTGW_HAVE_STATS 1
#include <librist/stats.h>
#endif

#ifndef SO_BINDTODEVICE
#define SO_BINDTODEVICE 25
#endif

struct peer_cfg {
    char *url;
    char *ifname;
    int weight;
    char *cname;
};

struct peer_cname_map {
    uint32_t peer_id;
    char cname[64];
};

struct peer_state {
    uint32_t peer_id;
    struct rist_peer *peer;
    uint32_t base_weight;
    uint32_t current_weight;
    time_t good_since;
    char ifname[32];
    char cname[64];
};

static volatile sig_atomic_t g_stop = 0;
static struct peer_cname_map g_peer_cnames[32];
static size_t g_peer_cnames_count = 0;
static struct peer_state g_peer_states[32];
static size_t g_peer_states_count = 0;
static struct rist_ctx *g_ctx = NULL;

static int g_auto_weight_enabled = 1;
static double g_auto_weight_low = 95.0;
static double g_auto_weight_disable = 90.0;
static double g_auto_weight_recover = 98.0;
static int g_auto_weight_recover_sec = 30;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s [--profile main|simple|advanced] [--log-level info|debug|warn|error] \\\n"
        "          [--stats-interval SEC] [--rist-stats-interval MS] \\\n"
        "          [--auto-weight 0|1] [--auto-weight-low N] [--auto-weight-disable N] \\\n"
        "          [--auto-weight-recover N] [--auto-weight-recover-sec N] \\\n"
        "          --peer <spec> [--peer <spec> ...]\n"
        "\n"
        "Peer spec format (comma-separated key=value):\n"
        "  url=rist://host:port?buffer=200&reorderbuffer=20&retx=3&fec=0&secret=pass\n"
        "  ifname=wwan0\n"
        "  weight=5\n"
        "  cname=link1\n"
        "\n"
        "Example:\n"
        "  %s --peer url=rist://1.2.3.4:6002?buffer=200,ifname=wwan0,weight=5 \\\n"
        "       --peer url=rist://1.2.3.4:6002?buffer=200,ifname=eth1,weight=1\n",
        prog, prog);
}

static int parse_peer(const char *spec, struct peer_cfg *out)
{
    char *tmp = strdup(spec);
    char *tok = tmp;
    char *save = NULL;

    memset(out, 0, sizeof(*out));
    out->weight = -1;

    while ((tok = strtok_r(tok, ",", &save)) != NULL) {
        char *eq = strchr(tok, '=');
        if (!eq) {
            fprintf(stderr, "Invalid peer spec token: %s\n", tok);
            free(tmp);
            return -1;
        }
        *eq = '\0';
        const char *key = tok;
        const char *val = eq + 1;

        if (strcmp(key, "url") == 0) {
            out->url = strdup(val);
        } else if (strcmp(key, "ifname") == 0) {
            out->ifname = strdup(val);
        } else if (strcmp(key, "weight") == 0) {
            out->weight = atoi(val);
        } else if (strcmp(key, "cname") == 0) {
            out->cname = strdup(val);
        } else {
            fprintf(stderr, "Unknown peer spec key: %s\n", key);
            free(tmp);
            return -1;
        }
        tok = NULL;
    }

    free(tmp);
    if (!out->url) {
        fprintf(stderr, "Peer spec missing url=...\n");
        return -1;
    }
    return 0;
}

static void free_peer(struct peer_cfg *p)
{
    free(p->url);
    free(p->ifname);
    free(p->cname);
    memset(p, 0, sizeof(*p));
}

static int bind_socket_to_ifname(int fd, const char *ifname)
{
    if (!ifname || !*ifname)
        return 0;
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, ifname, (socklen_t)strlen(ifname)) != 0) {
        fprintf(stderr, "WARN: SO_BINDTODEVICE(%s) failed: %s\n", ifname, strerror(errno));
        return -1;
    }
    return 0;
}

static void register_peer_cname(uint32_t peer_id, const char *cname)
{
    if (!cname || !*cname)
        return;
    if (g_peer_cnames_count >= (sizeof(g_peer_cnames) / sizeof(g_peer_cnames[0])))
        return;
    g_peer_cnames[g_peer_cnames_count].peer_id = peer_id;
    strncpy(g_peer_cnames[g_peer_cnames_count].cname, cname,
            sizeof(g_peer_cnames[g_peer_cnames_count].cname) - 1);
    g_peer_cnames[g_peer_cnames_count].cname[sizeof(g_peer_cnames[g_peer_cnames_count].cname) - 1] = '\0';
    g_peer_cnames_count++;
}

static const char *lookup_peer_cname(uint32_t peer_id)
{
    for (size_t i = 0; i < g_peer_cnames_count; i++) {
        if (g_peer_cnames[i].peer_id == peer_id)
            return g_peer_cnames[i].cname;
    }
    return "";
}

static struct peer_state *find_peer_state(uint32_t peer_id)
{
    for (size_t i = 0; i < g_peer_states_count; i++) {
        if (g_peer_states[i].peer_id == peer_id)
            return &g_peer_states[i];
    }
    return NULL;
}

static void maybe_adjust_peer_weight(struct peer_state *ps, double quality)
{
    if (!g_auto_weight_enabled || !ps || !ps->peer || !g_ctx)
        return;

    uint32_t target = ps->current_weight;
    time_t now = time(NULL);

    if (quality < g_auto_weight_disable) {
        target = 1;
        ps->good_since = 0;
    } else if (quality < g_auto_weight_low) {
        target = 1;
        ps->good_since = 0;
    } else if (quality >= g_auto_weight_recover) {
        if (ps->good_since == 0)
            ps->good_since = now;
        if (ps->current_weight != ps->base_weight &&
            (now - ps->good_since) >= g_auto_weight_recover_sec) {
            target = ps->base_weight;
        }
    } else {
        ps->good_since = 0;
    }

    if (target != ps->current_weight) {
        if (rist_peer_weight_set(g_ctx, ps->peer, target) == 0) {
            fprintf(stderr,
                "AUTO_WEIGHT: peer=%u cname=%s quality=%.2f weight %u->%u\n",
                ps->peer_id,
                ps->cname[0] ? ps->cname : "(unknown)",
                quality,
                ps->current_weight,
                target);
            ps->current_weight = target;
        }
    }
}

static int log_cb(void *arg, enum rist_log_level level, const char *msg)
{
    (void)arg;
    const char *lvl = "INFO";
    if (level <= RIST_LOG_ERROR)
        lvl = "ERROR";
    else if (level <= RIST_LOG_WARN)
        lvl = "WARN";
    else if (level <= RIST_LOG_INFO)
        lvl = "INFO";
    else if (level <= RIST_LOG_DEBUG)
        lvl = "DEBUG";
    fprintf(stderr, "[%s] %s", lvl, msg);
    return 0;
}

#if RISTGW_HAVE_STATS
static int stats_cb(void *arg, const struct rist_stats *stats)
{
    (void)arg;
    if (!stats)
        return 0;

    if (stats->stats_type == RIST_STATS_SENDER_PEER) {
        const char *cname = stats->stats.sender_peer.cname;
        if (!cname || !*cname)
            cname = lookup_peer_cname(stats->stats.sender_peer.peer_id);
        fprintf(stderr,
            "RIST_STATS: ts=%ld peer=%" PRIu32 " cname=%s rtt=%.2fms quality=%.2f sent=%" PRIu64 " recv=%" PRIu64 " retrans=%" PRIu64 " bw=%zu\n",
            (long)time(NULL),
            stats->stats.sender_peer.peer_id,
            cname,
            (double)stats->stats.sender_peer.rtt,
            stats->stats.sender_peer.quality,
            stats->stats.sender_peer.sent,
            stats->stats.sender_peer.received,
            stats->stats.sender_peer.retransmitted,
            stats->stats.sender_peer.bandwidth);
        maybe_adjust_peer_weight(find_peer_state(stats->stats.sender_peer.peer_id),
                                 stats->stats.sender_peer.quality);
    } else if (stats->stats_json && stats->json_size > 0) {
        fprintf(stderr, "RIST_STATS: ts=%ld json=%s\n", (long)time(NULL), stats->stats_json);
    }

    rist_stats_free((struct rist_stats *)stats);
    return 0;
}
#endif

int main(int argc, char **argv)
{
    int opt;
    int option_index = 0;
    const char *profile = "main";
    const char *log_level = "info";
    int stats_interval = 5;
    int rist_stats_interval_ms = 1000;

    struct peer_cfg *peers = NULL;
    size_t peer_count = 0;

    static struct option long_options[] = {
        {"peer", required_argument, 0, 'p'},
        {"profile", required_argument, 0, 'P'},
        {"log-level", required_argument, 0, 'l'},
        {"stats-interval", required_argument, 0, 's'},
        {"rist-stats-interval", required_argument, 0, 'S'},
        {"auto-weight", required_argument, 0, 'w'},
        {"auto-weight-low", required_argument, 0, 'a'},
        {"auto-weight-disable", required_argument, 0, 'd'},
        {"auto-weight-recover", required_argument, 0, 'r'},
        {"auto-weight-recover-sec", required_argument, 0, 'R'},
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };

    while ((opt = getopt_long(argc, argv, "p:P:l:s:S:w:a:d:r:R:h", long_options, &option_index)) != -1) {
        switch (opt) {
        case 'p':
            peers = realloc(peers, sizeof(*peers) * (peer_count + 1));
            if (!peers) {
                fprintf(stderr, "OOM\n");
                return 1;
            }
            if (parse_peer(optarg, &peers[peer_count]) != 0)
                return 1;
            peer_count++;
            break;
        case 'P':
            profile = optarg;
            break;
        case 'l':
            log_level = optarg;
            break;
        case 's':
            stats_interval = atoi(optarg);
            break;
        case 'S':
            rist_stats_interval_ms = atoi(optarg);
            break;
        case 'w':
            g_auto_weight_enabled = atoi(optarg) ? 1 : 0;
            break;
        case 'a':
            g_auto_weight_low = atof(optarg);
            break;
        case 'd':
            g_auto_weight_disable = atof(optarg);
            break;
        case 'r':
            g_auto_weight_recover = atof(optarg);
            break;
        case 'R':
            g_auto_weight_recover_sec = atoi(optarg);
            break;
        case 'h':
        default:
            usage(argv[0]);
            return 1;
        }
    }

    if (peer_count == 0) {
        usage(argv[0]);
        return 1;
    }

    int rist_profile = RIST_PROFILE_MAIN;
    if (strcmp(profile, "simple") == 0)
        rist_profile = RIST_PROFILE_SIMPLE;
    else if (strcmp(profile, "advanced") == 0)
        rist_profile = RIST_PROFILE_ADVANCED;

    struct rist_logging_settings *logset = NULL;
    enum rist_log_level log_level_enum = RIST_LOG_INFO;
    if (strcmp(log_level, "error") == 0)
        log_level_enum = RIST_LOG_ERROR;
    else if (strcmp(log_level, "warn") == 0)
        log_level_enum = RIST_LOG_WARN;
    else if (strcmp(log_level, "debug") == 0)
        log_level_enum = RIST_LOG_DEBUG;

    if (rist_logging_set(&logset, log_level_enum, log_cb, NULL, NULL, NULL) != 0) {
        fprintf(stderr, "Failed to init RIST logging\n");
        return 1;
    }

    struct rist_ctx *ctx = NULL;
    if (rist_sender_create(&ctx, rist_profile, 0, logset) != 0) {
        fprintf(stderr, "Failed to create RIST sender\n");
        return 1;
    }
    g_ctx = ctx;

    if (rist_stats_interval_ms > 0) {
#if RISTGW_HAVE_STATS
        rist_stats_callback_set(ctx, rist_stats_interval_ms, stats_cb, NULL);
#else
        fprintf(stderr, "WARN: librist stats headers not available; disabling stats output\n");
#endif
    }

    for (size_t i = 0; i < peer_count; i++) {
        struct rist_peer_config *peer_config = calloc(1, sizeof(*peer_config));
        if (!peer_config) {
            fprintf(stderr, "OOM\n");
            return 1;
        }
        if (rist_peer_config_defaults_set(peer_config) != 0) {
            fprintf(stderr, "Failed to init peer config\n");
            return 1;
        }

        if (rist_parse_address2(peers[i].url, &peer_config) != 0) {
            fprintf(stderr, "Invalid RIST URL: %s\n", peers[i].url);
            return 1;
        }

        if (peers[i].cname)
            strncpy(peer_config->cname, peers[i].cname, sizeof(peer_config->cname) - 1);

        struct rist_peer *peer = NULL;
        if (rist_peer_create(ctx, &peer, peer_config) != 0 || !peer) {
            fprintf(stderr, "Failed to create peer for %s\n", peers[i].url);
            return 1;
        }

        uint32_t peer_id = rist_peer_get_id(peer);
        register_peer_cname(peer_id, peer_config->cname);
        if (g_peer_states_count < (sizeof(g_peer_states) / sizeof(g_peer_states[0]))) {
            struct peer_state *ps = &g_peer_states[g_peer_states_count++];
            memset(ps, 0, sizeof(*ps));
            ps->peer_id = peer_id;
            ps->peer = peer;
            ps->base_weight = (peers[i].weight > 0) ? (uint32_t)peers[i].weight : 1;
            ps->current_weight = ps->base_weight;
            strncpy(ps->ifname, peers[i].ifname ? peers[i].ifname : "",
                    sizeof(ps->ifname) - 1);
            strncpy(ps->cname, peer_config->cname, sizeof(ps->cname) - 1);
        }

        if (peers[i].weight > 0)
            rist_peer_weight_set(ctx, peer, (uint32_t)peers[i].weight);

        int fd = -1;
        int fd_extra = -1;
        if (rist_peer_get_socket(peer, &fd, &fd_extra) == 0 && fd >= 0) {
            bind_socket_to_ifname(fd, peers[i].ifname);
            if (fd_extra >= 0)
                bind_socket_to_ifname(fd_extra, peers[i].ifname);
        }
        else if (peers[i].ifname)
            fprintf(stderr, "WARN: could not get peer socket for %s\n", peers[i].ifname);

        rist_peer_config_free2(&peer_config);
    }

    if (rist_start(ctx) != 0) {
        fprintf(stderr, "Failed to start RIST sender\n");
        return 1;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    const size_t buf_sz = 1316 * 7;
    uint8_t *buf = malloc(buf_sz);
    if (!buf) {
        fprintf(stderr, "OOM\n");
        return 1;
    }

    uint64_t bytes_total = 0;
    time_t last_stat = time(NULL);

    while (!g_stop) {
        ssize_t n = read(STDIN_FILENO, buf, buf_sz);
        if (n == 0) {
            fprintf(stderr, "INFO: ingest EOF\n");
            break;
        }
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "read error: %s\n", strerror(errno));
            break;
        }

        struct rist_data_block data_block;
        memset(&data_block, 0, sizeof(data_block));
        data_block.payload = buf;
        data_block.payload_len = (size_t)n;
        if (rist_sender_data_write(ctx, &data_block) < 0) {
            fprintf(stderr, "WARN: rist_sender_data_write failed\n");
        }

        bytes_total += (uint64_t)n;
        time_t now = time(NULL);
        if (stats_interval > 0 && now - last_stat >= stats_interval) {
            double bps = (double)bytes_total * 8.0 / (double)(now - last_stat);
            fprintf(stderr, "STATUS: bitrate=%.1f kbps peers=%zu\n", bps / 1000.0, peer_count);
            bytes_total = 0;
            last_stat = now;
        }
    }

    free(buf);
    for (size_t i = 0; i < peer_count; i++)
        free_peer(&peers[i]);
    free(peers);

    rist_destroy(ctx);
    rist_logging_settings_free2(&logset);
    return 0;
}
