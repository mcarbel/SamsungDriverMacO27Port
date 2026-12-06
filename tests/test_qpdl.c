/*
 * test_qpdl — End-to-end verification of rastertosec (CUPS Raster v2 -> QPDL v2)
 *
 * Generates real CUPS Raster v2 files using libcupsimage (cupsRasterOpen),
 * invokes `rastertosec`, parses the resulting PJL + QPDL v2 stream, validates
 * every header/checksum/footer, and decompresses Algorithm 0x11 band payloads
 * back to raw pixels to confirm bit-for-bit fidelity.
 */

#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cups/raster.h>

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           (uint32_t)p[3];
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool algo11_decompress(const uint8_t *in, size_t in_len,
                              uint8_t *out, size_t expected_out_len)
{
    if (in_len < 4U + 64U * 2U) {
        fprintf(stderr, "FAIL: algo11 stream too short (%zu bytes)\n", in_len);
        return false;
    }

    uint32_t uncomp_size = read_le32(in);
    uint16_t ptr_table[64];
    for (int i = 0; i < 64; i++) {
        ptr_table[i] = read_le16(in + 4 + i * 2);
    }

    size_t r = 4U + 64U * 2U;
    if (r + uncomp_size > in_len || uncomp_size > expected_out_len) {
        fprintf(stderr, "FAIL: invalid uncomp_size=%u\n", uncomp_size);
        return false;
    }

    memcpy(out, in + r, uncomp_size);
    r += uncomp_size;
    size_t w = uncomp_size;

    while (r < in_len) {
        uint8_t ctrl = in[r++];
        if ((ctrl & 0x80U) == 0) {
            size_t lit_len = (size_t)ctrl + 1U;
            if (r + lit_len > in_len || w + lit_len > expected_out_len) {
                fprintf(stderr, "FAIL: literal run overflow (lit=%zu, w=%zu, exp=%zu)\n",
                        lit_len, w, expected_out_len);
                return false;
            }
            memcpy(out + w, in + r, lit_len);
            r += lit_len;
            w += lit_len;
        } else {
            if (r >= in_len) {
                fprintf(stderr, "FAIL: truncated match token\n");
                return false;
            }
            uint8_t b1 = in[r++];
            size_t match_len = (size_t)((ctrl & 0x7FU) | (((uint32_t)(b1 & 0xC0U)) << 1)) + 3U;
            uint16_t off = ptr_table[b1 & 0x3FU];
            if (off == 0 || off > w || w + match_len > expected_out_len) {
                fprintf(stderr, "FAIL: invalid match off=%u len=%zu w=%zu exp=%zu\n",
                        off, match_len, w, expected_out_len);
                return false;
            }
            for (size_t i = 0; i < match_len; i++) {
                out[w] = out[w - off];
                w++;
            }
        }
    }

    if (w != expected_out_len) {
        fprintf(stderr, "FAIL: decompressed length %zu != expected %zu\n", w, expected_out_len);
        return false;
    }
    return true;
}

