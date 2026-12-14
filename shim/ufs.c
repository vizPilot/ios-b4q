/*
 * Milestone 5 probe: can we talk to the internal UFS that ABL booted from?
 *
 * Runs with the MMU off (all memory Device, so DMA is coherent with no cache
 * maintenance). Dumps the UFSHCI registers ABL left behind and, if the host
 * is enabled and the link is up, points the transfer request list at our own
 * buffers and issues READ-ONLY SCSI commands on LUN 0. Nothing is ever
 * written to the device: there is no SCSI WRITE in this file.
 *
 * Register layout and descriptor formats: JEDEC UFSHCI (JESD223).
 */
#include <stdint.h>
#include "console.h"
#include "ufs.h"

#define UFS_BASE	0x01d84000UL	/* ufshc@1d84000, b4q live FDT */

#define REG_CAP		0x00
#define REG_VER		0x08
#define REG_IS		0x20
#define REG_HCS		0x30
#define REG_HCE		0x34
#define REG_UTRLBA	0x50
#define REG_UTRLBAU	0x54
#define REG_UTRLDBR	0x58
#define REG_UTRLCLR	0x5c
#define REG_UTRLRSR	0x60
#define REG_IE		0x24
#define REG_UECPA	0x38
#define REG_UTMRLBA	0x70
#define REG_UTMRLBAU	0x74
#define REG_UTMRLRSR	0x80
#define REG_UIC_COMMAND	0x90
#define REG_UIC_COMMAND_ARG_1	0x94
#define REG_UIC_COMMAND_ARG_2	0x98
#define REG_UIC_COMMAND_ARG_3	0x9c

#define IS_UIC_COMMAND_COMPL	(1u << 10)
#define IS_UIC_POWER_MODE	(1u << 4)
#define UIC_CMD_DME_GET		0x01
#define UIC_CMD_DME_SET		0x02
#define UIC_CMD_DME_PEER_GET	0x03
#define UIC_CMD_DME_LINK_STARTUP	0x16

/* UniPro PHY-adapter attributes used for the HS gear-up (Linux unipro.h). */
#define PA_CONNECTEDTXDATALANES	0x1561
#define PA_TXGEAR		0x1568
#define PA_TXPWRMODE		0x1563
#define PA_TXTERMINATION	0x1569
#define PA_HSSERIES		0x156A
#define PA_PWRMODE		0x1571
#define PA_ACTIVETXDATALANES	0x1560
#define PA_ACTIVERXDATALANES	0x1580
#define PA_CONNECTEDRXDATALANES	0x1581
#define PA_RXGEAR		0x1583
#define PA_RXTERMINATION	0x1584
#define PA_MAXRXPWMGEAR		0x1586
#define PA_MAXRXHSGEAR		0x1587
#define PA_FAST_MODE		1
#define PA_HS_MODE_B		2

#define HCS_DP		(1u << 0)
#define HCS_UTRLRDY	(1u << 1)
#define HCS_UCRDY	(1u << 3)

#define BLOCK		4096u

static inline uint32_t ufs_rd(uint32_t off) { return *(volatile uint32_t *)(UFS_BASE + off); }
static inline void ufs_wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(UFS_BASE + off) = v; }

/* UTP transfer request descriptor (32 bytes). */
struct utrd {
	uint32_t dw0;		/* [31:28] CT, [26:25] DD, [24] I */
	uint32_t dw1;
	uint32_t dw2;		/* [7:0] OCS */
	uint32_t dw3;
	uint32_t ucdba;		/* command descriptor base, 128-byte aligned */
	uint32_t ucdbau;
	uint32_t resp;		/* [31:16] response UPIU offset, [15:0] length (DWORDs) */
	uint32_t prdt;		/* [31:16] PRDT offset, [15:0] entries (DWORDs/entries) */
};

/* UTP command descriptor: command UPIU, response UPIU, PRDT. */
struct ucd {
	uint8_t cmd[512];
	uint8_t resp[512];
	struct {
		uint32_t addr_lo, addr_hi, rsvd, dbc;	/* dbc = byte count - 1 */
	} prdt[1];
};

static struct utrd utrl[32] __attribute__((aligned(1024)));
static struct ucd ucd __attribute__((aligned(128)));
static uint8_t data[2 * BLOCK] __attribute__((aligned(4096)));

/* Everything the last command reported, for diagnostics. */
struct result {
	uint32_t rc, ocs, resp, status;
	uint8_t raw[64];		/* first 64 bytes of the response UPIU */
};
static struct result last;

