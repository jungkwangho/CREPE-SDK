/* Zephyr + CREPE: crepe_start() opens the link and answers the shell from a
 * thread of its own, so main() is free for the program's own work. */
#include <crepe.h>
#include "board.h"

int main(void)
{
    board_init();
    crepe_start(115200);
#if CREPE_NET_BLE
    crepe_start_ble(NULL); /* with a key (crepe key new) and ble.conf: west build ... -- -DEXTRA_CONF_FILE=ble.conf */
#endif
    return 0;
}
