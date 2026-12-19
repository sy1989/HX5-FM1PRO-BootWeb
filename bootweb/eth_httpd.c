/* SPDX-License-Identifier: GPL-2.0 */
#include "hw.h"
#include "web.inc"

static uint8_t g_mac[6];

/* 窗口期是否已建网。窗口 /recover/按键进入正式服务时链路与 TCP 连接仍然有效,
 * 绝不能二次全量初始化 —— zx_eth_hw_init 会清 ring/重置 g_tx_inflight/
 * 把 g_phy_state 打回 -1 重新协商链路, 再配合清空 g_conns, 会导致切换瞬间
 * ping 超时、页面 API 状态查询全部超时。只用这一标志保证"只建一次网"。 */
static int g_net_started = 0;

/* 窗口期 Web 门禁: 1=服务已激活(放行所有请求), 0=窗口未激活(只放行 /recover)。
 * 直接进服务(magic/one-shot/无内核)时置 1; 开机窗口开始时锁 0。 */
static volatile int g_web_gate_open = 1;

void bootweb_gate_lock(void)   { g_web_gate_open = 0; }
void bootweb_gate_unlock(void) { g_web_gate_open = 1; }
int  bootweb_gate_is_open(void){ return g_web_gate_open; }

#define IP_ADDR_1_1	0xc0a80101U /* 192.168.1.1 */
#define IP_DHCP_CLIENT	0xc0a80164U /* 192.168.1.100 */

static void process_eth_frame(int port, const uint8_t *pkt, uint32_t len);

#include "eth_zx279132_hw.h"

/* ---------- Checksums & Network Helpers ---------- */
static uint16_t ip_csum(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t sum = 0;
	while (len >= 2) {
		sum += ((uint32_t)p[0] << 8) | p[1];
		p += 2;
		len -= 2;
	}
	if (len)
		sum += (uint32_t)p[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffU) + (sum >> 16);
	return (uint16_t)(~sum & 0xffffU);
}

static uint16_t l4_csum(uint32_t src_ip, uint32_t dst_ip, uint8_t proto,
			const void *l4, size_t len)
{
	uint32_t sum = 0;
	const uint8_t *p = (const uint8_t *)l4;
	sum += (src_ip >> 16) & 0xffffU;
	sum += src_ip & 0xffffU;
	sum += (dst_ip >> 16) & 0xffffU;
	sum += dst_ip & 0xffffU;
	sum += proto;
	sum += (uint32_t)len;
	while (len >= 2) {
		sum += ((uint32_t)p[0] << 8) | p[1];
		p += 2;
		len -= 2;
	}
	if (len)
		sum += (uint32_t)p[0] << 8;
	while (sum >> 16)
		sum = (sum & 0xffffU) + (sum >> 16);
	return (uint16_t)(~sum & 0xffffU);
}

static int is_our_ip(uint32_t ip)
{
	return ip == IP_ADDR_1_1;
}

static uint16_t g_ip_id = 1;

static void send_ipv4_pkt(int port, const uint8_t dst_mac[6], uint32_t src_ip,
			  uint32_t dst_ip, uint8_t proto,
			  const uint8_t *l4, uint32_t l4_len)
{
	static uint8_t tx_frm[1600];
	uint32_t tot = 20U + l4_len;
	uint8_t *ip = tx_frm + 14;
	uint16_t csum;

	if (14U + tot > sizeof(tx_frm))
		return;

	bw_memcpy(tx_frm, dst_mac, 6);
	bw_memcpy(tx_frm + 6, g_mac, 6);
	tx_frm[12] = 0x08;
	tx_frm[13] = 0x00;

	bw_memset(ip, 0, 20);
	ip[0] = 0x45;
	ip[2] = (uint8_t)(tot >> 8);
	ip[3] = (uint8_t)tot;
	ip[4] = (uint8_t)(g_ip_id >> 8);
	ip[5] = (uint8_t)g_ip_id;
	g_ip_id++;
	ip[6] = 0x40;
	ip[8] = 64;
	ip[9] = proto;
	be32_w(ip + 12, src_ip);
	be32_w(ip + 16, dst_ip);
	csum = ip_csum(ip, 20);
	ip[10] = (uint8_t)(csum >> 8);
	ip[11] = (uint8_t)csum;

	bw_memcpy(ip + 20, l4, l4_len);
	eth_tx_send(port, tx_frm, 14U + tot);
}

/* ---------- ARP / ICMP / DHCP ---------- */
static void handle_arp(int port, const uint8_t *pkt, uint32_t len)
{
	const uint8_t *arp = pkt + 14;
	uint32_t tpa, spa;
	uint8_t reply[42];

	if (len < 42U)
		return;
	if (be16_r(arp + 0) != 1 || be16_r(arp + 2) != 0x0800 ||
	    arp[4] != 6 || arp[5] != 4 || be16_r(arp + 6) != 1)
		return;
	tpa = be32_r(arp + 24);
	if (!is_our_ip(tpa))
		return;
	spa = be32_r(arp + 14);

	bw_memcpy(reply, arp + 8, 6);
	bw_memcpy(reply + 6, g_mac, 6);
	reply[12] = 0x08; reply[13] = 0x06;
	bw_memcpy(reply + 14, arp, 8);
	reply[20] = 0x00; reply[21] = 0x02; /* reply */
	bw_memcpy(reply + 22, g_mac, 6);
	be32_w(reply + 28, tpa);
	bw_memcpy(reply + 32, arp + 8, 6);
	be32_w(reply + 38, spa);

	eth_tx_send(port, reply, sizeof(reply));
}

static void handle_icmp(int port, const uint8_t *eth_src, uint32_t src_ip,
			uint32_t dst_ip, const uint8_t *icmp, uint32_t icmp_len)
{
	static uint8_t buf[1520];
	uint16_t csum;
	if (icmp_len < 8 || icmp_len > sizeof(buf) || icmp[0] != 8 || icmp[1] != 0)
		return;
	bw_memcpy(buf, icmp, icmp_len);
	buf[0] = 0; /* Echo Reply */
	buf[2] = 0;
	buf[3] = 0;
	csum = ip_csum(buf, icmp_len);
	buf[2] = (uint8_t)(csum >> 8);
	buf[3] = (uint8_t)csum;
	send_ipv4_pkt(port, eth_src, dst_ip, src_ip, 1, buf, icmp_len);
}

static void handle_dhcp(int port, const uint8_t *udp, uint32_t udp_len)
{
	static uint8_t resp[360];
	const uint8_t *bootp;
	uint32_t bootp_len, off = 240, opt_off;
	uint8_t msg_type = 0, out_type;
	uint8_t *d;
	uint16_t csum;
	static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

	if (udp_len < 8U + 244U)
		return;
	bootp = udp + 8;
	bootp_len = udp_len - 8U;
	if (bootp[0] != 1 || be32_r(bootp + 236) != 0x63825363U)
		return;

	while (off < bootp_len) {
		uint8_t code = bootp[off++];
		uint8_t olen;
		if (code == 0xff)
			break;
		if (code == 0x00)
			continue;
		if (off >= bootp_len)
			break;
		olen = bootp[off++];
		if (off + olen > bootp_len)
			break;
		if (code == 53 && olen >= 1)
			msg_type = bootp[off];
		off += olen;
	}

	if (msg_type == 1)
		out_type = 2; /* DHCPOFFER */
	else if (msg_type == 3)
		out_type = 5; /* DHCPACK */
	else
		return;

	bw_memset(resp, 0, sizeof(resp));
	d = resp + 8;
	d[0] = 2; /* BOOTREPLY */
	d[1] = 1;
	d[2] = 6;
	bw_memcpy(d + 4, bootp + 4, 4); /* xid */
	be32_w(d + 16, IP_DHCP_CLIENT); /* yiaddr = 192.168.1.100 */
	be32_w(d + 20, IP_ADDR_1_1);    /* siaddr */
	bw_memcpy(d + 28, bootp + 28, 16); /* chaddr */
	be32_w(d + 236, 0x63825363U);

	opt_off = 240;
	d[opt_off++] = 53; d[opt_off++] = 1; d[opt_off++] = out_type;
	d[opt_off++] = 54; d[opt_off++] = 4; be32_w(d + opt_off, IP_ADDR_1_1); opt_off += 4;
	d[opt_off++] = 1;  d[opt_off++] = 4; be32_w(d + opt_off, 0xffffff00U); opt_off += 4;
	d[opt_off++] = 3;  d[opt_off++] = 4; be32_w(d + opt_off, IP_ADDR_1_1); opt_off += 4;
	d[opt_off++] = 51; d[opt_off++] = 4; be32_w(d + opt_off, 3600U); opt_off += 4;
	d[opt_off++] = 255;

	{
		uint32_t tot_udp = 8U + opt_off;
		if (tot_udp < 308U)
			tot_udp = 308U;
		resp[0] = 0; resp[1] = 67;
		resp[2] = 0; resp[3] = 68;
		resp[4] = (uint8_t)(tot_udp >> 8);
		resp[5] = (uint8_t)tot_udp;
		csum = l4_csum(IP_ADDR_1_1, 0xffffffffU, 17, resp, tot_udp);
		resp[6] = (uint8_t)(csum >> 8);
		resp[7] = (uint8_t)csum;
		send_ipv4_pkt(port, bcast, IP_ADDR_1_1, 0xffffffffU, 17, resp, tot_udp);
	}
}

/* ---------- Streaming TCP / HTTP Server ---------- */
#define TCP_SLOTS		4
#define TCP_MSS			1440U
#define TCP_RX_WND		32768U
#define TCP_FIN_F		0x01U
#define TCP_SYN_F		0x02U
#define TCP_RST_F		0x04U
#define TCP_PSH_F		0x08U
#define TCP_ACK_F		0x10U

enum tcp_st {
	TS_FREE = 0,
	TS_SYN_RCVD,
	TS_ESTAB,
	TS_FIN_WAIT,
};

struct tcp_conn {
	enum tcp_st state;
	uint32_t local_ip;
	uint32_t remote_ip;
	uint16_t local_port;
	uint16_t remote_port;
	int out_port;
	uint8_t remote_mac[6];

	uint32_t iss;
	uint32_t snd_una;
	uint32_t snd_nxt;
	uint32_t rcv_nxt;
	uint32_t peer_wnd;
	uint64_t last_tx_ms;
	uint64_t last_act_ms;

	/* HTTP Request state */
	uint8_t rx_hdr[4096];
	uint32_t rx_hdr_len;
	int rx_hdr_done;
	int rx_is_upload;
	uint32_t rx_content_len;
	uint32_t rx_body_got;

	/* HTTP Response state */
	char resp_hdr[384];
	uint32_t resp_hdr_len;
	const uint8_t *resp_body;
	uint32_t resp_body_len;
	int resp_bkp_mtd;     /* >= 0 if streaming mtd backup */
	uint32_t resp_total_len;
	int resp_active;
	int pending_reboot;
	int pending_ramboot;
	int pending_bootcont;
};

