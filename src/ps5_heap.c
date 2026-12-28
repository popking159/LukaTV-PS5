#include <errno.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int sceKernelMapFlexibleMemory(void **addr, size_t len, int prot, int flags);
extern int sceKernelMunmap(void *addr, size_t len);
extern size_t sceKernelGetDirectMemorySize(void);
extern int sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                         size_t length, size_t alignment, int memory_type,
                                         int64_t *phys_addr);
extern int sceKernelMapDirectMemory(void **addr, size_t length, int prot, int flags,
                                    int64_t phys_addr, size_t alignment);
extern int sceKernelCheckedReleaseDirectMemory(int64_t phys_addr, size_t length);

#define HEAP_MAGIC_SLAB UINT64_C(0x4C554B41534C4142)  /* "LUKASLAB" */
#define HEAP_MAGIC_LARGE UINT64_C(0x4C554B414D4D4150) /* "LUKAMMAP" */

#define HEAP_PAGE_SIZE ((size_t)0x4000)         /* 16 KB PS5 page */
#define HEAP_ARENA_SIZE ((size_t)(4 * 1024 * 1024))
#define HEAP_NUM_BINS 11                        /* 64 .. 65536 bytes */
#define HEAP_MAX_SLAB_SIZE ((size_t)65536)
#define HEAP_MIN_ALIGN ((size_t)64)

typedef struct HeapHdr
{
    uint64_t magic;
    uint64_t guard;
    void *base;
    size_t map_len;      /* Large: OS mapping length; Slab: bin index (0..10) */
    size_t usable_size;  /* Usable payload bytes */
    int64_t phys_addr;   /* -1 for mmap, >= 0 for Direct Memory */
    uint64_t pad0;
    uint64_t pad1;
} HeapHdr;

_Static_assert(sizeof(HeapHdr) == 64, "HeapHdr must be exactly 64 bytes");

static atomic_flag g_heap_lock = ATOMIC_FLAG_INIT;
static void *g_bins[HEAP_NUM_BINS];
static uint8_t *g_arena_cur = NULL;
static uint8_t *g_arena_end = NULL;

static inline void heap_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&g_heap_lock, memory_order_acquire))
    {
        __builtin_ia32_pause();
    }
}

static inline void heap_unlock(void)
{
    atomic_flag_clear_explicit(&g_heap_lock, memory_order_release);
}

