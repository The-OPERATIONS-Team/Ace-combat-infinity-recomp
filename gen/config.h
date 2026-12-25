#ifndef ACI_CONFIG_H
#define ACI_CONFIG_H

#include <stddef.h>

/* Load once before starting runtime threads. Config strings live until exit. */
void config_enter_folder(void);
int config_load(void);
const char* config_get(const char* section, const char* key);
const char* config_tuning(const char* section, const char* key);
const char* config_advanced(const char* key);

typedef struct {
    const char* section;
    const char* key;
    const char* value;
} ConfigChange;
int config_store(const ConfigChange* changes, size_t count);

#endif
