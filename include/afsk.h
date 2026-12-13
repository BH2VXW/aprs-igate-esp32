/*
 * afsk.h - Bell 202 AFSK modem (1200 baud, mark 1200 Hz / space 2200 Hz).
 *
 * Ported from tools/model_afsk.py, the reference implementation, which is
 * validated against:
 *   - the radio's 300-3000 Hz audio band-pass
 *   - additive noise down to 16 dB SNR
 *   - transmitter tone offset up to +-150 Hz
 *   - random payloads, round trip bit-exact
 *
 * How it works
 * ------------
 * AX.25 uses NRZI: a ZERO bit causes the tone to switch, a ONE bit does
 * not.  The data therefore lives in the TRANSITIONS, so the receiver only
 * has to find and time the moments where the tone changes:
 *
 *     a transition marks a ZERO bit
 *     a gap of g symbol periods -> (g-1) ONE bits, then a ZERO bit
 *
 * Bit stuffing keeps this self-clocking: the transmitter forces a zero
 * after five consecutive ones, so a transition occurs at least every six
 * symbols, and six consecutive ones (impossible in stuffed data) can only
 * be a flag.
 *
 * To find the transitions the receiver correlates the input against both
 * tone references over a sliding window and subtracts the two energies:
 *
 *     diff[n] = |X_mark[n]|^2 - |X_space[n]|^2
 *
 * diff is positive while mark dominates and negative while space
 * dominates, so its zero crossings are the tone transitions.
 *
 * Two measured details matter (see tools/probe2.py):
 *   - The transition must be taken at the INTERPOLATED zero crossing of
 *     diff, not at the end of the correlator window.  The window's group
 *     delay is up to half a window (667 us = 0.8 symbol), which would
 *     destroy the symbol counting.
 *   - The zero crossing lags the true transition by a constant ~1 us, the
 *     same for dense and sparse transitions, so the lag cancels when the
 *     difference between consecutive transitions is taken.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <vector>

#include "ax25.h"

#if defined(HOST_BUILD)
/* The host self test is single threaded, so the queue needs no lock. */
class FrameQueueLock {
public:
    void begin() {}
    void lock() {}
    void unlock() {}
};
#else
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
/* The audio task fills the queue of decoded frames and the main task
 * empties it, so both sides have to take this mutex.  It is created in
 * begin(), while the heap is still healthy. */
class FrameQueueLock {
public:
    void begin() { if (!handle_) handle_ = xSemaphoreCreateMutex(); }
    void lock() { if (handle_) xSemaphoreTake(handle_, portMAX_DELAY); }
    void unlock() { if (handle_) xSemaphoreGive(handle_); }
private:
    SemaphoreHandle_t handle_ = nullptr;
};
#endif

namespace afsk {

constexpr size_t kMaxFrame = ax25::kMaxFrame;

/* Size of the received bit stream and of the scratch buffers.
 *
 * These used to be local arrays in tryExtract(), which put roughly 9 KB
 * on the stack of the receive task - far more than the task had, so the
 * first frame candidate overflowed the stack and the device rebooted.
 * Everything now lives in the object, which is static. */
constexpr size_t kMaxBits = 16384;          // raw (stuffed) bit stream
constexpr size_t kKeepBits = 12288;         // what is kept when trimming
constexpr size_t kMaxPayloadBits = 5200;    // a frame plus its stuffing
constexpr size_t kMaxFlags = 16;            // flag candidates remembered

/* ---------------------------------------------------------------- TX ---- */

/* Modulator: turns an AX.25 frame into PCM samples.
 *
 * The waveform is generated with continuous phase, as Bell 202 requires:
 * when the tone switches, the phase is carried over rather than reset.
 */
class Modulator {
public:
    void begin(int sample_rate, int amplitude);

    /* Queue a frame for transmission.  Returns false if the frame does not
     * fit in the internal buffer. */
    bool start(const uint8_t *frame, size_t len);

    bool busy() const { return pos_ < total_; }
    void abort();

    /* Fill up to n samples.  Returns the number written. */
    size_t render(int16_t *out, size_t n);

private:
    int sample_rate_ = 19200;
    int amplitude_ = 9000;
    std::vector<int16_t> buf_;
    size_t pos_ = 0;
    size_t total_ = 0;
};

/* ---------------------------------------------------------------- RX ---- */

/* Demodulator: turns PCM samples into AX.25 frames.
 *
 * feedSample() is called from the audio task; frames are collected in
 * receive() and taken out with takeFrame().
 */
class Demodulator {
public:
    void begin(int sample_rate, int window);

    void feedSample(int16_t sample);
    void feedSamples(const int16_t *samples, size_t n);

    /* Copy out one received frame.  Returns false when none is pending. */
    bool takeFrame(uint8_t *out, size_t cap, size_t *len);

    /* Diagnostics. */
    uint32_t transitions() const { return transitions_; }
    uint32_t frames() const { return frames_; }
    uint32_t crcErrors() const { return crc_errors_; }
    void reset();

private:
    void onTransition(uint32_t sample_index);
    void emitBit(uint8_t bit);
    void tryExtract();
    void trimBits();

    int sample_rate_ = 19200;
    int window_ = 32;

    // correlator state
    std::vector<int16_t> ring_;
    size_t ring_pos_ = 0;
    size_t ring_count_ = 0;
    std::vector<float> hann_;
    std::vector<float> cos_mark_, sin_mark_, cos_space_, sin_space_;

    float prev_diff_ = 0.0f;
    uint32_t prev_index_ = 0;
    bool have_prev_ = false;
    uint32_t sample_index_ = 0;

    // transition -> bit stream
    uint32_t last_transition_sample_ = 0;
    bool have_transition_ = false;
    std::vector<uint8_t> bits_;
    std::vector<size_t> flag_pos_;
    size_t scan_from_ = 0;            // next position that may start a flag

    // scratch buffers (never on the stack - see kMaxBits above)
    std::vector<uint8_t> unstuffed_;
    std::vector<uint8_t> frame_scratch_;
    ax25::Frame parsed_scratch_;

    // completed frames waiting to be collected
    std::vector<uint8_t> pending_;
    std::vector<size_t> pending_len_;
    FrameQueueLock queue_lock_;

    uint32_t transitions_ = 0;
    uint32_t frames_ = 0;
    uint32_t crc_errors_ = 0;
};

}  // namespace afsk