static uint8_t *run_filter(const char *filter_path, const char *raster_path,
                           const char *options, size_t *out_len)
{
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        perror("pipe");
        return NULL;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        execl(filter_path, filter_path,
              "42", "testuser", "ML-1630 Test", "1", options, raster_path, (char *)NULL);
        perror("execl");
        _exit(127);
    }

    close(pipefd[1]);
    size_t cap = 65536;
    size_t len = 0;
    uint8_t *buf = malloc(cap);
    assert(buf != NULL);

    for (;;) {
        if (len + 16384 > cap) {
            cap *= 2;
            buf = realloc(buf, cap);
            assert(buf != NULL);
        }
        ssize_t n = read(pipefd[0], buf + len, cap - len);
        if (n < 0) {
            perror("read");
            free(buf);
            close(pipefd[0]);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    close(pipefd[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "FAIL: filter exited abnormally (status=%d)\n", status);
        free(buf);
        return NULL;
    }

    *out_len = len;
    return buf;
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <path-to-rastertosec>\n", argv[0]);
        return 1;
    }
    const char *filter_path = argv[1];

    char tmp_path[] = "/tmp/ml1630_test_XXXXXX.ras";
    int fd = mkstemps(tmp_path, 4);
    assert(fd >= 0);

    cups_raster_t *ras = cupsRasterOpen(fd, CUPS_RASTER_WRITE);
    assert(ras != NULL);

    /* ---- Page 1: 1-bit K, 600x600 DPI, Letter (384 rows = 3 bands, middle band blank) ---- */
    const uint32_t p1_w = 4896;
    const uint32_t p1_h = 384;
    const uint32_t p1_bpl = (p1_w + 7U) / 8U; /* 612 bytes */
    uint8_t *p1_pixels = calloc(p1_h, p1_bpl);
    assert(p1_pixels != NULL);

    /* Band 0 (rows 0..127): checkerboard + diagonal bars */
    for (uint32_t y = 0; y < 128; y++) {
        for (uint32_t x = 0; x < p1_bpl; x++) {
            if ((y >= 10 && y < 40 && x >= 20 && x < 200) || ((x + y) % 37 == 0)) {
                p1_pixels[y * p1_bpl + x] = (uint8_t)(0xA5U ^ (x & 0xFFU));
            }
        }
    }
    /* Band 1 (rows 128..255): intentionally blank — filter must skip it */
    /* Band 2 (rows 256..383): horizontal rule near bottom */
    for (uint32_t y = 300; y < 320; y++) {
        memset(p1_pixels + y * p1_bpl + 10, 0xFF, 400);
    }

    cups_page_header2_t hdr1;
    memset(&hdr1, 0, sizeof(hdr1));
    hdr1.HWResolution[0] = 600;
    hdr1.HWResolution[1] = 600;
    hdr1.PageSize[0] = 612;
    hdr1.PageSize[1] = 792;
    hdr1.cupsPageSize[0] = 612.0f;
    hdr1.cupsPageSize[1] = 792.0f;
    snprintf(hdr1.cupsPageSizeName, sizeof(hdr1.cupsPageSizeName), "Letter");
    hdr1.cupsWidth = p1_w;
    hdr1.cupsHeight = p1_h;
    hdr1.cupsBitsPerColor = 1;
    hdr1.cupsBitsPerPixel = 1;
    hdr1.cupsBytesPerLine = p1_bpl;
    hdr1.cupsColorSpace = CUPS_CSPACE_K;
    hdr1.NumCopies = 1;

    assert(cupsRasterWriteHeader2(ras, &hdr1) != 0);
    for (uint32_t y = 0; y < p1_h; y++) {
        assert(cupsRasterWritePixels(ras, p1_pixels + y * p1_bpl, p1_bpl) == p1_bpl);
    }

    /* ---- Page 2: 8-bit Grayscale (CUPS_CSPACE_W), 1200x600 DPI, A4 (160 rows) ---- */
    const uint32_t p2_w = 1024;
    const uint32_t p2_h = 160;
    uint8_t *p2_row = malloc(p2_w);
    assert(p2_row != NULL);

    cups_page_header2_t hdr2;
    memset(&hdr2, 0, sizeof(hdr2));
    hdr2.HWResolution[0] = 1200;
    hdr2.HWResolution[1] = 600;
    hdr2.PageSize[0] = 595;
    hdr2.PageSize[1] = 842;
    hdr2.cupsPageSize[0] = 595.0f;
    hdr2.cupsPageSize[1] = 842.0f;
    snprintf(hdr2.cupsPageSizeName, sizeof(hdr2.cupsPageSizeName), "A4");
    hdr2.cupsWidth = p2_w;
    hdr2.cupsHeight = p2_h;
    hdr2.cupsBitsPerColor = 8;
    hdr2.cupsBitsPerPixel = 8;
    hdr2.cupsBytesPerLine = p2_w;
    hdr2.cupsColorSpace = CUPS_CSPACE_W;
    hdr2.NumCopies = 2;

    assert(cupsRasterWriteHeader2(ras, &hdr2) != 0);
    for (uint32_t y = 0; y < p2_h; y++) {
        for (uint32_t x = 0; x < p2_w; x++) {
            p2_row[x] = (uint8_t)((x * 255U) / p2_w); /* Smooth black->white gradient */
        }
        assert(cupsRasterWritePixels(ras, p2_row, p2_w) == p2_w);
    }
    free(p2_row);

    cupsRasterClose(ras);
    close(fd);

    /* Invoke filter */
    size_t out_len = 0;
    uint8_t *out = run_filter(filter_path, tmp_path,
                              "Darkness=Dark TonerSave=On MediaType=Plain AltitudeOption=On Reprint=On",
                              &out_len);
    unlink(tmp_path);
    assert(out != NULL && out_len > 100);

    /* 1. Verify PJL header */
    const char *enter_marker = "@PJL ENTER LANGUAGE = QPDL\n";
    uint8_t *enter_pos = memmem(out, out_len, enter_marker, strlen(enter_marker));
    assert(enter_pos != NULL);
    size_t pjl_len = (size_t)(enter_pos - out) + strlen(enter_marker);
    assert(memcmp(out, "\x1b%-12345X@PJL ", 14) == 0);
    assert(memmem(out, pjl_len, "@PJL SET DENSITY=5\n", 19) != NULL);
    assert(memmem(out, pjl_len, "@PJL SET ECONOMODE=ON\n", 22) != NULL);
    assert(memmem(out, pjl_len, "@PJL SET PAPERTYPE=NORMAL\n", 26) != NULL);
    assert(memmem(out, pjl_len, "@PJL SET ALTITUDE=HIGH\n", 23) != NULL);
    assert(memmem(out, pjl_len, "@PJL SET JAMRECOVERY=ON\n", 24) != NULL);

    /* 2. Parse Page 1 QPDL v2 header + bands + bit-exact round-trip */
    size_t pos = pjl_len;
    assert(pos + 17 <= out_len);
    assert(out[pos + 0x00] == 0x00); /* Begin page */
    assert(out[pos + 0x01] == 6);    /* yRes = 600 */
    assert(read_be16(out + pos + 0x02) == 1); /* copies */
    assert(out[pos + 0x04] == 0);    /* Letter */
    assert(read_be16(out + pos + 0x05) == (uint16_t)ceil(300.0 * 612.0 / 72.0));
    assert(read_be16(out + pos + 0x07) == (uint16_t)ceil(300.0 * 792.0 / 72.0));
    assert(out[pos + 0x0E] == 2);    /* QPDL v2 */
    assert(out[pos + 0x0F] == 1);    /* 1 color plane */
    assert(out[pos + 0x10] == 6);    /* xRes = 600 */
    pos += 17;

    uint32_t p1_bands_seen = 0;
    uint8_t *reconstructed = calloc(p1_h, p1_bpl);
    assert(reconstructed != NULL);

    while (pos < out_len && out[pos] == 0x0C) {
        assert(pos + 11 <= out_len);
        uint8_t band_nr = out[pos + 1];
        uint16_t bw_px = read_be16(out + pos + 2);
        uint16_t bh = read_be16(out + pos + 4);
        uint8_t algo = out[pos + 6];
        uint32_t data_size = read_be32(out + pos + 7);
        pos += 11;

        assert(bw_px == 4960); /* FixedBandWidth for 600 DPI */
        assert(bh == 128);
        assert(algo == 0x11);
        assert(data_size >= 8 && pos + data_size <= out_len);

        /* Verify endianness sub-header 0x09ABCDEF (LE) */
        assert(read_le32(out + pos) == 0x09ABCDEFU);

        /* Verify 32-bit big-endian byte-sum checksum */
        uint32_t expected_sum = 0;
        for (uint32_t i = 0; i < data_size - 4U; i++) {
            expected_sum += out[pos + i];
        }
        uint32_t wire_sum = read_be32(out + pos + data_size - 4U);
        assert(expected_sum == wire_sum);

        /* Decompress Algo 0x11 payload back to raw column-major band */
        size_t band_bytes = (size_t)(bw_px / 8U) * bh;
        uint8_t *raw_band = malloc(band_bytes);
        assert(raw_band != NULL);
        assert(algo11_decompress(out + pos + 4, data_size - 8U, raw_band, band_bytes));

        /* Un-invert and un-transpose into reconstructed page */
        for (uint32_t y = 0; y < bh; y++) {
            uint32_t page_y = (uint32_t)band_nr * bh + y;
            assert(page_y < p1_h);
            for (uint32_t x = 0; x < p1_bpl; x++) {
                reconstructed[page_y * p1_bpl + x] = (uint8_t)~raw_band[(size_t)x * bh + y];
            }
            /* Verify right fixed-width padding beyond p1_bpl is white (0xFF before un-invert) */
            for (uint32_t x = p1_bpl; x < bw_px / 8U; x++) {
                assert(raw_band[(size_t)x * bh + y] == 0xFFU);
            }
        }
        free(raw_band);

        pos += data_size;
        p1_bands_seen++;
    }

    /* Blank band 1 must have been skipped: exactly bands 0 and 2 emitted */
    assert(p1_bands_seen == 2);
    assert(memcmp(reconstructed, p1_pixels, (size_t)p1_h * p1_bpl) == 0);
    free(reconstructed);
    free(p1_pixels);

    /* Page 1 End-Page footer */
    assert(pos + 3 <= out_len);
    assert(out[pos] == 0x01 && read_be16(out + pos + 1) == 1);
    pos += 3;

    /* 3. Parse Page 2 (8-bit Grayscale @ 1200x600 DPI, A4) */
    assert(pos + 17 <= out_len);
    assert(out[pos + 0x00] == 0x00);
    assert(out[pos + 0x01] == 6);  /* yRes = 600 */
    assert(read_be16(out + pos + 0x02) == 2); /* copies = 2 */
    assert(out[pos + 0x04] == 2);  /* A4 */
    assert(out[pos + 0x0E] == 2);  /* QPDL v2 */
    assert(out[pos + 0x10] == 12); /* xRes = 1200 */
    pos += 17;

    uint32_t p2_bands_seen = 0;
    size_t p2_black_bits = 0;
    while (pos < out_len && out[pos] == 0x0C) {
        uint16_t bw_px = read_be16(out + pos + 2);
        uint16_t bh = read_be16(out + pos + 4);
        uint8_t algo = out[pos + 6];
        uint32_t data_size = read_be32(out + pos + 7);
        pos += 11;

        assert(bw_px == 9920); /* FixedBandWidth for 1200 DPI = 1240 bytes */
        assert(bh == 128);
        assert(algo == 0x11);
        assert(read_le32(out + pos) == 0x09ABCDEFU);

        uint32_t expected_sum = 0;
        for (uint32_t i = 0; i < data_size - 4U; i++) {
            expected_sum += out[pos + i];
        }
        assert(expected_sum == read_be32(out + pos + data_size - 4U));

        size_t band_bytes = (size_t)(bw_px / 8U) * bh;
        uint8_t *raw_band = malloc(band_bytes);
        assert(raw_band != NULL);
        assert(algo11_decompress(out + pos + 4, data_size - 8U, raw_band, band_bytes));
        for (size_t i = 0; i < band_bytes; i++) {
            uint8_t k = (uint8_t)~raw_band[i];
            p2_black_bits += (size_t)__builtin_popcount(k);
        }
        free(raw_band);

        pos += data_size;
        p2_bands_seen++;
    }

    assert(p2_bands_seen == 2);
    /* Linear 0..255 gradient across 1024x160 pixels should halftone to ~50% black (~81,920 bits) */
    assert(p2_black_bits > 70000 && p2_black_bits < 95000);

    /* Page 2 End-Page footer */
    assert(pos + 3 <= out_len);
    assert(out[pos] == 0x01 && read_be16(out + pos + 1) == 2);
    pos += 3;

    /* 4. Verify PJL End-of-Document footer */
    static const uint8_t eod[] = { 0x09, 0x1B, '%', '-', '1', '2', '3', '4', '5', 'X' };
    assert(pos + sizeof(eod) == out_len);
    assert(memcmp(out + pos, eod, sizeof(eod)) == 0);

    free(out);
    printf("PASS: PJL + QPDL v2 (Algo 0x11) round-trip verified "
           "(Page 1: bit-exact 1-bit K, Page 2: Floyd-Steinberg halftone %zu black px, %zu total wire bytes)\n",
           p2_black_bits, out_len);
    return 0;
}
