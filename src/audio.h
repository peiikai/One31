// Sound on the Mac: a mixer for wave streams and the General MIDI instruments of macOS.
#pragma once
#include <vector>
void audioInit(bool live, void (*wake)());   // wake: a buffer was finished (called from any thread)
void audioTime(double seconds);              // the guest's clock: drives the sound in a test, and where there is no sound device
void audioEnd();
void audioUse(int change);                   // devices opened (+1) and closed (-1): the output runs only while there are any
int  waveNew(int rate); void waveFree(int s);
void waveAdd(int s, std::vector<float> stereo, unsigned id, bool loopStart, bool loopEnd, int loops);
void wavePause(int s, bool on); void waveReset(int s); void waveBreak(int s); void waveVolume(int s, float l, float r);
unsigned long long wavePos(int s);           // frames played since the last reset
bool waveDone(int &s, unsigned &id);         // next finished buffer
bool waveBusy(int s);
void midiSend(int status, int a, int b); void midiSysex(const unsigned char *p, int n); void midiReset(); void midiVolume(float l, float r);
