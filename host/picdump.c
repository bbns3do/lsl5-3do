/* Test tool: render pics/views to PPM to validate decoders. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/sci.h"

void host_dump(const char *name);
extern const char *g_dumpDir;

int main(int argc, char **argv)
{
    int i;
    plat_init();
    res_init();
    gfx_init();
    g_dumpDir = "frames";
    for (i = 1; i < argc; i++) {
        char name[64];
        if (argv[i][0] == 'p') {
            int n = atoi(argv[i] + 1);
            g_castCount = 0;
            gfx_draw_pic(n, 1, 0);
            gfx_present();
            sprintf(name, "pic%d", n);
            host_dump(name);
            /* priority & control views */
            {
                static u8 save[SCREEN_W * SCREEN_H];
                int k;
                memcpy(save, g_visual, sizeof(save));
                for (k = 0; k < SCREEN_W * SCREEN_H; k++) g_visual[k] = (u8)(g_priority[k] * 16 + 8);
                gfx_present(); sprintf(name, "pic%d_pri", n); host_dump(name);
                for (k = 0; k < SCREEN_W * SCREEN_H; k++) g_visual[k] = (u8)(g_control[k] * 16 + 8);
                gfx_present(); sprintf(name, "pic%d_ctl", n); host_dump(name);
                memcpy(g_visual, save, sizeof(save));
            }
        } else if (argv[i][0] == 'v') {
            int n = atoi(argv[i] + 1), l, c, x = 0, y = 12, rowh = 0;
            memset(g_visual, 5, sizeof(g_visual));
            g_castCount = 0;
            for (l = 0; l < view_num_loops(n); l++)
                for (c = 0; c < view_num_cels(n, l); c++) {
                    CelInfo ci;
                    if (!view_get_cel(n, l, c, &ci)) continue;
                    if (x + ci.width > SCREEN_W) { x = 0; y += rowh + 2; rowh = 0; }
                    if (g_castCount < 128) {
                        g_cast[g_castCount].view = n; g_cast[g_castCount].loop = l; g_cast[g_castCount].cel = c;
                        g_cast[g_castCount].x = (s16)x; g_cast[g_castCount].y = (s16)y; g_cast[g_castCount].pri = 255;
                        g_castCount++;
                    }
                    x += ci.width + 2;
                    if (ci.height > rowh) rowh = ci.height;
                }
            gfx_present();
            sprintf(name, "view%d", n);
            host_dump(name);
        }
    }
    return 0;
}
