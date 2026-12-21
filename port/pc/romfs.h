/* ROM chips from the player's own zip (2026-12-21): see romfs.c. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The chip listed as `key` ("fgtlayer/<chip>") in <rom_dir>/zips.txt, unpacked from its zip into a new malloc'd
 * buffer (free it), or NULL. */
uint8_t *romfs_read(const char *rom_dir, const char *key, size_t *size_out);
/* True if <rom_dir> has a zips.txt (an install that keeps the zip). */
int romfs_listed(const char *rom_dir);
