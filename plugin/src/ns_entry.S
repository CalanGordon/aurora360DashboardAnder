/*
 * Entry of the plugin's thread.
 *
 * The kernel calls a thread's start routine with the console calling
 * convention, which expects r14-r31 back in full 64 bits. The C code is
 * compiled for 32-bit PowerPC and saves only their low halves. Xenon
 * Forge's entry macro (src/sdk/crt/entry.inc, the same one that wraps
 * DllMain as _start) saves them in full and then calls the C function.
 */
#include "entry.inc"

	xbox360_entry ns_thread_entry, ns_thread_main