static uint32_t gen32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/*
 * Diagnose the last response. The field offsets after the 12-byte header are
 * controller/spec dependent (residual, sense length, sense data), so the raw
 * first 64 bytes are dumped separately; these lines decode the likely
 * candidates. Sense layout: [2]&0xf = key, [12] = ASC, [13] = ASCQ.
 */
static void dump_last(const char *tag)
{
	con_hex2(tag, "rc=", last.rc, "ocs=", last.ocs);
	con_hex2(tag, "rsp=", last.raw[6], "st=", last.raw[7]);
	con_hex2("SNS", "dseg=", (uint32_t)last.raw[10] << 8 | last.raw[11],
	    "len=", (uint32_t)last.raw[32] << 8 | last.raw[33]);
	con_hex2("SNS", "key=", last.raw[34 + 2] & 0xf,
	    "asc=", (uint32_t)last.raw[34 + 12] << 8 | last.raw[34 + 13]);
}

/* Raw response UPIU, first 64 bytes as 16 big-endian dwords. */
static void dump_raw(const char *tag)
{
	con_hex2(tag, "0=", gen32(last.raw + 0), "1=", gen32(last.raw + 4));
	con_hex2(tag, "2=", gen32(last.raw + 8), "3=", gen32(last.raw + 12));
	con_hex2(tag, "4=", gen32(last.raw + 16), "5=", gen32(last.raw + 20));
	con_hex2(tag, "6=", gen32(last.raw + 24), "7=", gen32(last.raw + 28));
	con_hex2(tag, "8=", gen32(last.raw + 32), "9=", gen32(last.raw + 36));
	con_hex2(tag, "a=", gen32(last.raw + 40), "b=", gen32(last.raw + 44));
	con_hex2(tag, "c=", gen32(last.raw + 48), "d=", gen32(last.raw + 52));
	con_hex2(tag, "e=", gen32(last.raw + 56), "f=", gen32(last.raw + 60));
}

/* First six dwords only: header, result and the query value at bytes 20..23. */
static void dump_raw6(const char *tag)
{
	con_hex2(tag, "0=", gen32(last.raw + 0), "1=", gen32(last.raw + 4));
	con_hex2(tag, "2=", gen32(last.raw + 8), "3=", gen32(last.raw + 12));
	con_hex2(tag, "4=", gen32(last.raw + 16), "5=", gen32(last.raw + 20));
}

static uint64_t ticks(void)
{
	uint64_t t;
	__asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(t));
	return t;
}

/* The b4q arch timer runs at 19.2 MHz (the timeout above assumes it too). */
static void delay_ms(uint32_t ms)
{
	uint64_t start = ticks();
	while (ticks() - start < (uint64_t)ms * 19200)
		;
}