static struct tcp_conn g_conns[TCP_SLOTS];
static uint32_t g_iss_seed = 0x13572468U;
static volatile int g_reboot_requested;
static uint64_t g_reboot_at_ms;
/* 「启动已安装系统」: 等 HTTP 响应发完/连接关闭后退出恢复服务, 由 main.c
 * 继续引导交接 (原厂直接退出等原厂引导 / 第三方加载内核后 bootm)。 */
static volatile int g_bootcont_requested;
static uint64_t g_bootcont_at_ms;
/* RAM boot is deferred until the HTTP 200 response has been ACKed and FINed:
 * do_bootm never returns on success, so it must not run inside a live socket.
 * The FIT stays in UPLOAD_BUF_ADDR (untouched by the response path). */
static volatile int g_ramboot_requested;
static uint64_t g_ramboot_at_ms;
static const uint8_t *g_ramboot_fit;
static size_t g_ramboot_len;
/* 两步刷写: upload_fw 与 flash_commit 共享的已上传固件状态 */
static size_t g_fw_len;
static int g_fw_valid;

/* 128 KiB cache for streaming MTD backups (supports all mtd0..mtd12) */
#define MAX_MTD_PARTS		13U
static uint8_t g_bkp_blk_buf[NAND_BLOCK_SIZE];
static int g_bkp_cached_mtd = -1;
static uint32_t g_bkp_cached_lidx = 0xffffffffU;
static uint16_t g_bkp_good_pool[NAND_TOTAL_BLOCKS];
static uint16_t g_bkp_good_cnt[MAX_MTD_PARTS];
static uint8_t g_bkp_map_ready[MAX_MTD_PARTS];

static uint32_t prepare_mtd_backup_map(int mtd_idx)
{
	uint32_t cnt = 0, start_blk, nr_blks, i, good;
	const struct mtd_info_entry *tbl = get_mtd_table(&cnt);

	if (mtd_idx < 0 || (uint32_t)mtd_idx >= cnt || (uint32_t)mtd_idx >= MAX_MTD_PARTS)
		return 0;

	start_blk = tbl[mtd_idx].offset / NAND_BLOCK_SIZE;
	nr_blks = tbl[mtd_idx].size / NAND_BLOCK_SIZE;
	if (nr_blks == 0U || start_blk + nr_blks > NAND_TOTAL_BLOCKS)
		return 0;

	if (!g_bkp_map_ready[mtd_idx]) {
		good = 0U;
		for (i = 0U; i < nr_blks; i++) {
			if (!nand_block_is_bad(start_blk + i))
				g_bkp_good_pool[start_blk + good++] = (uint16_t)(start_blk + i);
		}
		g_bkp_good_cnt[mtd_idx] = (uint16_t)good;
		g_bkp_map_ready[mtd_idx] = 1U;
	}
	return (uint32_t)g_bkp_good_cnt[mtd_idx] * NAND_BLOCK_SIZE;
}

static void read_mtd_backup_slice(int mtd_idx, uint32_t off, uint8_t *dst, uint32_t len)
{
	uint32_t cnt = 0, start_blk = 0, done = 0;
	const struct mtd_info_entry *tbl = get_mtd_table(&cnt);

	if (mtd_idx < 0 || (uint32_t)mtd_idx >= cnt || (uint32_t)mtd_idx >= MAX_MTD_PARTS ||
	    !g_bkp_map_ready[mtd_idx]) {
		bw_memset(dst, 0xff, len);
		return;
	}
	start_blk = tbl[mtd_idx].offset / NAND_BLOCK_SIZE;

	while (done < len) {
		uint32_t lidx = (off + done) / NAND_BLOCK_SIZE;
		uint32_t in_blk = (off + done) % NAND_BLOCK_SIZE;
		uint32_t take = NAND_BLOCK_SIZE - in_blk;
		if (take > len - done)
			take = len - done;

		if (lidx >= g_bkp_good_cnt[mtd_idx]) {
			bw_memset(dst + done, 0xff, take);
			done += take;
			continue;
		}

		if (g_bkp_cached_mtd != mtd_idx || g_bkp_cached_lidx != lidx) {
			uint32_t phys_blk = g_bkp_good_pool[start_blk + lidx];
			uint32_t p;
			for (p = 0; p < NAND_PAGES_PER_BLK; p++) {
				if (nand_read_page(phys_blk, p,
						   g_bkp_blk_buf + p * NAND_PAGE_SIZE) != 0)
					bw_memset(g_bkp_blk_buf + p * NAND_PAGE_SIZE,
						  0xff, NAND_PAGE_SIZE);
			}
			g_bkp_cached_mtd = mtd_idx;
			g_bkp_cached_lidx = lidx;
		}
		bw_memcpy(dst + done, g_bkp_blk_buf + in_blk, take);
		done += take;
	}
}

static void tcp_send_seg(struct tcp_conn *c, uint8_t flags, uint32_t seq,
			 const uint8_t *data, uint32_t dlen)
{
	static uint8_t seg[20 + TCP_MSS];
	uint32_t tot = 20U + dlen;
	uint16_t csum;
	uint32_t wnd = TCP_RX_WND;

	if (dlen > TCP_MSS)
		return;

	bw_memset(seg, 0, 20);
	seg[0] = (uint8_t)(c->local_port >> 8);
	seg[1] = (uint8_t)c->local_port;
	seg[2] = (uint8_t)(c->remote_port >> 8);
	seg[3] = (uint8_t)c->remote_port;
	be32_w(seg + 4, seq);
	be32_w(seg + 8, (flags & TCP_ACK_F) ? c->rcv_nxt : 0U);
	seg[12] = 0x50; /* 20 byte header */
	seg[13] = flags;
	if (c->rx_is_upload && c->rx_body_got < c->rx_content_len) {
		uint32_t left = c->rx_content_len - c->rx_body_got;
		if (left < wnd)
			wnd = (left < 16384U) ? 16384U : left;
	}
	seg[14] = (uint8_t)(wnd >> 8);
	seg[15] = (uint8_t)wnd;

	if (dlen)
		bw_memcpy(seg + 20, data, dlen);

	csum = l4_csum(c->local_ip, c->remote_ip, 6, seg, tot);
	seg[16] = (uint8_t)(csum >> 8);
	seg[17] = (uint8_t)csum;

	send_ipv4_pkt(c->out_port, c->remote_mac, c->local_ip, c->remote_ip, 6, seg, tot);
}

static void tcp_send_rst(int port, const uint8_t dst_mac[6], uint32_t src_ip,
			 uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
			 uint32_t seq, uint32_t ack, uint8_t in_flags)
{
	struct tcp_conn tmp;
	bw_memset(&tmp, 0, sizeof(tmp));
	tmp.out_port = port;
	bw_memcpy(tmp.remote_mac, dst_mac, 6);
	tmp.local_ip = src_ip;
	tmp.remote_ip = dst_ip;
	tmp.local_port = src_port;
	tmp.remote_port = dst_port;
	if (in_flags & TCP_ACK_F) {
		tcp_send_seg(&tmp, TCP_RST_F, ack, NULL, 0);
	} else {
		tmp.rcv_nxt = seq + 1U;
		tcp_send_seg(&tmp, TCP_RST_F | TCP_ACK_F, 0, NULL, 0);
	}
}

static void tcp_pump_tx(struct tcp_conn *c)
{
	uint64_t now = get_time_ms();
	uint32_t base_seq = c->iss + 1U;
	uint32_t max_in_flight = 6U * TCP_MSS;
	uint32_t wnd = c->peer_wnd ? c->peer_wnd : TCP_MSS;

	if (!c->resp_active)
		return;
	if (wnd < max_in_flight)
		max_in_flight = wnd;

	if ((int32_t)(c->snd_nxt - c->snd_una) > 0 &&
	    now > c->last_tx_ms && (now - c->last_tx_ms) > 250ULL) {
		/* Retransmit from snd_una */
		c->snd_nxt = c->snd_una;
	}

	while ((c->snd_nxt - c->snd_una) < max_in_flight) {
		uint32_t off = c->snd_nxt - base_seq;
		if (off < c->resp_total_len) {
			static uint8_t pkt_buf[TCP_MSS];
			uint32_t chunk = c->resp_total_len - off;
			uint32_t copied = 0;
			if (chunk > TCP_MSS)
				chunk = TCP_MSS;

			while (copied < chunk) {
				uint32_t cur = off + copied;
				uint32_t take = chunk - copied;
				if (cur < c->resp_hdr_len) {
					if (take > c->resp_hdr_len - cur)
						take = c->resp_hdr_len - cur;
					bw_memcpy(pkt_buf + copied, c->resp_hdr + cur, take);
				} else {
					uint32_t boff = cur - c->resp_hdr_len;
					if (c->resp_bkp_mtd >= 0) {
						read_mtd_backup_slice(c->resp_bkp_mtd, boff,
								      pkt_buf + copied, take);
					} else {
						bw_memcpy(pkt_buf + copied,
							  c->resp_body + boff, take);
					}
				}
				copied += take;
			}
			{
				uint8_t fl = TCP_ACK_F;
				if (off + chunk >= c->resp_total_len)
					fl |= TCP_PSH_F | TCP_FIN_F;
				tcp_send_seg(c, fl, c->snd_nxt, pkt_buf, chunk);
				c->snd_nxt += chunk;
				if (fl & TCP_FIN_F) {
					c->snd_nxt += 1U;
					c->state = TS_FIN_WAIT;
				}
				c->last_tx_ms = now;
			}
			if (c->state == TS_FIN_WAIT)
				break;
		} else {
			break;
		}
	}
}

static void start_http_resp(struct tcp_conn *c, int code, const char *ctype,
			    const char *extra_hdr, const uint8_t *body,
			    uint32_t body_len, int bkp_mtd)
{
	c->resp_hdr_len = (uint32_t)bsnprintf(
		c->resp_hdr, sizeof(c->resp_hdr),
		"HTTP/1.1 %d OK\r\n"
		"Content-Type: %s\r\n"
		"Content-Length: %u\r\n"
		"Connection: close\r\n"
		"Cache-Control: no-store\r\n"
		"%s\r\n",
		code, ctype, body_len, extra_hdr ? extra_hdr : "");
	c->resp_body = body;
	c->resp_body_len = body_len;
	c->resp_bkp_mtd = bkp_mtd;
	c->resp_total_len = c->resp_hdr_len + body_len;
	c->resp_active = 1;
	tcp_pump_tx(c);
}

static int ci_prefix(const char *s, const char *p)
{
	while (*p) {
		char a = *s++, b = *p++;
		if (a >= 'A' && a <= 'Z')
			a += 'a' - 'A';
		if (b >= 'A' && b <= 'Z')
			b += 'a' - 'A';
		if (a != b)
			return 0;
	}
	return 1;
}

/* Append a JSON string literal, escaping quotes/backslashes/controls. Values
 * come from U-Boot env (operator text) and must never be concatenated raw. */