static inline size_t align_up(size_t value, size_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static inline size_t bin_payload_size(size_t bin)
{
    return HEAP_MIN_ALIGN << bin;
}

static inline size_t select_bin(size_t size)
{
    size_t bin = 0;
    while (bin + 1 < HEAP_NUM_BINS && bin_payload_size(bin) < size)
    {
        bin++;
    }
    return bin;
}

static void *os_alloc_pages(size_t length, int64_t *out_phys)
{
    if (length == 0 || length > SIZE_MAX - (HEAP_PAGE_SIZE - 1))
    {
        return NULL;
    }
    size_t rounded = align_up(length, HEAP_PAGE_SIZE);

    void *ptr = NULL;
    if (sceKernelMapFlexibleMemory(&ptr, rounded, 3 /* PROT_READ | PROT_WRITE */, 0) == 0 && ptr != NULL)
    {
        *out_phys = -1;
        return ptr;
    }

    /* Fallback: PS5 Direct Memory (WB_ONION = 0, CPU_READ|CPU_WRITE = 3) */
    size_t dm_size = sceKernelGetDirectMemorySize();
    if (dm_size == 0 || dm_size > (size_t)INT64_MAX)
    {
        return NULL;
    }
    int64_t phys = -1;
    if (sceKernelAllocateDirectMemory(0, (int64_t)dm_size, rounded, HEAP_PAGE_SIZE, 0, &phys) != 0)
    {
        return NULL;
    }
    void *mapped = NULL;
    if (sceKernelMapDirectMemory(&mapped, rounded, 3, 0, phys, HEAP_PAGE_SIZE) != 0 || mapped == NULL)
    {
        (void)sceKernelCheckedReleaseDirectMemory(phys, rounded);
        return NULL;
    }
    *out_phys = phys;
    return mapped;
}

static void os_free_pages(void *addr, size_t length, int64_t phys)
{
    if (addr == NULL || length == 0)
    {
        return;
    }
    (void)sceKernelMunmap(addr, length);
    if (phys >= 0)
    {
        (void)sceKernelCheckedReleaseDirectMemory(phys, length);
    }
}

static void *slab_alloc(size_t size)
{
    size_t bin = select_bin(size);
    size_t payload = bin_payload_size(bin);
    size_t stride = sizeof(HeapHdr) + payload;

    for (;;)
    {
        heap_lock();
        if (g_bins[bin] != NULL)
        {
            void *user = g_bins[bin];
            g_bins[bin] = *(void **)user;
            heap_unlock();

            if (payload <= 256)
            {
                memset(user, 0, payload);
            }
            else
            {
                *(void **)user = NULL;
            }

            HeapHdr *h = ((HeapHdr *)user) - 1;
            h->magic = HEAP_MAGIC_SLAB;
            h->guard = HEAP_MAGIC_SLAB ^ (uintptr_t)user;
            h->base = NULL;
            h->map_len = bin;
            h->usable_size = payload;
            h->phys_addr = -1;
            return user;
        }

        if (g_arena_cur != NULL && (size_t)(g_arena_end - g_arena_cur) >= stride)
        {
            uint8_t *slot = g_arena_cur;
            g_arena_cur += stride;
            heap_unlock();

            void *user = slot + sizeof(HeapHdr);
            HeapHdr *h = (HeapHdr *)slot;
            h->magic = HEAP_MAGIC_SLAB;
            h->guard = HEAP_MAGIC_SLAB ^ (uintptr_t)user;
            h->base = NULL;
            h->map_len = bin;
            h->usable_size = payload;
            h->phys_addr = -1;
            return user;
        }
        heap_unlock();

        /* Refill a new 4 MB arena outside the spinlock */
        int64_t phys = -1;
        uint8_t *arena = (uint8_t *)os_alloc_pages(HEAP_ARENA_SIZE, &phys);
        if (arena == NULL)
        {
            return NULL;
        }

        int free_redundant = 0;
        heap_lock();
        if (g_arena_cur != NULL && (size_t)(g_arena_end - g_arena_cur) >= stride)
        {
            /* Another thread refilled first */
            free_redundant = 1;
        }
        else
        {
            g_arena_cur = arena;
            g_arena_end = arena + HEAP_ARENA_SIZE;
        }
        heap_unlock();

        if (free_redundant)
        {
            os_free_pages(arena, HEAP_ARENA_SIZE, phys);
        }
    }
}

static void *large_alloc_aligned(size_t alignment, size_t size)
{
    if (alignment < HEAP_MIN_ALIGN)
    {
        alignment = HEAP_MIN_ALIGN;
    }
    if (size == 0)
    {
        size = 1;
    }
    /* Guard overflow for size + alignment + sizeof(HeapHdr) + page rounding */
    if (size > SIZE_MAX - alignment || size + alignment > SIZE_MAX - sizeof(HeapHdr) - HEAP_PAGE_SIZE)
    {
        errno = ENOMEM;
        return NULL;
    }
    size_t total = align_up(size + alignment + sizeof(HeapHdr), HEAP_PAGE_SIZE);

    int64_t phys = -1;
    void *base = os_alloc_pages(total, &phys);
    if (base == NULL)
    {
        errno = ENOMEM;
        return NULL;
    }

    uintptr_t start = (uintptr_t)base + sizeof(HeapHdr);
    uintptr_t aligned_user = (start + (uintptr_t)alignment - 1) & ~((uintptr_t)alignment - 1);
    HeapHdr *h = ((HeapHdr *)aligned_user) - 1;
    h->magic = HEAP_MAGIC_LARGE;
    h->guard = HEAP_MAGIC_LARGE ^ aligned_user;
    h->base = base;
    h->map_len = total;
    h->usable_size = ((uintptr_t)base + total) - aligned_user;
    h->phys_addr = phys;
    h->pad0 = 0;
    h->pad1 = 0;
    return (void *)aligned_user;
}

static inline HeapHdr *validate_header(void *ptr)
{
    if (ptr == NULL || (((uintptr_t)ptr) & 0xFU) != 0)
    {
        return NULL;
    }
    HeapHdr *h = ((HeapHdr *)ptr) - 1;
    if ((h->magic == HEAP_MAGIC_SLAB || h->magic == HEAP_MAGIC_LARGE) &&
        h->guard == (h->magic ^ (uintptr_t)ptr))
    {
        return h;
    }
    return NULL;
}

void *malloc(size_t size)
{
    if (size == 0)
    {
        size = 1;
    }
    if (size <= HEAP_MAX_SLAB_SIZE)
    {
        void *p = slab_alloc(size);
        if (p != NULL)
        {
            return p;
        }
    }
    return large_alloc_aligned(HEAP_MIN_ALIGN, size);
}

void *calloc(size_t nmemb, size_t size)
{
    if (nmemb != 0 && size > SIZE_MAX / nmemb)
    {
        errno = ENOMEM;
        return NULL;
    }
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p != NULL && total > 0)
    {
        memset(p, 0, total);
    }
    return p;
}