static void zero(void *p, unsigned n)
{
	volatile uint8_t *b = p;
	for (unsigned i = 0; i < n; i++)
		b[i] = 0;
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/*
 * Put one UPIU in transfer slot 0, ring the doorbell and wait for the host to
 * consume it and update the OCS. The MMU is off, so all memory is Device
 * memory: the controller's writes to utrl[] and ucd.resp[] are visible without
 * cache maintenance. Returns 0 if the command completed (which may still be a
 * SCSI CHECK CONDITION), 1 on timeout, 2 on a controller error, 3 if the
 * response is not a UPIU. The response UPIU is kept in last.raw.
 */
static uint32_t run_slot0(uint32_t dw0, const uint8_t *upiu, unsigned upiu_len,
    void *buf, uint32_t len)
{
	zero(&utrl[0], sizeof(utrl[0]));
	zero(&ucd, sizeof(ucd));
	for (unsigned i = 0; i < upiu_len; i++)
		ucd.cmd[i] = upiu[i];

	uintptr_t ucd_pa = (uintptr_t)&ucd;
	utrl[0].dw0 = dw0;
	utrl[0].dw2 = 0x0f;			/* OCS: invalid until the host updates it */
	utrl[0].ucdba = (uint32_t)ucd_pa;
	utrl[0].ucdbau = (uint32_t)(ucd_pa >> 32);
	utrl[0].resp = (512u / 4) << 16 | (512u / 4);
	if (len) {
		uintptr_t buf_pa = (uintptr_t)buf;
		ucd.prdt[0].addr_lo = (uint32_t)buf_pa;
		ucd.prdt[0].addr_hi = (uint32_t)(buf_pa >> 32);
		ucd.prdt[0].dbc = len - 1;
		utrl[0].prdt = (1024u / 4) << 16 | 1;
	}
	__asm__ volatile("dsb sy" ::: "memory");

	ufs_wr(REG_UTRLDBR, 1);
	uint64_t start = ticks();
	uint32_t ocs;
	for (;;) {
		ocs = *(volatile uint32_t *)&utrl[0].dw2 & 0xf;
		/* The doorbell clears when the request is fetched; the OCS is the
		 * completion. Wait for both so a slow response is not missed. */
		if (!(ufs_rd(REG_UTRLDBR) & 1) && ocs != 0x0f)
			break;
		if (ticks() - start > 19200000) {	/* 1 s */
			ufs_wr(REG_UTRLCLR, ~1u);	/* clear slot 0 (write 0 to the bit) */
			last.rc = 1;
			last.ocs = last.resp = last.status = 0;
			for (int i = 0; i < 64; i++)
				last.raw[i] = 0;
			return 1;
		}
	}
	__asm__ volatile("dsb sy" ::: "memory");
	last.ocs = ocs;
	last.resp = ucd.resp[6];		/* UPIU response, 0 = success */
	last.status = ucd.resp[7];		/* SCSI status, 0 = good */
	for (int i = 0; i < 64; i++)
		last.raw[i] = ucd.resp[i];
	if (ocs) {
		last.rc = 2;
		return 2;
	}
	if (ucd.resp[0] != 0x20 && ucd.resp[0] != 0x21 && ucd.resp[0] != 0x36) {
		/* 0x20 NOP IN, 0x21 COMMAND, 0x36 QUERY response */
		last.rc = 3;
		return 3;
	}
	last.rc = 0;
	return 0;
}

/*
 * Issue one SCSI command (read direction or no data) in slot 0.
 * Returns 0 on success, otherwise a code describing the failure stage.
 */
static uint32_t scsi(uint8_t lun, const uint8_t *cdb, unsigned cdb_len, void *buf, uint32_t len,
    uint32_t *ocs_out, uint32_t *status_out)
{
	uint8_t upiu[64];

	zero(upiu, sizeof(upiu));
	/* Command UPIU: header (12 bytes), expected length, CDB. */
	upiu[0] = 0x01;				/* transaction type: COMMAND */
	upiu[1] = len ? 0x40 : 0x00;		/* flags: R (data in) */
	upiu[2] = lun;
	upiu[3] = 0;				/* task tag must match the UTRL slot (0) */
	upiu[12] = len >> 24;
	upiu[13] = len >> 16;
	upiu[14] = len >> 8;
	upiu[15] = len;
	for (unsigned i = 0; i < cdb_len; i++)
		upiu[16 + i] = cdb[i];

	uint32_t rc = run_slot0((1u << 28) | ((len ? 2u : 0u) << 25) | (1u << 24),
	    upiu, 16 + cdb_len, buf, len);	/* UFS storage, dev->host */
	*ocs_out = last.ocs;
	*status_out = last.status;
	if (rc)
		return rc;
	if (last.resp || last.status) {		/* target failure / CHECK CONDITION */
		last.rc = 4;
		return 4;
	}
	return 0;
}

/*
 * QUERY REQUEST UPIU (device management, no data): opcode 0x05 reads a flag
 * into *value, 0x06 sets it. Linux's ufshcd_complete_dev_init() sets
 * fDeviceInit (idn 1) and polls until the device clears it; until then every
 * SCSI command returns NOT READY / INITIALIZING COMMAND REQUIRED (2/04/02).
 */
static uint32_t query_flag(uint8_t opcode, uint8_t idn, uint32_t *value)
{
	uint8_t upiu[32];

	zero(upiu, sizeof(upiu));
	upiu[0] = 0x16;				/* transaction type: QUERY REQUEST */
	upiu[2] = 0;				/* device management: LUN 0 */
	upiu[3] = 0;				/* task tag must match the UTRL slot (0) */
	/* dword_1 is big-endian: UPIU_HEADER_DWORD(0, func, 0, 0) -> func at byte 5. */
	upiu[5] = opcode == 0x05 ? 0x01 : 0x81;	/* standard read / write request */
	upiu[12] = opcode;
	upiu[13] = idn;

	uint32_t rc = run_slot0((1u << 28) | (1u << 24), upiu, sizeof(upiu), 0, 0);
	if (rc)
		return rc;
	if (last.raw[0] != 0x36 || last.resp || last.status) {
		last.rc = 4;
		return 4;
	}
	if (value)
		*value = gen32(last.raw + 20);
	return 0;
}

/*
 * NOP OUT (device management): Linux ufshcd_verify_dev_init() sends this
 * before fDeviceInit to confirm the device's UTP layer is ready after a
 * reset. All-zero UPIU except the transaction type; the device answers NOP IN
 * (0x20). Skipping it leaves the device answering SCSI with NOT READY /
 * INITIALIZING COMMAND REQUIRED.
 */
static uint32_t nop_out(void)
{
	uint8_t upiu[32];

	zero(upiu, sizeof(upiu));
	upiu[0] = 0x00;				/* transaction type: NOP OUT */
	upiu[3] = 0;				/* task tag = UTRL slot */

	uint32_t rc = run_slot0((1u << 28) | (1u << 24), upiu, sizeof(upiu), 0, 0);
	if (rc)
		return rc;
	if (last.raw[0] != 0x20 || last.resp || last.status) {
		last.rc = 4;
		return 4;
	}
	return 0;
}

/*
 * DME_LINK_STARTUP (UIC command 0x16): Linux always issues this after the
 * handoff, before NOP OUT and fDeviceInit, even when ABL left the link up.
 * Our earlier probes inherited ABL's link and could round-trip NOP/query
 * UPIUs, but SET_FLAG was rejected with 0xFF and SCSI stayed at 2/04/02.
 * Returns 0 on completion (result in *result), 1 on timeout.
 */
static uint32_t dme_link_startup(uint32_t *result, uint32_t *is_out)
{
	uint32_t is = ufs_rd(REG_IS);
	ufs_wr(REG_IS, is);			/* clear stale completion bits */
	ufs_wr(REG_UIC_COMMAND_ARG_1, 0);
	ufs_wr(REG_UIC_COMMAND_ARG_2, 0);
	ufs_wr(REG_UIC_COMMAND_ARG_3, 0);
	__asm__ volatile("dsb sy" ::: "memory");
	ufs_wr(REG_UIC_COMMAND, UIC_CMD_DME_LINK_STARTUP);

	uint64_t start = ticks();
	for (;;) {
		is = ufs_rd(REG_IS);
		if (is & IS_UIC_COMMAND_COMPL) {
			*result = ufs_rd(REG_UIC_COMMAND_ARG_2) & 0xff;
			*is_out = is;
			ufs_wr(REG_IS, is);
			break;
		}
		if (ticks() - start > 19200000) {	/* 1 s */
			*result = 0xffffff;
			*is_out = is;
			return 1;
		}
	}
	/* Wait until the UIC command layer is ready again (lists come later). */
	start = ticks();
	while (!(ufs_rd(REG_HCS) & 0x08) && ticks() - start <= 19200000)
		;
	return 0;
}

/*
 * Generic UIC command: write args, issue, poll IS.UCCS (and IS.UPMS when
 * wait_power, for PA_PWRMODE changes). Returns the UIC result code
 * (ARG2 low byte), or 0xff on timeout. ARG3 is returned via arg3_out.
 */
static uint32_t uic_exec(uint32_t cmd, uint32_t arg1, uint32_t arg2, uint32_t arg3,
    uint32_t *arg3_out, uint32_t *is_out, int wait_power)
{
	uint32_t is = ufs_rd(REG_IS);
	ufs_wr(REG_IS, is);
	ufs_wr(REG_UIC_COMMAND_ARG_1, arg1);
	ufs_wr(REG_UIC_COMMAND_ARG_2, arg2);
	ufs_wr(REG_UIC_COMMAND_ARG_3, arg3);
	__asm__ volatile("dsb sy" ::: "memory");
	ufs_wr(REG_UIC_COMMAND, cmd);
	uint64_t start = ticks();
	for (;;) {
		is = ufs_rd(REG_IS);
		if ((is & IS_UIC_COMMAND_COMPL) &&
		    (!wait_power || (is & IS_UIC_POWER_MODE))) {
			uint32_t res = ufs_rd(REG_UIC_COMMAND_ARG_2) & 0xff;
			if (arg3_out)
				*arg3_out = ufs_rd(REG_UIC_COMMAND_ARG_3);
			if (is_out)
				*is_out = is;
			ufs_wr(REG_IS, is);
			return res;
		}
		if (ticks() - start > 19200000 * 2) {	/* 2 s */
			if (arg3_out)
				*arg3_out = ufs_rd(REG_UIC_COMMAND_ARG_3);
			if (is_out)
				*is_out = is;
			return 0xff;
		}
	}
}

static uint32_t dme_get(uint32_t attr, int peer, uint32_t *val)
{
	uint32_t v = 0, is = 0;
	uint32_t rc = uic_exec(peer ? UIC_CMD_DME_PEER_GET : UIC_CMD_DME_GET,
	    attr << 16, 0, 0, &v, &is, 0);
	if (!rc)
		*val = v;
	return rc;
}

static uint32_t dme_set(uint32_t attr, uint32_t val, int wait_power, uint32_t *is_out)
{
	return uic_exec(UIC_CMD_DME_SET, attr << 16, 0, val, 0, is_out, wait_power);
}

/*
 * Gear the UniPro link up to the maximum HS gear, as in Linux
 * ufshcd_get_max_pwr_mode() + ufshcd_change_power_mode() (FAST_MODE =
 * HS, PA_HS_MODE_B): read connected lanes and max RX/TX HS gears
 * (local for RX, peer for TX), program gears/lanes/termination/HS
 * series, then DME_SET PA_PWRMODE = FAST<<4 | FAST and wait for
 * UIC_POWER_MODE. The inherited ABL link runs at PWM-G1; HS gearing is
 * what Android's kernel does before heavy I/O. Returns 0 on success.
 */
static uint32_t gear_up_hs(void)
{
	uint32_t lane_rx = 0, lane_tx = 0, gear_rx = 0, gear_tx = 0, is = 0, rc;

	rc = dme_get(PA_CONNECTEDRXDATALANES, 0, &lane_rx);
	con_hex2("PA", "lanerx rc=", rc, "n=", lane_rx);
	rc = dme_get(PA_CONNECTEDTXDATALANES, 0, &lane_tx);
	con_hex2("PA", "lanetx rc=", rc, "n=", lane_tx);
	rc = dme_get(PA_MAXRXHSGEAR, 0, &gear_rx);
	if (!gear_rx)
		rc = dme_get(PA_MAXRXPWMGEAR, 0, &gear_rx);
	(void)dme_get(PA_MAXRXHSGEAR, 1, &gear_tx);
	if (!gear_tx)
		(void)dme_get(PA_MAXRXPWMGEAR, 1, &gear_tx);
	con_hex2("PA", "maxrx=", gear_rx, "maxtx=", gear_tx);
	if (!lane_rx || !lane_tx || !gear_rx || !gear_tx)
		return 1;

	uint32_t first = 0;
#define DMESET(attr, val) do { uint32_t r_ = dme_set(attr, val, 0, 0); if (!first) first = r_; } while (0)
	DMESET(PA_RXGEAR, gear_rx);
	DMESET(PA_ACTIVERXDATALANES, lane_rx);
	DMESET(PA_RXTERMINATION, 1);
	DMESET(PA_TXGEAR, gear_tx);
	DMESET(PA_ACTIVETXDATALANES, lane_tx);
	DMESET(PA_TXTERMINATION, 1);
	DMESET(PA_HSSERIES, PA_HS_MODE_B);
#undef DMESET
	con_hex2("PA", "sets rc=", first, "x=", 0);

	rc = dme_set(PA_PWRMODE, (PA_FAST_MODE << 4) | PA_FAST_MODE, 1, &is);
	con_hex2("PA", "pwrmode rc=", rc, "is=", is);
	con_hex2("PA", "hcs=", ufs_rd(REG_HCS), "upmcrs=", (ufs_rd(REG_HCS) >> 8) & 7);
	return rc;
}

/*
 * Host reset by HCE toggle, as in Linux ufshcd_hba_enable(): stop the
 * lists, disable interrupts, HCE 1->0->1 and wait for UICCOMMANDRDY.
 * ABL left the controller enabled with a live link; issuing
 * DME_LINKSTARTUP directly on that inherited link failed on hardware
 * (UIC result 1), so the controller must be reset first.
 */
static uint32_t host_reset(void)
{
	ufs_wr(REG_UTRLRSR, 0);
	ufs_wr(REG_UTMRLRSR, 0);
	ufs_wr(REG_IE, 0);
	ufs_wr(REG_HCE, 0);
	uint64_t start = ticks();
	while ((ufs_rd(REG_HCE) & 1) && ticks() - start <= 1920000)	/* 100 ms */
		;
	uint32_t off_failed = (ufs_rd(REG_HCE) & 1) ? 1 : 0;
	delay_ms(1);
	ufs_wr(REG_HCE, 1);
	delay_ms(1);
	start = ticks();
	while (!(ufs_rd(REG_HCS) & 0x08) && ticks() - start <= 19200000)	/* 1 s */
		;
	con_hex2("RST", "off=", off_failed, "hce=", ufs_rd(REG_HCE));
	con_hex2("RST", "hcs=", ufs_rd(REG_HCS), "is=", ufs_rd(REG_IS));
	return off_failed;
}

static uint32_t read_blocks(uint32_t lba, uint32_t count, void *buf)
{
	uint8_t cdb[10] = { 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, count >> 8, count, 0 };
	uint32_t ocs, st;
	return scsi(0, cdb, sizeof(cdb), buf, count * BLOCK, &ocs, &st);
}

static uint64_t le64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--)
		v = v << 8 | p[i];
	return v;
}

