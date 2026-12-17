# Hook relocation test (runs on a normal x86-64 Linux PC)
```bash
cp ../../np_logger/source/fn_hook.[ch] $GOLDHEN_SDK/include/{HDE64.h,Table64.h} $GOLDHEN_SDK/source/HDE64.c .
gcc -no-pie -fno-pie -I. -o t t.c fn_hook.c HDE64.c rip.s && ./t
```
It checks that hooking functions that start with RIP-relative loads and short jumps keeps their behavior identical.
