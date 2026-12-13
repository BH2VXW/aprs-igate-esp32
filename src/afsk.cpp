/*
 * afsk.cpp - Bell 202 AFSK modem.
 *
 * See afsk.h for the design notes; tools/model_afsk.py is the reference
 * implementation this file was ported from, and it is the authority on the
 * framing logic below.
 */
#include "afsk.h"

#include <math.h>
#include <string.h>
#include <vector>

#include "config.h"

namespace afsk {

// --------------------------------------------------------------------------
// helpers
// --------------------------------------------------------------------------

static const float kMarkHz = 1200.0f;
static const float kSpaceHz = 2200.0f;
static const float kBaud = 1200.0f;

// The flag octet 0x7E, LSB first.
static const uint8_t kFlagBits[8] = {0, 1, 1, 1, 1, 1, 1, 0};

// --------------------------------------------------------------------------
// Modulator
// --------------------------------------------------------------------------

void Modulator::begin(int sample_rate, int amplitude) {
    sample_rate_ = sample_rate;
    amplitude_ = amplitude;
}

bool Modulator::start(const uint8_t *frame, size_t len) {
    if (len == 0) return false;

    const size_t kPreZeros = AFSK_PREAMBLE_ZEROS;
    const size_t kPreFlags = AFSK_PREAMBLE_FLAGS;
    const size_t kPostFlags = AFSK_TRAILING_FLAGS;

    std::vector<uint8_t> bits;
    bits.reserve((kPreZeros + kPreFlags + kPostFlags) * 8 + len * 9 + 16);

    // 0x00 preamble octets: every symbol flips the tone, which gives the
    // receiver a strong clock reference.
    for (size_t i = 0; i < kPreZeros; i++) {
        for (int b = 0; b < 8; b++) bits.push_back(0);
    }
    // 0x7E flags: these delimit the frame.
    for (size_t i = 0; i < kPreFlags; i++) {
        for (int b = 0; b < 8; b++) bits.push_back(kFlagBits[b]);
    }
    // The frame itself, bit stuffed.
    {
        uint8_t ones = 0;
        for (size_t i = 0; i < len; i++) {
            for (int b = 0; b < 8; b++) {
                uint8_t bit = (uint8_t)((frame[i] >> b) & 1);
                bits.push_back(bit);
                if (bit) {
                    if (++ones == 5) {
                        bits.push_back(0);
                        ones = 0;
                    }
                } else {
                    ones = 0;
                }
            }
        }
    }
    for (size_t i = 0; i < kPostFlags; i++) {
        for (int b = 0; b < 8; b++) bits.push_back(kFlagBits[b]);
    }

    // NRZI: a zero toggles the tone.  The phase is carried across symbol
    // boundaries so the waveform is continuous-phase, as Bell 202 requires.
    const int sps = (int)(sample_rate_ / kBaud);
    float phase = 0.0f;
    float tone = kMarkHz;
    buf_.clear();
    buf_.reserve(bits.size() * (size_t)sps);
    for (size_t i = 0; i < bits.size(); i++) {
        if (bits[i] == 0) {
            tone = (tone == kMarkHz) ? kSpaceHz : kMarkHz;
        }
        float step = tone / (float)sample_rate_;
        for (int j = 0; j < sps; j++) {
            phase += step;
            buf_.push_back((int16_t)(amplitude_ * sinf(6.2831853f * phase)));
        }
    }
    pos_ = 0;
    total_ = buf_.size();
    return total_ > 0;
}

void Modulator::abort() {
    pos_ = total_ = 0;
    buf_.clear();
}

size_t Modulator::render(int16_t *out, size_t n) {
    size_t produced = 0;
    while (produced < n && pos_ < total_) {
        out[produced++] = buf_[pos_++];
    }
    return produced;
}

// --------------------------------------------------------------------------
// Demodulator
// --------------------------------------------------------------------------

void Demodulator::begin(int sample_rate, int window) {
    sample_rate_ = sample_rate;
    window_ = window;

    ring_.assign((size_t)window, 0);
    ring_pos_ = 0;
    ring_count_ = 0;

    hann_.resize((size_t)window);
    cos_mark_.resize((size_t)window);
    sin_mark_.resize((size_t)window);
    cos_space_.resize((size_t)window);
    sin_space_.resize((size_t)window);
    for (int i = 0; i < window; i++) {
        float fi = (float)i;
        hann_[i] = 0.5f - 0.5f * cosf(6.2831853f * fi / (float)window);
        float wm = 6.2831853f * kMarkHz * fi / (float)sample_rate;
        float ws = 6.2831853f * kSpaceHz * fi / (float)sample_rate;
        cos_mark_[i] = cosf(wm);
        sin_mark_[i] = sinf(wm);
        cos_space_[i] = cosf(ws);
        sin_space_[i] = sinf(ws);
    }

    // Allocate the scratch buffers once, here, so that the receive task
    // never has to ask the heap for memory while it is decoding.  These
    // buffers must NOT be local variables in tryExtract(): a 5 KB array on
    // a 4 KB task stack is exactly the stack overflow this replaces.
    bits_.reserve(kMaxBits);
    unstuffed_.assign(kMaxPayloadBits, 0);
    frame_scratch_.assign(kMaxFrame, 0);

    queue_lock_.begin();
    reset();
}

void Demodulator::reset() {
    ring_pos_ = 0;
    ring_count_ = 0;
    memset(ring_.data(), 0, ring_.size() * sizeof(int16_t));
    prev_diff_ = 0.0f;
    prev_index_ = 0;
    have_prev_ = false;
    sample_index_ = 0;
    last_transition_sample_ = 0;
    have_transition_ = false;
    bits_.clear();
    flag_pos_.clear();
    scan_from_ = 0;
    queue_lock_.lock();
    pending_.clear();
    pending_len_.clear();
    queue_lock_.unlock();
}

void Demodulator::feedSample(int16_t sample) {
    // Slide the analysis window.
    ring_[ring_pos_] = sample;
    ring_pos_ = (ring_pos_ + 1) % (size_t)window_;
    if (ring_count_ < (size_t)window_) ring_count_++;
    if (ring_count_ < (size_t)window_) return;

    // Correlate the window against both tone references.
    float em = 0, eq = 0, es = 0, sq = 0;
    size_t idx = ring_pos_;    // oldest sample first
    for (int j = 0; j < window_; j++) {
        float w = hann_[j] * (float)ring_[idx];
        em += w * cos_mark_[j];
        eq += w * sin_mark_[j];
        es += w * cos_space_[j];
        sq += w * sin_space_[j];
        idx = (idx + 1) % (size_t)window_;
    }
    float diff = (em * em + eq * eq) - (es * es + sq * sq);

    if (have_prev_) {
        bool prev_mark = prev_diff_ > 0;
        bool cur_mark = diff > 0;
        if (prev_mark != cur_mark) {
            // Interpolate the zero crossing of the energy difference.  This
            // is the transition instant, accurate to about a microsecond.
            float frac = 0.5f;
            if (prev_diff_ != diff) {
                frac = prev_diff_ / (prev_diff_ - diff);
            }
            uint32_t z = prev_index_ +
                         (uint32_t)(frac * (float)(sample_index_ - prev_index_));
            onTransition(z);
        }
    }
    prev_diff_ = diff;
    prev_index_ = sample_index_;
    have_prev_ = true;
    sample_index_++;
}

void Demodulator::feedSamples(const int16_t *samples, size_t n) {
    for (size_t i = 0; i < n; i++) feedSample(samples[i]);
}

void Demodulator::onTransition(uint32_t sample_index) {
    transitions_++;

    if (!have_transition_) {
        have_transition_ = true;
        last_transition_sample_ = sample_index;
        emitBit(0);
        return;
    }
    uint32_t delta = sample_index - last_transition_sample_;
    last_transition_sample_ = sample_index;

    // Symbol periods between the two transitions.  The sample rate is an
    // exact multiple of the baud rate (16 samples per symbol at 19.2 kHz),
    // so the count is exact.
    uint32_t sps = (uint32_t)(sample_rate_ / (int)kBaud);
    uint32_t n = (delta + sps / 2) / sps;
    if (n < 1) n = 1;
    if (n > 7) {
        // More than six ONE bits cannot occur in stuffed data, so the bit
        // stream is out of sync: drop it and start over.
        bits_.clear();
        flag_pos_.clear();
        scan_from_ = 0;
        have_transition_ = true;
        emitBit(0);
        return;
    }
    // (n-1) ONE bits, then the ZERO bit that this transition marks.
    for (uint32_t i = 1; i < n; i++) emitBit(1);
    emitBit(0);
}

/* Drop the oldest bits once the stream gets long, so that a channel with
 * nothing but noise cannot grow the buffer without bound.  The remembered
 * flag positions move with the bits. */
void Demodulator::trimBits() {
    if (bits_.size() <= kMaxBits) return;
    const size_t drop = bits_.size() - kKeepBits;
    bits_.erase(bits_.begin(), bits_.begin() + (long)drop);

    size_t kept = 0;
    for (size_t i = 0; i < flag_pos_.size(); i++) {
        if (flag_pos_[i] >= drop) flag_pos_[kept++] = flag_pos_[i] - drop;
    }
    flag_pos_.resize(kept);

    scan_from_ = scan_from_ > drop ? scan_from_ - drop : 0;
}

void Demodulator::emitBit(uint8_t bit) {
    bits_.push_back(bit);

    // Exactly one new position can have become a complete flag: the one
    // that starts eight bits back.  Searching the whole stream on every
    // bit, as this used to, cost far more than it found.
    const size_t n = bits_.size();
    if (n >= 8) {
        const size_t pos = n - 8;
        if (pos >= scan_from_) {
            bool is_flag = true;
            for (int k = 0; k < 8; k++) {
                if (bits_[pos + k] != kFlagBits[k]) {
                    is_flag = false;
                    break;
                }
            }
            scan_from_ = pos + 1;
            if (is_flag) {
                flag_pos_.push_back(pos);
                if (flag_pos_.size() > kMaxFlags) flag_pos_.erase(flag_pos_.begin());
                tryExtract();
            }
        }
    }
    trimBits();
}

void Demodulator::tryExtract() {
    // The preamble may mix 0x00 octets with 0x7E flags, and a run of zeros
    // has no delimiter of its own, so every candidate flag position is
    // tried and a frame is accepted only if its FCS checks out.
    //
    // Mirrors find_frames() in tools/model_afsk.py.
    //
    // Every buffer used here is a member of the object.  Local arrays would
    // put several kilobytes on the receive task's stack, which is what
    // used to overflow it and reboot the device.
    if (flag_pos_.size() < 2) return;

    // For each candidate start, the payload is everything up to the NEXT
    // flag.  Only the first frame whose FCS is valid is taken.
    for (size_t idx = 0; idx + 1 < flag_pos_.size(); idx++) {
        const size_t start = flag_pos_[idx] + 8;
        const size_t end = flag_pos_[idx + 1];
        if (end <= start) continue;
        if (end - start > unstuffed_.size()) continue;   // cannot be a frame

        // Destuff the payload bits and pack them into bytes.
        size_t un = ax25::destuff_bits(bits_.data() + start, end - start,
                                       unstuffed_.data(), unstuffed_.size());
        if (un < 16 * 8) continue;

        size_t flen = ax25::bits_to_bytes(unstuffed_.data(), un,
                                          frame_scratch_.data(),
                                          frame_scratch_.size());
        if (flen < 16) continue;

        if (!ax25::parse_ui(frame_scratch_.data(), flen, parsed_scratch_)) {
            crc_errors_++;
            continue;
        }
        frames_++;
        queue_lock_.lock();
        pending_.insert(pending_.end(), frame_scratch_.data(),
                        frame_scratch_.data() + flen);
        pending_len_.push_back(flen);
        queue_lock_.unlock();

        // Drop everything in front of the flag that closed the frame.  That
        // flag stays: it is also the opening flag of whatever comes next,
        // and it may close another frame on its own.
        bits_.erase(bits_.begin(), bits_.begin() + (long)end);
        flag_pos_.clear();
        flag_pos_.push_back(0);
        scan_from_ = 1;
        return;
    }
}

bool Demodulator::takeFrame(uint8_t *out, size_t cap, size_t *len) {
    queue_lock_.lock();
    if (pending_.empty()) {
        queue_lock_.unlock();
        return false;
    }
    size_t n = pending_len_.front();
    if (n > cap) {
        pending_.erase(pending_.begin(), pending_.begin() + (long)n);
        pending_len_.erase(pending_len_.begin());
        queue_lock_.unlock();
        return false;
    }
    memcpy(out, pending_.data(), n);
    *len = n;
    pending_.erase(pending_.begin(), pending_.begin() + (long)n);
    pending_len_.erase(pending_len_.begin());
    queue_lock_.unlock();
    return true;
}

}  // namespace afsk
