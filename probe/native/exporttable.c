/* Does the host driver serve the "cudart interface" export table that cudart
 * 12.8 asks for? If it does, the bridge can hand PE code its own thunks for
 * each slot instead of refusing the call. */
#include <stdio.h>
#include <dlfcn.h>

typedef struct { unsigned char b[16]; } uuid_t;

int main(void)
{
    void *lib = dlopen("libcuda.so.1", RTLD_NOW);
    if (!lib) { printf("no libcuda\n"); return 1; }
    int (*cuInit)(unsigned) = dlsym(lib, "cuInit");
    int (*cuGetExportTable)(const void **, const uuid_t *) = dlsym(lib, "cuGetExportTable");
    if (!cuGetExportTable) { printf("no cuGetExportTable on host\n"); return 1; }
    printf("cuInit -> %d\n", cuInit(0));

    /* 6bd5fb6c-5bf4-e74a-8987-d93912fd9df9, little-endian field order */
    uuid_t id = {{0x6c,0xfb,0xd5,0x6b, 0xf4,0x5b, 0x4a,0xe7,
                  0x89,0x87,0xd9,0x39,0x12,0xfd,0x9d,0xf9}};
    const void *table = NULL;
    int rc = cuGetExportTable(&table, &id);
    printf("cuGetExportTable -> rc=%d table=%p\n", rc, table);
    if (rc == 0 && table)
    {
        const void *const *slots = table;
        for (int i = 0; i < 8; i++) printf("  slot[%d] = %p\n", i, slots[i]);
    }
    return 0;
}
