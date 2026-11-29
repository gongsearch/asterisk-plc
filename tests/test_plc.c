/*
 * Unit tests of codecs/plc_g7xx.h:
 *  1. at 8 kHz bit-identical to Asterisk's main/plc.c (random signals, block sizes and losses)
 *  2. at 16 kHz: a voiced signal is continued (better than silence), the substitute fades out
 *     after 50 ms, and the joins have no clicks
 *  3. loss detection: losses, reordering, duplicates, DTX, wrap-around, outages, jitter buffer
 *
 * build: gcc -O1 -fsanitize=address,undefined -Itests/stub -I<asterisk>/include -Icodecs \
 *            -o test_plc tests/test_plc.c plc_core.c -lm
 * with plc_core.c = main/plc.c without its module part: sed "/^static int reload_module/,$d" main/plc.c
 */
#include "asterisk.h"
#include "asterisk/plc.h"
#include "plc_g7xx.h"
#include <stdio.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; if (failures < 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static unsigned int rnd = 12345;
static unsigned int rand32(void) { rnd = rnd * 1103515245 + 12345; return rnd >> 1; }

/* voiced test signal: harmonics of a slowly gliding f0 plus a little noise */
static void voiced(int16_t *x, int n, int rate, double f0a, double f0b, double amp, double *phase)
{
	int i, h;
	for (i = 0; i < n; i++) {
		double f0 = f0a + (f0b - f0a) * i / n, v = 0;
		*phase += 2 * M_PI * f0 / rate;
		for (h = 1; h <= 8 && h * f0 < rate / 2.2; h++) {
			v += sin(h * *phase) / h;
		}
		x[i] = (int16_t) (amp * v + (int) (rand32() % 201) - 100);
	}
}

static void test_identical_8k(void)
{
	int run;
	for (run = 0; run < 300; run++) {
		plc_state_t a;
		struct g7xx_plc b;
		double ph = 0;
		int blk, k;
		plc_init(&a);
		g7xx_plc_init(&b, 8000);
		for (blk = 0; blk < 120; blk++) {
			static const int sizes[] = { 80, 160, 240, 320 };
			int16_t x[320], y[320];
			int n = sizes[rand32() % 4], lost = rand32() % 100 < 15 + run % 40;
			voiced(x, n, 8000, 90 + run % 150, 100 + (run * 7) % 140, 2000 + run * 40, &ph);
			memcpy(y, x, sizeof(x));
			if (lost) {
				plc_fillin(&a, x, n);
				g7xx_plc_fillin(&b, y, n);
			} else {
				plc_rx(&a, x, n);
				g7xx_plc_rx(&b, y, n);
			}
			for (k = 0; k < n && x[k] == y[k]; k++);
			CHECK(k == n, "run %d block %d (%s, %d samples): differs at %d (%d vs %d)", run, blk, lost ? "fillin" : "rx", n, k, x[k], y[k]);
		}
	}
}

static double energy(const int16_t *x, int n) { double e = 0; while (n--) e += (double) x[n] * x[n]; return e; }

