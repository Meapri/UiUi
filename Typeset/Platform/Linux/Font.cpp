//
//  Typeset's Linux backend.
//

#include "Typeset/Font.h"
#include "Typeset/Platform/Linux/LinuxFont.h"
#include "Typeset/Source/Validation.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace typeset {
using detail::freetype::FaceRequest;
using detail::freetype::FamilyKind;

namespace {
double validPointSize(double pointSize) {
    if (!std::isfinite(pointSize) || pointSize <= 0 || pointSize > 16384) {
        throw std::invalid_argument("A font size must be finite, positive and at most 16384 points");
    }
    return pointSize;
}

// OpenType weights, 100 for UltraLight through 900 for Black.
int openTypeWeight(FontWeight weight) {
    return (static_cast<int>(weight) + 1) * 100;
}

FontWeight fontWeight(int openTypeWeight) {
    return static_cast<FontWeight>(std::clamp((openTypeWeight + 50) / 100, 1, 9) - 1);
}

// Resolves the faces of an edited copy of a font's storage.
std::shared_ptr<const Font::Storage> resolved(Font::Storage storage) {
    storage.faces = detail::freetype::faceSet(storage.request, storage.pointSize);
    if (!storage.faces) {
        throw std::runtime_error("The platform has no system font");
    }
    return std::make_shared<const Font::Storage>(std::move(storage));
}

Font::Storage systemStorage(FamilyKind kind, double pointSize, FontWeight weight) {
    Font::Storage storage;
    storage.pointSize = validPointSize(pointSize);
    storage.weight = weight;
    storage.request.kind = kind;
    storage.request.weight = openTypeWeight(weight);
    return storage;
}

struct SystemFontKey {
    uint64_t sizeBits = 0;
    uint8_t kind = 0;
    uint8_t weight = 0;

    bool operator==(const SystemFontKey &) const = default;
};

struct SystemFontKeyHash {
    size_t operator()(const SystemFontKey &key) const noexcept {
        return std::hash<uint64_t>{}(key.sizeBits) ^ (size_t(key.kind) << 1) ^ (size_t(key.weight) << 4);
    }
};

std::shared_ptr<const Font::Storage> cachedSystemFont(FamilyKind kind, double pointSize, FontWeight weight) {
    const double size = validPointSize(pointSize);
    struct Cache {
        std::mutex mutex;
        std::unordered_map<SystemFontKey, std::shared_ptr<const Font::Storage>, SystemFontKeyHash> fonts;
    };
    static Cache *const cache = new Cache;
    const SystemFontKey key{
        std::bit_cast<uint64_t>(size), static_cast<uint8_t>(kind), static_cast<uint8_t>(weight)
    };
    {
        std::lock_guard lock(cache->mutex);
        if (const auto found = cache->fonts.find(key); found != cache->fonts.end()) {
            return found->second;
        }
    }
    auto storage = resolved(systemStorage(kind, size, weight));
    std::lock_guard lock(cache->mutex);
    if (cache->fonts.size() >= 512) {
        cache->fonts.clear();
    }
    auto [it, inserted] = cache->fonts.emplace(key, std::move(storage));
    return it->second;
}
} // namespace

namespace detail::freetype {
Font withTabularFigures(const Font &font) {
    auto storage = linuxFont(font);
    storage.tabularFigures = true;
    return Font::Storage::font(std::make_shared<const Font::Storage>(std::move(storage)));
}

Font monospacedSystemFont(double pointSize, FontWeight weight) {
    return Font::Storage::font(cachedSystemFont(FamilyKind::Monospaced, pointSize, weight));
}
} // namespace detail::freetype

Font::Font() : Font(system(17)) {}

Font::Font(std::shared_ptr<const Storage> storage) : storage_(std::move(storage)) {}

Font Font::system(double pointSize, FontWeight weight) {
    return Font(cachedSystemFont(FamilyKind::System, pointSize, weight));
}

std::optional<Font> Font::named(std::string_view postScriptName, double pointSize) {
    Storage storage;
    storage.pointSize = validPointSize(pointSize);
    auto request = detail::freetype::requestForPostScriptName(postScriptName);
    if (!request) {
        return std::nullopt;
    }
    storage.request = std::move(*request);
    storage.weight = fontWeight(storage.request.weight);
    return Font(resolved(std::move(storage)));
}

Font Font::withSize(double pointSize) const {
    Storage storage = *storage_;
    storage.pointSize = validPointSize(pointSize);
    storage.leading.reset();
    return Font(resolved(std::move(storage)));
}

Font Font::withWeight(FontWeight weight) const {
    if (weight == storage_->weight) {
        return *this;
    }
    Storage storage = *storage_;
    storage.weight = weight;
    storage.request.weight = openTypeWeight(weight);
    storage.request.postScriptName.clear();
    return Font(resolved(std::move(storage)));
}

// The system fonts slant their upright outlines when the installed family has no italic face; a
// named family without one keeps its upright face.
Font Font::withItalic() const {
    if (isItalic() || (storage_->request.kind == FamilyKind::Named &&
                       !detail::freetype::hasItalicFace(storage_->request))) {
        return *this;
    }
    Storage storage = *storage_;
    storage.request.italic = true;
    storage.request.postScriptName.clear();
    return Font(resolved(std::move(storage)));
}

Font Font::withLeading(double leading) const {
    if (!std::isfinite(leading)) {
        throw std::invalid_argument("A font's leading must be finite");
    }
    Storage storage = *storage_;
    storage.leading = leading;
    return Font(std::make_shared<const Storage>(std::move(storage)));
}

double Font::pointSize() const {
    return storage_->pointSize;
}

FontWeight Font::weight() const {
    return storage_->weight;
}

bool Font::isItalic() const {
    return storage_->request.italic;
}

std::string Font::familyName() const {
    return storage_->request.kind == FamilyKind::Named ? storage_->request.family
                                                       : storage_->faces->primary()->description().family;
}

std::string Font::postScriptName() const {
    return storage_->faces->primary()->description().postScriptName;
}

double Font::ascender() const {
    return storage_->faces->primary()->metrics().ascent * storage_->pointSize;
}

double Font::descender() const {
    return -storage_->faces->primary()->metrics().descent * storage_->pointSize;
}

// The system font has no leading of its own, whichever family provides it.
double Font::leading() const {
    if (storage_->leading) {
        return *storage_->leading;
    }
    return storage_->request.kind == FamilyKind::Named
               ? storage_->faces->primary()->metrics().lineGap * storage_->pointSize
               : 0;
}

double Font::capHeight() const {
    return storage_->faces->primary()->metrics().capHeight * storage_->pointSize;
}

double Font::xHeight() const {
    return storage_->faces->primary()->metrics().xHeight * storage_->pointSize;
}

double Font::lineHeight() const {
    return ascender() - descender();
}

bool Font::operator==(const Font &other) const {
    return storage_ == other.storage_ ||
           (storage_->pointSize == other.storage_->pointSize && storage_->weight == other.storage_->weight &&
            storage_->request == other.storage_->request && storage_->leading == other.storage_->leading &&
            storage_->tabularFigures == other.storage_->tabularFigures);
}

const void *Font::platformFont() const {
    return storage_.get();
}
} // namespace typeset
