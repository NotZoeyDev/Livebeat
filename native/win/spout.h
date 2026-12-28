// A C door to Spout2's C++ classes. scripts/vendor.ps1 builds the other side, spout.cpp, into spout.lib.
// Everything here uses the device's immediate context, so call it with `win.context_lock` held.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ID3D11Device;
struct ID3D11Texture2D;
typedef struct SpoutEnd SpoutEnd; // a sender or a receiver

// The sender starts with its first picture. When another app sends under this name, a number is added.
SpoutEnd *spout_sender(struct ID3D11Device *device, const char *name);
int spout_send(SpoutEnd *sender, struct ID3D11Texture2D *texture);
// The name it really has, empty before the first picture.
const char *spout_name(SpoutEnd *sender);
void spout_sender_close(SpoutEnd *sender);

SpoutEnd *spout_receiver(struct ID3D11Device *device, const char *name);
// The last picture, or NULL while there is none. It stays the receiver's and is the same texture until the sender
// changes size. `fresh` tells whether it changed since the last call.
struct ID3D11Texture2D *spout_receive(SpoutEnd *receiver, int *fresh);
void spout_receiver_close(SpoutEnd *receiver);

// The names of all senders, one a line. Returns the whole length and copies what fits.
size_t spout_names(char *out, size_t cap);
int spout_is_sending(const char *name);

#ifdef __cplusplus
}
#endif
