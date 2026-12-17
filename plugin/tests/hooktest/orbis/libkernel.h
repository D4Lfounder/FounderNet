#include <sys/mman.h>
#include <stdint.h>
static inline int sceKernelMmap(void *a, size_t l, int p, int f, int fd, long o, void **out){ void*m=mmap(a,l,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); if(m==MAP_FAILED) return -1; *out=m; return 0;}
static inline int sceKernelMunmap(void *a, size_t l){ return munmap(a,l);}
static inline int sceKernelMprotect(void *a, size_t l, int p){ return mprotect(a,l,PROT_READ|PROT_WRITE|PROT_EXEC);}
