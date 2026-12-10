/*
 * Minimal SCSI passthrough for Android/TWRP over /dev/sgN (SG_IO).
 * Read-only commands only. Build:
 *   aarch64-linux-gnu-gcc -O2 -static -o sgtest sgtest.c
 * On the b4q: /dev/sg3 = LUN 0, /dev/sg4 = LUN 1, ... /dev/sg8 = LUN 5.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <scsi/sg.h>

static unsigned char sense[64];

static unsigned be32(const unsigned char *p)
{
	return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static int do_cmd(const char *dev, unsigned char *cdb, int cdblen,
		  void *buf, unsigned len, int dir, int verbose)
{
	int fd = open(dev, O_RDWR);
	sg_io_hdr_t io;

	if (fd < 0) {
		printf("%s: open: %s\n", dev, strerror(errno));
		return -1;
	}
	memset(&io, 0, sizeof io);
	memset(sense, 0, sizeof sense);
	io.interface_id = 'S';
	io.dxfer_direction = dir;
	io.cmd_len = cdblen;
	io.cmdp = cdb;
	io.mx_sb_len = sizeof sense;
	io.sbp = sense;
	io.dxfer_len = len;
	io.dxferp = buf;
	io.timeout = 10000;
	if (ioctl(fd, SG_IO, &io) < 0) {
		printf("%s: SG_IO: %s\n", dev, strerror(errno));
		close(fd);
		return -1;
	}
	close(fd);
	printf("%s: status=%02x host=%02x driver=%02x sb=%u resid=%u\n",
	       dev, io.status, io.host_status, io.driver_status,
	       io.sb_len_wr, io.resid);
	if (io.sb_len_wr) {
		int n = io.sb_len_wr < 24 ? io.sb_len_wr : 24;
		printf("  sense:");
		for (int i = 0; i < n; i++)
			printf(" %02x", sense[i]);
		printf("\n");
		if ((sense[0] & 0x7f) == 0x70 || (sense[0] & 0x7f) == 0x71)
			printf("  fixed: key=0x%x asc=0x%02x ascq=0x%02x\n",
			       sense[2] & 0xf, sense[12], sense[13]);
		else if ((sense[0] & 0x7f) == 0x72 || (sense[0] & 0x7f) == 0x73)
			printf("  desc: key=0x%x asc=0x%02x ascq=0x%02x\n",
			       sense[1] & 0xf, sense[2], sense[3]);
	}
	if (verbose && buf && len) {
		unsigned char *p = buf;
		unsigned m = len < 64 ? len : 64;
		for (unsigned i = 0; i < m; i++) {
			printf("%02x%s", p[i], (i % 16 == 15) ? "\n" : " ");
		}
		if (m % 16)
			printf("\n");
	}
	return io.status == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
	static unsigned char buf[1 << 20];
	unsigned char cdb[16];
	const char *dev, *cmd;

	if (argc < 3) {
		printf("usage: %s dev tur|rqs|cap|read|luns|raw [args]\n", argv[0]);
		return 2;
	}
	dev = argv[1];
	cmd = argv[2];
	memset(cdb, 0, sizeof cdb);

	if (!strcmp(cmd, "tur"))
		return do_cmd(dev, cdb, 6, NULL, 0, SG_DXFER_NONE, 0);
	if (!strcmp(cmd, "rqs")) {
		unsigned char c[6] = { 0x03, 0, 0, 0, 18, 0 };
		return do_cmd(dev, c, 6, buf, 18, SG_DXFER_FROM_DEV, 1);
	}
	if (!strcmp(cmd, "cap")) {
		unsigned char c[10] = { 0x25 };
		int r = do_cmd(dev, c, 10, buf, 8, SG_DXFER_FROM_DEV, 1);
		if (!r)
			printf("  lastlba=%u blk=%u\n", be32(buf), be32(buf + 4));
		return r;
	}
	if (!strcmp(cmd, "read") && argc >= 5) {
		unsigned long lba = strtoul(argv[3], 0, 0);
		unsigned long cnt = strtoul(argv[4], 0, 0);
		unsigned char c[10] = { 0x28, 0,
			(lba >> 24) & 0xff, (lba >> 16) & 0xff, (lba >> 8) & 0xff, lba & 0xff,
			0, (cnt >> 8) & 0xff, cnt & 0xff, 0 };
		if (cnt > 256)
			cnt = 256;
		printf("read lba=%lu count=%lu\n", lba, cnt);
		return do_cmd(dev, c, 10, buf, cnt * 4096, SG_DXFER_FROM_DEV, 1);
	}
	if (!strcmp(cmd, "raw") && argc >= 4) {
		const char *hex = argv[3];
		int n = (int)strlen(hex) / 2;
		unsigned len = argc >= 5 ? strtoul(argv[4], 0, 0) : 0;
		if (n > 16)
			n = 16;
		for (int i = 0; i < n; i++) {
			unsigned v = 0;
			sscanf(hex + 2 * i, "%2x", &v);
			cdb[i] = v;
		}
		return do_cmd(dev, cdb, n, len ? buf : NULL, len,
			      len ? SG_DXFER_FROM_DEV : SG_DXFER_NONE, 1);
	}
	printf("unknown cmd\n");
	return 2;
}
