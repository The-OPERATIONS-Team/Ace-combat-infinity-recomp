#ifndef ACI_CONFIG_H
#define ACI_CONFIG_H

/* Load once before starting runtime threads. Config strings live until exit. */
void config_enter_folder(void);
int config_load(void);
const char* config_get(const char* section, const char* key);
const char* config_advanced(const char* key);

#endif
