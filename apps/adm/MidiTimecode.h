// SAWTCH ADM - entree MIDI virtuelle "SAWTCH ADM Timecode" : Nuendo la voit comme une sortie MIDI et y envoie son MTC.
#pragma once
#import <CoreMIDI/CoreMIDI.h>
#include "AdmTimecode.h"
#include "LiveAudio.h"

namespace sawtch::live
{
class TimecodePort
{
public:
    ~TimecodePort() { close(); }
    bool open (sawtch::adm::MtcReader* r)
    {
        close();
        if (MIDIClientCreate (CFSTR ("SAWTCH ADM"), nullptr, nullptr, &client) != noErr) { client = 0; return false; }
        const MIDIReadBlock got = ^(const MIDIPacketList* l, void*) {
            const MIDIPacket* p = &l->packet[0];
            for (UInt32 i = 0; i < l->numPackets; ++i, p = MIDIPacketNext (p)) r->feed (p->data, p->length, seconds (p->timeStamp ? p->timeStamp : AudioGetCurrentHostTime()));
        };
        if (MIDIDestinationCreateWithBlock (client, CFSTR ("SAWTCH ADM Timecode"), &port, got) != noErr) { close(); return false; }
        MIDIObjectSetIntegerProperty (port, kMIDIPropertyUniqueID, 0x5354434D);   // toujours le meme : Nuendo retrouve le port ; refuse si une autre copie est ouverte, sans gravite
        return true;
    }
    void close() { if (port) MIDIEndpointDispose (port); if (client) MIDIClientDispose (client); port = 0; client = 0; }
private:
    MIDIClientRef client = 0; MIDIEndpointRef port = 0;
};
}
