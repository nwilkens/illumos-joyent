/*
 * This file and its contents are supplied under the terms of the
 * Common Development and Distribution License ("CDDL"), version 1.0.
 * You may only use this file in accordance with the terms of version
 * 1.0 of the CDDL.
 *
 * A full copy of the text of the CDDL should have accompanied this
 * source.  A copy of the CDDL is also available via the Internet at
 * http://www.illumos.org/license/CDDL.
 */

/*
 * Copyright 2026 Edgecast Cloud LLC.
 */

/*
 * Stress the memory ordering of viona's virtqueue index accesses.  The test
 * plays the guest driver on another CPU: it publishes avail entries with a
 * release store of the avail index and reads used entries after an acquire
 * load of the used index, and it reuses every buffer as soon as viona hands
 * it back.  Each frame carries its sequence number and bytes derived from it,
 * so a frame that does not match means viona read a descriptor or buffer
 * before the index store that published it, or published a used entry before
 * it had finished with the buffer.
 *
 * TX frames are UDP over IPv4, large enough that viona loans the guest buffer
 * to MAC rather than copying it, so the TX used index is published from the
 * mblk free path.  RX frames come from the peer through DLPI.
 *
 * Usage: viona_ring_order [link peer].  Unicast between the two links must be
 * delivered by the MAC switch without leaving the host: a simnet pair, or two
 * VNICs on one NIC.
 */

#include <stdio.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <libdladm.h>
#include <libdllink.h>
#include <libdlpi.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#include <sys/ccompile.h>
#include <sys/ethernet.h>
#include <sys/time.h>
#include <sys/sysmacros.h>
#include <sys/vmm.h>
#include <sys/viona_io.h>
#include <vmmapi.h>
#include <virtio_spec.h>

#define	DEF_LINK	"bhyvetest_viona0"
#define	DEF_PEER	"bhyvetest_viona1"

#define	MEM_SIZE	(16 * 1024 * 1024)
#define	QSZ		256
#define	BUF_SZ		2048

/* Offsets from the start of guest RAM. */
#define	RX_RING_OFF	0x000000
#define	RX_BUF_OFF	0x010000
#define	TX_RING_OFF	0x100000
#define	TX_BUF_OFF	0x110000
CTASSERT(RX_BUF_OFF + QSZ * BUF_SZ <= TX_RING_OFF);
CTASSERT(TX_BUF_OFF + QSZ * BUF_SZ <= MEM_SIZE);

#define	RX_Q		0
#define	TX_Q		1
/* Two descriptors (header, frame) per TX packet. */
#define	TX_SLOTS	(QSZ / 2)

#define	VNET_HDR_SZ	10
#define	FRAME_SZ	1400
#define	UDP_PORT	0x7e57
#define	HDRS_SZ		(sizeof (struct ether_header) + 20 + 8)
#define	PAYLOAD_SZ	(FRAME_SZ - HDRS_SZ)

#define	NFRAMES		20000
#define	TIMEOUT_NS	(30 * NANOSEC)
/* TX frames the DLPI peer may be behind, so that it does not drop any. */
#define	TX_WINDOW	4

typedef struct vq {
	virtio_vq_desc_t	*vq_desc;
	virtio_vq_driver_t	*vq_avail;
	virtio_vq_device_t	*vq_used;
	uint16_t		*vq_avail_idx;
	uint16_t		*vq_used_idx;
	uint8_t			*vq_bufs;
	uint64_t		vq_buf_gpa;
	uint16_t		vq_next_avail;
	uint16_t		vq_last_used;
} vq_t;

static const char *test_name = "viona_ring_order";
static struct vmctx *ctx;
static uint8_t link_mac[ETHERADDRL];
static uint8_t peer_mac[ETHERADDRL];
static dlpi_handle_t peer_dh;

static bool rx_stop;
static uint32_t peer_good, peer_bad, peer_sent;
static uint32_t rx_consumed;
static uint8_t rx_seen[NFRAMES];

static bool
stopping(void)
{
	return (__atomic_load_n(&rx_stop, __ATOMIC_ACQUIRE));
}

static void
set_stop(bool v)
{
	__atomic_store_n(&rx_stop, v, __ATOMIC_RELEASE);
}

/* TX frames the peer has received, intact or not. */
static uint32_t
peer_seen(void)
{
	return (__atomic_load_n(&peer_good, __ATOMIC_RELAXED) +
	    __atomic_load_n(&peer_bad, __ATOMIC_RELAXED));
}

