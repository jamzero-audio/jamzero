#include "jamzero/network/secure_envelope.hpp"

#include <cstring>

namespace jamzero::network {

namespace {

constexpr uint8_t kMagic[3] = {'J', 'Z', 'E'};
constexpr uint64_t kMaxSequence = (uint64_t(1) << 48) - 1;

void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (56 - 8 * i));
}
uint32_t get32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
uint64_t get64(const uint8_t* p) { return (uint64_t(get32(p)) << 32) | get32(p + 4); }
uint64_t get48(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 6; ++i) v = (v << 8) | p[i];
    return v;
}

// Nonce: 6 zero bytes, then the 48-bit sequence as it is in the header
void nonceFor(const uint8_t* header, uint8_t nonce[crypto::kNonceBytes]) {
    std::memset(nonce, 0, 6);
    std::memcpy(nonce + 6, header + 16, 6);
}

}  // namespace

bool isEnvelope(const uint8_t* data, size_t size) noexcept {
    return size >= 4 && std::memcmp(data, kMagic, 3) == 0;
}

bool deriveSenderKey(const RoomKey& key, uint64_t sender, uint8_t out[crypto::kKeyBytes]) noexcept {
    uint8_t salt[15 + 4];
    std::memcpy(salt, "JamZero room v1", 15);
    put32(salt + 15, key.id);
    uint8_t info[6 + 8];
    std::memcpy(info, "sender", 6);
    put64(info + 6, sender);
    return crypto::hkdfSha256(salt, sizeof(salt), key.secret.data(), key.secret.size(), info, sizeof(info), out, crypto::kKeyBytes);
}

bool ReplayWindow::fresh(uint64_t seq) const noexcept {
    if (!any_ || seq > highest_) return true;
    const uint64_t back = highest_ - seq;
    if (back >= kSize) return false;
    return (bits_[back / 64] & (uint64_t(1) << (back % 64))) == 0;
}

void ReplayWindow::mark(uint64_t seq) noexcept {
    if (!any_) {
        any_ = true;
        highest_ = seq;
        bits_.fill(0);
        bits_[0] = 1;
        return;
    }
    if (seq > highest_) {
        const uint64_t shift = seq - highest_;
        if (shift >= kSize) {
            bits_.fill(0);
        } else {
            // Bit i = highest - i: moving the window ahead shifts every bit up by `shift`
            const size_t words = static_cast<size_t>(shift / 64);
            const unsigned bitsShift = static_cast<unsigned>(shift % 64);
            for (size_t i = bits_.size(); i-- > 0;) {
                uint64_t v = 0;
                if (i >= words) {
                    v = bits_[i - words] << bitsShift;
                    if (bitsShift != 0 && i > words) v |= bits_[i - words - 1] >> (64 - bitsShift);
                }
                bits_[i] = v;
            }
        }
        highest_ = seq;
        bits_[0] |= 1;
        return;
    }
    const uint64_t back = highest_ - seq;
    if (back < kSize) bits_[back / 64] |= uint64_t(1) << (back % 64);
}

bool EnvelopeSealer::setKey(const RoomKey& key) noexcept {
    clear();
    uint8_t s[8];
    if (key.id == 0 || !crypto::randomBytes(s, sizeof(s))) return false;
    uint64_t sender = get64(s);
    uint8_t k[crypto::kKeyBytes];
    const bool ok = deriveSenderKey(key, sender, k) && aead_.setKey(k);
    crypto::wipe(k, sizeof(k));
    if (!ok) return false;
    keyId_ = key.id;
    sender_ = sender;
    seq_ = 0;
    return true;
}

void EnvelopeSealer::clear() noexcept {
    aead_.clear();
    keyId_ = 0;
    sender_ = 0;
    seq_ = 0;
}

size_t EnvelopeSealer::seal(const uint8_t* in, size_t size, uint8_t* out, size_t capacity) noexcept {
    if (!aead_.hasKey() || size + kEnvelopeOverhead > capacity || seq_ > kMaxSequence) return 0;
    std::memcpy(out, kMagic, 3);
    out[3] = kEnvelopeVersion;
    put32(out + 4, keyId_);
    put64(out + 8, sender_);
    const uint64_t seq = seq_++;
    for (int i = 0; i < 6; ++i) out[16 + i] = static_cast<uint8_t>(seq >> (40 - 8 * i));
    uint8_t nonce[crypto::kNonceBytes];
    nonceFor(out, nonce);
    if (!aead_.seal(nonce, out, kEnvelopeHeaderBytes, in, size, out + kEnvelopeHeaderBytes)) return 0;
    return size + kEnvelopeOverhead;
}

