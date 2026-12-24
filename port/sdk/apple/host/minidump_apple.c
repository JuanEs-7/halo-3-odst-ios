// port/sdk/apple: the module and memory queries of the game's own minidump writer (cseries/xenon_minidump.cpp).
// iOS writes its crash reports itself, so the walk finds nothing and the game's dump holds only its thread records.
#include "../../runtime/port_runtime.h"

#include <string.h>

long long PORT_MS_ABI xenon_minidump_get_loaded_module_count(void) { return 0; }
int PORT_MS_ABI xenon_minidump_get_module_info(int module, void *info) { (void)module; (void)info; return 0; }
int PORT_MS_ABI tag_resource_cache_module_section_count(int module) { (void)module; return 0; }
int PORT_MS_ABI tag_resource_cache_module_get_section(int module, unsigned int section_index, void *section)
{
    (void)module; (void)section_index; (void)section;
    return 0;
}
int PORT_MS_ABI tag_resource_cache_next_readable_memory_range(int address, void *range) { (void)address; (void)range; return 0; }