/* Name the filesystem whose superblock starts at block lba (f2fs/ext4). */
static const char *fs_type(uint32_t lba)
{
	if (read_blocks(lba, 1, data))
		return "read error";
	const uint8_t *sb = data + 1024;
	if (sb[0] == 0x10 && sb[1] == 0x20 && sb[2] == 0xf5 && sb[3] == 0xf2)
		return "f2fs";
	if (sb[56] == 0x53 && sb[57] == 0xef)
		return "ext4";
	return "other";
}

/* One line per GPT entry of at least 64 MiB: name, first LBA, size in MiB (4K blocks). */
static void list_partitions(uint32_t entry_lba, uint32_t nent)
{
	static uint8_t ents[128 * 128] __attribute__((aligned(4096)));
	uint32_t blocks = (nent * 128 + BLOCK - 1) / BLOCK;
	if (read_blocks(entry_lba, blocks, ents)) {
		con_str("UFS PART", "read error");
		return;
	}
	for (uint32_t i = 0; i < nent; i++) {
		const uint8_t *e = ents + i * 128;
		uint64_t first = le64(e + 32), last = le64(e + 40);
		if (!first)
			continue;
		char name[17];
		for (int c = 0; c < 16; c++) {
			uint8_t ch = e[56 + 2 * c];
			name[c] = (ch >= 32 && ch < 127) ? ch : (ch ? '?' : 0);
		}
		name[16] = 0;
		if (((last - first + 1) >> 8) < 64)	/* keep the screen to the big ones */
			continue;
		con_hex2(name, "lba=", (uint32_t)first, "MiB=", (uint32_t)((last - first + 1) >> 8));
		if (!__builtin_strcmp(name, "userdata") || !__builtin_strcmp(name, "cust") ||
		    !__builtin_strcmp(name, "cache"))
			con_str(" fs", fs_type((uint32_t)first));
	}
}