static void __NORETURN
fail(const char *fmt, ...)
{
	va_list ap;

	(void) printf("FAIL %s: ", test_name);
	va_start(ap, fmt);
	(void) vprintf(fmt, ap);
	va_end(ap);
	(void) printf("\n");
	if (ctx != NULL)
		vm_destroy(ctx);
	exit(EXIT_FAILURE);
}

static uint16_t
idx_acquire(const uint16_t *p)
{
	return (__atomic_load_n(p, __ATOMIC_ACQUIRE));
}

static void
idx_release(uint16_t *p, uint16_t v)
{
	__atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static uint8_t
pattern(uint32_t seq, uint_t i)
{
	return ((uint8_t)(seq * 131 + i * 7 + (i >> 8)));
}

/* Build a UDP/IPv4 frame from src to dst carrying seq. */
static void
build_frame(uint8_t *f, const uint8_t *dst, const uint8_t *src, uint32_t seq)
{
	struct ether_header *eh = (struct ether_header *)f;
	uint8_t *ip = f + sizeof (*eh);
	uint8_t *udp = ip + 20;
	uint8_t *pl = udp + 8;
	const uint16_t iplen = FRAME_SZ - sizeof (*eh);
	const uint16_t udplen = iplen - 20;
	uint32_t sum = 0;

	bcopy(dst, &eh->ether_dhost, ETHERADDRL);
	bcopy(src, &eh->ether_shost, ETHERADDRL);
	eh->ether_type = htons(ETHERTYPE_IP);

	bzero(ip, 20);
	ip[0] = 0x45;
	ip[2] = iplen >> 8;
	ip[3] = iplen & 0xff;
	ip[8] = 1;
	ip[9] = IPPROTO_UDP;
	/* 198.18.0.0/15 (RFC 2544 benchmarking) */
	ip[12] = 198; ip[13] = 18; ip[14] = 0; ip[15] = 1;
	ip[16] = 198; ip[17] = 18; ip[18] = 0; ip[19] = 2;
	for (uint_t i = 0; i < 20; i += 2)
		sum += (ip[i] << 8) | ip[i + 1];
	sum = (sum & 0xffff) + (sum >> 16);
	sum = (sum & 0xffff) + (sum >> 16);
	ip[10] = (~sum >> 8) & 0xff;
	ip[11] = ~sum & 0xff;

	udp[0] = udp[2] = UDP_PORT >> 8;
	udp[1] = udp[3] = UDP_PORT & 0xff;
	udp[4] = udplen >> 8;
	udp[5] = udplen & 0xff;
	udp[6] = udp[7] = 0;

	bcopy(&seq, pl, sizeof (seq));
	for (uint_t i = sizeof (seq); i < PAYLOAD_SZ; i++)
		pl[i] = pattern(seq, i);
}

/*
 * Check a received frame; returns false if it is ours and damaged, and sets
 * *ours if it is a test frame from src.
 */
static bool
check_frame(const uint8_t *f, size_t len, const uint8_t *src, bool *ours,
    uint32_t *seqp)
{
	const struct ether_header *eh = (const struct ether_header *)f;
	const uint8_t *udp = f + sizeof (*eh) + 20;
	const uint8_t *pl = udp + 8;
	uint32_t seq;

	*ours = false;
	if (len < HDRS_SZ || ntohs(eh->ether_type) != ETHERTYPE_IP ||
	    bcmp(&eh->ether_shost, src, ETHERADDRL) != 0 ||
	    f[sizeof (*eh) + 9] != IPPROTO_UDP ||
	    ((udp[2] << 8) | udp[3]) != UDP_PORT)
		return (true);
	*ours = true;
	if (len != FRAME_SZ)
		return (false);
	bcopy(pl, &seq, sizeof (seq));
	if (seq >= NFRAMES)
		return (false);
	for (uint_t i = sizeof (seq); i < PAYLOAD_SZ; i++) {
		if (pl[i] != pattern(seq, i))
			return (false);
	}
	*seqp = seq;
	return (true);
}

#define	DESC_SZ		(QSZ * sizeof (virtio_vq_desc_t))
#define	AVAIL_SZ	(sizeof (virtio_vq_driver_t) + \
	(QSZ + 1) * sizeof (uint16_t))
#define	USED_OFF	P2ROUNDUP(DESC_SZ + AVAIL_SZ, VIRTIO_PAGE_SIZE)
#define	RING_SZ		(USED_OFF + 2 * VIRTIO_PAGE_SIZE)

