/*
 * The two helpers a C compiler may call on its own (for copying or
 * clearing a structure). The plugin links no C library, so they are here.
 * Console build only.
 */
typedef __SIZE_TYPE__ ns_size;

void *memset(void *destination, int value, ns_size count) {
    unsigned char *to = (unsigned char *)destination;

    while (count != 0) {
        *to++ = (unsigned char)value;
        count--;
    }
    return destination;
}

void *memcpy(void *destination, const void *source, ns_size count) {
    unsigned char *to = (unsigned char *)destination;
    const unsigned char *from = (const unsigned char *)source;

    while (count != 0) {
        *to++ = *from++;
        count--;
    }
    return destination;
}
