/* Preloaded into FreeSWITCH for the sanitizer run.
   - dlclose is a no-op so the module stays mapped and leak stacks keep their
     symbols.
   - the destructor asks for the leak check explicitly: on its own LeakSanitizer
     reported nothing for this process, even for a planted leak. run.py's caller
     requires the LEAKCHECK line, so a check that did not run cannot pass. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>

extern int __lsan_do_recoverable_leak_check(void);

int dlclose(void *handle) { (void) handle; return 0; }

__attribute__((destructor)) static void leakcheck(void) {
  if (strstr(program_invocation_name, "freeswitch")) {
    fprintf(stderr, "LEAKCHECK ran rc=%d\n", __lsan_do_recoverable_leak_check());
  }
}
