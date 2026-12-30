#include "UiUiLinux/LumenGlassClient.h"
#include "lumen-glass-v1-client-protocol.h"
#include <wayland-client.h>
#include <algorithm>
#include <utility>

namespace uiui::wayland {
namespace {
std::string reasonText(uint32_t reason) {
    switch (reason) {
        case LUMEN_GLASS_SURFACE_V1_REASON_OK:
            return "ok";
        case LUMEN_GLASS_SURFACE_V1_REASON_STALE:
            return "stale";
        case LUMEN_GLASS_SURFACE_V1_REASON_INVALID:
            return "invalid";
        case LUMEN_GLASS_SURFACE_V1_REASON_UNAVAILABLE:
            return "unavailable";
        case LUMEN_GLASS_SURFACE_V1_REASON_OVER_BUDGET:
            return "over_budget";
        case LUMEN_GLASS_SURFACE_V1_REASON_REVOKED_CONFIG:
            return "revoked_config";
        case LUMEN_GLASS_SURFACE_V1_REASON_REVOKED_SURFACE:
            return "revoked_surface";
        default:
            return "reason " + std::to_string(reason);
    }
}

constexpr uint32_t kPrepare = LUMEN_GLASS_SURFACE_V1_PHASE_PREPARE;
constexpr uint32_t kActivate = LUMEN_GLASS_SURFACE_V1_PHASE_ACTIVATE;
constexpr uint32_t kClear = LUMEN_GLASS_SURFACE_V1_PHASE_CLEAR;

uint64_t join(uint32_t high, uint32_t low) {
    return uint64_t(high) << 32 | low;
}
} // namespace

LumenGlassClient::LumenGlassClient(std::function<void()> requestFrame)
    : requestFrame_(std::move(requestFrame)) {}

LumenGlassClient::~LumenGlassClient() {
    detach();
}

LumenGlassClient::State LumenGlassClient::state() const {
    return glass_ ? state_ : State::Unavailable;
}

void LumenGlassClient::attach(lumen_glass_manager_v1 *manager, wl_surface *surface) {
    detach();
    static constexpr lumen_glass_surface_v1_listener listener{
        &onPrepared, &onActive, &onRejected, &onRevoked, &onBackdropTone
    };
    glass_ = lumen_glass_manager_v1_get_surface(manager, surface);
    lumen_glass_surface_v1_add_listener(glass_, &listener, this);
    if (!cards_.empty()) {
        state_ = State::Preparing;
        requestFrame_();
    }
}

void LumenGlassClient::detach() {
    if (!glass_) {
        return;
    }
    const bool wasActive = state_ == State::Active;
    dropPrepareMark();
    lumen_glass_surface_v1_destroy(glass_);
    glass_ = nullptr;
    state_ = State::Idle;
    serverHolds_ = prepareSent_ = accepted_ = confirmed_ = false;
    expected_.clear();
    refused_.reset();
    if (wasActive) {
        requestFrame_(); // Draws the client glass again.
    }
    forgetBackdropTone();
}

void LumenGlassClient::setBackdropToneHandler(BackdropToneHandler handler) {
    backdropToneHandler_ = std::move(handler);
}

void LumenGlassClient::forgetBackdropTone() {
    backdropLuma_ = 0;
    if (std::exchange(backdropTone_, std::nullopt) && backdropToneDidChange_) {
        backdropToneDidChange_();
    }
}

void LumenGlassClient::markPrepare() {
    dropPrepareMark();
    static constexpr wl_callback_listener listener{&onPrepareMark};
    prepareMark_ = wl_display_sync(wl_proxy_get_display(reinterpret_cast<wl_proxy *>(glass_)));
    if (prepareMark_) {
        wl_callback_add_listener(prepareMark_, &listener, this);
    }
}

void LumenGlassClient::dropPrepareMark() {
    if (auto *mark = std::exchange(prepareMark_, nullptr)) {
        wl_callback_destroy(mark);
    }
}

void LumenGlassClient::onPrepareMark(void *data, wl_callback *, uint32_t) {
    static_cast<LumenGlassClient *>(data)->dropPrepareMark();
}

// Identifies a list for "do not retry": which cards it has, not where they are.
std::string LumenGlassClient::key() const {
    std::string key = palette_ + '\n';
    for (const auto &card : cards_) {
        key += std::to_string(card.id) + ':' + std::to_string(static_cast<int>(card.profile)) + ':' +
               std::to_string(static_cast<int>(card.ink)) + ' ';
    }
    return key;
}

void LumenGlassClient::finishSetCards() {
    if (!glass_) {
        return;
    }
    if (cards_.empty()) {
        refused_.reset();
        state_ = expected_.empty() || accepted_ ? State::Idle : State::Preparing;
        return;
    }
    if (cards_.size() > glasswire::maxCards) {
        error_ = "more than 64 cards on one surface";
        refused_ = key();
        state_ = State::Fallback;
        return;
    }
    if (state_ == State::Idle && accepted_) {
        state_ = State::Active;
    } else if (state_ == State::Idle || (state_ == State::Fallback && refused_ != key())) {
        prepareSent_ = false;
        state_ = State::Preparing;
    }
}

void LumenGlassClient::setCards(std::vector<GlassCard> cards, std::string paletteRevision) {
    std::erase_if(cards, [](const GlassCard &card) { return !glasswire::encode(card); });
    cards_ = std::move(cards);
    palette_ = std::move(paletteRevision);
    finishSetCards();
}

void LumenGlassClient::setCards(std::span<const GlassCard> cards, std::string_view paletteRevision) {
    cards_.clear();
    for (const auto &card : cards) {
        if (glasswire::encode(card)) {
            cards_.push_back(card);
        }
    }
    palette_.assign(paletteRevision);
    finishSetCards();
}

void LumenGlassClient::expectCards(std::vector<GlassCard> cards) {
    if (!glass_ || state_ != State::Idle || accepted_) {
        return;
    }
    std::erase_if(cards, [](const GlassCard &card) { return !glasswire::encode(card); });
    if (cards.size() <= glasswire::maxCards) {
        expected_ = std::move(cards);
    }
}

void LumenGlassClient::expectCards(std::span<const GlassCard> cards) {
    if (!glass_ || state_ != State::Idle || accepted_) {
        return;
    }
    size_t valid = 0;
    for (const auto &card : cards) {
        valid += glasswire::encode(card).has_value() ? 1u : 0u;
    }
    if (valid <= glasswire::maxCards) {
        expected_.clear();
        for (const auto &card : cards) {
            if (glasswire::encode(card)) {
                expected_.push_back(card);
            }
        }
    }
}

bool LumenGlassClient::isCompositorGlassActive(uint32_t cardId) const {
    return glass_ && state_ == State::Active &&
           std::ranges::any_of(cards_, [&](const GlassCard &card) { return card.id == cardId; });
}

std::optional<LumenGlassClient::DueBatch> LumenGlassClient::due(int32_t width, int32_t height) const {
    if (!glass_) {
        return std::nullopt;
    }
    if (state_ == State::Active) {
        if (serverHolds_ && last_.phase == kActivate && last_.width == width && last_.height == height &&
            last_.cards == cards_ && last_.palette == palette_) {
            return std::nullopt;
        }
        return DueBatch{kActivate, width, height, &cards_, &palette_};
    }
    if (state_ == State::Preparing && !prepareSent_ && !serverHolds_) {
        return DueBatch{kPrepare, width, height, cards_.empty() ? &expected_ : &cards_, &palette_};
    }
    // A list from before the handshake started over, or one the cards left behind.
    if (serverHolds_ && !(state_ == State::Preparing && prepareSent_)) {
        return DueBatch{.phase = kClear};
    }
    return std::nullopt;
}

bool LumenGlassClient::sendPrepare(int32_t width, int32_t height) {
    const auto batch = due(width, height);
    if (!batch || batch->phase != kPrepare) {
        return false;
    }
    send(*batch);
    return true;
}

bool LumenGlassClient::isDue(int32_t width, int32_t height) const {
    return due(width, height).has_value();
}

bool LumenGlassClient::sendBeforeCommit(int32_t width, int32_t height) {
    const auto batch = due(width, height);
    if (!batch) {
        return false;
    }
    send(*batch);
    if (batch->phase == kClear && state_ == State::Preparing) {
        requestFrame_(); // The prepare follows with the next frame.
    }
    return true;
}

void LumenGlassClient::commitWasLost() {
    if (state_ == State::Active) {
        serverHolds_ = false;
    }
}

void LumenGlassClient::sendClearForHide() {
    if (glass_ && serverHolds_) {
        send(DueBatch{.phase = kClear});
    }
    dropPrepareMark();
    state_ = State::Idle;
    serverHolds_ = prepareSent_ = accepted_ = false;
    expected_.clear();
    refused_.reset();
    // The surface tells its delegate once it is hidden.
    backdropTone_.reset();
    backdropLuma_ = 0;
}

void LumenGlassClient::send(const DueBatch &batch) {
    const size_t count = batch.cards ? batch.cards->size() : 0;
    const char *paletteStr = batch.palette ? batch.palette->c_str() : "";
    wireBuffer_.resize(count * glasswire::cardBytes);
    for (size_t index = 0; index < count; ++index) {
        const auto &card = (*batch.cards)[index];
        // setCards dropped every card that does not encode.
        glasswire::store(*glasswire::encode(card), wireBuffer_.data() + index * glasswire::cardBytes);
        lumen_glass_surface_v1_set_profile(
            glass_, card.id, static_cast<uint32_t>(card.profile), paletteStr
        );
    }
    wl_array cards{
        .size = wireBuffer_.size(),
        .alloc = wireBuffer_.size(),
        .data = wireBuffer_.empty() ? nullptr : wireBuffer_.data(),
    };
    ++serial_;
    if (batch.phase == kPrepare && lumen_glass_surface_v1_get_version(glass_) >= 2) {
        markPrepare();
    }
    lumen_glass_surface_v1_replace(
        glass_,
        static_cast<uint32_t>(serial_ >> 32),
        static_cast<uint32_t>(serial_),
        batch.phase,
        batch.width,
        batch.height,
        &cards
    );
    last_.phase = batch.phase;
    last_.width = batch.width;
    last_.height = batch.height;
    if (batch.cards) {
        last_.cards.assign(batch.cards->begin(), batch.cards->end());
    } else {
        last_.cards.clear();
    }
    if (batch.palette) {
        last_.palette.assign(*batch.palette);
    } else {
        last_.palette.clear();
    }
    serverHolds_ = batch.phase != kClear;
    if (batch.phase == kClear) {
        clearSerial_ = serial_;
        confirmed_ = false;
    } else if (batch.phase == kPrepare) {
        prepareSent_ = true;
    }
}

void LumenGlassClient::fail(std::string error) {
    const bool wasActive = state_ == State::Active;
    error_ = std::move(error);
    refused_ = key();
    state_ = cards_.empty() ? State::Idle : State::Fallback;
    accepted_ = confirmed_ = false;
    expected_.clear();
    if (wasActive || serverHolds_) {
        requestFrame_();
    }
    forgetBackdropTone();
}

void LumenGlassClient::onPrepared(void *data, lumen_glass_surface_v1 *, uint32_t high, uint32_t low) {
    auto *self = static_cast<LumenGlassClient *>(data);
    if (self->state_ != State::Preparing || !self->prepareSent_ || self->last_.phase != kPrepare ||
        join(high, low) != self->serial_) {
        return;
    }
    self->error_.clear();
    self->accepted_ = true;
    self->serverHolds_ = false; // It has looked at the list, and keeps none before the first activate.
    self->expected_.clear();
    self->state_ = self->cards_.empty() ? State::Idle : State::Active;
    self->requestFrame_();
}

void LumenGlassClient::onActive(void *data, lumen_glass_surface_v1 *, uint32_t high, uint32_t low) {
    // Confirmation only: ownership moved with the activating commit.
    auto *self = static_cast<LumenGlassClient *>(data);
    if (self->state_ == State::Active && join(high, low) > self->clearSerial_) {
        self->confirmed_ = true;
    }
}

void LumenGlassClient::onRejected(
    void *data, lumen_glass_surface_v1 *, uint32_t high, uint32_t low, uint32_t reason
) {
    auto *self = static_cast<LumenGlassClient *>(data);
    if (join(high, low) <= self->clearSerial_ || (self->state_ == State::Preparing && !self->prepareSent_)) {
        return; // About a handshake that was abandoned.
    }
    // A refused prepare left nothing behind. A refused update leaves the last good list to clear.
    if (self->state_ == State::Preparing) {
        self->serverHolds_ = false;
    }
    if (self->state_ == State::Preparing || self->state_ == State::Active) {
        self->fail("rejected: " + reasonText(reason));
    }
}

void LumenGlassClient::onRevoked(void *data, lumen_glass_surface_v1 *, uint32_t reason) {
    auto *self = static_cast<LumenGlassClient *>(data);
    self->serverHolds_ = false;
    if (self->state_ == State::Preparing || self->state_ == State::Active) {
        self->fail("revoked: " + reasonText(reason));
    }
    self->forgetBackdropTone();
}

void LumenGlassClient::onBackdropTone(
    void *data, lumen_glass_surface_v1 *, uint32_t toneRaw, uint32_t lumaFixed
) {
    auto *self = static_cast<LumenGlassClient *>(data);
    // The compositor looks before it answers: then the first frame has the right ink.
    const bool answersPrepare =
        self->state_ == State::Preparing && self->prepareSent_ && !self->prepareMark_;
    if (!self->accepted_ && !answersPrepare) {
        return; // Still about the glass from before a hide, a refusal or a revocation.
    }
    const auto tone = toneRaw == LUMEN_GLASS_SURFACE_V1_TONE_DARK ? BackdropTone::Dark : BackdropTone::Light;
    self->backdropLuma_ = std::clamp(static_cast<float>(lumaFixed) / 1000.0f, 0.0f, 1.0f);
    if (self->backdropTone_ == tone) {
        return;
    }
    self->backdropTone_ = tone;
    if (self->backdropToneDidChange_) {
        self->backdropToneDidChange_();
    }
    // The delegate may have hidden the surface.
    if (self->backdropTone_ == tone && self->backdropToneHandler_) {
        self->backdropToneHandler_(tone, self->backdropLuma_);
    }
}

} // namespace uiui::wayland