static int json_esc_append(char *buf, size_t cap, int pos, const char *s)
{
	const unsigned char *p = (const unsigned char *)s;

	if (pos < 0 || (size_t)pos >= cap)
		return pos;
	if (pos + 1 >= (int)cap)
		return -1;
	buf[pos++] = '"';
	while (*p && pos + 6 < (int)cap) {
		unsigned char ch = *p++;
		if (ch == '"' || ch == '\\') {
			buf[pos++] = '\\';
			buf[pos++] = (char)ch;
		} else if (ch == '\n') {
			buf[pos++] = '\\';
			buf[pos++] = 'n';
		} else if (ch == '\r') {
			buf[pos++] = '\\';
			buf[pos++] = 'r';
		} else if (ch >= 0x20U && ch < 0x7fU) {
			buf[pos++] = (char)ch;
		} else {
			/* encode non-printable as \u00xx */
			static const char hex[] = "0123456789abcdef";
			buf[pos++] = '\\';
			buf[pos++] = 'u';
			buf[pos++] = '0';
			buf[pos++] = '0';
			buf[pos++] = hex[ch >> 4];
			buf[pos++] = hex[ch & 0xfU];
		}
	}
	if (pos + 1 >= (int)cap)
		return -1;
	buf[pos++] = '"';
	buf[pos] = '\0';
	return pos;
}

/* Key length within a "key=value" string. */
static int env_kv_keylen(const char *kv)
{
	int i = 0;
	while (kv[i] && kv[i] != '=' && i < 64)
		i++;
	return (kv[i] == '=') ? i : -1;
}

/* 窗口期未激活时的门禁页: 只有 GET /recover 能把服务激活为常驻。
 * 其余请求(含 "/" 和端口扫描)只回提示, 不会被误当成激活, 也不延长窗口。 */
static const char WEB_GATE_MSG[] =
	"<!doctype html><meta charset=utf-8><title>BootWeb</title>"
	"<h3>BootWeb 恢复服务未激活</h3>"
	"<p>请在开机后的 Web 窗口内访问 <a href=\"/recover\">/recover</a> 激活，"
	"或按住 WiFi / LED / Reset 按键。超时未激活则设备照常启动。</p>";

/* 从请求路径查询串取 key 的值 (仅 ASCII 参数, 不做 URL 解码)。1=找到 */
static int query_param(const char *path, const char *key, char *out, size_t out_sz)
{
	size_t kl = bw_strlen(key);
	const char *p = path;

	while (*p && *p != '?')
		p++;
	if (*p != '?')
		return 0;
	p++;
	while (*p) {
		const char *k = p;
		const char *v = NULL;
		size_t vl = 0;
		int match;

		while (*p && *p != '=' && *p != '&')
			p++;
		match = ((size_t)(p - k) == kl && bw_memcmp(k, key, kl) == 0);
		if (*p == '=') {
			v = ++p;
			while (*p && *p != '&')
				p++;
			vl = (size_t)(p - v);
		}
		if (match) {
			if (v) {
				if (out_sz && vl >= out_sz)
					vl = out_sz - 1U;
				if (out_sz) {
					bw_memcpy(out, v, vl);
					out[vl] = '\0';
				}
			} else if (out_sz) {
				out[0] = '\0';
			}
			return 1;
		}
		if (*p == '&')
			p++;
	}
	return 0;
}

static const char *read_mode_name(int m)
{
	return (m == ZXBW_READ_PRE) ? "pre" :
	       ((m == ZXBW_READ_POST) ? "post" : "web");
}

static int read_mode_parse(const char *s)
{
	if (bw_strcmp(s, "web") == 0)
		return ZXBW_READ_WEB;
	if (bw_strcmp(s, "pre") == 0)
		return ZXBW_READ_PRE;
	if (bw_strcmp(s, "post") == 0)
		return ZXBW_READ_POST;
	return -1;
}

/* 解析引导选项查询参数: read=web|pre|post (内核读取方式) + bootm=ochain|bootweb
 * (缺省 web/ochain)。 */
static int parse_boot_query(const char *path, int *read_mode, int *web_bootm)
{
	char v[24];

	*read_mode = ZXBW_READ_WEB;
	*web_bootm = 0;
	if (query_param(path, "read", v, sizeof(v))) {
		int m = read_mode_parse(v);

		if (m < 0)
			return -1;
		*read_mode = m;
	}
	if (query_param(path, "bootm", v, sizeof(v))) {
		if (bw_strcmp(v, "ochain") == 0)
			*web_bootm = 0;
		else if (bw_strcmp(v, "bootweb") == 0)
			*web_bootm = 1;
		else
			return -1;
	}
	if (*read_mode == ZXBW_READ_POST)
		*web_bootm = 0;
	return 0;
}

static void boot_mode_desc(int read_mode, int web_bootm, char *buf, size_t sz)
{
	bsnprintf(buf, sz, "%s+%s",
		  (read_mode == ZXBW_READ_PRE) ? "pre" :
		  ((read_mode == ZXBW_READ_POST) ? "post" : "web"),
		  web_bootm ? "web-bootm" : "o-bootm");
}

