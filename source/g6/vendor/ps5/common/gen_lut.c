/* Build with the host libm so g6-report needs no pow/floor imports. SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include "ovl_tile.h"

int main(void) {
    ovl_lut lut;
    ovl_lut_build(&lut, OVL_PAPER_WHITE);
    puts("static const ovl_lut hdr_lut = {{");
    for (int i = 0; i < 256; i++) printf("%af,%c", (double)lut.srgb_lin[i], (i & 7) == 7 ? '\n' : ' ');
    puts("}, {");
    for (int i = 0; i < 4096; i++) printf("%u,%c", (unsigned)lut.pq[i], (i & 15) == 15 ? '\n' : ' ');
    printf("}, %af};\n", (double)lut.gain);
    return fflush(stdout) || ferror(stdout);
}