/* Clear a ring and hand its addresses to viona. */
static void
vq_init(int vfd, uint16_t qidx, uint64_t ring_off)
{
	const uint64_t ring_gpa = VM_HIGHMEM_BASE + ring_off;
	uint8_t *ring = vm_map_gpa(ctx, ring_gpa, RING_SZ);
	vioc_ring_init_modern_t ri = {
		.rim_index = qidx,
		.rim_qsize = QSZ,
		.rim_qaddr_desc = ring_gpa,
		.rim_qaddr_avail = ring_gpa + DESC_SZ,
		.rim_qaddr_used = ring_gpa + USED_OFF,
	};

	if (ring == NULL)
		fail("cannot map ring %u", qidx);
	bzero(ring, RING_SZ);
	if (ioctl(vfd, VNA_IOC_RING_INIT_MODERN, &ri) != 0)
		fail("VNA_IOC_RING_INIT_MODERN %u: %s", qidx, strerror(errno));
}

static void
vq_map(vq_t *vq, uint64_t ring_off, uint64_t buf_off)
{
	uint8_t *ring = vm_map_gpa(ctx, VM_HIGHMEM_BASE + ring_off, RING_SZ);

	vq->vq_desc = (virtio_vq_desc_t *)ring;
	vq->vq_avail = (virtio_vq_driver_t *)(ring + DESC_SZ);
	vq->vq_used = (virtio_vq_device_t *)(ring + USED_OFF);
	/* The ring structures are packed; the indices are 2-byte aligned. */
	vq->vq_avail_idx = (uint16_t *)(ring + DESC_SZ +
	    offsetof(virtio_vq_driver_t, vqdr_index));
	vq->vq_used_idx = (uint16_t *)(ring + USED_OFF +
	    offsetof(virtio_vq_device_t, vqde_index));
	vq->vq_buf_gpa = VM_HIGHMEM_BASE + buf_off;
	vq->vq_bufs = vm_map_gpa(ctx, vq->vq_buf_gpa, QSZ * BUF_SZ);
	if (ring == NULL || vq->vq_bufs == NULL)
		fail("cannot map ring memory");
	vq->vq_next_avail = 0;
	vq->vq_last_used = 0;
}

/* Hand the device descriptor head 'id'. */
static void
vq_post(vq_t *vq, uint16_t id)
{
	vq->vq_avail->vqdr_ring[vq->vq_next_avail % QSZ] = id;
	vq->vq_next_avail++;
	idx_release(vq->vq_avail_idx, vq->vq_next_avail);
}

static hrtime_t
deadline(void)
{
	return (gethrtime() + TIMEOUT_NS);
}

static void *
peer_rx_thread(void *arg __unused)
{
	uint8_t buf[2048];

	while (!stopping()) {
		size_t len = sizeof (buf);
		bool ours;
		uint32_t seq;
		int err = dlpi_recv(peer_dh, NULL, NULL, buf, &len, 100, NULL);

		if (err == DL_SYSERR && errno == EINTR)
			continue;
		if (err == DLPI_ETIMEDOUT)
			continue;
		if (err != DLPI_SUCCESS)
			fail("dlpi_recv: %s", dlpi_strerror(err));
		if (!check_frame(buf, len, link_mac, &ours, &seq))
			__atomic_fetch_add(&peer_bad, 1, __ATOMIC_RELAXED);
		else if (ours)
			__atomic_fetch_add(&peer_good, 1, __ATOMIC_RELAXED);
	}
	return (NULL);
}