static void dispatch_http_request(struct tcp_conn *c)
{
	static char json_buf[1536];
	const char *req = (const char *)c->rx_hdr;
	char method[8], path[96];
	uint32_t i = 0, j = 0;

	while (i < c->rx_hdr_len && req[i] != ' ' && j + 1 < sizeof(method))
		method[j++] = req[i++];
	method[j] = '\0';
	while (i < c->rx_hdr_len && req[i] == ' ')
		i++;
	j = 0;
	while (i < c->rx_hdr_len && req[i] != ' ' && req[i] != '\r' &&
	       j + 1 < sizeof(path))
		path[j++] = req[i++];
	path[j] = '\0';

	/* ---- /recover 归一: 无论门禁是否已激活, GET /recover 都跳到主页。
	 * 兼容 /recover/ 与 /recover?xxx (刷新、书签、带参数访问)。否则门禁
	 * 打开后 (再次访问/按键进入/一次进去服务) 会落到末尾兜底路由, 返回
	 * 404 JSON {"ok":false,"msg":"404 Not Found"}, 表现为"有时是 JSON"。 */
	if (bw_strcmp(method, "GET") == 0 &&
	    (bw_strcmp(path, "/recover") == 0 ||
	     bw_strncmp(path, "/recover?", 9) == 0 ||
	     bw_strncmp(path, "/recover/", 9) == 0)) {
		if (!g_web_gate_open) {
			g_web_gate_open = 1;
			bprintf("[BootWeb] /recover -> Web recovery service armed\n");
		}
		start_http_resp(c, 302, "text/plain; charset=utf-8",
				"Location: /\r\n",
				(const uint8_t *)"", 0U, -1);
		return;
	}

	/* ---- 开机窗口门禁 ---- */
	if (!g_web_gate_open) {
		start_http_resp(c, 403, "text/html; charset=utf-8",
				NULL, (const uint8_t *)WEB_GATE_MSG,
				(uint32_t)(sizeof(WEB_GATE_MSG) - 1U), -1);
		return;
	}

	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/") == 0) {
		/* BOOTWEB_HTML is compressed with BOOTWEB_WEB_ENC ("br" or
		 * "gzip", see tools/mk_webinc.py); the browser decodes it. */
		start_http_resp(c, 200, "text/html; charset=utf-8",
				"Content-Encoding: " BOOTWEB_WEB_ENC "\r\n",
				(const uint8_t *)BOOTWEB_HTML,
				(uint32_t)(sizeof(BOOTWEB_HTML) - 1U), -1);
		return;
	}

	/* ---- Saved state query (env zxbw_state + kernel recipe + boot summary) ---- */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/state") == 0) {
		static char sbuf[4096];
		struct zxbw_state st;
		int st_ok = (zxbw_load_state(&st) == 0);
		const char *km = "probe";
		const char *installed = "none";
		char bc[ZXBW_ENV_VALUE_MAX + 1], oc[ZXBW_ENV_VALUE_MAX + 1];
		int ubi_ready = 0, fw_ok = 0, oem_ok;
		int o_has_bootm, kernel_loaded;
		int boot_read = ZXBW_READ_WEB, boot_web_bootm = 0;
		int pos;

		if (st_ok && st.recipe_magic == ZXBW_RECIPE_MAGIC)
			km = (st.kern_read_mode == ZXBW_KREAD_RAW_FIT) ? "rawfit" :
			     ((st.kern_read_mode == ZXBW_KREAD_UBI_VOL) ? "ubi" : "probe");
		bc[0] = oc[0] = '\0';
		if (zxbw_env_get("bootcmd", bc, sizeof(bc)) != 0) bc[0] = '\0';
		if (zxbw_env_get("o", oc, sizeof(oc)) != 0) oc[0] = '\0';

		ubi_get_status(&ubi_ready, &fw_ok, NULL, NULL, NULL);
		oem_ok = oem_k1_is_valid();
		/* 参数(env kstart/klen/kmode)有记录 = 已刷第三方; 无记录 = 原厂 */
		if (st_ok && st.recipe_magic == ZXBW_RECIPE_MAGIC)
			installed = (st.kern_read_mode == ZXBW_KREAD_UBI_VOL) ? "ubi" : "rawfit";
		else
			installed = "oem";
		o_has_bootm = zxbw_env_o_boots_kernel();
		kernel_loaded = (be32_r((const void *)FIT_LOAD_ADDR) == 0xd00dfeedU) ? 1 : 0;
		uboot_env_o_mode(&boot_read, &boot_web_bootm);

		pos = bsnprintf(sbuf, sizeof(sbuf),
			"{\"ok\":true,\"mode\":%u,"
			"\"mac_valid\":%u,\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\","
			"\"sn\":\"%s\","
			"\"read\":\"%s\",\"bootm\":\"%s\","
			"\"layout_lock\":%u,\"ubi_rebuilt\":%s,"
			"\"kernel_read\":\"%s\",\"kern_start\":%u,\"kern_len\":%u,"
			"\"installed\":\"%s\",\"oem_k1_ok\":%s,\"fw_ok\":%s,"
			"\"kernel_loaded\":%s,\"o_has_bootm\":%s,\"env_crc_ok\":%s,"
			"\"kern_start_blk\":%u,\"kern_blocks\":%u,"
			"\"ubi_start_blk\":%u,\"ubi_blocks\":%u,"
			"\"rootfs_start_blk\":%u,\"rootfs_blocks\":%u,"
			"\"rdata_start_blk\":%u,\"rdata_blocks\":%u,"
			"\"bootcmd\":",
			st_ok ? (unsigned)st.mode : 0U,
			st_ok ? (unsigned)st.mac_valid : 0U,
			st_ok ? st.mac[0] : 0, st_ok ? st.mac[1] : 0,
			st_ok ? st.mac[2] : 0, st_ok ? st.mac[3] : 0,
			st_ok ? st.mac[4] : 0, st_ok ? st.mac[5] : 0,
			st_ok ? st.sn : "",
			read_mode_name(boot_read),
			boot_web_bootm ? "bootweb" : "ochain",
			st_ok ? (unsigned)((st.reserved0 & ZXBW_LAYOUT_MASK) >> 1U) : 0U,
			(st_ok && (st.reserved0 & ZXBW_FLAG_UBI_REBUILT)) ? "true" : "false",
			km, st_ok ? (unsigned)st.kern_start : 0U,
			st_ok ? (unsigned)st.kern_len : 0U,
			installed, oem_ok ? "true" : "false", fw_ok ? "true" : "false",
			kernel_loaded ? "true" : "false",
			o_has_bootm ? "true" : "false",
			zxbw_env_crc_ok() ? "true" : "false",
			(unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
			(unsigned)g_ubi_start_blk, (unsigned)g_ubi_nr_blks,
			(unsigned)g_rootfs_start_blk, (unsigned)g_rootfs_nr_blks,
			(unsigned)g_rdata_start_blk, (unsigned)g_rdata_nr_blks);
		pos = json_esc_append(sbuf, sizeof(sbuf), pos, bc);
		if (pos >= 0 && (size_t)pos < sizeof(sbuf)) {
			int add = bsnprintf(sbuf + pos, sizeof(sbuf) - (size_t)pos,
					    ",\"o\":");
			if (add > 0) pos += add;
		}
		pos = json_esc_append(sbuf, sizeof(sbuf), pos, oc);
		if (pos >= 0 && (size_t)(pos + 1) < sizeof(sbuf)) {
			sbuf[pos++] = '}';
			sbuf[pos] = '\0';
		}
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)sbuf, (uint32_t)bw_strlen(sbuf), -1);
		return;
	}

	/* ---- o chain: read single env variable as JSON (bootzpon runs `run o`) ---- */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/o") == 0) {
		char ov[ZXBW_ENV_VALUE_MAX + 1];
		int pos;
		ov[0] = '\0';
		if (zxbw_env_get("o", ov, sizeof(ov)) != 0)
			ov[0] = '\0';
		pos = bsnprintf(json_buf, sizeof(json_buf),
				"{\"ok\":%s,\"env_crc_ok\":%s,\"o\":",
				zxbw_env_crc_ok() ? "true" : "false",
				zxbw_env_crc_ok() ? "true" : "false");
		pos = json_esc_append(json_buf, sizeof(json_buf), pos, ov);
		if (pos >= 0 && (size_t)(pos + 2) < sizeof(json_buf)) {
			json_buf[pos++] = '}';
			json_buf[pos] = '\0';
		}
		if (pos < 0) pos = 0;
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* ---- env: full variable list as JSON array of {k,v} ---- */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/env") == 0) {
		static char env_list[8U * 1024U];
		int nbytes = zxbw_env_list(env_list, sizeof(env_list));
		int pos = 0;
		if (nbytes < 0) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"env 读取或 CRC 校验失败\"}");
		} else {
			char *p = env_list, *end = env_list + nbytes;
			int first = 1, cnt = 0, add;
			pos = bsnprintf(json_buf, sizeof(json_buf),
					"{\"ok\":true,\"env_crc_ok\":%s,\"count\":",
					zxbw_env_crc_ok() ? "true" : "false");
			/* count filled below via a second small pass */
			{
				char *q = env_list, *e = env_list + nbytes;
				while (q < e) { size_t l = bw_strlen(q); if (env_kv_keylen(q) > 0) cnt++; q += l + 1; }
			}
			if (pos >= 0 && (size_t)pos < sizeof(json_buf)) {
				add = bsnprintf(json_buf + pos, sizeof(json_buf) - (size_t)pos, "%d,\"vars\":[", cnt);
				if (add > 0) pos += add;
			}
			while (p < end && pos >= 0) {
				const char *kv = p;
				int kl = env_kv_keylen(kv);
				size_t plen = bw_strlen(kv);
				if (kl <= 0) { p += plen + 1; continue; }
				add = bsnprintf(json_buf + pos, sizeof(json_buf) - (size_t)pos,
						"%s{\"k\":\"%.*s\",\"v\":", first ? "" : ",",
						kl, kv);
				if (add <= 0) { pos = -1; break; }
				pos += add;
				pos = json_esc_append(json_buf, sizeof(json_buf), pos, kv + kl + 1);
				if (pos >= 0 && (size_t)(pos + 1) < sizeof(json_buf))
					json_buf[pos++] = '}';
				first = 0;
				p += plen + 1;
			}
			if (pos >= 0 && (size_t)(pos + 2) < sizeof(json_buf)) {
				json_buf[pos++] = ']';
				json_buf[pos++] = '}';
				json_buf[pos] = '\0';
			}
		}
		if (pos < 0) bsnprintf(json_buf, sizeof(json_buf), "{\"ok\":false,\"msg\":\"env 过大\"}");
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* ---- env text: all variables, one "key=value" per line ---- */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/env/text") == 0) {
		static char env_list[8U * 1024U];
		int nbytes = zxbw_env_list(env_list, sizeof(env_list));
		if (nbytes < 0) {
			static const char err[] = "env read failed (CRC mismatch?)";
			start_http_resp(c, 200, "text/plain; charset=utf-8", NULL,
					(const uint8_t *)err, sizeof(err) - 1U, -1);
		} else {
			char *p = env_list, *end = env_list + nbytes;
			while (p < end) { if (*p == '\0') *p = '\n'; p++; }
			start_http_resp(c, 200, "text/plain; charset=utf-8", NULL,
					(const uint8_t *)env_list, (uint32_t)nbytes, -1);
		}
		return;
	}

	/* ---- env export: raw 128 KiB block as a download ---- */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/env/export") == 0) {
		if (zxbw_env_export((uint8_t *)UPLOAD_BUF_ADDR, NAND_BLOCK_SIZE) != 0) {
			bsnprintf(json_buf, sizeof(json_buf), "{\"ok\":false,\"msg\":\"env 导出失败\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		} else {
			start_http_resp(c, 200, "application/octet-stream",
				"Content-Disposition: attachment; filename=\"env-mtd1-0x280000-128K.bin\"\r\n",
				(const uint8_t *)UPLOAD_BUF_ADDR, NAND_BLOCK_SIZE, -1);
		}
		return;
	}

	/* ---- env image export: full 512 KiB skipnand (good blocks compacted) ---- */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/env/image") == 0) {
		if (zxbw_env_export_full((uint8_t *)UPLOAD_BUF_ADDR, ZXBW_ENV_IMAGE_SIZE) != 0) {
			bsnprintf(json_buf, sizeof(json_buf), "{\"ok\":false,\"msg\":\"env 整区导出失败\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		} else {
			start_http_resp(c, 200, "application/octet-stream",
				"Content-Disposition: attachment; filename=\"env-mtd1-0x280000-512K.bin\"\r\n",
				(const uint8_t *)UPLOAD_BUF_ADDR, ZXBW_ENV_IMAGE_SIZE, -1);
		}
		return;
	}

	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/info") == 0) {
		int ubi_ready = 0, fw_ok = 0;
		uint32_t bad = 0, kbytes = 0, avg_ec = 0, cnt = 0, p;
		const struct mtd_info_entry *tbl = get_mtd_table(&cnt);
		int pos;

		ubi_get_status(&ubi_ready, &fw_ok, &bad, &kbytes, &avg_ec);
		pos = bsnprintf(json_buf, sizeof(json_buf),
				"{\"model\":\"%s\","
				"\"version\":\"%s\","
				"\"ubi_ready\":%s,"
				"\"fw_ok\":%s,"
				"\"oem_k1_ok\":%s,"
				"\"pt_layout\":\"%s\","
				"\"pt_vid\":%u,"
				"\"pt_manual\":%s,"
				"\"kernel_bytes\":%u,"
				"\"bad_blocks\":%u,"
				"\"avg_ec\":%u,"
				"\"parts\":[",
				hw_get_model_name(),
				BOOTWEB_VERSION,
				ubi_ready ? "true" : "false",
				fw_ok ? "true" : "false",
				oem_k1_is_valid() ? "true" : "false",
				hw_is_unicom_layout() ? "unicom" :
					(hw_is_telecom_layout() ? "telecom" : "std"),
				hw_partition_vid(),
				hw_get_part_layout_manual() >= 0 ? "true" : "false",
				kbytes, bad, avg_ec);
		if (pos < 0 || (size_t)pos >= sizeof(json_buf))
			pos = (int)sizeof(json_buf) - 1;
		for (p = 0U; p < cnt && (size_t)pos + 64U < sizeof(json_buf); p++) {
			int n = bsnprintf(json_buf + pos, sizeof(json_buf) - (size_t)pos,
					  "%s{\"idx\":%u,\"name\":\"%s\",\"size\":%u,\"off\":%u}",
					  p ? "," : "", p, tbl[p].name, tbl[p].size, tbl[p].offset);
			if (n <= 0 || (size_t)(pos + n) >= sizeof(json_buf))
				break;
			pos += n;
		}
		bsnprintf(json_buf + pos, sizeof(json_buf) - (size_t)pos, "]}");
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "GET") == 0 && bw_strncmp(path, "/api/backup?mtd=", 16) == 0) {
		const char *p = path + 16;
		int mtd_idx = 0, has_digit = 0;
		while (*p >= '0' && *p <= '9') {
			mtd_idx = mtd_idx * 10 + (*p - '0');
			has_digit = 1;
			p++;
			if (mtd_idx > 99)
				break;
		}
		if (has_digit && (*p == '\0' || *p == '&')) {
			uint32_t cnt = 0;
			const struct mtd_info_entry *tbl = get_mtd_table(&cnt);
			uint32_t bsz = prepare_mtd_backup_map(mtd_idx);
			if (bsz > 0 && (uint32_t)mtd_idx < cnt) {
				static char hdr_extra[128];
				bsnprintf(hdr_extra, sizeof(hdr_extra),
					  "Content-Disposition: attachment; filename=\"mtd%d_%s.bin\"\r\n",
					  mtd_idx, tbl[mtd_idx].name);
				start_http_resp(c, 200, "application/octet-stream", hdr_extra,
						NULL, bsz, mtd_idx);
				return;
			}
		}
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/rebuild_ubi") == 0) {
		static char msg[160];
		int rc = ubi_rebuild_partition(msg, sizeof(msg));
		g_bkp_cached_mtd = -1;
		g_bkp_cached_lidx = 0xffffffffU;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* 清空配置（factoryreset 等价）：只释放 rootfs_data 已映射的 PEB，
	 * 不动 kernel/rootfs/卷表，不重建 UBI。无请求体。 */
	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/clear_overlay") == 0) {
		static char msg[160];
		uint32_t freed = 0;
		int rc = ubi_clear_overlay(&freed, msg, sizeof(msg));
		g_bkp_cached_mtd = -1;
		g_bkp_cached_lidx = 0xffffffffU;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"freed\":%u,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", freed, msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/layout?set=oem") == 0) {
		bw_layout_select(BW_LAYOUT_OEM);
		g_bkp_cached_mtd = -1;
	} else if (bw_strcmp(method, "POST") == 0 &&
		   bw_strcmp(path, "/api/layout?set=compact") == 0) {
		bw_layout_select(BW_LAYOUT_COMPACT);
		g_bkp_cached_mtd = -1;
	} else if (bw_strcmp(method, "POST") == 0 &&
		   bw_strcmp(path, "/api/layout?set=auto") == 0) {
		bw_layout_select(BW_LAYOUT_AUTO);
		g_bkp_cached_mtd = -1;
	}

	/* ---- POST /api/ptable?set=auto|std|telecom|unicom: 分区刷写页右上角手动切换
	 * 原厂分区布局。仅本次运行有效(内存态), 不写 env/flash, 重启回到自动识别。
	 * 切换后必须清备份映射缓存(分区偏移变了)。 ---- */
	if (bw_strcmp(method, "POST") == 0 && bw_strncmp(path, "/api/ptable?set=", 16) == 0) {
		const char *v = path + 16;
		int layout;
		if (bw_strcmp(v, "auto") == 0)
			layout = -1;
		else if (bw_strcmp(v, "std") == 0)
			layout = (int)BW_PT_STD;
		else if (bw_strcmp(v, "telecom") == 0)
			layout = (int)BW_PT_TELECOM;
		else if (bw_strcmp(v, "unicom") == 0)
			layout = (int)BW_PT_UNICOM;
		else
			layout = -2;
		if (layout == -2) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"无效的分区布局参数\"}");
		} else {
			uint32_t i;
			hw_set_part_layout_manual(layout);
			/* 分区表偏移/大小变了: 备份映射与整片重建缓存全部失效 */
			g_bkp_cached_mtd = -1;
			g_bkp_cached_lidx = 0xffffffffU;
			for (i = 0U; i < MAX_MTD_PARTS; i++)
				g_bkp_map_ready[i] = 0U;
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":true,\"pt_layout\":\"%s\",\"pt_vid\":%u,\"pt_manual\":%s,"
				  "\"msg\":\"分区布局已切换为 %s（仅本次有效，重启后恢复自动识别）\"}",
				  hw_is_unicom_layout() ? "unicom" :
					(hw_is_telecom_layout() ? "telecom" : "std"),
				  hw_partition_vid(),
				  hw_get_part_layout_manual() >= 0 ? "true" : "false",
				  hw_is_unicom_layout() ? "联通（G7615 联通版 11 分区）" :
					(hw_is_telecom_layout() ? "电信（vid=91）" : "标准（HX5/移动）"));
		}
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* ---- POST /api/o: body is the raw `o` chain value; single-variable
	 * set keeps every other env pair intact. bootcmd stays factory-stock. ---- */
	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/o") == 0) {
		static char msg[160];
		char *body = (char *)UPLOAD_BUF_ADDR;
		uint32_t len = c->rx_content_len;
		int rc;
		while (len > 0 && (body[len - 1] == '\n' || body[len - 1] == '\r'))
			len--;
		body[len] = '\0';
		if (len == 0 || len > ZXBW_ENV_VALUE_MAX) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"o 链为空或超过 %u 字节\"}",
				  ZXBW_ENV_VALUE_MAX);
		} else {
			rc = zxbw_env_set("o", body, msg, sizeof(msg));
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":%s,\"msg\":\"%s\"}",
				  rc == 0 ? "true" : "false", msg);
		}
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* ---- POST /api/env/text: body is a full env listing (one key=value per
	 * line). This REPLACES the whole variable block (MAC preserved). ---- */
	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/env/text") == 0) {
		static char msg[160];
		char *body = (char *)UPLOAD_BUF_ADDR;
		uint32_t len = c->rx_content_len;
		uint32_t i, w = 0;
		int rc;
		/* Convert LF/CRLF line endings into the NUL separators zxbw_env_replace
		 * expects, skipping blank lines and stray CR. */
		for (i = 0; i < len; i++) {
			char ch = body[i];
			if (ch == '\n') {
				if (w > 0 && body[w - 1] != '\0')
					body[w++] = '\0';
			} else if (ch == '\r') {
				continue;
			} else {
				body[w++] = ch;
			}
		}
		if (w > 0 && body[w - 1] != '\0')
			body[w++] = '\0';
		rc = zxbw_env_replace(body, w, msg, sizeof(msg));
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* ---- POST /api/env/image: flash a 512 KiB skipnand env image back to
	 * blocks 20..23. Body is the raw image; size/CRC guarded in the driver. ---- */
	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/env/image") == 0) {
		static char msg[200];
		int rc;
		if (c->rx_content_len != ZXBW_ENV_IMAGE_SIZE) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"env 镜像大小必须是 %u 字节，收到 %u 字节\"}",
				  (unsigned)ZXBW_ENV_IMAGE_SIZE, (unsigned)c->rx_content_len);
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		rc = zxbw_env_import_full((const uint8_t *)UPLOAD_BUF_ADDR,
					  c->rx_content_len, msg, sizeof(msg));
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* 引导方式查询: 刷写随 /api/flash_commit?read=&bootm= 设置,
	 * 独立切换走 POST /api/boot_mode?read=&bootm=;
	 * 读取方式与 bootm 位置均从 env `o` 链形态推断（不写 state）。 */
	if (bw_strcmp(method, "GET") == 0 && bw_strcmp(path, "/api/layout") == 0) {
		const char *locked = "auto";
		struct zxbw_state st;
		int read_mode = ZXBW_READ_WEB, web_bootm = 0;

		bw_memset(&st, 0, sizeof(st));
		if (zxbw_load_state(&st) == 0) {
			uint8_t b = (uint8_t)(st.reserved0 & ZXBW_LAYOUT_MASK) >> 1U;
			if (b == 1U)
				locked = "oem";
			else if (b == 2U)
				locked = "compact";
		}
		uboot_env_o_mode(&read_mode, &web_bootm);
		{
			const char *krec = "probe";
			if (st.recipe_magic == ZXBW_RECIPE_MAGIC)
				krec = (st.kern_read_mode == ZXBW_KREAD_RAW_FIT) ? "rawfit" :
				       ((st.kern_read_mode == ZXBW_KREAD_UBI_VOL) ? "ubi" : "probe");
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":true,\"locked\":\"%s\",\"kern_start\":%u,\"kern_blocks\":%u,"
				  "\"ubi_start\":%u,\"ubi_blocks\":%u,\"ubi_mb\":%u,"
				  "\"rootfs_start\":%u,\"rootfs_blocks\":%u,"
				  "\"rdata_start\":%u,\"rdata_blocks\":%u,"
				  "\"rootfs_mb\":%u,\"rdata_mb\":%u,"
				  "\"read\":\"%s\",\"bootm\":\"%s\",\"k1_fit\":%d,"
				  "\"kernel_read\":\"%s\",\"kern_rec_start\":%u,\"kern_rec_len\":%u}",
				  locked,
				  (unsigned)g_kern_start_blk, (unsigned)g_kern_nr_blks,
				  (unsigned)g_ubi_start_blk, (unsigned)g_ubi_nr_blks,
				  (unsigned)((uint64_t)g_ubi_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
				  (unsigned)g_rootfs_start_blk, (unsigned)g_rootfs_nr_blks,
				  (unsigned)g_rdata_start_blk, (unsigned)g_rdata_nr_blks,
				  (unsigned)((uint64_t)g_rootfs_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
				  (unsigned)((uint64_t)g_rdata_nr_blks * NAND_BLOCK_SIZE / 1024U / 1024U),
				  read_mode_name(read_mode),
				  web_bootm ? "bootweb" : "ochain",
				  kernel1_fit_header_ok(),
				  krec, (unsigned)st.kern_start, (unsigned)st.kern_len);
		}
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/reboot") == 0) {
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":true,\"msg\":\"设备正在重启，请等待约 55~65 秒后访问 http://192.168.1.1/ ...\"}");
		c->pending_reboot = 1;
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* 启动系统（不重启）：退出恢复台, 交回主流程。原厂系统直接退出等
	 * 原厂引导; 已刷第三方系统则加载内核后 bootm (env o 有下一步 bootm
	 * 时交回 U-Boot, 没有则由 BootWeb 直接 bootm)。 */
	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/boot_installed") == 0) {
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":true,\"msg\":\"正在退出恢复台并启动系统，页面随后会断开（不重启设备）...\"}");
		c->pending_bootcont = 1;
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/flash") == 0) {
		static char msg[160];
		int rc;
		if (c->rx_content_len == 0 || c->rx_content_len > UPLOAD_MAX_SIZE) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"上传固件大小无效或超出限制\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		rc = mtd8_flash_image((const uint8_t *)UPLOAD_BUF_ADDR,
				      c->rx_content_len, 0, msg, sizeof(msg));
		g_bkp_cached_mtd = -1;
		g_bkp_cached_lidx = 0xffffffffU;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* 两步刷写·第一步: 上传固件到内存并只读探测, 返回包类型/内核独立
	 * 分区/DTB 声明布局, 前端据此提示用户并联动引导方式选择。 */
	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/upload_fw") == 0) {
		static char msg[192];
		struct fw_probe pr;
		int rc;
		const char *kind;
		int raw_ok;

		if (c->rx_content_len == 0 || c->rx_content_len > UPLOAD_MAX_SIZE) {
			g_fw_valid = 0;
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"上传固件大小无效或超出限制\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		g_fw_len = c->rx_content_len;
		rc = fw_probe_image((const uint8_t *)UPLOAD_BUF_ADDR, g_fw_len,
				    &pr, msg, sizeof(msg));
		if (rc != 0) {
			g_fw_valid = 0;
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"%s\"}", msg);
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		g_fw_valid = 1;
		kind = (pr.kind == FWPROBE_COMBO) ? "combo" : "ubi";
		/* 默认引导: 独立 kernel 分区 FIT -> o 链后读 (post) + o 链末尾 bootm;
		 * UBI 卷内核 -> BootWeb 读 (web) + o 链末尾 bootm。 */
		raw_ok = pr.has_kernel_part ? 1 : 0;
		{
			uint32_t rres = 0;
			char why_u[192];

			why_u[0] = 0;
			/* 复用判定直接以固件包 DTS 声明的 UBI 区间
			 * [ubi_start_blk, +ubi_blks) 读取 NAND，核对现存 UBI
			 * 是否与 DTS 布局相符（起点/范围/卷表/映射完整）；
			 * 不再拿运行时 g_ubi_* 当比对基准。相符才显示
			 * “利用之前 UBI 卷”并默认勾选（就地更新）；不符则
			 * 提示原因并走整区重建。 */
			int uok = 0;

			if (pr.has_kernel_part && pr.dts == 0) {
				if (pr.rdata_dedicated) {
					/* 独立 rootfs_data 分区: 复用勾选控制
					 * “仅清空 overlay 已用块”还是整区重建,
					 * 仅当该分区已有有效 UBI 卷时可勾选 */
					uok = pr.rdata_ubi_ok ? 1 : 0;
					if (!uok)
						bsnprintf(why_u, sizeof(why_u),
							  "rootfs_data 分区无有效 UBI 卷");
				} else if (pr.rootfs_lebs) {
					uok = ubi_fit_squash_reuse_probe(pr.rootfs_lebs,
									 pr.ubi_start_blk,
									 pr.ubi_blks,
									 &rres,
									 why_u,
									 sizeof(why_u));
				}
			}
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":true,\"kind\":\"%s\",\"kernel_part\":%d,\"dts\":%d,"
				  "\"kern_start\":%u,\"kern_blocks\":%u,\"ubi_start\":%u,\"ubi_blocks\":%u,"
				  "\"rootfs_start\":%u,\"rootfs_blocks\":%u,"
				  "\"rdata_start\":%u,\"rdata_blocks\":%u,"
				  "\"kern_mb\":%u,\"ubi_mb\":%u,"
				  "\"kern_part_mb\":%u,\"ubi_part_mb\":%u,"
				  "\"rootfs_part_mb\":%u,\"rdata_part_mb\":%u,"
				  "\"kern_label\":\"%s\",\"ubi_label\":\"%s\","
				  "\"read_default\":\"%s\",\"read_locked\":%d,"
				  "\"pre_ok\":%d,\"post_ok\":%d,\"bootm_default\":\"ochain\","
				  "\"kern_in_ubi\":%d,"
				  "\"rdata_dedicated\":%d,\"rdata_ubi_ok\":%d,"
				  "\"ubi_ok\":%s,\"ubi_msg\":\"%s\",\"kern_res\":%u,\"rootfs_res\":%u,"
				  "\"msg\":\"已上传并识别\"}",
				  kind, pr.has_kernel_part, pr.dts,
				  (unsigned)pr.kern_start_blk, (unsigned)pr.kern_blks,
				  (unsigned)pr.ubi_start_blk, (unsigned)pr.ubi_blks,
				  (unsigned)pr.rootfs_start_blk, (unsigned)pr.rootfs_blks,
				  (unsigned)pr.rdata_start_blk, (unsigned)pr.rdata_blks,
				  (unsigned)pr.kern_mb, (unsigned)pr.ubi_mb,
				  (unsigned)pr.kern_part_mb, (unsigned)pr.ubi_part_mb,
				  (unsigned)pr.rootfs_part_mb, (unsigned)pr.rdata_part_mb,
				  pr.kern_label, pr.ubi_label,
				  raw_ok ? "post" : "web", raw_ok ? 0 : 1,
				  raw_ok, raw_ok, pr.kern_in_ubi,
				  pr.rdata_dedicated, pr.rdata_ubi_ok,
				  uok ? "true" : "false", why_u,
				  0U, uok ? rres : 0U);
		}
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* 两步刷写·第二步: 确认写入 (使用 upload_fw 已上传的镜像)。
	 * 引导选项随请求执行: read=web|pre|post + bootm=ochain|bootweb
	 * (缺省 web/ochain)。pre/post 仅内核有独立分区(裸 FIT)时生效，否则
	 * 回退 read=web（BootWeb 启动后读内核，FIT/UBI 均可）。bootcmd 本身
	 * 始终保持原厂值，引导方式只写 env `o`（从链形态即可读回）。
	 * reuse=1 时 kernel+SquashFS 包优先就地更新（利用之前 UBI 卷），
	 * 条件不满足自动回退全量重建。 */
	{
		char rv[8];
		int read_mode, web_bootm, reuse;

		if (parse_boot_query(path, &read_mode, &web_bootm) != 0) {
			read_mode = ZXBW_READ_WEB;
			web_bootm = 0;
		}
		reuse = (query_param(path, "reuse", rv, sizeof(rv)) &&
			 bw_strcmp(rv, "1") == 0) ? 1 : 0;
		if (bw_strcmp(method, "POST") == 0 &&
		    bw_strncmp(path, "/api/flash_commit", 17) == 0) {
			static char msg[192];
			struct fw_probe pr;
			int rc, has_part, erc, want_read;

			if (!g_fw_valid || g_fw_len == 0) {
				bsnprintf(json_buf, sizeof(json_buf),
					  "{\"ok\":false,\"msg\":\"尚未上传固件，请先执行「上传并检测」\"}");
				start_http_resp(c, 200, "application/json", NULL,
						(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
				return;
			}
			has_part = (fw_probe_image((const uint8_t *)UPLOAD_BUF_ADDR, g_fw_len,
						   &pr, msg, sizeof(msg)) == 0) &&
				   pr.has_kernel_part;
			rc = mtd8_flash_image((const uint8_t *)UPLOAD_BUF_ADDR, g_fw_len,
					      reuse, msg, sizeof(msg));
			g_bkp_cached_mtd = -1;
			g_bkp_cached_lidx = 0xffffffffU;
			g_fw_valid = 0;
			if (rc != 0) {
				bsnprintf(json_buf, sizeof(json_buf),
					  "{\"ok\":false,\"msg\":\"%s\"}", msg);
				start_http_resp(c, 200, "application/json", NULL,
						(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
				return;
			}
			want_read = read_mode;
			if (read_mode != ZXBW_READ_WEB && !has_part)
				read_mode = ZXBW_READ_WEB;
			if (read_mode == ZXBW_READ_POST)
				web_bootm = 0;
			erc = uboot_env_apply_boot_mode(read_mode, web_bootm);
			{
				char bdesc[160];

				boot_mode_desc(read_mode, web_bootm, bdesc, sizeof(bdesc));
				if (erc == 0) {
					bsnprintf(json_buf, sizeof(json_buf),
						  "{\"ok\":true,\"msg\":\"%s；引导方式：%s%s\"}",
						  msg, bdesc,
						  (want_read != read_mode) ?
						  " (UBI: read->web)" : "");
				} else {
					bsnprintf(json_buf, sizeof(json_buf),
						  "{\"ok\":true,\"msg\":\"%s；env o 写入失败，本次开机仍由 BootWeb 读内核兜底\"}",
						  msg);
				}
			}
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
	}

	/* 独立切换引导方式 (不刷写): read=web|pre|post + bootm=ochain|bootweb。
	 * 只改写 env `o`（从链形态读回引导方式）, 不动 bootcmd、不写内核分区;
	 * 下次开机生效。pre/post 仅独立 kernel 分区裸 FIT 可用; UBI 卷内核只能
	 * read=web; post (交回后 o 链读内核) 的 bootm 只能在 o 链。 */
	if (bw_strcmp(method, "POST") == 0 &&
	    bw_strncmp(path, "/api/boot_mode", 14) == 0 &&
	    (path[14] == '\0' || path[14] == '?')) {
		char rv[16], bv[16], mstr[160];
		struct zxbw_state st;
		int read_mode = ZXBW_READ_WEB, web_bootm = 0, st_ok;

		if (query_param(path, "read", rv, sizeof(rv))) {
			read_mode = read_mode_parse(rv);
			if (read_mode < 0) {
				bsnprintf(json_buf, sizeof(json_buf),
					  "{\"ok\":false,\"msg\":\"read must be web|pre|post\"}");
				goto boot_mode_reply;
			}
		}
		if (query_param(path, "bootm", bv, sizeof(bv))) {
			if (bw_strcmp(bv, "ochain") == 0)
				web_bootm = 0;
			else if (bw_strcmp(bv, "bootweb") == 0)
				web_bootm = 1;
			else {
				bsnprintf(json_buf, sizeof(json_buf),
					  "{\"ok\":false,\"msg\":\"bootm 只能是 ochain 或 bootweb\"}");
				goto boot_mode_reply;
			}
		}
		st_ok = (zxbw_load_state(&st) == 0);
		if (!st_ok || st.recipe_magic != ZXBW_RECIPE_MAGIC) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"未刷入第三方系统，不能切换引导方式\"}");
			goto boot_mode_reply;
		}
		if (read_mode != ZXBW_READ_WEB &&
		    (st.kern_read_mode != ZXBW_KREAD_RAW_FIT ||
		     !kernel1_fit_header_ok())) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"UBI kernel: read=web only\"}");
			goto boot_mode_reply;
		}
		if (read_mode == ZXBW_READ_POST && web_bootm) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"post read: bootm=ochain only\"}");
			goto boot_mode_reply;
		}
		if (uboot_env_apply_boot_mode(read_mode, web_bootm) != 0) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"写入 env o 失败（env CRC 异常或 NAND 写失败）\"}");
			goto boot_mode_reply;
		}
		boot_mode_desc(read_mode, web_bootm, mstr, sizeof(mstr));
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":true,\"read\":\"%s\",\"bootm\":\"%s\","
			  "\"msg\":\"引导方式已切换为 %s（下次开机生效）\"}",
			  read_mode_name(read_mode),
			  web_bootm ? "bootweb" : "ochain", mstr);
