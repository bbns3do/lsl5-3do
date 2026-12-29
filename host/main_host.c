/* Headless host runner: lsl5 [-d datadir] [-i inputscript] [-e N dump every N frames] [-t trace] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/vm.h"

void host_set_data_dir(const char *d);
void host_load_input(const char *f);
extern int g_dumpEvery;
extern const char *g_dumpDir;
extern int g_kernelTrace;

int main(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d") && i + 1 < argc) host_set_data_dir(argv[++i]);
        else if (!strcmp(argv[i], "-i") && i + 1 < argc) host_load_input(argv[++i]);
        else if (!strcmp(argv[i], "-e") && i + 1 < argc) g_dumpEvery = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) g_dumpDir = argv[++i];
        else if (!strcmp(argv[i], "-t")) g_vmTrace++;
        else if (!strcmp(argv[i], "-k")) g_kernelTrace = 1;
    }
    plat_init();
    plat_audio_init();
    res_init();
    gfx_init();
    vm_init();
    vm_run_game();
    plat_log("game returned\n");
    return 0;
}