static void
test_tx(int vfd)
{
	vq_t vq;
	pthread_t tid;
	uint16_t freeids[TX_SLOTS];
	uint32_t seq = 0, inflight = 0, nfree = 0;
	hrtime_t end = deadline();

	vq_map(&vq, TX_RING_OFF, TX_BUF_OFF);
	set_stop(false);
	if (pthread_create(&tid, NULL, peer_rx_thread, NULL) != 0)
		fail("pthread_create");

	for (uint_t s = 0; s < TX_SLOTS; s++) {
		virtio_vq_desc_t *d = &vq.vq_desc[s * 2];
		const uint64_t gpa = vq.vq_buf_gpa + (uint64_t)s * BUF_SZ;

		d[0].vqd_addr = gpa;
		d[0].vqd_len = VNET_HDR_SZ;
		d[0].vqd_flags = VIRTQ_DESC_F_NEXT;
		d[0].vqd_next = s * 2 + 1;
		d[1].vqd_addr = gpa + 64;
		d[1].vqd_len = FRAME_SZ;
		d[1].vqd_flags = 0;
		freeids[nfree++] = s * 2;
	}

	while (seq < NFRAMES || inflight > 0) {
		const uint16_t used = idx_acquire(vq.vq_used_idx);
		bool posted = false;

		while (vq.vq_last_used != used) {
			const virtio_vq_elem_t *e =
			    &vq.vq_used->vqde_ring[vq.vq_last_used % QSZ];
			const uint32_t id = e->vqe_start;

			if (id >= QSZ || (id & 1) != 0)
				fail("TX used ring returned id %u", id);
			if (inflight == 0 || nfree == TX_SLOTS)
				fail("TX used ring returned more than posted");
			vq.vq_last_used++;
			inflight--;
			freeids[nfree++] = id;
		}
		/* Reuse each buffer as soon as the peer has room. */
		while (nfree > 0 && seq < NFRAMES &&
		    seq - peer_seen() < TX_WINDOW) {
			const uint16_t id = freeids[--nfree];
			uint8_t *b = vq.vq_bufs + (size_t)(id / 2) * BUF_SZ;

			bzero(b, VNET_HDR_SZ);
			build_frame(b + 64, peer_mac, link_mac, seq++);
			vq_post(&vq, id);
			inflight++;
			posted = true;
		}
		if (posted && ioctl(vfd, VNA_IOC_RING_KICK, TX_Q) != 0)
			fail("VNA_IOC_RING_KICK: %s", strerror(errno));
		if (posted)
			end = deadline();
		else
			(void) usleep(20);
		if (gethrtime() > end) {
			fail("TX stalled: %u sent, %u in flight, peer saw %u",
			    seq, inflight, peer_seen());
		}
	}

	/* Let the peer drain. */
	end = gethrtime() + 2 * NANOSEC;
	while (peer_seen() < NFRAMES && gethrtime() < end)
		(void) usleep(1000);
	set_stop(true);
	(void) pthread_join(tid, NULL);

	(void) printf("TX: %u frames, peer got %u intact, %u damaged\n",
	    NFRAMES, peer_good, peer_bad);
	if (peer_bad != 0)
		fail("TX: %u damaged frames", peer_bad);
	if (peer_good < NFRAMES - TX_WINDOW)
		fail("TX: only %u of %u frames arrived", peer_good, NFRAMES);
}

static void *
peer_tx_thread(void *arg __unused)
{
	uint8_t f[FRAME_SZ];

	for (uint32_t seq = 0; seq < NFRAMES; seq++) {
		/* Stay within the ring so most frames have a buffer. */
		while (seq - __atomic_load_n(&rx_consumed, __ATOMIC_RELAXED) >
		    QSZ * 3 / 4 && !stopping())
			(void) usleep(20);
		if (stopping())
			break;
		build_frame(f, link_mac, peer_mac, seq);
		if (dlpi_send(peer_dh, NULL, 0, f, sizeof (f), NULL) !=
		    DLPI_SUCCESS)
			fail("dlpi_send");
		__atomic_store_n(&peer_sent, seq + 1, __ATOMIC_RELAXED);
	}
	return (NULL);
}

static void
test_rx(void)
{
	vq_t vq;
	pthread_t tid;
	uint_t good = 0, bad = 0;
	hrtime_t idle = 0;

	vq_map(&vq, RX_RING_OFF, RX_BUF_OFF);
	for (uint16_t i = 0; i < QSZ; i++) {
		vq.vq_desc[i].vqd_addr = vq.vq_buf_gpa + (uint64_t)i * BUF_SZ;
		vq.vq_desc[i].vqd_len = BUF_SZ;
		vq.vq_desc[i].vqd_flags = VIRTQ_DESC_F_WRITE;
		vq_post(&vq, i);
	}

	set_stop(false);
	if (pthread_create(&tid, NULL, peer_tx_thread, NULL) != 0)
		fail("pthread_create");

	for (;;) {
		const uint16_t used = idx_acquire(vq.vq_used_idx);

		if (idle == 0)
			idle = gethrtime();
		if (gethrtime() - idle > 2 * NANOSEC)
			break;
		if (vq.vq_last_used == used) {
			(void) usleep(20);
			continue;
		}
		while (vq.vq_last_used != used) {
			const virtio_vq_elem_t *e =
			    &vq.vq_used->vqde_ring[vq.vq_last_used % QSZ];
			const uint32_t id = e->vqe_start;
			const uint32_t len = e->vqe_len;
			uint8_t *b;
			bool ours;
			uint32_t seq;

			if (id >= QSZ || len > BUF_SZ || len < VNET_HDR_SZ)
				fail("RX used entry id %u len %u", id, len);
			b = vq.vq_bufs + (size_t)id * BUF_SZ;
			if (!check_frame(b + VNET_HDR_SZ, len - VNET_HDR_SZ,
			    peer_mac, &ours, &seq) ||
			    (ours && rx_seen[seq]++ != 0))
				bad++;
			else if (ours)
				good++;
			/* A stale byte left here would show up as damage. */
			bzero(b, len);
			vq.vq_last_used++;
			vq_post(&vq, id);
			/*
			 * Other traffic on the link, such as LAN broadcasts
			 * on a VNIC, neither paces the peer nor keeps the
			 * test running.
			 */
			if (ours) {
				__atomic_fetch_add(&rx_consumed, 1,
				    __ATOMIC_RELAXED);
				idle = 0;
			}
		}
	}
	set_stop(true);
	(void) pthread_join(tid, NULL);

	(void) printf("RX: %u of %u frames sent, ring got %u intact, "
	    "%u damaged or repeated\n", peer_sent, NFRAMES, good, bad);
	if (bad != 0)
		fail("RX: %u damaged frames", bad);
	if (peer_sent != NFRAMES)
		fail("RX: the peer sent only %u of %u frames", peer_sent,
		    NFRAMES);
	if (good < NFRAMES / 2)
		fail("RX: only %u of %u frames arrived", good, NFRAMES);
}

