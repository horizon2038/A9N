#ifndef A9N_TEST_BOOT_CPUID_H
#define A9N_TEST_BOOT_CPUID_H

#define __cpuid_count(leaf, count, eax, ebx, ecx, edx) \
    do \
    { \
        (void)(leaf); \
        (void)(count); \
        (eax) = 0x80000001U; \
        (ebx) = 0; \
        (ecx) = 0; \
        (edx) = A9N_TEST_PDPE1GB << 26; \
    } while (0)

#endif
