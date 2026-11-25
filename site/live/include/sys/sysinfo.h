#pragma once
struct sysinfo { long uptime; unsigned long totalram, freeram, bufferram; unsigned mem_unit; };
static inline int sysinfo(struct sysinfo *s) { *s = (struct sysinfo){ 5400, 512ul << 20, 400ul << 20, 12ul << 20, 1 }; return 0; }
