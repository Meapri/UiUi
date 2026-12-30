#pragma once

#include "UiUiLinux/LumenGlassWire.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct lumen_glass_manager_v1;
struct lumen_glass_surface_v1;
struct wl_callback;
struct wl_surface;

namespace uiui::wayland {

// Hands the outer glass of one surface to the lumen-glass compositor plugin.
//
// Exactly one side draws a card's glass in every frame. The compositor is asked once each time the surface is
// shown, and the frame that needs the answer waits for it: glass that starts out as the client's and then
// changes hands would flash. From then on cards come and go without asking, and every frame carries its
// `activate` in the same commit. A refusal, a revocation or the plugin's absence brings the client glass back
// with the next frame. A refused list is not retried until its cards change (their geometry and opacity do not
// count) or the plugin comes back.
class LumenGlassClient {
    public:
    enum class State { Unavailable, Idle, Preparing, Active, Fallback };

    // What lies behind the glass: Light asks for light glass and dark ink, Dark for the opposite.
    // The values are lumen_glass_surface_v1.tone's.
    enum class BackdropTone : uint32_t { Light = 0, Dark = 1 };
    // `luma` is the perceptual luminance, from 0 (black) to 1 (white).
    using BackdropToneHandler = std::function<void(BackdropTone tone, float luma)>;

    // `requestFrame` asks for a frame because the owner of the glass changed.
    explicit LumenGlassClient(std::function<void()> requestFrame);
    ~LumenGlassClient();
    LumenGlassClient(const LumenGlassClient &) = delete;
    LumenGlassClient &operator=(const LumenGlassClient &) = delete;

    // The surface's cards in paint order, called from the frame that lays them out and before it draws.
    // An empty palette revision selects the system palette.
    void setCards(std::vector<GlassCard> cards, std::string paletteRevision = {});
    void setCards(std::span<const GlassCard> cards, std::string_view paletteRevision = {});

    // The cards an unmapped surface is about to show, called before setCards: the first frame of a fade has
    // none that is visible, and the answer should be there before the fade begins.
    void expectCards(std::vector<GlassCard> cards);
    void expectCards(std::span<const GlassCard> cards);

    // Whether the compositor draws this card's glass in the frame being prepared: draw no blur, material or
    // refraction for it. Valid from setCards until the frame is presented.
    bool isCompositorGlassActive(uint32_t cardId) const;

    State state() const;

    // The compositor confirmed the active list.
    bool isConfirmed() const {
        return confirmed_;
    }

    // The last refusal or revocation, empty after a successful prepare.
    const std::string &lastError() const {
        return error_;
    }

    // Called with the first tone since the surface was shown, which may precede its first frame, and whenever it
    // changes, not when only the luminance does. A plugin of protocol version 1 never tells.
    void setBackdropToneHandler(BackdropToneHandler handler);

    // Unknown until the compositor has looked, and again after a revocation or refusal, without the plugin
    // and while the surface is hidden.
    std::optional<BackdropTone> backdropTone() const {
        return backdropTone_;
    }

    // The latest luminance, meaningful while the tone is known.
    float backdropLuma() const {
        return backdropLuma_;
    }

    private:
    friend class LinuxSurface;
    friend class WaylandApp;

    struct Batch {
        uint32_t phase = 0;
        int32_t width = 0;
        int32_t height = 0;
        std::vector<GlassCard> cards;
        std::string palette;
        bool operator==(const Batch &) const = default;
    };

    // Non-owning description of a pending request, avoiding per-frame copies of cards_ and palette_.
    struct DueBatch {
        uint32_t phase = 0;
        int32_t width = 0;
        int32_t height = 0;
        const std::vector<GlassCard> *cards = nullptr;
        const std::string *palette = nullptr;
    };

    void attach(lumen_glass_manager_v1 *manager, wl_surface *surface);
    void detach();
    // Asks the compositor if it has to be asked, which takes no commit. True when it was: the answer precedes
    // that to a following wl_display.sync, and the frame should be drawn after it.
    bool sendPrepare(int32_t width, int32_t height);
    // Whether the next commit of a surface of this size has to carry a request.
    bool isDue(int32_t width, int32_t height) const;
    // Writes the due request; the caller commits. True when something was written.
    bool sendBeforeCommit(int32_t width, int32_t height);
    // That commit had no buffer and mapped nothing: the compositor has dropped its request.
    void commitWasLost();
    // The surface is about to be unmapped: writes a clear for the commit that detaches its buffer.
    void sendClearForHide();

    void finishSetCards();
    std::optional<DueBatch> due(int32_t width, int32_t height) const;
    void send(const DueBatch &batch);
    void fail(std::string error);
    void forgetBackdropTone();
    // Tells the tones from before a prepare from those that belong to its answer.
    void markPrepare();
    void dropPrepareMark();
    std::string key() const;

    static void onPrepared(void *, lumen_glass_surface_v1 *, uint32_t, uint32_t);
    static void onActive(void *, lumen_glass_surface_v1 *, uint32_t, uint32_t);
    static void onRejected(void *, lumen_glass_surface_v1 *, uint32_t, uint32_t, uint32_t);
    static void onRevoked(void *, lumen_glass_surface_v1 *, uint32_t);
    static void onBackdropTone(void *, lumen_glass_surface_v1 *, uint32_t, uint32_t);
    static void onPrepareMark(void *, wl_callback *, uint32_t);

    std::function<void()> requestFrame_;
    BackdropToneHandler backdropToneHandler_;
    // For the surface: the tone changed or was forgotten, except by sendClearForHide.
    std::function<void()> backdropToneDidChange_;
    std::optional<BackdropTone> backdropTone_;
    float backdropLuma_ = 0;
    lumen_glass_surface_v1 *glass_ = nullptr;
    State state_ = State::Idle;
    std::vector<GlassCard> cards_;
    std::vector<GlassCard> expected_;
    std::string palette_;
    // The last batch written and its serial.
    Batch last_;
    std::vector<uint8_t> wireBuffer_;
    uint64_t serial_ = 0;
    uint64_t clearSerial_ = 0;
    // The compositor may still hold a list that has to be cleared.
    bool serverHolds_ = false;
    bool prepareSent_ = false;
    // Comes back when everything sent before the last prepare has arrived.
    wl_callback *prepareMark_ = nullptr;
    // The compositor said yes since the surface was shown, and has not taken it back.
    bool accepted_ = false;
    bool confirmed_ = false;
    std::optional<std::string> refused_;
    std::string error_;
};

} // namespace uiui::wayland
