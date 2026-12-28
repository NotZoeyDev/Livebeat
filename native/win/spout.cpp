#include "spout.h"

#include "SpoutDX.h"

#include <algorithm>
#include <new>
#include <string>

struct SpoutEnd {
    spoutDX spout;
};

// Spout numbers its pictures only where a program of its own has allowed that in the registry. Without numbers every
// look at a sender finds a "new" picture, so ours always have them, and those who receive them can tell as well.
struct Counting : spoutFrameCount {
    static void start(spoutFrameCount &frame) { frame.*(&Counting::m_bFrameCount) = true; }
};

static SpoutEnd *make(ID3D11Device *device) {
    SpoutEnd *end = new (std::nothrow) SpoutEnd;
    if (!end) return nullptr;
    Counting::start(end->spout.frame);
    end->spout.OpenDirectX11(device);
    return end;
}

SpoutEnd *spout_sender(ID3D11Device *device, const char *name) {
    SpoutEnd *end = make(device);
    if (end) end->spout.SetSenderName(name);
    return end;
}

int spout_send(SpoutEnd *sender, ID3D11Texture2D *texture) { return sender->spout.SendTexture(texture); }

const char *spout_name(SpoutEnd *sender) { return sender->spout.IsInitialized() ? sender->spout.GetName() : ""; }

void spout_sender_close(SpoutEnd *sender) {
    if (!sender) return;
    sender->spout.ReleaseSender();
    sender->spout.CloseDirectX11();
    delete sender;
}

SpoutEnd *spout_receiver(ID3D11Device *device, const char *name) {
    SpoutEnd *end = make(device);
    if (end) end->spout.SetReceiverName(name);
    return end;
}

ID3D11Texture2D *spout_receive(SpoutEnd *receiver, int *fresh) {
    *fresh = 0;
    if (!receiver->spout.ReceiveTexture()) return nullptr;
    // Asking also takes the note back; until then nothing more is received.
    const bool changed = receiver->spout.IsUpdated();
    *fresh = changed || receiver->spout.IsFrameNew();
    return receiver->spout.GetSenderTexture();
}

void spout_receiver_close(SpoutEnd *receiver) {
    if (!receiver) return;
    receiver->spout.ReleaseReceiver();
    receiver->spout.CloseDirectX11();
    delete receiver;
}

size_t spout_names(char *out, size_t cap) {
    spoutSenderNames names;
    std::set<std::string> all;
    names.GetSenderNames(&all);
    std::string text;
    for (const std::string &name : all) {
        if (!text.empty()) text += '\n';
        text += name;
    }
    memcpy(out, text.data(), (std::min)(text.size(), cap));
    return text.size();
}

int spout_is_sending(const char *name) {
    spoutSenderNames names;
    return names.FindSenderName(name);
}
