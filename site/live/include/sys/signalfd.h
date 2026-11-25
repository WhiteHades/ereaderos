#pragma once
#include "wait.h"
#include <stdint.h>
/* The kernel's record of one signal, 128 bytes; the page never reads one. */
struct signalfd_siginfo { uint32_t ssi_signo; uint8_t pad[124]; };
