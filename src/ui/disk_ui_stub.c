#include "ui/disk_ui.h"

#include <stdio.h>

int disk_ui_run(const char *path) {
    (void)path;
    fputs("atlas-disk: built without GTK3; use the text or --json report\n",
          stderr);
    return 1;
}
