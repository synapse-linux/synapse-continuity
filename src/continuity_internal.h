// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SYNAPSE_CONTINUITY_INTERNAL_H
#define SYNAPSE_CONTINUITY_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifndef SYNAPSE_CONTINUITY_VERSION
#define SYNAPSE_CONTINUITY_VERSION "0.1.0-alpha.1"
#endif

#define CONTINUITY_PROVIDER_COUNT 4U
#define CONTINUITY_CAPABILITY_COUNT 8U

typedef enum {
    OUTPUT_TEXT = 0,
    OUTPUT_JSON = 1
} output_format;

typedef struct {
    const char *id;
    bool inventory_supported;
    bool installed;
    bool ready;
    const char *state;
    const char *reason;
} provider_status;

typedef struct {
    provider_status providers[CONTINUITY_PROVIDER_COUNT];
    size_t provider_count;
} continuity_inventory;

typedef struct {
    const char *id;
    const char *state;
} continuity_capability;

extern const continuity_capability continuity_capabilities[CONTINUITY_CAPABILITY_COUNT];

void continuity_inventory_probe(continuity_inventory *inventory);
int continuity_parse_format(int argc, char **argv, int start, output_format *format);
int continuity_print_status(const continuity_inventory *inventory, output_format format);
int continuity_print_providers(const continuity_inventory *inventory, output_format format);
int continuity_print_capabilities(output_format format);
int continuity_print_peers(output_format format);
int continuity_print_routes(output_format format);
void continuity_usage(FILE *out);

#endif
