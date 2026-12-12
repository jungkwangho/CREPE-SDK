/* Zephyr + CREPE: crepe_start() opens the link and answers the shell from a
 * thread of its own, so main() is free for the program's own work. */
#include <crepe.h>
#include "board.h"

int main(void)
{
    board_init();
    crepe_start(115200);
    return 0;
}
