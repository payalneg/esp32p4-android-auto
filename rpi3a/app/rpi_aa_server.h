#ifndef RPI_AA_SERVER_H
#define RPI_AA_SERVER_H

#include <stdbool.h>

void rpi_aa_server_start(void);
void rpi_aa_server_stop(void);
void rpi_aa_server_disconnect(void);
bool rpi_aa_server_is_connected(void);
const char *rpi_aa_server_status(void);

#endif /* RPI_AA_SERVER_H */