static void test_16k(void)
{
	int run, better = 0;
	for (run = 0; run < 50; run++) {
		struct g7xx_plc s;
		int16_t ref[16000], out[16000];
		double ph = 0, e_plc = 0, e_zero = 0;
		int i, maxjump = 0, sigjump = 0;
		g7xx_plc_init(&s, 16000);
		voiced(ref, 16000, 16000, 100 + run * 3, 105 + run * 3, 3000, &ph);
		memcpy(out, ref, sizeof(out));
		/* 1 s in 20 ms blocks (320 samples), blocks 10, 30-31 and 50-54 lost */
		for (i = 0; i < 50; i++) {
			int16_t *b = out + i * 320, lost = i == 10 || i == 30 || i == 31 || (i >= 40 && i <= 44);
			if (lost) {
				g7xx_plc_fillin(&s, b, 320);
			} else {
				g7xx_plc_rx(&s, b, 320);
			}
		}
		/* single 20 ms loss: the substitute is closer to the signal than silence */
		for (i = 3200; i < 3520; i++) {
			e_plc += (double) (out[i] - ref[i]) * (out[i] - ref[i]);
			e_zero += (double) ref[i] * ref[i];
		}
		better += e_plc < e_zero;
		/* 100 ms loss (blocks 40-44): silent from 50 ms on */
		CHECK(energy(out + 40 * 320 + 800 + 10, 1600 - 810) == 0, "run %d: substitute not silent after 50 ms", run);
		CHECK(energy(out + 40 * 320, 320) > 0.1 * energy(ref + 40 * 320, 320), "run %d: first 20 ms of a long loss too weak", run);
		/* no clicks: the sample-to-sample step stays in the range of the signal's own steps */
		for (i = 1; i < 16000; i++) {
			int j = abs(out[i] - out[i - 1]), r = abs(ref[i] - ref[i - 1]);
			if (j > maxjump) maxjump = j;
			if (r > sigjump) sigjump = r;
		}
		CHECK(maxjump <= sigjump * 1.6 + 200, "run %d: step %d at a join, signal max %d", run, maxjump, sigjump);
	}
	CHECK(better >= 45, "16 kHz: substitute better than silence in only %d of 50 runs", better);
}

static void test_gap(void)
{
	struct g7xx_gap g;
	long r;
	int i;

	memset(&g, 0, sizeof(g));
	CHECK(g7xx_gap_check(&g, 0, 0, 0, 20) == 0, "sample frame (no timing)");
	CHECK(g7xx_gap_check(&g, 0, 0, 0, 20) == 0, "second sample frame with the same seqno is not a duplicate");
	CHECK(g7xx_gap_check(&g, 1, 100, 1000, 20) == 0, "first frame");
	CHECK(g7xx_gap_check(&g, 1, 101, 1020, 20) == 0, "next frame");
	CHECK((r = g7xx_gap_check(&g, 1, 103, 1060, 20)) == 20, "one lost: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 107, 1140, 20)) == 60, "three lost: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 106, 1120, 20)) == -1, "late (reordered): %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 107, 1140, 20)) == -1, "duplicate: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 108, 1160, 20)) == 0, "after the late one: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 109, 3160, 20)) == 0, "DTX (timestamp gap, no sequence gap): %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 115, 3280, 20)) == 100, "5 lost = 100 ms (the limit): %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 122, 3420, 20)) == 0, "6 lost = 120 ms: outage, not filled: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 124, 3460, 30)) == 20, "ptime change: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 126, 3520, 30)) == 30, "lost at 30 ms ptime: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 129, 3580, 30)) == 30, "two lost but timestamp shows 30 ms: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 140, 900000, 20)) == 0, "timestamp jump (new stream): %ld", r);
	memset(&g, 0, sizeof(g));
	g7xx_gap_check(&g, 1, 65534, 0, 20);
	CHECK((r = g7xx_gap_check(&g, 1, 65535, 20, 20)) == 0, "before wrap: %ld", r);
	CHECK((r = g7xx_gap_check(&g, 1, 1, 60, 20)) == 20, "lost over the wrap: %ld", r);
	/* jitter buffer: an interpolated frame covers a loss */
	g7xx_gap_interpolated(&g, 20);
	CHECK((r = g7xx_gap_check(&g, 1, 3, 100, 20)) == 0, "loss already interpolated: %ld", r);
	g7xx_gap_interpolated(&g, 20);
	CHECK((r = g7xx_gap_check(&g, 1, 6, 160, 20)) == 20, "two lost, one interpolated: %ld", r);
	/* a source with a constant sequence number but advancing timestamps is not dropped */
	memset(&g, 0, sizeof(g));
	for (i = 0; i < 10; i++) {
		r = g7xx_gap_check(&g, 1, 7, 1000 + 20 * i, 20);
		CHECK(r == 0, "constant seqno frame %d: %ld", i, r);
	}
}

int main(void)
{
	test_identical_8k();
	test_16k();
	test_gap();
	printf("%s (%d checks, %d failures)\n", failures ? "TESTS FAILED" : "all tests passed", checks, failures);
	return failures != 0;
}
