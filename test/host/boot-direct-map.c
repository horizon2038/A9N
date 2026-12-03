#include <assert.h>
#include <stddef.h>
#include <stdint.h>

enum
{
    PAGE_BYTES = 4096,
    TABLE_ENTRIES = PAGE_BYTES / sizeof(uint64_t),
    DIRECTORY_ENTRIES = TABLE_ENTRIES * TABLE_ENTRIES,
};

// Supply the storage normally reserved by kernel.ld to the production boot.c.
_Alignas(PAGE_BYTES) uint64_t __kernel_pml4[TABLE_ENTRIES];
_Alignas(PAGE_BYTES) uint64_t __kernel_pdpt[TABLE_ENTRIES];
_Alignas(PAGE_BYTES) uint64_t __kernel_pd[DIRECTORY_ENTRIES + TABLE_ENTRIES];

extern void init_page_table(void);

int main(void)
{
    const uint64_t guard = UINT64_C(0xfeed0123456789ab);
    const uint64_t large_page_bytes = UINT64_C(1) << 21;
    const uint64_t gigabyte_page_bytes = UINT64_C(1) << 30;
    const uint64_t table_flags = 0x7;
    const uint64_t leaf_flags = 0x187;
    for (size_t i = 0; i < DIRECTORY_ENTRIES + TABLE_ENTRIES; ++i)
    {
        __kernel_pd[i] = guard;
    }

    init_page_table();

    assert(__kernel_pml4[0] == ((uintptr_t)__kernel_pdpt | table_flags));
    assert(__kernel_pml4[256] == __kernel_pml4[0]);
    for (size_t i = 0; i < TABLE_ENTRIES; ++i)
    {
        if (A9N_TEST_PDPE1GB)
        {
            assert(__kernel_pdpt[i] == (i * gigabyte_page_bytes | leaf_flags));
        }
        else if (i < 16)
        {
            assert(__kernel_pdpt[i] == ((uintptr_t)&__kernel_pd[i * TABLE_ENTRIES] | table_flags));
        }
        else
        {
            assert(__kernel_pdpt[i] == 0);
        }
    }
    for (size_t i = 0; i < DIRECTORY_ENTRIES; ++i)
    {
        if (!A9N_TEST_PDPE1GB && i < 16 * TABLE_ENTRIES)
        {
            assert(__kernel_pd[i] == (i * large_page_bytes | leaf_flags));
        }
        else
        {
            assert(__kernel_pd[i] == guard);
        }
    }
    for (size_t i = DIRECTORY_ENTRIES; i < DIRECTORY_ENTRIES + TABLE_ENTRIES; ++i)
    {
        assert(__kernel_pd[i] == guard);
    }

    // The old map ended at 16 GiB. Include both observed failing allocations,
    // 64-GiB configurations with a PCI hole, and the final mapped byte.
    const uint64_t addresses[] = {
        0, (UINT64_C(16) << 30) - 1, UINT64_C(16) << 30,
        UINT64_C(0x86da00000), UINT64_C(0x103fa00040),
        (UINT64_C(65) << 30) - 1, (UINT64_C(512) << 30) - 1,
    };
    const uint64_t address_mask = ~(large_page_bytes - 1);
    for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]); ++i)
    {
        uint64_t physical = addresses[i];
        size_t directory = physical >> 30;
        size_t entry = physical / large_page_bytes;
        if (!A9N_TEST_PDPE1GB && physical >= (UINT64_C(16) << 30))
        {
            assert(__kernel_pdpt[directory] == 0);
            continue;
        }
        assert(__kernel_pdpt[directory] & 1);
        uint64_t translated;
        if (A9N_TEST_PDPE1GB)
        {
            translated = (__kernel_pdpt[directory] & ~(gigabyte_page_bytes - 1))
                | (physical & (gigabyte_page_bytes - 1));
        }
        else
        {
            translated = (__kernel_pd[entry] & address_mask)
                | (physical & (large_page_bytes - 1));
        }
        assert(translated == physical);
    }
    return 0;
}