void test_ufs(void)
{
	con_str("UFS", "milestone 5 probe (read-only)");
	uint32_t cap = ufs_rd(REG_CAP), hcs = ufs_rd(REG_HCS), hce = ufs_rd(REG_HCE);
	con_hex2("UFS", "ver=", ufs_rd(REG_VER), "cap=", cap);
	con_hex2("UFS", "hce=", hce, "hcs=", hcs);
	/* Real UFSHCI (JESD223) offsets, for comparison with the ones above. */
	con_hex2("UFS", "hcs28=", ufs_rd(0x28), "hce2c=", ufs_rd(0x2c));
	con_hex2("UFS", "r30=", ufs_rd(0x30), "r34=", ufs_rd(0x34));
	con_hex2("UFS", "ie=", ufs_rd(0x24), "is=", ufs_rd(REG_IS));
	con_hex2("UFS", "utrlba=", ufs_rd(REG_UTRLBA), "hi=", ufs_rd(REG_UTRLBAU));
	con_hex2("UFS", "dbr=", ufs_rd(REG_UTRLDBR), "nutrs=", (cap & 0x1f) + 1);

	/*
	 * Full Linux-style cold bring-up. ABL left HCE=1/HCS ready with a live
	 * link, but DME_LINKSTARTUP on that inherited link completed with UIC
	 * result 1 on hardware and SET_FLAG stayed 0xFF. So: save ABL's task
	 * list base, reset the host (HCE toggle), issue LINKSTARTUP, then
	 * program our transfer list (and restore the task list) ourselves.
	 */
	uint32_t saved_utmrlba = ufs_rd(REG_UTMRLBA);
	uint32_t saved_utmrlbau = ufs_rd(REG_UTMRLBAU);
	con_hex2("UFS", "utmrl=", saved_utmrlba, "rsr=", ufs_rd(REG_UTMRLRSR));
	uint32_t rrc = host_reset();
	con_hex2("RST", "rc=", rrc, "hce=", ufs_rd(REG_HCE));
	uint32_t uic_res = 0xffffff, uic_is = 0;
	uint32_t lrc = dme_link_startup(&uic_res, &uic_is);
	con_hex2("UIC", "link rc=", lrc, "res=", uic_res);
	con_hex2("UIC", "is=", uic_is, "hcs=", ufs_rd(REG_HCS));
	con_hex2("UIC", "uecpa=", ufs_rd(REG_UECPA), "rsr=", ufs_rd(REG_UTRLRSR));
	if (!(ufs_rd(REG_HCS) & HCS_DP)) {
		con_str("UIC", "device not present: stop");
		return;
	}

	/* Program the lists: stop, point at ours (task list restored), run. */
	ufs_wr(REG_UTRLRSR, 0);
	ufs_wr(REG_UTMRLRSR, 0);
	uintptr_t list = (uintptr_t)utrl;
	ufs_wr(REG_UTRLBA, (uint32_t)list);
	ufs_wr(REG_UTRLBAU, (uint32_t)(list >> 32));
	ufs_wr(REG_UTMRLBA, saved_utmrlba);
	ufs_wr(REG_UTMRLBAU, saved_utmrlbau);
	__asm__ volatile("dsb sy" ::: "memory");
	ufs_wr(REG_UTRLRSR, 1);
	ufs_wr(REG_UTMRLRSR, 1);
	con_hex2("UFS", "ours=", (uint32_t)list, "rsr=", ufs_rd(REG_UTRLRSR));
	/*
	 * Never ring a doorbell unless the host really uses our list: otherwise
	 * it would execute whatever ABL left in its own slot 0 (maybe a write).
	 */
	if (ufs_rd(REG_UTRLBA) != (uint32_t)list || ufs_rd(REG_UTRLBAU) != (uint32_t)(list >> 32) ||
	    !(ufs_rd(REG_UTRLRSR) & 1)) {
		con_str("UFS", "list base not taken: stop");
		return;
	}

	uint32_t ocs = 0, st = 0, rc;
	static const uint8_t tur[6] = { 0x00 };

	/*
	 * Replicate Linux ufshcd_probe_hba() for this diagnostic: DME link
	 * startup (above), NOP OUT (verify UTP), then SET fDeviceInit
	 * (flag 1), then poll until the device clears it. SCSI commands
	 * answer CHECK CONDITION, sense 2/04/02 (NOT READY, INITIALIZING
	 * COMMAND REQUIRED) until then. Every step is logged and a step
	 * failing does not abort, so one boot shows which stage fails.
	 * (NOP/tag 0 alone were not enough on hardware: see NOTES.md.)
	 */
	rc = nop_out();
	con_hex2("INIT", "nop rc=", rc, "type=", last.raw[0]);
	if (rc)
		dump_raw("NOP");
	uint32_t flag = 0xffffffff;
	rc = query_flag(0x05, 0x01, &flag);	/* READ FLAG fDeviceInit */
	con_hex2("INIT", "read rc=", rc, "flag=", flag);
	dump_raw6("RD");
	/* TUR before SET: did NOP OUT alone make the LUN ready? */
	rc = scsi(0, tur, sizeof(tur), 0, 0, &ocs, &st);
	con_hex2("TUR#0", "rc=", rc, "ocs/st=", ocs << 8 | st);
	dump_last("TUR");
	uint32_t qrc = query_flag(0x06, 0x01, 0);	/* SET FLAG fDeviceInit */
	con_hex2("INIT", "set rc=", qrc, "x=", 0);
	if (qrc)
		dump_raw("SET");
	uint32_t polls = 0;
	for (polls = 0; !qrc && polls < 300; polls++) {
		flag = 1;
		qrc = query_flag(0x05, 0x01, &flag);
		if (!qrc && !(flag & 1))
			break;
		delay_ms(5);
	}
	con_hex2("INIT", "poll rc=", qrc, "n=", polls);
	if (qrc)
		dump_raw("INIT");

	/* TUR: the simplest command. Any status here is not about the CDB data. */
	rc = scsi(0, tur, sizeof(tur), 0, 0, &ocs, &st);
	con_hex2("TUR#1", "rc=", rc, "ocs/st=", ocs << 8 | st);
	dump_last("TUR");

	/* REQUEST SENSE(6), 18 bytes, to see what the device is complaining about. */
	static const uint8_t rqs[6] = { 0x03, 0, 0, 0, 18, 0 };
	rc = scsi(0, rqs, sizeof(rqs), data, 18, &ocs, &st);
	con_hex2("RQSNS", "rc=", rc, "ocs/st=", ocs << 8 | st);
	con_hex2("RQD", "a=", gen32(data), "b=", gen32(data + 4));
	con_hex2("RQD", "c=", gen32(data + 8), "d=", gen32(data + 12));
	con_hex2("RQD", "e=", gen32(data + 16), "len=", 18);

	/* A second TUR after the sense read: is it a one-shot unit attention? */
	rc = scsi(0, tur, sizeof(tur), 0, 0, &ocs, &st);
	con_hex2("TUR#2", "rc=", rc, "ocs/st=", ocs << 8 | st);
	dump_last("TUR2");

	/*
	 * Time 16 reads of 2 blocks at the inherited (PWM) gear, gear the
	 * link up to max HS, then time the same reads again. This is the
	 * measurement that decides whether to port the gear-up to XNU.
	 */
	{
		uint64_t t0 = ticks();
		uint32_t trc = 0;
		for (int k = 0; k < 16 && !trc; k++)
			trc = read_blocks(2, 2, data);
		con_hex2("TIM", "pre rc=", trc, "ms=", (uint32_t)((ticks() - t0) / 19200));
	}
	rc = gear_up_hs();
	con_hex2("PA", "gearup rc=", rc, "x=", 0);
	{
		uint64_t t0 = ticks();
		uint32_t trc = 0;
		for (int k = 0; k < 16 && !trc; k++)
			trc = read_blocks(2, 2, data);
		con_hex2("TIM", "post rc=", trc, "ms=", (uint32_t)((ticks() - t0) / 19200));
	}

	static const uint8_t cap10[10] = { 0x25 };	/* READ CAPACITY(10) */
	rc = scsi(0, cap10, sizeof(cap10), data, 8, &ocs, &st);
	con_hex2("RDCAP", "rc=", rc, "ocs/st=", ocs << 8 | st);
	if (!rc)
		con_hex2("RDCAP", "lastlba=", be32(data), "blk=", be32(data + 4));

	/* READ(10) LBA 0, 2 blocks: protective MBR and the GPT header. */
	static const uint8_t rd10[10] = { 0x28, 0, 0, 0, 0, 0, 0, 0, 2, 0 };
	rc = scsi(0, rd10, sizeof(rd10), data, 2 * BLOCK, &ocs, &st);
	con_hex2("READ", "rc=", rc, "ocs/st=", ocs << 8 | st);
	if (rc) {
		dump_last("READ");
	} else {
		con_hex2("MBR", "sig=", data[510] | data[511] << 8, "type=", data[450]);
		const uint8_t *gpt = data + BLOCK;
		char sig[9];
		for (int i = 0; i < 8; i++)
			sig[i] = (gpt[i] >= 32 && gpt[i] < 127) ? gpt[i] : '.';
		sig[8] = 0;
		con_str("GPT", sig);
		uint32_t nent = gpt[80] | gpt[81] << 8 | gpt[82] << 16, esz = gpt[84] | gpt[85] << 8;
		uint32_t elba = gpt[72] | gpt[73] << 8;
		con_hex2("GPT", "entries=", nent, "lba=", elba);
		if (esz == 128 && nent <= 128)
			list_partitions(elba, nent);
	}

	/* REPORT LUNS: which LUNs does the device expose? */
	static const uint8_t rl[10] = { 0xa0, 0, 0, 0, 0, 0, 0, 0x10, 0x00, 0 };
	rc = scsi(0, rl, sizeof(rl), data, 4096, &ocs, &st);
	con_hex2("RPTLUN", "rc=", rc, "ocs/st=", ocs << 8 | st);
	if (!rc)
		con_hex2("RPTLUN", "len=", gen32(data), "l0=", data[8] | data[9] << 8);

	/* TUR on the other LUNs: one line each, status only. */
	for (uint32_t l = 1; l < 6; l++) {
		rc = scsi(l, tur, sizeof(tur), 0, 0, &ocs, &st);
		con_hex2("LUN", "n=", l, "rc/st=", rc << 8 | st);
	}
}
