// audio.h: sound on the Mac, for both modes. A mixer for
// wave streams and the General MIDI instruments of macOS.
//
// audio.mm has the functions, sound.h uses them. All may be called from the thread that runs Windows while
// the Mac asks for sound on another one. A stream is a number from waveNew().

#pragma once
#include <vector>

// wake: a buffer was finished. It is called from any thread and must return quickly.
void audioInit(bool live, void (*wake)());

// The guest's clock in seconds: drives the sound in a test, and where there is no sound device.
void audioTime(double seconds);

// Stops the output and completes the file of a recording.
void audioEnd();

// Devices opened (+1) and closed (-1): the output runs only while there are any.
void audioUse(int change);

// ---- Wave streams

// A new stream for `rate` samples a second, -1 if there is none free.
int waveNew(int rate);
void waveFree(int s);

// Adds a buffer: samples left, right, left, right from -1 to 1. id: any number, returned by waveDone().
// loopStart, loopEnd: first and last buffer of a part that is played `loops` times.
void waveAdd(int s, std::vector<float> stereo, unsigned id, bool loopStart, bool loopEnd, int loops);

// Pause, stop and return all buffers, leave the loop after this pass.
void wavePause(int s, bool on);
void waveReset(int s);
void waveBreak(int s);
void waveVolume(int s, float l, float r);

// Frames played since the last reset.
unsigned long long wavePos(int s);

// The next finished buffer, false if there is none.
bool waveDone(int &s, unsigned &id);

// Are there buffers that have not been played?
bool waveBusy(int s);

// ---- MIDI

// A message: status and two data bytes. midiReset() ends all notes on all channels.
void midiSend(int status, int a, int b);
void midiSysex(const unsigned char *p, int n);
void midiReset();
void midiVolume(float l, float r);