static void
link_info(const char *name, datalink_id_t *idp, uint8_t *mac)
{
	dladm_handle_t dh;
	dlpi_handle_t lh;
	uint8_t addr[DLPI_PHYSADDR_MAX];
	size_t alen = sizeof (addr);

	if (dladm_open(&dh) != DLADM_STATUS_OK)
		fail("dladm_open");
	if (dladm_name2info(dh, name, idp, NULL, NULL, NULL) !=
	    DLADM_STATUS_OK)
		fail("no datalink %s", name);
	dladm_close(dh);

	if (dlpi_open(name, &lh, 0) != DLPI_SUCCESS)
		fail("dlpi_open %s", name);
	if (dlpi_get_physaddr(lh, DL_CURR_PHYS_ADDR, addr, &alen) !=
	    DLPI_SUCCESS || alen != ETHERADDRL)
		fail("no MAC address for %s", name);
	dlpi_close(lh);
	bcopy(addr, mac, ETHERADDRL);
}

int
main(int argc, char *argv[])
{
	const char *link = argc > 2 ? argv[1] : DEF_LINK;
	const char *peer = argc > 2 ? argv[2] : DEF_PEER;
	char name[VM_MAX_NAMELEN];
	datalink_id_t linkid, peerid;
	uint64_t features = 0;
	int vfd, err;

	(void) setvbuf(stdout, NULL, _IOLBF, 0);
	link_info(link, &linkid, link_mac);
	link_info(peer, &peerid, peer_mac);

	(void) snprintf(name, sizeof (name), "bhyve-test-%s-%d", test_name,
	    getpid());
	if (vm_create(name, 0) != 0)
		fail("vm_create: %s", strerror(errno));
	if ((ctx = vm_open(name)) == NULL)
		fail("vm_open: %s", strerror(errno));
	if (vm_setup_memory(ctx, MEM_SIZE, VM_MMAP_ALL) != 0)
		fail("vm_setup_memory: %s", strerror(errno));

	if ((vfd = open("/dev/viona", O_RDWR)) < 0)
		fail("open /dev/viona: %s", strerror(errno));
	vioc_create_t vc = {
		.c_linkid = linkid,
		.c_vmfd = vm_get_device_fd(ctx),
	};
	if (ioctl(vfd, VNA_IOC_CREATE, &vc) != 0)
		fail("VNA_IOC_CREATE: %s", strerror(errno));
	if (ioctl(vfd, VNA_IOC_SET_FEATURES, &features) != 0)
		fail("VNA_IOC_SET_FEATURES: %s", strerror(errno));

	vq_init(vfd, RX_Q, RX_RING_OFF);
	vq_init(vfd, TX_Q, TX_RING_OFF);

	if ((err = dlpi_open(peer, &peer_dh, DLPI_RAW)) != DLPI_SUCCESS)
		fail("dlpi_open %s: %s", peer, dlpi_strerror(err));
	if ((err = dlpi_bind(peer_dh, ETHERTYPE_IP, NULL)) != DLPI_SUCCESS)
		fail("dlpi_bind: %s", dlpi_strerror(err));

	test_tx(vfd);

	if (ioctl(vfd, VNA_IOC_RING_KICK, RX_Q) != 0)
		fail("VNA_IOC_RING_KICK: %s", strerror(errno));
	test_rx();

	dlpi_close(peer_dh);
	(void) close(vfd);
	vm_destroy(ctx);
	(void) printf("PASS %s\n", test_name);
	return (EXIT_SUCCESS);
}
