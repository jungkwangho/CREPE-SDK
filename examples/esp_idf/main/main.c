/* ESP-IDF + CREPE: crepe_start() opens the link and answers the shell from a
 * task of its own, so app_main is free for the program's own work. */
#include <crepe.h>
#include "board.h"

void app_main(void)
{
    board_init();
    crepe_start(115200);
}
