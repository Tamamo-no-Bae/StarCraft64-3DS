#include "rec.h"
#include "plat.h"
#include "os.h"
void audio_run(uint32_t task) {
    static int n;
    if (n++ < 5) plat_log("audio task %08X data %08X size %X", task, MEM_W(task + 48), MEM_W(task + 52));
}
