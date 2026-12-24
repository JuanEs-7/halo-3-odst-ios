// Darwin stand-in for the two fields GlobalMemoryStatus reads.
#pragma once
struct sysinfo { unsigned long totalram, freeram; unsigned int mem_unit; };
#ifdef __cplusplus
extern "C"
#endif
int sysinfo(struct sysinfo *info);
