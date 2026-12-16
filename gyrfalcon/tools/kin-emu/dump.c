/* dump.c — a dependency-free 24-bit truecolour PNG writer and an ANSI
 * half-block dump for RGB222 frames. Nothing here is in the freestanding
 * library: this is a host tool, so libc + malloc are fine. The PNG writer emits
 * stored (uncompressed) deflate blocks, so there is no inflate dependency
 * anywhere.
 *
 * One writer, colour only: the retired 1-bit path carried a second copy of this
 * PNG code that differed only in bit depth and row packing. */
#include "dump.h"

#include <stdio.h>
#include <stdlib.h>

/* ---- checksums ---- */

static uint32_t crc_update(uint32_t crc, const uint8_t *buf, size_t n) {
  for (size_t i = 0; i < n; i++) {
    crc ^= buf[i];
    for (int k = 0; k < 8; k++)
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return crc;
}

static uint32_t crc32_chunk(const char type[4], const uint8_t *data, size_t n) {
  uint32_t crc = 0xFFFFFFFFu;
  crc = crc_update(crc, (const uint8_t *)type, 4);
  if (n > 0)
    crc = crc_update(crc, data, n);
  return crc ^ 0xFFFFFFFFu;
}

static uint32_t adler32(const uint8_t *data, size_t n) {
  uint32_t a = 1u, b = 0u;
  for (size_t i = 0; i < n; i++) {
    a = (a + data[i]) % 65521u;
    b = (b + a) % 65521u;
  }
  return (b << 16) | a;
}

/* ---- byte helpers ---- */

static void be32(uint8_t out[4], uint32_t v) {
  out[0] = (uint8_t)(v >> 24);
  out[1] = (uint8_t)(v >> 16);
  out[2] = (uint8_t)(v >> 8);
  out[3] = (uint8_t)v;
}

static int put_chunk(FILE *f, const char type[4], const uint8_t *data,
                     size_t n) {
  uint8_t b[4];
  be32(b, (uint32_t)n);
  if (fwrite(b, 1, 4, f) != 4)
    return -1;
  if (fwrite(type, 1, 4, f) != 4)
    return -1;
  if (n > 0 && fwrite(data, 1, n, f) != n)
    return -1;
  be32(b, crc32_chunk(type, data, n));
  if (fwrite(b, 1, 4, f) != 4)
    return -1;
  return 0;
}

/* ---- RGB222 colour: ch*85 expansion, Bayer lives in the frame ---- */

static void rgb222_px(const uint8_t *fb, int stride, int x, int y, int rgb[3]) {
  uint8_t v = fb[(size_t)y * (size_t)stride + (size_t)x];
  rgb[0] = (int)(((v >> 4) & 3u) * 85u);
  rgb[1] = (int)(((v >> 2) & 3u) * 85u);
  rgb[2] = (int)((v & 3u) * 85u);
}

int dump_png_color(const char *path, const uint8_t *fb, int w, int h,
                   int stride) {
  FILE *f;
  int rc = 0;
  size_t raw_len, blocks, zlen, p = 0, off = 0;
  uint8_t *raw, *z;
  static const uint8_t sig[8] = {0x89, 0x50, 0x4E, 0x47,
                                 0x0D, 0x0A, 0x1A, 0x0A};
  uint8_t ihdr[13];
  if (w <= 0 || h <= 0 || fb == 0 || path == 0)
    return -1;
  f = fopen(path, "wb");
  if (f == 0)
    return -1;
  if (fwrite(sig, 1, 8, f) != 8)
    rc = -1;
  be32(ihdr, (uint32_t)w);
  be32(ihdr + 4, (uint32_t)h);
  ihdr[8] = 8;  /* bit depth: 8 */
  ihdr[9] = 2;  /* colour type: truecolour */
  ihdr[10] = 0; /* compression: deflate */
  ihdr[11] = 0; /* filter method */
  ihdr[12] = 0; /* interlace: none */
  if (rc == 0 && put_chunk(f, "IHDR", ihdr, 13) != 0)
    rc = -1;
  raw_len = (size_t)(w * 3 + 1) * (size_t)h;
  raw = (uint8_t *)malloc(raw_len);
  if (raw == 0)
    rc = -1;
  if (rc == 0) {
    for (int y = 0; y < h; y++) {
      uint8_t *row = raw + (size_t)y * (size_t)(w * 3 + 1);
      row[0] = 0;
      for (int x = 0; x < w; x++) {
        int rgb[3];
        rgb222_px(fb, stride, x, y, rgb);
        row[1 + x * 3] = (uint8_t)rgb[0];
        row[1 + x * 3 + 1] = (uint8_t)rgb[1];
        row[1 + x * 3 + 2] = (uint8_t)rgb[2];
      }
    }
  }
  if (rc == 0) {
    blocks = (raw_len + 65534u) / 65535u;
    if (blocks == 0)
      blocks = 1;
    zlen = 2 + blocks * 5 + raw_len + 4;
    z = (uint8_t *)malloc(zlen);
    if (z == 0) {
      rc = -1;
    } else {
      z[p++] = 0x78;
      z[p++] = 0x01;
      while (off < raw_len) {
        size_t blk = raw_len - off;
        int last;
        uint16_t len, nlen;
        if (blk > 65535u)
          blk = 65535u;
        last = (off + blk == raw_len);
        z[p++] = (uint8_t)(last ? 0x01 : 0x00);
        len = (uint16_t)blk;
        nlen = (uint16_t)(~len);
        z[p++] = (uint8_t)(len & 0xFF);
        z[p++] = (uint8_t)(len >> 8);
        z[p++] = (uint8_t)(nlen & 0xFF);
        z[p++] = (uint8_t)(nlen >> 8);
        for (size_t i = 0; i < blk; i++)
          z[p++] = raw[off + i];
        off += blk;
      }
      be32(&z[p], adler32(raw, raw_len));
      p += 4;
      if (put_chunk(f, "IDAT", z, p) != 0)
        rc = -1;
      free(z);
    }
  }
  if (raw != 0)
    free(raw);
  if (rc == 0 && put_chunk(f, "IEND", 0, 0) != 0)
    rc = -1;
  if (fclose(f) != 0)
    rc = -1;
  return rc;
}

void dump_ansi_color(const uint8_t *fb, int w, int h, int stride) {
  for (int y = 0; y < h; y += 2) {
    for (int x = 0; x < w; x++) {
      int top[3], bot[3] = {0, 0, 0};
      rgb222_px(fb, stride, x, y, top);
      if (y + 1 < h)
        rgb222_px(fb, stride, x, y + 1, bot);
      printf("\x1b[38;2;%d;%d;%dm\x1b[48;2;%d;%d;%dm\xe2\x96\x80", top[0],
             top[1], top[2], bot[0], bot[1], bot[2]);
    }
    printf("\x1b[0m\n");
  }
}
