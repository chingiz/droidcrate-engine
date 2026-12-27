// Where a picture of Android's is in this program; in C, because Android's headers and ours name the same things
#include "../buffer.h"
void *droidcrate_map(buffer_handle_t handle) { struct buffer *b = buffer_of(handle); return b ? buffer_map(b) : NULL; }