void free(void *ptr)
{
    HeapHdr *h = validate_header(ptr);
    if (h == NULL)
    {
        return;
    }

    uint64_t magic = h->magic;
    size_t map_len = h->map_len;
    void *base = h->base;
    int64_t phys = h->phys_addr;

    h->magic = 0;
    h->guard = 0;

    if (magic == HEAP_MAGIC_SLAB)
    {
        if (map_len < HEAP_NUM_BINS)
        {
            heap_lock();
            *(void **)ptr = g_bins[map_len];
            g_bins[map_len] = ptr;
            heap_unlock();
        }
        return;
    }

    os_free_pages(base, map_len, phys);
}

void *realloc(void *ptr, size_t size)
{
    if (ptr == NULL)
    {
        return malloc(size);
    }
    if (size == 0)
    {
        free(ptr);
        return NULL;
    }
    HeapHdr *h = validate_header(ptr);
    if (h == NULL)
    {
        return NULL;
    }
    if (size <= h->usable_size)
    {
        return ptr;
    }

    void *np = malloc(size);
    if (np == NULL)
    {
        return NULL;
    }
    size_t copy_len = h->usable_size < size ? h->usable_size : size;
    memcpy(np, ptr, copy_len);
    free(ptr);
    return np;
}

int posix_memalign(void **memptr, size_t alignment, size_t size)
{
    if (memptr == NULL)
    {
        return EINVAL;
    }
    if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0)
    {
        return EINVAL;
    }
    if (size == 0)
    {
        size = 1;
    }

    void *p = NULL;
    if (alignment <= HEAP_MIN_ALIGN && size <= HEAP_MAX_SLAB_SIZE)
    {
        p = slab_alloc(size);
    }
    if (p == NULL)
    {
        p = large_alloc_aligned(alignment, size);
    }
    if (p == NULL)
    {
        return ENOMEM;
    }
    *memptr = p;
    return 0;
}

void *aligned_alloc(size_t alignment, size_t size)
{
    if (alignment == 0)
    {
        alignment = sizeof(void *);
    }
    if (alignment < sizeof(void *))
    {
        alignment = sizeof(void *);
    }
    if ((alignment & (alignment - 1)) != 0)
    {
        errno = EINVAL;
        return NULL;
    }
    void *p = NULL;
    int rc = posix_memalign(&p, alignment, size);
    if (rc != 0)
    {
        errno = rc;
        return NULL;
    }
    return p;
}

void *memalign(size_t alignment, size_t size)
{
    return aligned_alloc(alignment, size);
}

char *strdup(const char *s)
{
    if (s == NULL)
    {
        return NULL;
    }
    size_t len = strlen(s) + 1;
    char *copy = (char *)malloc(len);
    if (copy == NULL)
    {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(copy, s, len);
    return copy;
}

char *strndup(const char *s, size_t n)
{
    if (s == NULL)
    {
        return NULL;
    }
    size_t len = strnlen(s, n);
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL)
    {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

int vasprintf(char **strp, const char *fmt, va_list ap)
{
    if (strp == NULL || fmt == NULL)
    {
        errno = EINVAL;
        return -1;
    }
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int needed = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);
    if (needed < 0)
    {
        *strp = NULL;
        return -1;
    }

    size_t len = (size_t)needed + 1;
    char *buf = (char *)malloc(len);
    if (buf == NULL)
    {
        *strp = NULL;
        errno = ENOMEM;
        return -1;
    }

    int written = vsnprintf(buf, len, fmt, ap);
    if (written < 0)
    {
        free(buf);
        *strp = NULL;
        return -1;
    }
    *strp = buf;
    return written;
}

int asprintf(char **strp, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int rc = vasprintf(strp, fmt, ap);
    va_end(ap);
    return rc;
}
