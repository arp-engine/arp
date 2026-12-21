#pragma once
#if defined(__EMSCRIPTEN__)
#include "core/io/atomic_file_service.h"

namespace arp::core::io {
// One IndexedDB key, one operation at a time on the browser main thread.
// A successful load (including missing) establishes a conditional-write baseline.
class BrowserSaveSlot final {
public:
    using Validate = bool (*)(const pmr::Vector<std::uint8_t>&, std::size_t, pmr::String&);

    BrowserSaveSlot(pmr::String key, std::size_t maxBytes, Validate validate);
    ~BrowserSaveSlot();
    BrowserSaveSlot(const BrowserSaveSlot&) = delete;
    BrowserSaveSlot& operator=(const BrowserSaveSlot&) = delete;

    bool load();
    bool save(const pmr::String& content);
    bool take(AtomicFileResult& result);

    const pmr::String& diagnostic() const { return diagnostic_; }

private:
    bool begin(const pmr::String* content);

    pmr::String key_;
    std::size_t maxBytes_;
    Validate validate_;
    pmr::String diagnostic_;
    bool pending_ = false;
    bool writable_ = false;
};
} // namespace arp::core::io
#endif
