#include <stdint.h>
#include <cpuid.h>

#define KERNEL_VMA 0xFFFF800000000000;
#define KERNEL_LMA 0x200000;
#define KERNEL_DIRECT_MAP_GIB 16
#define PAGE_TABLE_ENTRIES (0x1000 / sizeof(uint64_t))
#define CPUID_EXTENDED_FEATURES 0x80000001U
#define CPUID_PDPE1GB (1U << 26)
#define PAGE_GLOBAL (1ULL << 8)

extern uint64_t __kernel_start, __kernel_end;
extern uint64_t __kernel_pml4, __kernel_pdpt, __kernel_pd;
extern uint8_t  __boot_stack_end;

extern void __attribute__((section(".text"))) kernel_entry(void *boot_info);

void __attribute__((section(".boot"))) init_page_table(void)
{
    uint64_t *pml4_table = (uint64_t *)&__kernel_pml4;
    // Temporarily, PML4[0] is pointing to the same area as PML[256], but this
    // is temporary, and it is necessary to reconfigure this within the kernel
    // and unmap the identity map.
    pml4_table[0]   = (uint64_t)&__kernel_pdpt | 0x3 | 0x04;
    pml4_table[256] = (uint64_t)&__kernel_pdpt | 0x3 | 0x04;

    // Set up the PDPT table
    uint64_t *pdpt_table = (uint64_t *)&__kernel_pdpt;
    // CPUID macros stay inline even in Debug: higher-half helpers are not
    // callable until these boot tables have been installed.
    unsigned int eax, ebx, ecx, edx;
    __cpuid_count(CPUID_EXTENDED_FEATURES, 0, eax, ebx, ecx, edx);
    if (edx & CPUID_PDPE1GB)
    {
        // A full PDPT covers 512 GiB without enlarging the Kernel image.
        for (uint64_t i = 0; i < PAGE_TABLE_ENTRIES; i++)
        {
            pdpt_table[i] = (i << 30) | 0x83 | 0x04 | PAGE_GLOBAL;
        }
        return;
    }
    for (uint64_t i = 0; i < KERNEL_DIRECT_MAP_GIB; i++)
    {
        pdpt_table[i] = (uint64_t)(&__kernel_pd + i * 512) | 0x3 | 0x04;
    }

    // Set up the PD table for 2MiB pages
    // TODO: reconsider virtual-address-map-policy
    uint64_t *pd_table = (uint64_t *)&__kernel_pd;
    for (uint64_t i = 0; i < KERNEL_DIRECT_MAP_GIB * 512; i++)
    {
        // 512 entries for 2MiB pages cover 1GiB
        uint64_t physical_addr = i * 0x200000; // 2MiB per page
        uint64_t virtual_addr  = 0xFFFF800000000000 + i * 0x200000;
        pd_table[i]            = physical_addr | 0x83 | 0x04 | PAGE_GLOBAL; // Present, Writeable,
                                                                            // Page Size, and Global
    }
}
