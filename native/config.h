#ifndef OCWLED_CONFIG_H
#define OCWLED_CONFIG_H
#include "wled_native.h"
int wled_config_parse(const char *json,WledConfig *cfg);
int wled_config_serialize(const WledConfig *cfg,char *out,size_t cap);
#endif
