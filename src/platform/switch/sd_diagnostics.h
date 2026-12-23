#pragma once
#include <stdbool.h>
#include <stddef.h>

enum { SCRAP_DIAG_SECONDS = 120 };
typedef enum {
    SCRAP_DIAG_OFF, SCRAP_DIAG_ACTIVE, SCRAP_DIAG_STOPPING,
    SCRAP_DIAG_SAVED, SCRAP_DIAG_ERROR
} ScrapDiagState;

void scrap_diag_init(void);
bool scrap_diag_start(void);
void scrap_diag_stop(void);
void scrap_diag_save_report(void);
bool scrap_diag_active(void);
ScrapDiagState scrap_diag_status(unsigned *seconds);
void scrap_diag_profile(const char *line);
void scrap_diag_shutdown(int status);
bool scrap_diag_reserve_bulk(size_t bytes);
