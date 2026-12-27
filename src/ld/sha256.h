#ifndef NAX_LD_SHA256_H
#define NAX_LD_SHA256_H

#include <stddef.h>
#include <stdint.h>

void ld_sha256(const void *data, size_t size, uint8_t digest[32]);

#endif