boot_mode_reply:
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/boot_ram") == 0) {
		static char msg[200];

		if (c->rx_content_len == 0 || c->rx_content_len > FIT_MAX_SIZE) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"内存引导镜像大小无效或超过 31 MiB 上限\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		if (fit_validate_initramfs((const uint8_t *)UPLOAD_BUF_ADDR,
					   c->rx_content_len, msg, sizeof(msg)) != 0) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"%s\"}", msg);
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}

		/* Accepted: run do_bootm only after this response is fully ACKed.
		 * No flash write and no env/bootcmd change on this path.
		 *
		 * The FIT was received into UPLOAD_BUF_ADDR (0x90000000). ZTE's
		 * U-Boot 2016.01-rc3 must bootm from FIT_LOAD_ADDR (0x88000000):
		 * parsing/relocating a 64-bit FIT in place at 0x90000000 corrupts
		 * the ramdisk/recovery region and hits do_sync exception. Mirror it
		 * to the canonical load point first; dcache is cleaned in
		 * uboot_bootm_fit_common() against the new address. Space
		 * 0x88000000..+FIT_MAX_SIZE stays clear of force-web magic and the
		 * BootWeb image itself. */
		bw_memcpy((void *)FIT_LOAD_ADDR, (const void *)UPLOAD_BUF_ADDR,
			  c->rx_content_len);
		__asm__ volatile("dsb sy; isb" ::: "memory");
		g_ramboot_fit = (const uint8_t *)FIT_LOAD_ADDR;
		g_ramboot_len = c->rx_content_len;
		c->pending_ramboot = 1;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":true,\"msg\":\"校验通过，正在引导内存系统；页面随后会断开，断电或重启即回到原系统\"}");
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strcmp(path, "/api/update_bootweb") == 0) {
		static char msg[160];
		int rc;
		if (c->rx_content_len == 0 || c->rx_content_len > BOOTWEB_MAX_UIMAGE_SIZE) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"BootWeb 镜像大小无效或超过 256 KiB 上限\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		rc = bootweb_self_update((const uint8_t *)UPLOAD_BUF_ADDR,
					 c->rx_content_len, msg, sizeof(msg));
		g_bkp_cached_mtd = -1;
		g_bkp_cached_lidx = 0xffffffffU;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 && bw_strncmp(path, "/api/restore_mtd?mtd=", 21) == 0) {
		static char msg[256];
		const char *p = path + 21;
		int mtd_idx = 0, has_digit = 0, rc, mode = 0;
		while (*p >= '0' && *p <= '9') {
			mtd_idx = mtd_idx * 10 + (*p - '0');
			has_digit = 1;
			p++;
			if (mtd_idx > 99)
				break;
		}
		if (!has_digit || (*p != '\0' && *p != '&')) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"无效的分区编号参数\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		/* 可选 &mode=padnand|skipnand|oob；缺省 0=自动 */
		if (*p == '&') {
			if (bw_strncmp(p, "&mode=padnand", 13) == 0)
				mode = 1;
			else if (bw_strncmp(p, "&mode=skipnand", 14) == 0)
				mode = 2;
			else if (bw_strncmp(p, "&mode=oob", 9) == 0)
				mode = 3;
			else if (bw_strncmp(p, "&mode=auto", 10) != 0) {
				bsnprintf(json_buf, sizeof(json_buf),
					  "{\"ok\":false,\"msg\":\"无效的还原模式参数\"}");
				start_http_resp(c, 200, "application/json", NULL,
						(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
				return;
			}
		}
		if (c->rx_content_len == 0 || c->rx_content_len > RESTORE_MAX_SIZE) {
			bsnprintf(json_buf, sizeof(json_buf),
				  "{\"ok\":false,\"msg\":\"上传备份文件大小无效或超出 100 MiB 上限\"}");
			start_http_resp(c, 200, "application/json", NULL,
					(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
			return;
		}
		rc = mtd_restore_partition((uint32_t)mtd_idx, (const uint8_t *)UPLOAD_BUF_ADDR,
					   c->rx_content_len, mode, msg, sizeof(msg));
		g_bkp_cached_mtd = -1;
		g_bkp_cached_lidx = 0xffffffffU;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	/* Reset env `o` back to the install-time bootweb-only chain (used after
	 * restoring OEM partitions). Keeps BootWeb + bootzpon hook; no reboot. */
	if (bw_strcmp(method, "POST") == 0 &&
	    bw_strcmp(path, "/api/restore_boot_oem") == 0) {
		static char msg[256];
		int rc = bootweb_restore_boot_oem(msg, sizeof(msg));
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 &&
	    bw_strcmp(path, "/api/syzygy_restore") == 0) {
		static char msg[256];
		const uint8_t *img = NULL;
		int rc;

		/* body 非空 = 全新安装模式: body 即他家 uImage, 写入 A/B 双槽;
		 * body 为空 = 常规还原: 依赖设备上现存的有效槽位 (A/B 任一)。 */
		if (c->rx_content_len > 0) {
			if (c->rx_content_len > BOOTWEB_MAX_UIMAGE_SIZE) {
				bsnprintf(json_buf, sizeof(json_buf),
					  "{\"ok\":false,\"msg\":\"镜像超过 256 KiB 上限\"}");
				start_http_resp(c, 200, "application/json", NULL,
						(const uint8_t *)json_buf,
						(uint32_t)bw_strlen(json_buf), -1);
				return;
			}
			img = (const uint8_t *)UPLOAD_BUF_ADDR;
		}
		rc = syzygy_restore_boot(img, img ? c->rx_content_len : 0,
					 msg, sizeof(msg));

		if (rc == 0)
			c->pending_reboot = 1;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	if (bw_strcmp(method, "POST") == 0 &&
	    (bw_strcmp(path, "/api/restore_oem_boot") == 0 ||
	     bw_strcmp(path, "/api/restore_oem_boot?restore_saveenv=1") == 0 ||
	     bw_strcmp(path, "/api/restore_oem_boot?restore_saveenv=0") == 0)) {
		static char msg[256];
		int restore_saveenv = !(bw_strcmp(path, "/api/restore_oem_boot?restore_saveenv=0") == 0);
		int rc = bootweb_restore_oem_boot(msg, sizeof(msg), restore_saveenv);
		g_bkp_cached_mtd = -1;
		g_bkp_cached_lidx = 0xffffffffU;
		if (rc == 0)
			c->pending_reboot = 1;
		bsnprintf(json_buf, sizeof(json_buf),
			  "{\"ok\":%s,\"msg\":\"%s\"}",
			  rc == 0 ? "true" : "false", msg);
		start_http_resp(c, 200, "application/json", NULL,
				(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
		return;
	}

	bsnprintf(json_buf, sizeof(json_buf), "{\"ok\":false,\"msg\":\"404 Not Found\"}");
	start_http_resp(c, 404, "application/json", NULL,
			(const uint8_t *)json_buf, (uint32_t)bw_strlen(json_buf), -1);
}

static void parse_http_headers(struct tcp_conn *c)
{
	uint32_t i;
	for (i = 0; i + 4 <= c->rx_hdr_len; i++) {
		if (c->rx_hdr[i] == '\r' && c->rx_hdr[i + 1] == '\n' &&
		    c->rx_hdr[i + 2] == '\r' && c->rx_hdr[i + 3] == '\n') {
			uint32_t hdr_end = i + 4U;
			uint32_t extra = c->rx_hdr_len - hdr_end;
			uint32_t line_start = 0;
			c->rx_hdr[i + 2] = '\0';
			c->rx_hdr_done = 1;
			c->rx_content_len = 0;

			while (line_start < i) {
				if (ci_prefix((const char *)&c->rx_hdr[line_start],
					      "content-length:")) {
					const char *p = (const char *)&c->rx_hdr[line_start + 15];
					uint32_t cl = 0;
					while (*p == ' ' || *p == '\t')
						p++;
					while (*p >= '0' && *p <= '9') {
						cl = cl * 10U + (uint32_t)(*p - '0');
						p++;
					}
					c->rx_content_len = cl;
				}
				while (line_start < i && c->rx_hdr[line_start] != '\n')
					line_start++;
				line_start++;
			}

			{
				uint32_t max_upload = 0;
				if (bw_strncmp((const char *)c->rx_hdr, "POST /api/flash ", 16) == 0)
					max_upload = UPLOAD_MAX_SIZE;
				/* 两步刷写第一步: 上传固件到 UPLOAD_BUF_ADDR 供 fw_probe_image
				 * 只读探测。漏掉此项会让 body 不落内存、却按 Content-Length
				 * 探测未写入的缓冲 -> 连接被 RST, 前端报"传输中断"。*/
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/upload_fw ", 20) == 0)
					max_upload = UPLOAD_MAX_SIZE;
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/update_bootweb ", 25) == 0)
					max_upload = BOOTWEB_MAX_UIMAGE_SIZE;
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/syzygy_restore ", 25) == 0)
					max_upload = BOOTWEB_MAX_UIMAGE_SIZE; /* 可选: 他家镜像全新安装 */
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/boot_ram ", 19) == 0)
					max_upload = FIT_MAX_SIZE;
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/restore_mtd?mtd=", 26) == 0)
					max_upload = RESTORE_MAX_SIZE;
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/o ", 12) == 0)
					max_upload = ZXBW_ENV_VALUE_MAX + 16U;
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/env/text ", 19) == 0)
					max_upload = 0x20000U; /* 128 KiB env block */
				else if (bw_strncmp((const char *)c->rx_hdr, "POST /api/env/image ", 20) == 0)
					max_upload = ZXBW_ENV_IMAGE_SIZE; /* 512 KiB full env region */

				if (max_upload != 0 && c->rx_content_len > 0 &&
				    c->rx_content_len <= max_upload) {
					c->rx_is_upload = 1;
					c->rx_body_got = 0;
					if (extra) {
						uint32_t cp = (extra > c->rx_content_len) ? c->rx_content_len : extra;
						bw_memcpy((void *)UPLOAD_BUF_ADDR, c->rx_hdr + hdr_end, cp);
						c->rx_body_got = cp;
					}
					bprintf("[BootWeb] Receiving upload: %u bytes...\n",
						c->rx_content_len);
					if (c->rx_body_got >= c->rx_content_len) {
						tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
						dispatch_http_request(c);
					}
				} else {
					dispatch_http_request(c);
				}
			}
			return;
		}
	}
}

static void handle_tcp(int port, const uint8_t *eth_src, uint32_t src_ip,
		       uint32_t dst_ip, const uint8_t *tcp, uint32_t tcp_len)
{
	uint16_t src_port, dst_port, hlen, dlen;
	uint32_t seq, ack, wnd;
	uint8_t flags;
	struct tcp_conn *c = NULL;
	int i;
	uint64_t now = get_time_ms();

	if (tcp_len < 20U)
		return;
	src_port = be16_r(tcp + 0);
	dst_port = be16_r(tcp + 2);
	seq = be32_r(tcp + 4);
	ack = be32_r(tcp + 8);
	hlen = (uint16_t)((tcp[12] >> 4) * 4U);
	flags = tcp[13];
	wnd = be16_r(tcp + 14);
	if (hlen < 20U || hlen > tcp_len)
		return;
	dlen = (uint16_t)(tcp_len - hlen);

	if (dst_port != 80U) {
		if (!(flags & TCP_RST_F))
			tcp_send_rst(port, eth_src, dst_ip, src_ip, dst_port, src_port,
				     seq, ack, flags);
		return;
	}

	for (i = 0; i < TCP_SLOTS; i++) {
		if (g_conns[i].state != TS_FREE &&
		    g_conns[i].remote_ip == src_ip &&
		    g_conns[i].remote_port == src_port &&
		    g_conns[i].local_ip == dst_ip) {
			c = &g_conns[i];
			break;
		}
	}

	if (flags & TCP_RST_F) {
		if (c)
			c->state = TS_FREE;
		return;
	}

	if (flags & TCP_SYN_F) {
		if (!c) {
			int oldest = 0;
			for (i = 0; i < TCP_SLOTS; i++) {
				if (g_conns[i].state == TS_FREE) {
					c = &g_conns[i];
					break;
				}
				if (g_conns[i].last_act_ms < g_conns[oldest].last_act_ms)
					oldest = i;
			}
			if (!c)
				c = &g_conns[oldest];
		}
		bw_memset(c, 0, sizeof(*c));
		c->state = TS_SYN_RCVD;
		c->local_ip = dst_ip;
		c->remote_ip = src_ip;
		c->local_port = 80U;
		c->remote_port = src_port;
		c->out_port = port;
		bw_memcpy(c->remote_mac, eth_src, 6);
		g_iss_seed += 0x01010101U;
		c->iss = g_iss_seed;
		c->snd_una = c->iss;
		c->snd_nxt = c->iss + 1U;
		c->rcv_nxt = seq + 1U;
		c->peer_wnd = wnd ? wnd : TCP_MSS;
		c->last_act_ms = now;
		c->last_tx_ms = now;
		tcp_send_seg(c, TCP_SYN_F | TCP_ACK_F, c->iss, NULL, 0);
		return;
	}

	if (!c) {
		tcp_send_rst(port, eth_src, dst_ip, src_ip, dst_port, src_port,
			     seq, ack, flags);
		return;
	}

	c->out_port = port;
	c->last_act_ms = now;
	c->peer_wnd = wnd ? wnd : c->peer_wnd;

	if (flags & TCP_ACK_F) {
		if (c->state == TS_SYN_RCVD && ack == c->iss + 1U) {
			c->state = TS_ESTAB;
			c->snd_una = ack;
		} else if ((int32_t)(ack - c->snd_una) > 0 &&
			   (int32_t)(ack - c->snd_nxt) <= 0) {
			c->snd_una = ack;
			if (c->state == TS_FIN_WAIT &&
			    c->snd_una == c->iss + 1U + c->resp_total_len + 1U) {
				if (c->pending_reboot && !g_reboot_requested) {
					g_reboot_requested = 1;
					g_reboot_at_ms = now + 150ULL;
				}
				if (c->pending_ramboot && !g_ramboot_requested) {
					g_ramboot_requested = 1;
					g_ramboot_at_ms = now + 150ULL;
				}
				if (c->pending_bootcont && !g_bootcont_requested) {
					g_bootcont_requested = 1;
					g_bootcont_at_ms = now + 150ULL;
				}
				c->state = TS_FREE;
				return;
			}
		}
	}

	if (dlen > 0) {
		const uint8_t *payload = tcp + hlen;
		if (seq == c->rcv_nxt) {
			c->rcv_nxt += dlen;
			if (!c->rx_hdr_done) {
				uint32_t cp = dlen;
				if (c->rx_hdr_len + cp > sizeof(c->rx_hdr) - 1U)
					cp = sizeof(c->rx_hdr) - 1U - c->rx_hdr_len;
				if (cp) {
					bw_memcpy(c->rx_hdr + c->rx_hdr_len, payload, cp);
					c->rx_hdr_len += cp;
				}
				parse_http_headers(c);
				if (c->rx_hdr_done && c->rx_is_upload && cp < dlen &&
				    c->rx_body_got < c->rx_content_len) {
					uint32_t rem_seg = dlen - cp;
					uint32_t rem_body = c->rx_content_len - c->rx_body_got;
					uint32_t bcp = (rem_seg > rem_body) ? rem_body : rem_seg;
					bw_memcpy((void *)(UPLOAD_BUF_ADDR + c->rx_body_got),
						  payload + cp, bcp);
					c->rx_body_got += bcp;
					if (c->rx_body_got >= c->rx_content_len) {
						tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
						dispatch_http_request(c);
					}
				}
				if (c->rx_hdr_done && !c->resp_active)
					tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
			} else if (c->rx_is_upload && c->rx_body_got < c->rx_content_len) {
				uint32_t rem = c->rx_content_len - c->rx_body_got;
				uint32_t cp = (dlen > rem) ? rem : dlen;
				bw_memcpy((void *)(UPLOAD_BUF_ADDR + c->rx_body_got), payload, cp);
				c->rx_body_got += cp;
				tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
				if (c->rx_body_got >= c->rx_content_len)
					dispatch_http_request(c);
			} else {
				tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
			}
		} else {
			/* Out-of-order or duplicate segment: ACK current rcv_nxt immediately */
			tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
		}
	}

	if (flags & TCP_FIN_F) {
		if (seq == c->rcv_nxt)
			c->rcv_nxt += 1U;
		if (c->pending_reboot && !g_reboot_requested) {
			g_reboot_requested = 1;
			g_reboot_at_ms = now + 150ULL;
		}
		if (c->pending_ramboot && !g_ramboot_requested) {
			g_ramboot_requested = 1;
			g_ramboot_at_ms = now + 150ULL;
		}
		if (c->pending_bootcont && !g_bootcont_requested) {
			g_bootcont_requested = 1;
			g_bootcont_at_ms = now + 150ULL;
		}
		tcp_send_seg(c, TCP_ACK_F, c->snd_nxt, NULL, 0);
		if (c->state == TS_FIN_WAIT) {
			c->state = TS_FREE;
			return;
		}
	}

	if (c->resp_active)
		tcp_pump_tx(c);
}

static void process_eth_frame(int port, const uint8_t *pkt, uint32_t len)
{
	uint16_t ethertype;
	const uint8_t *ip;
	uint32_t ihl, tot_len, src_ip, dst_ip;
	uint8_t proto;

	if (len < 14U)
		return;
	ethertype = be16_r(pkt + 12);
	if (ethertype == 0x0806U) {
		handle_arp(port, pkt, len);
		return;
	}
	if (ethertype != 0x0800U || len < 34U)
		return;

	ip = pkt + 14;
	if ((ip[0] >> 4) != 4U)
		return;
	ihl = (uint32_t)(ip[0] & 0x0fU) * 4U;
	tot_len = be16_r(ip + 2);
	if (ihl < 20U || tot_len < ihl || 14U + tot_len > len)
		return;

	proto = ip[9];
	src_ip = be32_r(ip + 12);
	dst_ip = be32_r(ip + 16);

	if (proto == 17U && tot_len >= ihl + 8U) {
		const uint8_t *udp = ip + ihl;
		if (be16_r(udp + 2) == 67U)
			handle_dhcp(port, udp, tot_len - ihl);
		return;
	}

	if (!is_our_ip(dst_ip))
		return;

	if (proto == 1U)
		handle_icmp(port, pkt + 6, src_ip, dst_ip, ip + ihl, tot_len - ihl);
	else if (proto == 6U)
		handle_tcp(port, pkt + 6, src_ip, dst_ip, ip + ihl, tot_len - ihl);
}


/* 窗口期/正式服务共用的网络初始化 —— 真正"只建一次网"。
 * 从窗口 /recover/按键进入服务时链路已 up、TCP 连接仍在, 若再跑一遍
 * zx_eth_hw_init 会: 清 buffer pool/ring、g_tx_inflight 归零、g_phy_state
 * 打回 -1 触发 2~3 秒重新协商, 直接造成切换瞬间 ping 超时、页面 API
 * 状态查询全部超时。所以已建网就直接返回, 复用窗口期建立的链路与连接。 */
static void bootweb_net_start(const uint8_t mac[6])
{
	if (g_net_started)
		return;
	bw_memcpy(g_mac, mac, 6);
	ubi_get_status(NULL, NULL, NULL, NULL, NULL);
	zx_eth_hw_init(g_mac);
	g_net_started = 1;
}

void bootweb_net_init(const uint8_t mac[6])
{
	bootweb_net_start(mac);
}

/* 任一端口链路已 up? 直接读底层 g_phy_state (phy_poll_once 维护: link up
 * 且速率有效时为非 -1)。窗口期据此只在链路真正可用后才开始计访问时间。 */
int bootweb_net_link_up(void)
{
	int i;

	for (i = 0; i < BW_NR_PORTS; i++)
		if (g_phy_state[i] != -1)
			return 1;
	return 0;
}

/* 单次网络轮询: 收帧 + TCP 重传/回收 + PHY 链路。窗口期与正式服务共用,
 * 时基用静态变量, 保证窗口切到服务时不重复触发。 */
void bootweb_net_poll_once(void)
{
	static uint64_t last_tcp_ms = 0, last_phy_ms = 0;
	uint64_t now = get_time_ms();
	int i;

	eth_poll_rx();
	tx_reclaim();
	now = get_time_ms();

	if (now - last_tcp_ms >= 50ULL) {
		last_tcp_ms = now;
		for (i = 0; i < TCP_SLOTS; i++) {
			if (g_conns[i].state != TS_FREE) {
				if (g_conns[i].resp_active)
					tcp_pump_tx(&g_conns[i]);
				if (now > g_conns[i].last_act_ms &&
				    (now - g_conns[i].last_act_ms) > 30000ULL)
					g_conns[i].state = TS_FREE;
			}
		}
	}

	if (now - last_phy_ms >= 500ULL) {
		last_phy_ms = now;
		phy_poll_once();
	}
}

/* 窗口超时、交回系统引导前尽力清零网络硬件状态。
 * 350h 的外置 GPY211C 因 soft_reset 期望掉电态 + 边沿触发 port enable 而
 "清不干净", 只能靠 reset-only 构建规避; HX5 是 ZX279132 内置 GEPHY,
 * 这里把 3 处状态还原到接近 U-Boot 交回时的样子:
 *   1. SMAC 端口 RX/TX disable; 2. BMU disable + route clock 关回;
 *   3. GEPHY 重新置 BMCR_PDOWN, 让内核驱动从干净态 probe。
 * BOOTWEB_WINDOW_QUIESCE_FULL=0 时跳过第 3 步, 供内核网口异常时排查。 */
void bootweb_net_quiesce(void)
{
	int i;

	for (i = 0; i < BW_NR_PORTS; i++)
		mmio_w32(ZX32_SMAC_BASE(i),
			 mmio_r32(ZX32_SMAC_BASE(i)) & ~0x3U);
	zx32_xmac1_enable(0);	/* lan1 XMAC1: stop before handback */
	nppt_w(0x3c000U, 0U);	/* BMU disable */
	nppt_w(0x4000U, 2U);	/* route clock off, matching pre-init state */

#if BOOTWEB_WINDOW_QUIESCE_FULL
	for (i = 0; i < BW_NR_PORTS; i++) {
		mdio_write_reg(g_phy_addr[i], 0x00, 0x0800U); /* BMCR_PDOWN */
		mdio_write_reg(g_phy_addr[i], 0x1e, 0U);
	}
#endif
	g_net_started = 0;	/* 网络已清, 下次进入服务需重新建网 */
	bprintf("[BootWeb] Network quiesced before handback\n");
}

void bootweb_server_run(const uint8_t mac[6], const char *sn)
{
	uint64_t last_led_ms = 0;
	int led_on = 1;

	(void)sn;
	/* 不能清空 g_conns: 从窗口 /recover 进入时, 那条连接(及浏览器随后
	 * 的 GET /、/api/state)都在表里, 清掉会让页面状态查询超时。全局
	 * 静态区初值本就是 0, 直接进服务(magic)也无需清。 */
	g_reboot_requested = 0;
	g_bootcont_requested = 0;
	g_ramboot_requested = 0;
	g_ramboot_fit = (const uint8_t *)0;
	g_ramboot_len = 0U;
	g_bkp_cached_mtd = -1;
	g_bkp_cached_lidx = 0xffffffffU;
	bw_memset(g_bkp_map_ready, 0, sizeof(g_bkp_map_ready));

	bprintf("[BootWeb] Starting HTTP Recovery Server (http://192.168.1.1/)...\n");

	g_web_gate_open = 1;	/* 正式服务常开, 不再走窗口门禁 */
	bootweb_net_start(mac);
	led_set(GPIO_LED_FAULT, 1);
	led_set(GPIO_LED_POWER, 1);

	for (;;) {
		uint64_t now = get_time_ms();

		bootweb_net_poll_once();
		now = get_time_ms();

		if (now - last_led_ms >= 350ULL) {
			last_led_ms = now;
			led_on = !led_on;
			led_set(GPIO_LED_FAULT, led_on);
		}

		/* One-shot RAM boot runs only after the 200 response was ACKed and
		 * the socket closed. do_bootm never returns on success; on failure
		 * it returns here and the recovery page stays available. */
		if (g_ramboot_requested && now >= g_ramboot_at_ms) {
			static char rbmsg[200];
			g_ramboot_requested = 0;
			bootweb_boot_ram_fit(g_ramboot_fit, g_ramboot_len, rbmsg, sizeof(rbmsg));
			bprintf("[BootWeb] RAM boot rejected: %s\n", rbmsg);
			g_ramboot_fit = (const uint8_t *)0;
			g_ramboot_len = 0U;
		}

		if (g_bootcont_requested && now >= g_bootcont_at_ms) {
			g_bootcont_requested = 0;
			bootweb_net_quiesce();
			bprintf("[BootWeb] /api/boot_installed -> leaving recovery server\n");
			return;
		}

		if (g_reboot_requested && now >= g_reboot_at_ms)
			soc_reset();
	}
}
