#include <stdio.h>
#include <stdint.h>
#include "fn_hook.h"
int target_rip(int); int target_jcc(int);
static FnHook H1, H2; static int calls;
static int hook_rip(int x){ calls++; return ((int(*)(int))H1.stub)(x); }
static int hook_jcc(int x){ calls++; return ((int(*)(int))H2.stub)(x); }
int main(){
  char why[96];
  int b1=target_rip(5), b2=target_jcc(0), b3=target_jcc(7);
  if(fn_hook_install(&H1,(uint64_t)target_rip,hook_rip,why,96)){printf("H1 fail %s\n",why);return 1;}
  if(fn_hook_install(&H2,(uint64_t)target_jcc,hook_jcc,why,96)){printf("H2 fail %s\n",why);return 1;}
  int a1=target_rip(5), a2=target_jcc(0), a3=target_jcc(7);
  printf("before %d %d %d | after %d %d %d | hook calls %d\n",b1,b2,b3,a1,a2,a3,calls);
  fn_hook_remove(&H1); fn_hook_remove(&H2);
  printf("removed: %d %d calls %d\n", target_rip(5), target_jcc(0), calls);
  return !(a1==b1&&a2==b2&&a3==b3&&calls==3);
}