struct EnvelopeOpener::Sender {
    uint32_t keyId = 0;  // 0 = free
    uint64_t sender = 0;
    uint64_t lastUse = 0;
    crypto::Aead aead;
    ReplayWindow window;
};

EnvelopeOpener::EnvelopeOpener() : senders_(new Sender[kMaxSenders]) {}
EnvelopeOpener::~EnvelopeOpener() = default;

void EnvelopeOpener::setKeys(const RoomKey* keys, size_t count) noexcept {
    keyCount_ = count < kMaxKeys ? count : kMaxKeys;
    for (size_t i = 0; i < keyCount_; ++i) keys_[i] = keys[i];
    for (size_t i = keyCount_; i < kMaxKeys; ++i) {
        crypto::wipe(keys_[i].secret.data(), keys_[i].secret.size());
        keys_[i] = RoomKey{};
    }
    for (size_t i = 0; i < kMaxSenders; ++i) {
        Sender& s = senders_[i];
        if (s.keyId == 0) continue;
        bool listed = false;
        for (size_t k = 0; k < keyCount_; ++k) listed = listed || keys_[k].id == s.keyId;
        if (!listed) {
            s.aead.clear();
            s.keyId = 0;
        }
    }
}

EnvelopeOpener::Result EnvelopeOpener::open(const uint8_t* in, size_t size, uint8_t* out, size_t capacity, size_t& outSize,
                                            uint64_t nowMs) noexcept {
    outSize = 0;
    if (size < kEnvelopeOverhead || !isEnvelope(in, size) || in[3] != kEnvelopeVersion || size - kEnvelopeOverhead > capacity) {
        ++stats_.malformed;
        return Result::Malformed;
    }
    const uint32_t keyId = get32(in + 4);
    const uint64_t sender = get64(in + 8);
    const uint64_t seq = get48(in + 16);
    const RoomKey* key = nullptr;
    for (size_t k = 0; k < keyCount_ && keyId != 0; ++k) {
        if (keys_[k].id == keyId) key = &keys_[k];
    }
    if (!key) {
        ++stats_.unknownKey;
        return Result::UnknownKey;
    }
    uint8_t nonce[crypto::kNonceBytes];
    nonceFor(in, nonce);
    const size_t plainSize = size - kEnvelopeOverhead;

    Sender* known = nullptr;
    for (size_t i = 0; i < kMaxSenders && !known; ++i) {
        if (senders_[i].keyId == keyId && senders_[i].sender == sender) known = &senders_[i];
    }
    if (known) {
        // The window is checked before and marked after the tag: a forged copy cannot take a sequence number
        if (!known->window.fresh(seq)) {
            ++stats_.replayed;
            return Result::Replayed;
        }
        if (!known->aead.open(nonce, in, kEnvelopeHeaderBytes, in + kEnvelopeHeaderBytes, size - kEnvelopeHeaderBytes, out)) {
            ++stats_.forged;
            return Result::Forged;
        }
        known->window.mark(seq);
        known->lastUse = ++useClock_;
        outSize = plainSize;
        ++stats_.opened;
        return Result::Ok;
    }

    // A sender not seen yet: derive its key (budgeted), keep it only once a packet of it authenticates
    if (nowMs >= budgetMs_ + 1000) {
        budgetMs_ = nowMs;
        budget_ = kDerivationsPerSecond;
    }
    if (budget_ == 0) {
        ++stats_.throttled;
        return Result::Throttled;
    }
    --budget_;
    ++stats_.derivations;
    Sender* slot = &senders_[0];
    for (size_t i = 0; i < kMaxSenders; ++i) {
        if (senders_[i].keyId == 0) {
            slot = &senders_[i];
            break;
        }
        if (senders_[i].lastUse < slot->lastUse) slot = &senders_[i];
    }
    uint8_t k[crypto::kKeyBytes];
    crypto::Aead aead;
    const bool derived = deriveSenderKey(*key, sender, k) && aead.setKey(k);
    crypto::wipe(k, sizeof(k));
    if (!derived) return Result::UnknownKey;
    if (!aead.open(nonce, in, kEnvelopeHeaderBytes, in + kEnvelopeHeaderBytes, size - kEnvelopeHeaderBytes, out)) {
        ++stats_.forged;
        return Result::Forged;
    }
    // Authentic: the slot takes this sender (its key is derived once more into the slot: Aead is not copyable)
    deriveSenderKey(*key, sender, k);
    slot->aead.setKey(k);
    crypto::wipe(k, sizeof(k));
    slot->keyId = keyId;
    slot->sender = sender;
    slot->window.reset();
    slot->window.mark(seq);
    slot->lastUse = ++useClock_;
    outSize = plainSize;
    ++stats_.opened;
    return Result::Ok;
}

}  // namespace jamzero::network
